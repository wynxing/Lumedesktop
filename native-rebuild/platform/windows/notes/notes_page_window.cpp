#include "platform/windows/notes/notes_page_window.h"

#include "core/notes/markdown_doc.h"
#include "core/notes/notes_store.h"
#include "core/ui/zh_convert.h"
#include "platform/windows/local_settings_file_store.h"
#include "platform/windows/lume_resource.h"
#include "platform/windows/lume_window_ids.h"
#include "platform/windows/material/widget_material_runtime.h"
#include "platform/windows/native_ui/native_ui_controls.h"
#include "platform/windows/rounded_window_surface.h"
#include "platform/windows/widget_ui/LumeWidgetMenu.h"
#include "platform/windows/widget_ui/desktop_level.h"
#include "platform/windows/widget_ui/widget_snap_controller.h"
#include "vendor/nlohmann/json.hpp"

#include <dwmapi.h>
#include <gdiplus.h>
#include <imm.h>
#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <set>
#include <utility>
#include <vector>

namespace lume::platform::windows {
namespace {

constexpr wchar_t kClass[] = L"LumeNotesWindow";
constexpr wchar_t kStickyClass[] = L"LumeStickyNoteWindow";
constexpr UINT kReadySnapshotMsg = WM_APP + 0x6e1;
constexpr UINT_PTR kCloseTimer = 1;
constexpr UINT_PTR kSaveTimer = 2;
constexpr UINT_PTR kCaretTimer = 3;
constexpr float kCornerRadius = 22.f;
constexpr std::size_t kMaxChunkBytes = 3500;
constexpr std::size_t kMaxUndoDepth = 32;

void DesktopLevel(HWND window) { desktop_level::Place(window, false); }

std::wstring Utf8ToWide(std::string_view utf8) {
    if (utf8.empty()) return {};
    const int needed = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (needed <= 0) return {};
    std::wstring out(static_cast<std::size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), needed);
    return out;
}

std::string WideToUtf8(std::wstring_view wide) {
    if (wide.empty()) return {};
    const int needed = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return {};
    std::string out(static_cast<std::size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), out.data(), needed, nullptr, nullptr);
    return out;
}

std::wstring FormatDateShort(notes::Millis epochMs) {
    if (epochMs <= 0) return {};
    const auto ticks = (static_cast<std::uint64_t>(epochMs) + 11644473600000ULL) * 10000ULL;
    FILETIME ft{static_cast<DWORD>(ticks & 0xFFFFFFFFULL), static_cast<DWORD>(ticks >> 32)};
    FILETIME localFt{};
    SYSTEMTIME st{};
    if (!FileTimeToLocalFileTime(&ft, &localFt) || !FileTimeToSystemTime(&localFt, &st)) return {};
    wchar_t buf[32]{};
    swprintf(buf, 32, L"%02u/%02u %02u:%02u", st.wMonth, st.wDay, st.wHour, st.wMinute);
    return buf;
}

std::wstring FormatBytesLabel(std::size_t bytes) {
    wchar_t buf[32]{};
    if (bytes >= 1024u) {
        swprintf(buf, 32, L"%.1f KB", static_cast<double>(bytes) / 1024.0);
    } else {
        swprintf(buf, 32, L"%zu B", bytes);
    }
    return buf;
}

std::wstring StripCr(std::wstring_view text) {
    std::wstring out;
    out.reserve(text.size());
    for (wchar_t ch : text) {
        if (ch != L'\r') out.push_back(ch);
    }
    return out;
}

std::wstring SingleLineSanitized(std::wstring_view text) {
    std::wstring out;
    out.reserve(text.size());
    for (wchar_t ch : text) {
        if (ch != L'\r' && ch != L'\n' && ch != L'\0') out.push_back(ch);
    }
    return out;
}

bool ContainsFold(std::wstring_view haystack, std::wstring_view needle) {
    if (needle.empty()) return true;
    auto toLower = [](wchar_t ch) -> wchar_t {
        return (ch >= L'A' && ch <= L'Z') ? static_cast<wchar_t>(ch + (L'a' - L'A')) : ch;
    };
    if (needle.size() > haystack.size()) return false;
    for (std::size_t i = 0; i <= haystack.size() - needle.size(); ++i) {
        bool match = true;
        for (std::size_t j = 0; j < needle.size(); ++j) {
            if (toLower(haystack[i + j]) != toLower(needle[j])) {
                match = false;
                break;
            }
        }
        if (match) return true;
    }
    return false;
}

std::vector<std::string> SplitUtf8Chunks(const std::string& utf8, std::size_t maxChunk) {
    std::vector<std::string> chunks;
    if (utf8.empty()) {
        chunks.emplace_back();
        return chunks;
    }
    std::size_t pos = 0;
    while (pos < utf8.size()) {
        std::size_t end = std::min(utf8.size(), pos + maxChunk);
        if (end < utf8.size()) {
            while (end > pos && (static_cast<unsigned char>(utf8[end]) & 0xC0u) == 0x80u) {
                --end;
            }
            if (end == pos) end = std::min(utf8.size(), pos + maxChunk);
        }
        chunks.push_back(utf8.substr(pos, end - pos));
        pos = end;
    }
    return chunks;
}

// Toggles the N-th markdown task line (`- [ ]` <-> `- [x]`) directly in UTF-8 body,
// skipping fenced code blocks so examples inside ``` or ~~~ do not shift task indices.
bool ToggleTaskInBody(std::string& utf8Body, std::size_t targetTaskIndex) {
    std::size_t pos = 0;
    std::size_t taskIdx = 0;
    bool inFence = false;
    char fenceChar = 0;
    std::size_t fenceLen = 0;
    while (pos <= utf8Body.size()) {
        std::size_t eol = utf8Body.find('\n', pos);
        if (eol == std::string::npos) eol = utf8Body.size();
        std::size_t scan = pos;
        while (scan < eol && (utf8Body[scan] == ' ' || utf8Body[scan] == '\t')) ++scan;
        if (scan + 3 <= eol && (utf8Body[scan] == '`' || utf8Body[scan] == '~')) {
            const char ch = utf8Body[scan];
            std::size_t run = 0;
            while (scan + run < eol && utf8Body[scan + run] == ch) ++run;
            if (run >= 3) {
                if (!inFence) {
                    inFence = true;
                    fenceChar = ch;
                    fenceLen = run;
                } else if (ch == fenceChar && run >= fenceLen) {
                    inFence = false;
                }
                if (eol >= utf8Body.size()) break;
                pos = eol + 1;
                continue;
            }
        }
        if (!inFence && scan + 5 <= eol &&
            (utf8Body[scan] == '-' || utf8Body[scan] == '*' || utf8Body[scan] == '+') &&
            utf8Body[scan + 1] == ' ' && utf8Body[scan + 2] == '[' &&
            (utf8Body[scan + 3] == ' ' || utf8Body[scan + 3] == 'x' || utf8Body[scan + 3] == 'X') &&
            utf8Body[scan + 4] == ']') {
            if (taskIdx == targetTaskIndex) {
                utf8Body[scan + 3] = (utf8Body[scan + 3] == ' ') ? 'x' : ' ';
                return true;
            }
            ++taskIdx;
        }
        if (eol >= utf8Body.size()) break;
        pos = eol + 1;
    }
    return false;
}

bool IsHighSurrogate(wchar_t ch) noexcept { return ch >= 0xD800 && ch <= 0xDBFF; }
bool IsLowSurrogate(wchar_t ch) noexcept { return ch >= 0xDC00 && ch <= 0xDFFF; }

struct NoteSummaryItem {
    std::string id;
    std::wstring title;
    std::wstring preview;
    notes::Millis createdAt = 0;
    notes::Millis updatedAt = 0;
    std::size_t chars = 0;
    std::size_t bytes = 0;
};

struct ActiveNoteDoc {
    std::string id;
    std::wstring title;
    std::string bodyUtf8;
    std::wstring bodyWide;
    notes::Millis createdAt = 0;
    notes::Millis updatedAt = 0;
};

struct TextEditor {
    std::wstring text;
    std::size_t cursor = 0;
    std::size_t anchor = 0;
    float scrollY = 0.f;
    bool multiLine = false;
    std::vector<std::wstring> undo;

    void Reset(std::wstring initial) {
        text = multiLine ? StripCr(initial) : SingleLineSanitized(initial);
        cursor = text.size();
        anchor = cursor;
        scrollY = 0.f;
        undo.clear();
    }

    void Clamp() noexcept {
        cursor = std::min(cursor, text.size());
        anchor = std::min(anchor, text.size());
    }

    bool HasSelection() const noexcept { return cursor != anchor; }
    std::pair<std::size_t, std::size_t> SelectionRange() const noexcept {
        return {std::min(cursor, anchor), std::max(cursor, anchor)};
    }

    void PushUndo() {
        if (!undo.empty() && undo.back() == text) return;
        if (undo.size() >= kMaxUndoDepth) undo.erase(undo.begin());
        undo.push_back(text);
    }

    bool Undo() {
        if (undo.empty()) return false;
        text = std::move(undo.back());
        undo.pop_back();
        cursor = text.size();
        anchor = cursor;
        return true;
    }

    bool DeleteSelection() {
        Clamp();
        if (!HasSelection()) return false;
        PushUndo();
        const auto [lo, hi] = SelectionRange();
        text.erase(lo, hi - lo);
        cursor = anchor = lo;
        return true;
    }

    void Insert(std::wstring_view value) {
        std::wstring clean = multiLine ? StripCr(value) : SingleLineSanitized(value);
        if (clean.empty()) return;
        Clamp();
        PushUndo();
        if (HasSelection()) {
            const auto [lo, hi] = SelectionRange();
            text.erase(lo, hi - lo);
            cursor = anchor = lo;
        }
        text.insert(cursor, clean);
        cursor += clean.size();
        anchor = cursor;
    }

    bool Backspace() {
        Clamp();
        if (HasSelection()) return DeleteSelection();
        if (cursor == 0) return false;
        PushUndo();
        std::size_t prev = cursor - 1;
        if (prev > 0 && IsLowSurrogate(text[prev]) && IsHighSurrogate(text[prev - 1])) --prev;
        text.erase(prev, cursor - prev);
        cursor = anchor = prev;
        return true;
    }

    bool DeleteForward() {
        Clamp();
        if (HasSelection()) return DeleteSelection();
        if (cursor >= text.size()) return false;
        PushUndo();
        std::size_t next = cursor + 1;
        if (next < text.size() && IsHighSurrogate(text[cursor]) && IsLowSurrogate(text[next])) ++next;
        text.erase(cursor, next - cursor);
        anchor = cursor;
        return true;
    }

    void MoveBy(int delta, bool extend) noexcept {
        Clamp();
        std::size_t next = cursor;
        if (delta < 0 && next > 0) {
            --next;
            if (next > 0 && IsLowSurrogate(text[next]) && IsHighSurrogate(text[next - 1])) --next;
        } else if (delta > 0 && next < text.size()) {
            ++next;
            if (next < text.size() && IsLowSurrogate(text[next]) && IsHighSurrogate(text[next - 1])) ++next;
        }
        cursor = next;
        if (!extend) anchor = cursor;
    }

    void MoveLineBoundary(bool toEnd, bool extend) noexcept {
        Clamp();
        if (!multiLine) {
            cursor = toEnd ? text.size() : 0;
        } else if (!toEnd) {
            const auto pos = text.rfind(L'\n', cursor > 0 ? cursor - 1 : 0);
            cursor = (cursor == 0 || pos == std::wstring::npos) ? 0 : pos + 1;
        } else {
            const auto pos = text.find(L'\n', cursor);
            cursor = pos == std::wstring::npos ? text.size() : pos;
        }
        if (!extend) anchor = cursor;
    }

    void ComputeLineCol(int& outLine, int& outCol) const noexcept {
        const std::size_t limit = std::min(cursor, text.size());
        int line = 1;
        int col = 1;
        for (std::size_t i = 0; i < limit; ++i) {
            if (text[i] == L'\n') {
                ++line;
                col = 1;
            } else if (!IsLowSurrogate(text[i])) {
                ++col;
            }
        }
        outLine = line;
        outCol = col;
    }

    std::wstring SelectedText() const {
        if (!HasSelection()) return {};
        const auto [lo, hi] = SelectionRange();
        return text.substr(lo, hi - lo);
    }
};

struct RenderedBlock {
    notes::Block block;
    std::wstring text;
    Microsoft::WRL::ComPtr<IDWriteTextLayout> layout;
    native_ui::UiRect rect{};
    native_ui::UiRect checkRect{};
    std::size_t taskIndex = 0;
    bool hasTask = false;
    bool ordered = false;
    std::size_t orderNumber = 0;
};

enum class ViewMode { Edit, Split, Preview };

} // namespace

struct NotesPageWindow::State : std::enable_shared_from_this<State> {
    HWND hwnd = nullptr;
    MessageHandler onMessage;
    std::function<void()> closed;
    NotesPageOptions options;

    native_ui::NativeSurface surface;
    native_ui::UiInteractionState ui;
    std::vector<native_ui::UiControl> controls;
    WidgetMaterialRuntime material;
    WidgetSnapController snap;

    bool darkTheme = true;
    std::string language = "zh-CN";

    bool ready = false;
    bool closing = false;
    bool closeRequested = false;
    bool transparentHost = false;
    bool dragSelecting = false;

    // Move/snap anchor state
    POINT moveCursor{};
    RECT moveOrigin{};
    bool moveAnchored = false;

    // Manager & sticky state
    bool sidebarOpen = true;
    ViewMode mode = ViewMode::Split;
    bool compactEditing = false;
    bool pinnedActive = false;
    bool conflict = false;
    bool dirty = false;
    bool editedDuringSave = false;
    bool saveInFlight = false;
    std::string pendingAction;
    std::string pendingActionId;
    std::string loadStatus;
    std::string errorCode;
    std::wstring noticeText;
    std::string activeId;
    notes::Millis baseUpdatedAt = 0;
    bool loadedOnce = false;

    std::vector<NoteSummaryItem> notes;
    std::set<std::string> desktopIds;
    std::string pinnedId;

    TextEditor searchBox;
    TextEditor titleBox;
    TextEditor bodyBox;
    enum class FocusTarget { None, Search, Title, Body } focus = FocusTarget::None;

    // IME deduplication (only blocks WM_CHAR mirroring an active IME result within 80ms)
    std::wstring imeComposition;
    std::wstring lastImeCommitted;
    ULONGLONG lastImeTick = 0;
    bool caretVisible = true;

    // Scroll & virtualized geometry
    float sidebarScrollY = 0.f;
    float previewScrollY = 0.f;
    float previewTotalH = 0.f;
    float editorTotalH = 0.f;
    native_ui::UiRect captionDragRect{};
    native_ui::UiRect searchRect{};
    native_ui::UiRect titleRect{};
    native_ui::UiRect sidebarListRect{};
    native_ui::UiRect editorPaneRect{};
    native_ui::UiRect previewPaneRect{};
    std::vector<RenderedBlock> previewBlocks;
    std::string markdownSourceUtf8;
    bool previewDirty = true;

    // Layout text caching for active editor & caret coordinates
    Microsoft::WRL::ComPtr<IDWriteTextLayout> editorLayout;
    float editorLayoutW = 0.f;
    std::wstring editorLayoutStr;

    bool Compact() const noexcept { return !options.noteId.empty(); }

    std::wstring Tr(std::wstring_view zhCn, std::wstring_view en) const {
        if (language == "en") return std::wstring(en);
        if (language == "zh-TW") return lume::ui::ToTraditional(zhCn);
        return std::wstring(zhCn);
    }

    void LoadPreferencesFromDisk() {
        LocalSettingsFileStore files;
        std::string raw;
        if (!files.ReadBounded(GetApplicationSettingsPath(), 65536, raw)) return;
        try {
            const auto j = nlohmann::json::parse(raw);
            if (j.is_object()) {
                if (j.contains("uiTheme") && j["uiTheme"].is_string()) {
                    darkTheme = (j["uiTheme"].get<std::string>() != "light-blue");
                }
                if (j.contains("language") && j["language"].is_string()) {
                    language = j["language"].get<std::string>();
                }
            }
        } catch (...) {
        }
    }

    native_ui::ThemePalette BuildPalette() const noexcept {
        auto p = native_ui::MakeThemePalette(darkTheme);
        if (surface.UsesDirectComposition()) {
            const bool glassReady = transparentHost && material.State() == WidgetMaterialState::Ready;
            if (glassReady) {
                p.backdropTint = darkTheme
                    ? D2D1::ColorF(0.06f, 0.07f, 0.09f, 0.24f)
                    : D2D1::ColorF(0.95f, 0.96f, 0.98f, 0.34f);
                p.surface = darkTheme
                    ? D2D1::ColorF(0.10f, 0.11f, 0.14f, 0.42f)
                    : D2D1::ColorF(0.98f, 0.98f, 1.0f, 0.56f);
            }
        }
        return p;
    }

    TextEditor* FocusedEditor() noexcept {
        switch (focus) {
        case FocusTarget::Search: return &searchBox;
        case FocusTarget::Title: return &titleBox;
        case FocusTarget::Body: return &bodyBox;
        case FocusTarget::None: return nullptr;
        }
        return nullptr;
    }

    widget::Preferences Bounds() const {
        auto result = options.preferences;
        RECT rect{};
        if (hwnd && GetWindowRect(hwnd, &rect)) {
            const auto dpi = static_cast<int>(GetDpiForWindow(hwnd));
            result.x = rect.left;
            result.y = rect.top;
            result.placed = true;
            result.width = MulDiv(rect.right - rect.left, 96, dpi ? dpi : 96);
            result.height = MulDiv(rect.bottom - rect.top, 96, dpi ? dpi : 96);
        }
        return result;
    }

    void UpdateMaterial() {
        if (!hwnd || closing || !transparentHost) return;
        LumeMaterialParameters p{};
        p.size = sizeof(p);
        p.owner = hwnd;
        p.frosted = !Compact() || options.preferences.frosted ? 1u : 0u;
        p.studioScope = glass_scope::Notes;
        p.opticalProfile = 1;
        p.lightForeground = darkTheme ? 1u : 0u;
        p.cornerRadius = kCornerRadius;
        BOOL animation = TRUE;
        SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &animation, 0);
        p.reducedMotion = animation ? 0u : 1u;
        if (material.State() == WidgetMaterialState::Detached)
            material.Attach(p);
        else
            material.Update(p);
    }

    void SendCommand(const nlohmann::json& cmd) {
        if (closing || !onMessage) return;
        const std::wstring payload = Utf8ToWide(cmd.dump(-1, ' ', true));
        onMessage(payload);
    }

    void SendSimpleAction(std::string_view action) {
        SendCommand({{"version", 1}, {"scope", "notes"}, {"action", action}});
    }

    void SendIdAction(std::string_view action, const std::string& id) {
        if (!notes::ValidId(id)) return;
        SendCommand({{"version", 1}, {"scope", "notes"}, {"action", action}, {"id", id}});
    }

    void MarkDirtyAndScheduleSave() {
        dirty = true;
        if (saveInFlight) editedDuringSave = true;
        previewDirty = true;
        editorLayout.Reset();
        noticeText = Tr(L"未保存", L"Unsaved");
        if (hwnd) SetTimer(hwnd, kSaveTimer, 700, nullptr);
    }

    bool FlushSave(bool ignoreBase = false) {
        if (hwnd) KillTimer(hwnd, kSaveTimer);
        if (activeId.empty() || !notes::ValidId(activeId) || saveInFlight) return false;
        const std::string titleUtf8 = WideToUtf8(SingleLineSanitized(titleBox.text));
        const std::string bodyUtf8 = WideToUtf8(bodyBox.text);
        if (titleUtf8.size() > notes::MaxTitleBytes || bodyUtf8.size() > notes::MaxBodyBytes) {
            noticeText = Tr(L"超出长度限制", L"Size limit exceeded");
            return false;
        }
        const auto chunks = SplitUtf8Chunks(bodyUtf8, kMaxChunkBytes);
        const int count = static_cast<int>(chunks.size());
        saveInFlight = true;
        editedDuringSave = false;
        noticeText = Tr(L"正在保存…", L"Saving…");
        for (int i = 0; i < count; ++i) {
            nlohmann::json cmd{
                {"version", 1},
                {"scope", "notes"},
                {"action", "save"},
                {"id", activeId},
                {"title", titleUtf8},
                {"part", chunks[static_cast<std::size_t>(i)]},
                {"index", i},
                {"count", count}};
            if (!ignoreBase && baseUpdatedAt > 0) {
                cmd["baseUpdatedAt"] = baseUpdatedAt;
            }
            SendCommand(cmd);
        }
        return true;
    }

    void SetDesktopEditing(bool editing) {
        if (!Compact()) return;
        if (compactEditing == editing) return;
        if (!editing && dirty) FlushSave();
        compactEditing = editing;
        options.edit = editing;
        if (hwnd) {
            window_layer::Register(hwnd, editing ? window_layer::Kind::Editor : window_layer::Kind::Desktop);
            if (editing) {
                SetForegroundWindow(hwnd);
                focus = FocusTarget::Body;
            } else {
                focus = FocusTarget::None;
                DesktopLevel(hwnd);
            }
        }
        previewDirty = true;
        Invalidate();
    }

    void ApplyLoadedNote(const nlohmann::json& j) {
        const std::string id = j.value("id", std::string{});
        if (!notes::ValidId(id)) return;
        activeId = id;
        baseUpdatedAt = j.value("updatedAt", notes::Millis{0});
        titleBox.multiLine = false;
        titleBox.Reset(Utf8ToWide(j.value("title", std::string{})));
        bodyBox.multiLine = true;
        bodyBox.Reset(Utf8ToWide(j.value("body", std::string{})));
        editorLayout.Reset();
        dirty = false;
        conflict = false;
        previewDirty = true;
        loadedOnce = true;
        if (Compact()) {
            focus = compactEditing ? FocusTarget::Body : FocusTarget::None;
        } else if (mode != ViewMode::Preview) {
            focus = FocusTarget::Body;
        }
        Invalidate();
    }

    void Post(const std::wstring& json) {
        if (closing) return;
        try {
            const auto j = nlohmann::json::parse(WideToUtf8(json));
            if (!j.is_object() || j.value("version", 0) != 1) return;
            const std::string type = j.value("type", std::string{});
            if (type == "notes-close") {
                if (dirty || saveInFlight) {
                    closeRequested = true;
                    const bool armed = saveInFlight || FlushSave();
                    if (!armed) {
                        closeRequested = false;
                        Invalidate();
                        return;
                    }
                    if (hwnd) SetTimer(hwnd, kCloseTimer, 2500, nullptr);
                } else if (hwnd) {
                    DestroyWindow(hwnd);
                }
                return;
            }
            if (type == "notes-note" || type == "notes-update") {
                const std::string incomingId = j.value("id", std::string{});
                if (Compact() && incomingId != options.noteId) return;
                if (type == "notes-update" && dirty && incomingId == activeId) {
                    // Preserve uncommitted edits while flagging remote change.
                    Invalidate();
                    return;
                }
                if (type == "notes-note" || activeId.empty() || incomingId == activeId) {
                    ApplyLoadedNote(j);
                }
                return;
            }
            if (type == "notes-state") {
                loadStatus = j.value("loadStatus", std::string{});
                errorCode = j.value("error", std::string{});
                pinnedId = j.value("pinnedId", std::string{});
                desktopIds.clear();
                if (j.contains("desktopIds") && j["desktopIds"].is_array()) {
                    for (const auto& item : j["desktopIds"]) {
                        if (item.is_string()) desktopIds.insert(item.get<std::string>());
                    }
                }
                notes.clear();
                if (j.contains("notes") && j["notes"].is_array()) {
                    for (const auto& n : j["notes"]) {
                        if (!n.is_object()) continue;
                        NoteSummaryItem item;
                        item.id = n.value("id", std::string{});
                        item.title = Utf8ToWide(n.value("title", std::string{}));
                        item.preview = Utf8ToWide(n.value("preview", std::string{}));
                        item.createdAt = n.value("createdAt", notes::Millis{0});
                        item.updatedAt = n.value("updatedAt", notes::Millis{0});
                        item.chars = n.value("chars", std::size_t{0});
                        item.bytes = n.value("bytes", std::size_t{0});
                        if (notes::ValidId(item.id)) notes.push_back(std::move(item));
                    }
                }
                const std::string result = j.value("result", std::string{});
                const std::string savedId = j.value("savedId", std::string{});
                const bool saved = j.value("saved", false);
                if (result == "saved" || saveInFlight) {
                    saveInFlight = false;
                    if (!savedId.empty() && savedId == activeId) {
                        if (saved) {
                            dirty = editedDuringSave;
                            editedDuringSave = false;
                            for (const auto& n : notes) {
                                if (n.id == activeId) {
                                    baseUpdatedAt = n.updatedAt;
                                    break;
                                }
                            }
                            if (dirty) {
                                noticeText = Tr(L"未保存", L"Unsaved");
                                if (hwnd) SetTimer(hwnd, kSaveTimer, 700, nullptr);
                            } else {
                                noticeText = Tr(L"已保存", L"Saved");
                                if (closeRequested && hwnd) {
                                    KillTimer(hwnd, kCloseTimer);
                                    DestroyWindow(hwnd);
                                    return;
                                }
                                if (!pendingAction.empty()) {
                                    const std::string act = std::move(pendingAction);
                                    const std::string target = std::move(pendingActionId);
                                    pendingAction.clear();
                                    pendingActionId.clear();
                                    if (act == "create") SendSimpleAction("create");
                                    else if (act == "open" && !target.empty()) SendIdAction("open", target);
                                }
                            }
                        } else {
                            dirty = true;
                            editedDuringSave = false;
                            if (errorCode == "conflict") {
                                conflict = true;
                                noticeText = Tr(L"存在内容冲突", L"Edit conflict");
                            } else {
                                noticeText = Tr(L"保存失败", L"Save failed");
                            }
                            closeRequested = false;
                            pendingAction.clear();
                            pendingActionId.clear();
                            if (hwnd) KillTimer(hwnd, kCloseTimer);
                        }
                    } else if (!saved) {
                        dirty = true;
                        closeRequested = false;
                        pendingAction.clear();
                        pendingActionId.clear();
                        if (hwnd) KillTimer(hwnd, kCloseTimer);
                    }
                }
                // Pick initial note automatically once state arrives.
                if (Compact()) {
                    if (!loadedOnce && !notes.empty()) {
                        const bool exists = std::any_of(notes.begin(), notes.end(),
                            [&](const auto& n) { return n.id == options.noteId; });
                        if (exists) SendIdAction("open", options.noteId);
                    }
                } else {
                    const bool activeExists = !activeId.empty() && std::any_of(notes.begin(), notes.end(),
                        [&](const auto& n) { return n.id == activeId; });
                    if (!activeExists) {
                        activeId.clear();
                        loadedOnce = false;
                        if (!notes.empty()) {
                            SendIdAction("open", notes.front().id);
                        } else {
                            titleBox.Reset({});
                            bodyBox.Reset({});
                            previewDirty = true;
                        }
                    } else if (!loadedOnce) {
                        SendIdAction("open", activeId);
                    }
                }
                pinnedActive = !activeId.empty() && desktopIds.count(activeId) > 0;
                Invalidate();
            }
        } catch (...) {
        }
    }

    void Menu() {
        if (!Compact() || !hwnd || closing) return;
        POINT point{};
        GetCursorPos(&point);
        Gdiplus::GdiplusStartupInput input;
        ULONG_PTR token = 0;
        if (Gdiplus::GdiplusStartup(&token, &input, nullptr) != Gdiplus::Ok) return;
        const auto command = LumeWidgetMenu::ShowNotes(hwnd, point, options.preferences.frosted, options.preferences.locked);
        Gdiplus::GdiplusShutdown(token);
        if (hwnd && !closing && options.menu) options.menu(command);
    }

    void Invalidate() const noexcept {
        if (hwnd && !closing) InvalidateRect(hwnd, nullptr, FALSE);
    }

    std::pair<float, float> ClientDips() const noexcept {
        RECT r{};
        if (!hwnd || !GetClientRect(hwnd, &r)) return {320.f, 260.f};
        const UINT dpi = GetDpiForWindow(hwnd);
        const float scale = dpi ? (static_cast<float>(dpi) / 96.f) : 1.f;
        return {
            std::max(1.f, static_cast<float>(r.right - r.left) / scale),
            std::max(1.f, static_cast<float>(r.bottom - r.top) / scale)};
    }

    void EnsureMarkdownBlocks(float wrapWidth) {
        const std::string currentUtf8 = WideToUtf8(bodyBox.text);
        if (!previewDirty && markdownSourceUtf8 == currentUtf8 && !previewBlocks.empty() &&
            std::abs((previewBlocks.front().rect.w) - wrapWidth) < 1.f) {
            return;
        }
        markdownSourceUtf8 = currentUtf8;
        previewDirty = false;
        previewBlocks.clear();
        previewTotalH = 0.f;
        if (!surface.WriteFactory() || wrapWidth <= 12.f) return;

        const auto doc = notes::MarkdownDoc::Parse(currentUtf8);
        std::size_t taskIdx = 0;
        std::size_t orderIdx = 0;
        float y = 6.f;

        for (const auto& block : doc.Blocks()) {
            RenderedBlock rb;
            rb.block = block;

            if (block.kind == notes::BlockKind::ThematicBreak) {
                rb.rect = {0.f, y + 6.f, wrapWidth, 10.f};
                y += 18.f;
                previewBlocks.push_back(std::move(rb));
                orderIdx = 0;
                continue;
            }

            std::string flatUtf8;
            for (const auto& span : block.spans) flatUtf8 += span.text;
            std::wstring textW = Utf8ToWide(flatUtf8);

            float sizeDip = 13.5f;
            bool semibold = false;
            float leftInset = 0.f;
            float topGap = 4.f;
            float bottomGap = 8.f;
            bool mono = false;

            switch (block.kind) {
            case notes::BlockKind::Heading1: sizeDip = 21.f; semibold = true; topGap = 6.f; bottomGap = 10.f; orderIdx = 0; break;
            case notes::BlockKind::Heading2: sizeDip = 18.f; semibold = true; topGap = 6.f; bottomGap = 8.f; orderIdx = 0; break;
            case notes::BlockKind::Heading3: sizeDip = 15.5f; semibold = true; topGap = 4.f; bottomGap = 6.f; orderIdx = 0; break;
            case notes::BlockKind::Heading4:
            case notes::BlockKind::Heading5:
            case notes::BlockKind::Heading6: sizeDip = 14.f; semibold = true; orderIdx = 0; break;
            case notes::BlockKind::BulletListItem: leftInset = 18.f; bottomGap = 5.f; orderIdx = 0; break;
            case notes::BlockKind::OrderedListItem:
                rb.ordered = true;
                rb.orderNumber = ++orderIdx;
                leftInset = 22.f;
                bottomGap = 5.f;
                break;
            case notes::BlockKind::TaskListItem:
                rb.hasTask = true;
                rb.taskIndex = taskIdx++;
                leftInset = 24.f;
                bottomGap = 6.f;
                orderIdx = 0;
                break;
            case notes::BlockKind::Quote: leftInset = 14.f; bottomGap = 8.f; orderIdx = 0; break;
            case notes::BlockKind::CodeBlock: mono = true; sizeDip = 12.5f; leftInset = 10.f; bottomGap = 10.f; orderIdx = 0; break;
            case notes::BlockKind::Paragraph: orderIdx = 0; break;
            case notes::BlockKind::ThematicBreak: break;
            }

            if (textW.empty()) textW = L" ";
            rb.text = std::move(textW);

            Microsoft::WRL::ComPtr<IDWriteTextFormat> fmt;
            if (mono) {
                surface.WriteFactory()->CreateTextFormat(L"Consolas", nullptr,
                    DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                    sizeDip, L"zh-CN", fmt.GetAddressOf());
            } else {
                fmt = surface.TextFormat(sizeDip, semibold, DWRITE_TEXT_ALIGNMENT_LEADING, false);
            }
            const float availW = std::max(24.f, wrapWidth - leftInset - (mono ? 10.f : 0.f));
            if (fmt) {
                fmt->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
                surface.WriteFactory()->CreateTextLayout(rb.text.c_str(), static_cast<UINT32>(rb.text.size()),
                    fmt.Get(), availW, 10000.f, rb.layout.GetAddressOf());
            }
            float blockH = 20.f;
            if (rb.layout) {
                DWRITE_TEXT_METRICS metrics{};
                if (SUCCEEDED(rb.layout->GetMetrics(&metrics))) {
                    blockH = std::max(sizeDip * 1.35f, metrics.height);
                }
            }
            if (block.kind == notes::BlockKind::CodeBlock) blockH += 14.f;
            y += topGap;
            rb.rect = {0.f, y, wrapWidth, blockH};
            if (rb.hasTask) {
                rb.checkRect = {2.f, y + 2.f, 16.f, 16.f};
            }
            y += blockH + bottomGap;
            previewBlocks.push_back(std::move(rb));
        }
        previewTotalH = y + 12.f;
    }

    bool EnsureEditorLayout(float paneW) {
        if (!surface.WriteFactory() || paneW <= 12.f) return false;
        if (editorLayout && std::abs(editorLayoutW - paneW) < 0.5f && editorLayoutStr == bodyBox.text) {
            return true;
        }
        auto* fmt = surface.TextFormat(13.5f, false, DWRITE_TEXT_ALIGNMENT_LEADING, false);
        if (!fmt) return false;
        fmt->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
        const std::wstring content = bodyBox.text.empty() ? L" " : bodyBox.text;
        Microsoft::WRL::ComPtr<IDWriteTextLayout> next;
        if (FAILED(surface.WriteFactory()->CreateTextLayout(content.c_str(),
                static_cast<UINT32>(content.size()), fmt, paneW, 20000.f, next.GetAddressOf()))) {
            return false;
        }
        DWRITE_TEXT_METRICS metrics{};
        if (SUCCEEDED(next->GetMetrics(&metrics))) {
            editorTotalH = metrics.height + 24.f;
        }
        editorLayout = std::move(next);
        editorLayoutW = paneW;
        editorLayoutStr = bodyBox.text;
        return true;
    }

    void UpdateImeCandidatePosition() {
        if (!hwnd) return;
        HIMC himc = ImmGetContext(hwnd);
        if (!himc) return;
        const UINT dpi = GetDpiForWindow(hwnd);
        const float scale = dpi ? (static_cast<float>(dpi) / 96.f) : 1.f;
        float dipX = 24.f;
        float dipY = 64.f;
        if (focus == FocusTarget::Body && EnsureEditorLayout(std::max(40.f, editorPaneRect.w - 20.f))) {
            DWRITE_HIT_TEST_METRICS hm{};
            float px = 0.f, py = 0.f;
            const UINT32 pos = static_cast<UINT32>(std::min(bodyBox.cursor, bodyBox.text.size()));
            if (SUCCEEDED(editorLayout->HitTestTextPosition(pos, FALSE, &px, &py, &hm))) {
                dipX = editorPaneRect.x + 10.f + px;
                dipY = editorPaneRect.y + 8.f + py - bodyBox.scrollY + hm.height + 4.f;
            }
        } else if (focus == FocusTarget::Title) {
            dipX = titleRect.x + 10.f;
            dipY = titleRect.y + titleRect.h + 4.f;
        }
        COMPOSITIONFORM cf{};
        cf.dwStyle = CFS_POINT;
        cf.ptCurrentPos = {static_cast<LONG>(dipX * scale), static_cast<LONG>(dipY * scale)};
        ImmSetCompositionWindow(himc, &cf);
        ImmReleaseContext(hwnd, himc);
    }

    void ApplyMarkdownSnippet(std::string_view tag) {
        if (Compact() && !compactEditing) SetDesktopEditing(true);
        focus = FocusTarget::Body;
        if (tag == "h1") bodyBox.Insert(L"# ");
        else if (tag == "h2") bodyBox.Insert(L"## ");
        else if (tag == "b") bodyBox.Insert(L"**text**");
        else if (tag == "i") bodyBox.Insert(L"*text*");
        else if (tag == "s") bodyBox.Insert(L"~~text~~");
        else if (tag == "code") bodyBox.Insert(L"`code`");
        else if (tag == "quote") bodyBox.Insert(L"> ");
        else if (tag == "ul") bodyBox.Insert(L"- ");
        else if (tag == "todo") bodyBox.Insert(L"- [ ] ");
        else if (tag == "hr") bodyBox.Insert(L"\n---\n");
        MarkDirtyAndScheduleSave();
        Invalidate();
    }

    void Paint() {
        if (!hwnd || closing) return;
        RECT client{};
        GetClientRect(hwnd, &client);
        const int wPx = client.right - client.left;
        const int hPx = client.bottom - client.top;
        if (wPx <= 0 || hPx <= 0) return;

        const UINT dpiRaw = GetDpiForWindow(hwnd);
        const float dpi = dpiRaw ? static_cast<float>(dpiRaw) : 96.f;
        if (!surface.EnsureTarget(hwnd, static_cast<unsigned>(wPx), static_cast<unsigned>(hPx), dpi)) {
            return;
        }

        const auto palette = BuildPalette();
        if (!surface.BeginDraw(palette)) return;

        controls.clear();
        const auto [w, h] = ClientDips();
        if (Compact()) {
            DrawCompactSticky(palette, w, h);
        } else {
            DrawManagerWindow(palette, w, h);
        }

        surface.EndDraw();
    }

    void DrawCompactSticky(const native_ui::ThemePalette& p, float w, float h) {
        using namespace native_ui;
        const float pad = 16.f;
        const UiRect card{0.f, 0.f, w, h};
        surface.StrokeRounded({0.5f, 0.5f, w - 1.f, h - 1.f}, kCornerRadius, p.border, 1.f);
        (void)card;

        // Top sticky header
        const float headerH = 42.f;
        captionDragRect = {0.f, 0.f, w - 110.f, headerH};
        surface.DrawTextLine(Tr(L"便签", L"Note"), {pad, 10.f, 64.f, 24.f}, 13.f, p.textSecondary, true);

        const std::wstring dateLabel = FormatDateShort(baseUpdatedAt);
        if (!dateLabel.empty() && w >= 250.f) {
            surface.DrawTextLine(dateLabel, {80.f, 10.f, w - 196.f, 24.f}, 11.5f, p.textSecondary, false);
        }

        UiControl editBtn{"sticky.edit", ControlKind::Button, {w - 102.f, 9.f, 54.f, 24.f},
            compactEditing ? Tr(L"完成", L"Done") : Tr(L"编辑", L"Edit")};
        editBtn.primary = compactEditing;
        editBtn.cornerRadius = 7.f;
        editBtn.onClick = [this] { SetDesktopEditing(!compactEditing); };
        surface.DrawControl(editBtn, p, ui);
        controls.push_back(std::move(editBtn));

        UiControl menuBtn{"sticky.menu", ControlKind::Button, {w - 42.f, 9.f, 28.f, 24.f}, L"⋯"};
        menuBtn.cornerRadius = 7.f;
        menuBtn.onClick = [this] { Menu(); };
        surface.DrawControl(menuBtn, p, ui);
        controls.push_back(std::move(menuBtn));

        surface.FillRounded({pad, headerH, std::max(1.f, w - pad * 2.f), 1.f}, 0.5f, p.border);

        const float bodyTop = headerH + 8.f;
        if (compactEditing) {
            titleRect = {pad, bodyTop, std::max(40.f, w - pad * 2.f), 30.f};
            DrawSingleLineInput(p, titleRect, titleBox, focus == FocusTarget::Title, Tr(L"标题…", L"Title…"), true);
            editorPaneRect = {pad, bodyTop + 36.f, std::max(40.f, w - pad * 2.f), std::max(40.f, h - (bodyTop + 50.f))};
            previewPaneRect = {};
            DrawBodyEditor(p, editorPaneRect, focus == FocusTarget::Body);
        } else {
            titleRect = {};
            editorPaneRect = {};
            const std::wstring shownTitle = titleBox.text.empty() ? Tr(L"无标题笔记", L"Untitled") : titleBox.text;
            surface.DrawTextLine(shownTitle, {pad, bodyTop, std::max(40.f, w - pad * 2.f), 26.f}, 16.5f, p.textPrimary, true);
            previewPaneRect = {pad, bodyTop + 30.f, std::max(40.f, w - pad * 2.f), std::max(40.f, h - (bodyTop + 42.f))};
            DrawMarkdownPreview(p, previewPaneRect);
        }
    }

    void DrawManagerWindow(const native_ui::ThemePalette& p, float w, float h) {
        using namespace native_ui;
        surface.FillRounded({0.f, 0.f, w, h}, kCornerRadius, p.surface);
        surface.StrokeRounded({0.5f, 0.5f, w - 1.f, h - 1.f}, kCornerRadius, p.border, 1.f);

        // Caption bar (44 DIP)
        const float capH = 44.f;
        captionDragRect = {0.f, 0.f, w - 340.f, capH};
        surface.DrawTextLine(Tr(L"Lume 便签", L"Lume Notes"), {18.f, 10.f, 150.f, 24.f}, 15.f, p.textPrimary, true);

        UiControl sideBtn{"mgr.sidebar", ControlKind::Button, {168.f, 9.f, 64.f, 26.f},
            sidebarOpen ? Tr(L"收起栏", L"Hide") : Tr(L"列表", L"List")};
        sideBtn.cornerRadius = 7.f;
        sideBtn.onClick = [this] { sidebarOpen = !sidebarOpen; Invalidate(); };
        surface.DrawControl(sideBtn, p, ui);
        controls.push_back(std::move(sideBtn));

        const struct { const char* id; ViewMode vm; std::wstring label; } modes[] = {
            {"mgr.mode.edit", ViewMode::Edit, Tr(L"编辑", L"Edit")},
            {"mgr.mode.split", ViewMode::Split, Tr(L"分栏", L"Split")},
            {"mgr.mode.prev", ViewMode::Preview, Tr(L"预览", L"Preview")}};
        float mx = w - 266.f;
        for (const auto& m : modes) {
            UiControl mb{m.id, ControlKind::Segmented, {mx, 9.f, 68.f, 26.f}, m.label};
            mb.active = (mode == m.vm);
            mb.cornerRadius = 7.f;
            mb.onClick = [this, vm = m.vm] {
                mode = vm;
                previewDirty = true;
                if (vm == ViewMode::Preview && focus == FocusTarget::Body) focus = FocusTarget::None;
                Invalidate();
            };
            surface.DrawControl(mb, p, ui);
            controls.push_back(std::move(mb));
            mx += 72.f;
        }

        UiControl closeBtn{"mgr.close", ControlKind::CaptionButton, {w - 44.f, 8.f, 30.f, 28.f}, L"×"};
        closeBtn.danger = true;
        closeBtn.cornerRadius = 7.f;
        closeBtn.onClick = [this] { if (hwnd) PostMessageW(hwnd, WM_CLOSE, 0, 0); };
        surface.DrawControl(closeBtn, p, ui);
        controls.push_back(std::move(closeBtn));

        surface.FillRounded({0.f, capH, w, 1.f}, 0.f, p.border);

        const float statusH = 28.f;
        float mainX = 14.f;
        if (sidebarOpen) {
            const float sideW = 248.f;
            DrawSidebar(p, {12.f, capH + 10.f, sideW, std::max(60.f, h - capH - statusH - 18.f)});
            mainX = 12.f + sideW + 12.f;
        } else {
            searchRect = {};
            sidebarListRect = {};
        }

        const float mainW = std::max(160.f, w - mainX - 14.f);
        float mainY = capH + 10.f;
        const float mainBottom = h - statusH - 8.f;

        if (conflict) {
            surface.FillRounded({mainX, mainY, mainW, 34.f}, 8.f, D2D1::ColorF(p.danger.r, p.danger.g, p.danger.b, 0.16f));
            surface.DrawTextLine(Tr(L"此笔记在另一窗口有新修改", L"Changed in another window"),
                {mainX + 12.f, mainY + 6.f, std::max(40.f, mainW - 220.f), 22.f}, 12.5f, p.textPrimary, true);
            UiControl keepBtn{"mgr.conflict.keep", ControlKind::Button, {mainX + mainW - 204.f, mainY + 4.f, 96.f, 26.f},
                Tr(L"保存我的", L"Keep Mine")};
            keepBtn.primary = true;
            keepBtn.onClick = [this] { conflict = false; FlushSave(true); Invalidate(); };
            surface.DrawControl(keepBtn, p, ui);
            controls.push_back(std::move(keepBtn));

            UiControl loadBtn{"mgr.conflict.load", ControlKind::Button, {mainX + mainW - 102.f, mainY + 4.f, 94.f, 26.f},
                Tr(L"载入新版", L"Reload")};
            loadBtn.onClick = [this] { conflict = false; SendIdAction("open", activeId); Invalidate(); };
            surface.DrawControl(loadBtn, p, ui);
            controls.push_back(std::move(loadBtn));
            mainY += 42.f;
        }

        if (activeId.empty()) {
            titleRect = {};
            editorPaneRect = {};
            previewPaneRect = {};
            surface.DrawTextLine(Tr(L"暂无选中笔记，点击左侧“新建”开始记录", L"No note selected. Click New to start."),
                {mainX + 20.f, mainY + 60.f, mainW - 40.f, 30.f}, 15.f, p.textSecondary, true, DWRITE_TEXT_ALIGNMENT_CENTER);
        } else {
            titleRect = {mainX, mainY, mainW, 36.f};
            DrawSingleLineInput(p, titleRect, titleBox, focus == FocusTarget::Title, Tr(L"无标题笔记", L"Untitled note"), true);
            mainY += 44.f;

            // Markdown format bar
            const struct { const char* id; const char* tag; const wchar_t* label; } tools[] = {
                {"fmt.h1", "h1", L"H1"}, {"fmt.h2", "h2", L"H2"}, {"fmt.b", "b", L"B"},
                {"fmt.i", "i", L"I"}, {"fmt.s", "s", L"S"}, {"fmt.code", "code", L"Code"},
                {"fmt.quote", "quote", L"Quote"}, {"fmt.ul", "ul", L"•"}, {"fmt.todo", "todo", L"☐"},
                {"fmt.hr", "hr", L"—"}};
            float tx = mainX;
            for (const auto& tool : tools) {
                const float bw = (std::wcslen(tool.label) > 2) ? 46.f : 32.f;
                if (tx + bw > mainX + mainW) break;
                UiControl fb{tool.id, ControlKind::Button, {tx, mainY, bw, 24.f}, tool.label};
                fb.cornerRadius = 6.f;
                fb.onClick = [this, t = std::string(tool.tag)] { ApplyMarkdownSnippet(t); };
                surface.DrawControl(fb, p, ui);
                controls.push_back(std::move(fb));
                tx += bw + 6.f;
            }
            mainY += 32.f;

            const float paneH = std::max(60.f, mainBottom - mainY);
            if (mode == ViewMode::Edit) {
                editorPaneRect = {mainX, mainY, mainW, paneH};
                previewPaneRect = {};
                DrawBodyEditor(p, editorPaneRect, focus == FocusTarget::Body);
            } else if (mode == ViewMode::Preview) {
                editorPaneRect = {};
                previewPaneRect = {mainX, mainY, mainW, paneH};
                DrawMarkdownPreview(p, previewPaneRect);
            } else {
                const float half = std::max(80.f, (mainW - 10.f) * 0.5f);
                editorPaneRect = {mainX, mainY, half, paneH};
                previewPaneRect = {mainX + half + 10.f, mainY, half, paneH};
                DrawBodyEditor(p, editorPaneRect, focus == FocusTarget::Body);
                DrawMarkdownPreview(p, previewPaneRect);
            }
        }

        // Bottom status bar
        surface.FillRounded({0.f, h - statusH, w, 1.f}, 0.f, p.border);
        int ln = 1, col = 1;
        bodyBox.ComputeLineCol(ln, col);
        wchar_t statusLeft[64]{};
        swprintf(statusLeft, 64, L"Ln %d, Col %d  |  Markdown", ln, col);
        surface.DrawTextLine(statusLeft, {16.f, h - statusH + 4.f, 240.f, 20.f}, 11.5f, p.textSecondary);
        if (!noticeText.empty()) {
            surface.DrawTextLine(noticeText, {260.f, h - statusH + 4.f, std::max(60.f, w - 420.f), 20.f},
                11.5f, conflict ? p.danger : p.accent, false, DWRITE_TEXT_ALIGNMENT_CENTER);
        }
        const std::wstring rightMeta = L"UTF-8  |  " + FormatBytesLabel(WideToUtf8(bodyBox.text).size());
        surface.DrawTextLine(rightMeta, {w - 160.f, h - statusH + 4.f, 144.f, 20.f},
            11.5f, p.textSecondary, false, DWRITE_TEXT_ALIGNMENT_TRAILING);
    }

    void DrawSidebar(const native_ui::ThemePalette& p, const native_ui::UiRect& box) {
        using namespace native_ui;
        surface.FillRounded(box, 12.f, p.surfaceElevated);
        surface.StrokeRounded(box, 12.f, p.border, 1.f);

        const float pad = 10.f;
        const float innerW = box.w - pad * 2.f;

        // Action row: New | Pin/Unpin | Delete
        const float btnW = (innerW - 12.f) / 3.f;
        UiControl newBtn{"side.new", ControlKind::Button, {box.x + pad, box.y + pad, btnW, 28.f}, Tr(L"+ 新建", L"+ New")};
        newBtn.primary = true;
        newBtn.cornerRadius = 7.f;
        newBtn.onClick = [this] {
            if (dirty || saveInFlight) {
                pendingAction = "create";
                pendingActionId.clear();
                if (!saveInFlight && !FlushSave()) {
                    pendingAction.clear();
                    Invalidate();
                }
                return;
            }
            SendSimpleAction("create");
        };
        surface.DrawControl(newBtn, p, ui);
        controls.push_back(std::move(newBtn));

        const bool isPinned = !activeId.empty() && desktopIds.count(activeId) > 0;
        UiControl pinBtn{"side.pin", ControlKind::Button, {box.x + pad + btnW + 6.f, box.y + pad, btnW, 28.f},
            isPinned ? Tr(L"取消贴", L"Unpin") : Tr(L"贴桌面", L"Pin")};
        pinBtn.disabled = activeId.empty();
        pinBtn.active = isPinned;
        pinBtn.cornerRadius = 7.f;
        pinBtn.onClick = [this, nextPin = !isPinned] {
            if (!activeId.empty()) SendCommand({{"version", 1}, {"scope", "notes"}, {"action", "pin"}, {"id", activeId}, {"value", nextPin}});
        };
        surface.DrawControl(pinBtn, p, ui);
        controls.push_back(std::move(pinBtn));

        UiControl delBtn{"side.del", ControlKind::Button, {box.x + pad + (btnW + 6.f) * 2.f, box.y + pad, btnW, 28.f}, Tr(L"删除", L"Del")};
        delBtn.danger = true;
        delBtn.disabled = activeId.empty();
        delBtn.cornerRadius = 7.f;
        delBtn.onClick = [this] {
            if (!activeId.empty()) {
                dirty = false;
                SendIdAction("delete", activeId);
            }
        };
        surface.DrawControl(delBtn, p, ui);
        controls.push_back(std::move(delBtn));

        // Search box
        searchRect = {box.x + pad, box.y + pad + 36.f, innerW, 28.f};
        DrawSingleLineInput(p, searchRect, searchBox, focus == FocusTarget::Search, Tr(L"搜索笔记…", L"Search…"), false);

        // Filtered virtualized list
        std::vector<const NoteSummaryItem*> filtered;
        filtered.reserve(notes.size());
        for (const auto& n : notes) {
            if (ContainsFold(n.title, searchBox.text) || ContainsFold(n.preview, searchBox.text)) {
                filtered.push_back(&n);
            }
        }

        const float listTop = box.y + pad + 72.f;
        sidebarListRect = {box.x + pad, listTop, innerW, std::max(20.f, box.y + box.h - listTop - pad)};
        const float rowH = 56.f;
        const float rowGap = 6.f;
        const auto vis = ComputeVirtualGridRange(filtered.size(), 1, rowH, rowGap, sidebarScrollY, sidebarListRect.h, 1);
        const float maxScroll = std::max(0.f, vis.totalHeight - sidebarListRect.h);
        sidebarScrollY = std::clamp(sidebarScrollY, 0.f, maxScroll);

        auto* rt = surface.RenderTarget();
        if (!rt) return;
        rt->PushAxisAlignedClip(D2D1::RectF(sidebarListRect.x, sidebarListRect.y,
            sidebarListRect.x + sidebarListRect.w, sidebarListRect.y + sidebarListRect.h), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);

        for (std::size_t idx = vis.firstIndex; idx < vis.endIndex; ++idx) {
            const auto* item = filtered[idx];
            const float ry = sidebarListRect.y + static_cast<float>(idx) * (rowH + rowGap) - sidebarScrollY;
            UiRect rowRect{sidebarListRect.x, ry, sidebarListRect.w, rowH};
            const bool selected = (item->id == activeId);
            const bool pinned = (desktopIds.count(item->id) > 0);

            UiControl rowCtrl{"side.note." + item->id, ControlKind::Card, rowRect};
            rowCtrl.active = selected;
            rowCtrl.cornerRadius = 8.f;
            rowCtrl.onClick = [this, targetId = item->id] {
                if (targetId == activeId) return;
                if (dirty || saveInFlight) {
                    pendingAction = "open";
                    pendingActionId = targetId;
                    if (!saveInFlight && !FlushSave()) {
                        pendingAction.clear();
                        pendingActionId.clear();
                        Invalidate();
                    }
                    return;
                }
                SendIdAction("open", targetId);
            };
            const auto rowBg = selected ? D2D1::ColorF(p.accent.r, p.accent.g, p.accent.b, 0.22f)
                : (ui.hoverId == rowCtrl.id ? p.controlHover : p.controlBg);
            surface.FillRounded(rowRect, 8.f, rowBg);
            if (selected) surface.StrokeRounded(rowRect, 8.f, p.accent, 1.f);

            const std::wstring rowTitle = (pinned ? L"📌 " : L"") +
                (item->title.empty() ? Tr(L"无标题笔记", L"Untitled") : item->title);
            surface.DrawTextLine(rowTitle, {rowRect.x + 10.f, rowRect.y + 7.f, rowRect.w - 20.f, 20.f}, 13.f, p.textPrimary, true);
            const std::wstring sub = item->preview.empty() ? Tr(L"空白", L"Empty") : item->preview;
            surface.DrawTextLine(sub, {rowRect.x + 10.f, rowRect.y + 29.f, rowRect.w - 64.f, 18.f}, 11.5f, p.textSecondary);
            wchar_t cnt[24]{};
            swprintf(cnt, 24, L"%zu", item->chars);
            surface.DrawTextLine(cnt, {rowRect.x + rowRect.w - 50.f, rowRect.y + 29.f, 40.f, 18.f},
                11.f, p.textSecondary, false, DWRITE_TEXT_ALIGNMENT_TRAILING);

            controls.push_back(std::move(rowCtrl));
        }

        rt->PopAxisAlignedClip();
    }

    void DrawSingleLineInput(const native_ui::ThemePalette& p, const native_ui::UiRect& rect,
        const TextEditor& ed, bool focused, std::wstring_view placeholder, bool bold) {
        using namespace native_ui;
        surface.FillRounded(rect, 8.f, p.controlBg);
        surface.StrokeRounded(rect, 8.f, focused ? p.accent : p.border, focused ? 1.5f : 1.f);
        const std::size_t cur = std::min(ed.cursor, ed.text.size());
        const std::wstring display = focused
            ? (ed.text.substr(0, cur) + imeComposition + ed.text.substr(cur))
            : ed.text;
        const float sizeDip = bold ? 16.f : 13.f;
        const UiRect textArea{rect.x + 10.f, rect.y + (rect.h - sizeDip * 1.35f) * 0.5f, std::max(10.f, rect.w - 20.f), sizeDip * 1.4f};
        if (display.empty()) {
            surface.DrawTextLine(placeholder, textArea, sizeDip, p.textSecondary, bold);
        } else {
            surface.DrawTextLine(display, textArea, sizeDip, p.textPrimary, bold);
        }
        if (focused && caretVisible && surface.WriteFactory()) {
            auto* fmt = surface.TextFormat(sizeDip, bold, DWRITE_TEXT_ALIGNMENT_LEADING, false);
            Microsoft::WRL::ComPtr<IDWriteTextLayout> layout;
            const std::wstring prefix = ed.text.substr(0, std::min(ed.cursor, ed.text.size())) + imeComposition;
            float cx = textArea.x;
            if (fmt && !prefix.empty() && SUCCEEDED(surface.WriteFactory()->CreateTextLayout(prefix.c_str(),
                    static_cast<UINT32>(prefix.size()), fmt, 4000.f, rect.h, layout.GetAddressOf()))) {
                DWRITE_TEXT_METRICS m{};
                if (SUCCEEDED(layout->GetMetrics(&m))) {
                    cx = std::min(rect.x + rect.w - 10.f, textArea.x + m.widthIncludingTrailingWhitespace);
                }
            }
            surface.FillRounded({cx, rect.y + 6.f, 1.5f, std::max(8.f, rect.h - 12.f)}, 0.5f, p.accent);
        }
    }

    void DrawBodyEditor(const native_ui::ThemePalette& p, const native_ui::UiRect& pane, bool focused) {
        surface.FillRounded(pane, 10.f, p.surfaceElevated);
        surface.StrokeRounded(pane, 10.f, focused ? p.accent : p.border, focused ? 1.5f : 1.f);

        const float padX = 12.f, padY = 10.f;
        const float wrapW = std::max(24.f, pane.w - padX * 2.f);
        if (!EnsureEditorLayout(wrapW)) return;
        const float viewH = std::max(10.f, pane.h - padY * 2.f);
        bodyBox.scrollY = std::clamp(bodyBox.scrollY, 0.f, std::max(0.f, editorTotalH - viewH));

        auto* rt = surface.RenderTarget();
        if (!rt) return;
        rt->PushAxisAlignedClip(D2D1::RectF(pane.x + 2.f, pane.y + 2.f, pane.x + pane.w - 2.f, pane.y + pane.h - 2.f),
            D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);

        const float ox = pane.x + padX;
        const float oy = pane.y + padY - bodyBox.scrollY;

        // Selection highlight rectangles
        if (focused && bodyBox.HasSelection()) {
            const auto [lo, hi] = bodyBox.SelectionRange();
            UINT32 actualCount = 0;
            editorLayout->HitTestTextRange(static_cast<UINT32>(lo), static_cast<UINT32>(hi - lo),
                ox, oy, nullptr, 0, &actualCount);
            if (actualCount > 0) {
                std::vector<DWRITE_HIT_TEST_METRICS> boxes(actualCount);
                if (SUCCEEDED(editorLayout->HitTestTextRange(static_cast<UINT32>(lo), static_cast<UINT32>(hi - lo),
                        ox, oy, boxes.data(), actualCount, &actualCount))) {
                    const auto selColor = D2D1::ColorF(p.accent.r, p.accent.g, p.accent.b, 0.28f);
                    for (UINT32 i = 0; i < actualCount; ++i) {
                        surface.FillRounded({boxes[i].left, boxes[i].top, std::max(2.f, boxes[i].width), boxes[i].height}, 2.f, selColor);
                    }
                }
            }
        }

        if (bodyBox.text.empty()) {
            surface.DrawTextLine(Tr(L"开始书写…支持 Markdown", L"Start writing… Markdown supported"),
                {ox, oy, wrapW, 24.f}, 13.5f, p.textSecondary);
        } else if (auto* brush = surface.Brush(p.textPrimary)) {
            rt->DrawTextLayout(D2D1::Point2F(ox, oy), editorLayout.Get(), brush);
        }

        if (focused) {
            DWRITE_HIT_TEST_METRICS hm{};
            float px = 0.f, py = 0.f;
            const UINT32 pos = static_cast<UINT32>(std::min(bodyBox.cursor, bodyBox.text.size()));
            if (SUCCEEDED(editorLayout->HitTestTextPosition(pos, FALSE, &px, &py, &hm))) {
                const float cx = ox + px;
                const float cy = oy + py;
                const float ch = std::max(16.f, hm.height);
                if (caretVisible) {
                    surface.FillRounded({cx, cy, 1.8f, ch}, 0.5f, p.accent);
                }
                if (!imeComposition.empty()) {
                    const float imeW = std::max(24.f, std::min(wrapW, static_cast<float>(imeComposition.size()) * 14.f + 12.f));
                    surface.FillRounded({cx, cy, imeW, ch + 2.f}, 4.f, p.controlActive);
                    surface.DrawTextLine(imeComposition, {cx + 4.f, cy, imeW - 6.f, ch}, 13.5f, p.textPrimary);
                    surface.FillRounded({cx + 2.f, cy + ch - 1.5f, imeW - 4.f, 1.5f}, 0.5f, p.accent);
                }
            }
        }

        rt->PopAxisAlignedClip();
    }

    void DrawMarkdownPreview(const native_ui::ThemePalette& p, const native_ui::UiRect& pane) {
        if (!Compact()) {
            surface.FillRounded(pane, 10.f, p.surfaceElevated);
            surface.StrokeRounded(pane, 10.f, p.border, 1.f);
        }
        const float padX = Compact() ? 2.f : 14.f;
        const float padY = Compact() ? 4.f : 12.f;
        const float wrapW = std::max(24.f, pane.w - padX * 2.f);
        EnsureMarkdownBlocks(wrapW);

        const float viewH = std::max(10.f, pane.h - padY * 2.f);
        previewScrollY = std::clamp(previewScrollY, 0.f, std::max(0.f, previewTotalH - viewH));

        auto* rt = surface.RenderTarget();
        if (!rt) return;
        rt->PushAxisAlignedClip(D2D1::RectF(pane.x, pane.y, pane.x + pane.w, pane.y + pane.h),
            D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);

        if (previewBlocks.empty()) {
            surface.DrawTextLine(Tr(L"空白笔记", L"Empty note"),
                {pane.x + padX, pane.y + padY, wrapW, 24.f}, 13.f, p.textSecondary);
        }

        const float ox = pane.x + padX;
        const float oy = pane.y + padY - previewScrollY;

        for (auto& rb : previewBlocks) {
            const float bx = ox + rb.rect.x;
            const float by = oy + rb.rect.y;
            if (by + rb.rect.h < pane.y || by > pane.y + pane.h) continue;

            if (rb.block.kind == notes::BlockKind::ThematicBreak) {
                surface.FillRounded({bx, by + 4.f, wrapW, 1.f}, 0.5f, p.border);
                continue;
            }
            if (rb.block.kind == notes::BlockKind::Quote) {
                surface.FillRounded({bx, by - 2.f, wrapW, rb.rect.h + 4.f}, 6.f,
                    D2D1::ColorF(p.accent.r, p.accent.g, p.accent.b, 0.10f));
                surface.FillRounded({bx, by - 2.f, 3.f, rb.rect.h + 4.f}, 1.5f, p.accent);
            } else if (rb.block.kind == notes::BlockKind::CodeBlock) {
                surface.FillRounded({bx, by - 2.f, wrapW, rb.rect.h}, 6.f, p.controlBg);
            } else if (rb.block.kind == notes::BlockKind::BulletListItem) {
                surface.FillRounded({bx + 5.f, by + 7.f, 5.f, 5.f}, 2.5f, p.accent);
            } else if (rb.ordered) {
                wchar_t numBuf[16]{};
                swprintf(numBuf, 16, L"%zu.", rb.orderNumber);
                surface.DrawTextLine(numBuf, {bx, by, 20.f, 20.f}, 13.f, p.accent, true);
            } else if (rb.hasTask) {
                const native_ui::UiRect cr{ox + rb.checkRect.x, oy + rb.checkRect.y, rb.checkRect.w, rb.checkRect.h};
                if (rb.block.checked) {
                    surface.FillRounded(cr, 4.f, p.accent);
                    surface.DrawTextLine(L"✓", {cr.x, cr.y - 1.f, cr.w, cr.h}, 11.f,
                        D2D1::ColorF(1.f, 1.f, 1.f, 1.f), true, DWRITE_TEXT_ALIGNMENT_CENTER);
                } else {
                    surface.StrokeRounded(cr, 4.f, p.textSecondary, 1.5f);
                }
                native_ui::UiControl chk{"prev.task." + std::to_string(rb.taskIndex),
                    native_ui::ControlKind::Button, {cr.x - 2.f, cr.y - 2.f, cr.w + 4.f, cr.h + 4.f}};
                chk.onClick = [this, idx = rb.taskIndex] {
                    std::string nextUtf8 = WideToUtf8(bodyBox.text);
                    if (ToggleTaskInBody(nextUtf8, idx)) {
                        bodyBox.PushUndo();
                        bodyBox.text = Utf8ToWide(nextUtf8);
                        bodyBox.Clamp();
                        MarkDirtyAndScheduleSave();
                        Invalidate();
                    }
                };
                controls.push_back(std::move(chk));
            }

            if (rb.layout) {
                float tx = bx;
                float ty = by;
                if (rb.block.kind == notes::BlockKind::BulletListItem) tx += 18.f;
                else if (rb.ordered) tx += 22.f;
                else if (rb.hasTask) tx += 24.f;
                else if (rb.block.kind == notes::BlockKind::Quote) tx += 14.f;
                else if (rb.block.kind == notes::BlockKind::CodeBlock) {
                    tx += 10.f;
                    ty += 6.f;
                }
                const auto textColor = (rb.hasTask && rb.block.checked) ? p.textSecondary : p.textPrimary;
                if (auto* brush = surface.Brush(textColor)) {
                    rt->DrawTextLayout(D2D1::Point2F(tx, ty), rb.layout.Get(), brush);
                }
            }
        }
        rt->PopAxisAlignedClip();
    }

    std::size_t HitTestBodyOffset(float dipX, float dipY) {
        const float padX = 12.f, padY = 10.f;
        const float wrapW = std::max(24.f, editorPaneRect.w - padX * 2.f);
        if (!EnsureEditorLayout(wrapW)) return bodyBox.text.size();
        const float lx = std::max(0.f, dipX - (editorPaneRect.x + padX));
        const float ly = std::max(0.f, dipY - (editorPaneRect.y + padY) + bodyBox.scrollY);
        BOOL isTrailing = FALSE, isInside = FALSE;
        DWRITE_HIT_TEST_METRICS hm{};
        if (FAILED(editorLayout->HitTestPoint(lx, ly, &isTrailing, &isInside, &hm))) {
            return bodyBox.text.size();
        }
        std::size_t pos = static_cast<std::size_t>(hm.textPosition + (isTrailing ? 1u : 0u));
        return std::min(pos, bodyBox.text.size());
    }

    void CopySelectionToClipboard() const {
        const auto* ed = const_cast<State*>(this)->FocusedEditor();
        if (!ed || !ed->HasSelection() || !OpenClipboard(hwnd)) return;
        EmptyClipboard();
        const std::wstring sel = ed->SelectedText();
        if (HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, (sel.size() + 1) * sizeof(wchar_t))) {
            if (auto* ptr = static_cast<wchar_t*>(GlobalLock(hMem))) {
                std::memcpy(ptr, sel.c_str(), (sel.size() + 1) * sizeof(wchar_t));
                GlobalUnlock(hMem);
                SetClipboardData(CF_UNICODETEXT, hMem);
            } else {
                GlobalFree(hMem);
            }
        }
        CloseClipboard();
    }

    void PasteFromClipboard() {
        auto* ed = FocusedEditor();
        if (!ed || !OpenClipboard(hwnd)) return;
        if (HANDLE hData = GetClipboardData(CF_UNICODETEXT)) {
            if (const auto* ptr = static_cast<const wchar_t*>(GlobalLock(hData))) {
                ed->Insert(ptr);
                GlobalUnlock(hData);
                if (focus != FocusTarget::Search) MarkDirtyAndScheduleSave();
                Invalidate();
            }
        }
        CloseClipboard();
    }

    void Release() {
        closing = true;
        ready = false;
        snap.Clear();
        material.Detach();
        surface.DiscardDeviceResources();
        editorLayout.Reset();
        previewBlocks.clear();
    }

    static LRESULT CALLBACK Proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
        auto* raw = reinterpret_cast<State*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (message == WM_NCCREATE) {
            raw = static_cast<State*>(reinterpret_cast<CREATESTRUCTW*>(lparam)->lpCreateParams);
            raw->hwnd = hwnd;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(raw));
        }
        if (!raw) return DefWindowProcW(hwnd, message, wparam, lparam);
        const auto self = raw->shared_from_this();

        if (message == desktop_level::Message()) {
            if (self->Compact() && !self->compactEditing && GetForegroundWindow() != hwnd && IsWindowVisible(hwnd))
                DesktopLevel(hwnd);
            return 0;
        }

        switch (message) {
        case kReadySnapshotMsg:
            self->ready = true;
            self->SendSimpleAction("snapshot");
            return 0;
        case WM_NCHITTEST: {
            if (self->Compact() && self->options.preferences.locked) return HTCLIENT;
            POINT point{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
            ScreenToClient(hwnd, &point);
            RECT client{};
            GetClientRect(hwnd, &client);
            const int edge = MulDiv(8, static_cast<int>(GetDpiForWindow(hwnd)), 96);
            const bool left = point.x < edge, right = point.x >= client.right - edge;
            const bool top = point.y < edge, bottom = point.y >= client.bottom - edge;
            if (top && left) return HTTOPLEFT;
            if (top && right) return HTTOPRIGHT;
            if (bottom && left) return HTBOTTOMLEFT;
            if (bottom && right) return HTBOTTOMRIGHT;
            if (left) return HTLEFT;
            if (right) return HTRIGHT;
            if (top) return HTTOP;
            if (bottom) return HTBOTTOM;
            const UINT dpi = GetDpiForWindow(hwnd);
            const float scale = dpi ? (static_cast<float>(dpi) / 96.f) : 1.f;
            const float dx = static_cast<float>(point.x) / scale;
            const float dy = static_cast<float>(point.y) / scale;
            if (self->captionDragRect.Contains(dx, dy) && !self->ui.HitTest(self->controls, dx, dy)) {
                return HTCAPTION;
            }
            return HTCLIENT;
        }
        case WM_ENTERSIZEMOVE:
            widget_snap::BeginInteraction(hwnd);
            self->moveAnchored = GetWindowRect(hwnd, &self->moveOrigin) && GetCursorPos(&self->moveCursor);
            return 0;
        case WM_MOVING: {
            auto& bounds = *reinterpret_cast<RECT*>(lparam);
            POINT cursor{};
            if (self->moveAnchored && GetCursorPos(&cursor)) {
                const auto width = bounds.right - bounds.left, height = bounds.bottom - bounds.top;
                bounds.left = self->moveOrigin.left + cursor.x - self->moveCursor.x;
                bounds.top = self->moveOrigin.top + cursor.y - self->moveCursor.y;
                bounds.right = bounds.left + width;
                bounds.bottom = bounds.top + height;
            }
            self->snap.Move(bounds);
            return TRUE;
        }
        case WM_SIZING:
            self->moveAnchored = false;
            self->snap.Resize(*reinterpret_cast<RECT*>(lparam), wparam);
            return TRUE;
        case WM_EXITSIZEMOVE:
            if (self->Compact() && self->options.boundsChanged) self->options.boundsChanged(self->Bounds());
            self->moveAnchored = false;
            self->snap.Clear();
            return 0;
        case WM_CANCELMODE:
        case WM_CAPTURECHANGED:
        case widget_snap::CancelMessage:
            self->moveAnchored = false;
            self->snap.Clear();
            self->dragSelecting = false;
            return 0;
        case WM_SIZE: {
            const UINT wPx = LOWORD(lparam), hPx = HIWORD(lparam);
            const UINT dpi = GetDpiForWindow(hwnd);
            self->surface.Resize(wPx, hPx, dpi ? static_cast<float>(dpi) : 96.f);
            self->previewDirty = true;
            self->editorLayout.Reset();
            self->UpdateMaterial();
            self->Invalidate();
            return 0;
        }
        case WM_MOVE:
            self->UpdateMaterial();
            return 0;
        case WM_DISPLAYCHANGE:
        case WM_SETTINGCHANGE:
            self->UpdateMaterial();
            return 0;
        case WM_GETMINMAXINFO: {
            const auto dpi = GetDpiForWindow(hwnd);
            auto* info = reinterpret_cast<MINMAXINFO*>(lparam);
            info->ptMinTrackSize = {MulDiv(self->Compact() ? 220 : 720, static_cast<int>(dpi ? dpi : 96), 96),
                                    MulDiv(self->Compact() ? 160 : 480, static_cast<int>(dpi ? dpi : 96), 96)};
            if (self->Compact()) {
                info->ptMaxTrackSize = {MulDiv(720, static_cast<int>(dpi ? dpi : 96), 96),
                                        MulDiv(720, static_cast<int>(dpi ? dpi : 96), 96)};
            }
            return 0;
        }
        case WM_DPICHANGED: {
            const auto* rect = reinterpret_cast<RECT*>(lparam);
            SetWindowPos(hwnd, nullptr, rect->left, rect->top, rect->right - rect->left, rect->bottom - rect->top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
            ConfigureRoundedWindow(hwnd, kCornerRadius * static_cast<float>(HIWORD(wparam)) / 96.f, true);
            if (self->moveAnchored) {
                self->moveAnchored = GetWindowRect(hwnd, &self->moveOrigin) && GetCursorPos(&self->moveCursor);
                self->snap.Clear();
            }
            self->Invalidate();
            return 0;
        }
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            BeginPaint(hwnd, &ps);
            self->Paint();
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_MOUSEMOVE: {
            const UINT dpi = GetDpiForWindow(hwnd);
            const float scale = dpi ? (static_cast<float>(dpi) / 96.f) : 1.f;
            const float dx = static_cast<float>(GET_X_LPARAM(lparam)) / scale;
            const float dy = static_cast<float>(GET_Y_LPARAM(lparam)) / scale;
            if (self->dragSelecting && self->focus == FocusTarget::Body) {
                self->bodyBox.cursor = self->HitTestBodyOffset(dx, dy);
                self->Invalidate();
                return 0;
            }
            if (self->ui.OnMouseMove(self->controls, dx, dy)) self->Invalidate();
            return 0;
        }
        case WM_LBUTTONDBLCLK: {
            if (self->Compact() && !self->compactEditing) {
                self->SetDesktopEditing(true);
                return 0;
            }
            return 0;
        }
        case WM_LBUTTONDOWN: {
            SetFocus(hwnd);
            const UINT dpi = GetDpiForWindow(hwnd);
            const float scale = dpi ? (static_cast<float>(dpi) / 96.f) : 1.f;
            const float dx = static_cast<float>(GET_X_LPARAM(lparam)) / scale;
            const float dy = static_cast<float>(GET_Y_LPARAM(lparam)) / scale;
            if (self->ui.OnMouseDown(self->controls, dx, dy)) {
                self->Invalidate();
                return 0;
            }
            if (self->searchRect.Contains(dx, dy)) {
                self->focus = FocusTarget::Search;
            } else if (self->titleRect.Contains(dx, dy)) {
                self->focus = FocusTarget::Title;
            } else if (self->editorPaneRect.Contains(dx, dy)) {
                self->focus = FocusTarget::Body;
                const std::size_t offset = self->HitTestBodyOffset(dx, dy);
                self->bodyBox.cursor = offset;
                if (!(GetKeyState(VK_SHIFT) & 0x8000)) self->bodyBox.anchor = offset;
                self->dragSelecting = true;
                SetCapture(hwnd);
            } else {
                self->focus = FocusTarget::None;
            }
            self->caretVisible = true;
            self->Invalidate();
            return 0;
        }
        case WM_LBUTTONUP: {
            if (self->dragSelecting) {
                self->dragSelecting = false;
                if (GetCapture() == hwnd) ReleaseCapture();
            }
            const UINT dpi = GetDpiForWindow(hwnd);
            const float scale = dpi ? (static_cast<float>(dpi) / 96.f) : 1.f;
            const float dx = static_cast<float>(GET_X_LPARAM(lparam)) / scale;
            const float dy = static_cast<float>(GET_Y_LPARAM(lparam)) / scale;
            if (self->ui.OnMouseUp(self->controls, dx, dy)) self->Invalidate();
            return 0;
        }
        case WM_RBUTTONUP:
            if (self->Compact()) self->Menu();
            return 0;
        case WM_MOUSEWHEEL: {
            POINT pt{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
            ScreenToClient(hwnd, &pt);
            const UINT dpi = GetDpiForWindow(hwnd);
            const float scale = dpi ? (static_cast<float>(dpi) / 96.f) : 1.f;
            const float dx = static_cast<float>(pt.x) / scale;
            const float dy = static_cast<float>(pt.y) / scale;
            const float delta = static_cast<float>(GET_WHEEL_DELTA_WPARAM(wparam)) / 120.f * 42.f;
            if (self->sidebarListRect.Contains(dx, dy)) self->sidebarScrollY = std::max(0.f, self->sidebarScrollY - delta);
            else if (self->previewPaneRect.Contains(dx, dy)) self->previewScrollY = std::max(0.f, self->previewScrollY - delta);
            else if (self->editorPaneRect.Contains(dx, dy)) self->bodyBox.scrollY = std::max(0.f, self->bodyBox.scrollY - delta);
            else self->previewScrollY = std::max(0.f, self->previewScrollY - delta);
            self->Invalidate();
            return 0;
        }
        case WM_KEYDOWN: {
            auto* ed = self->FocusedEditor();
            if (!ed) {
                if (wparam == VK_ESCAPE && !self->Compact()) {
                    PostMessageW(hwnd, WM_CLOSE, 0, 0);
                    return 0;
                }
                break;
            }
            const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
            const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
            bool changed = false;
            if (ctrl) {
                if (wparam == 'A') { ed->anchor = 0; ed->cursor = ed->text.size(); self->Invalidate(); return 0; }
                if (wparam == 'C') { self->CopySelectionToClipboard(); return 0; }
                if (wparam == 'X') { self->CopySelectionToClipboard(); changed = ed->DeleteSelection(); }
                else if (wparam == 'V') { self->PasteFromClipboard(); return 0; }
                else if (wparam == 'Z') { changed = ed->Undo(); }
                else if (wparam == 'S') { self->FlushSave(); return 0; }
            } else {
                switch (wparam) {
                case VK_LEFT: ed->MoveBy(-1, shift); break;
                case VK_RIGHT: ed->MoveBy(1, shift); break;
                case VK_HOME: ed->MoveLineBoundary(false, shift); break;
                case VK_END: ed->MoveLineBoundary(true, shift); break;
                case VK_BACK: changed = ed->Backspace(); break;
                case VK_DELETE: changed = ed->DeleteForward(); break;
                case VK_RETURN:
                    if (ed->multiLine) { ed->Insert(L"\n"); changed = true; }
                    else if (self->focus == FocusTarget::Title) self->focus = FocusTarget::Body;
                    break;
                case VK_TAB:
                    if (ed->multiLine) { ed->Insert(L"  "); changed = true; }
                    break;
                default:
                    return 0;
                }
            }
            if (changed && self->focus != FocusTarget::Search) self->MarkDirtyAndScheduleSave();
            self->caretVisible = true;
            self->Invalidate();
            return 0;
        }
        case WM_IME_STARTCOMPOSITION:
            self->imeComposition.clear();
            self->UpdateImeCandidatePosition();
            break;
        case WM_IME_COMPOSITION: {
            if (lparam & GCS_COMPSTR) {
                if (HIMC himc = ImmGetContext(hwnd)) {
                    const LONG bytes = ImmGetCompositionStringW(himc, GCS_COMPSTR, nullptr, 0);
                    if (bytes > 0) {
                        std::wstring buf(static_cast<std::size_t>(bytes) / sizeof(wchar_t), L'\0');
                        ImmGetCompositionStringW(himc, GCS_COMPSTR, buf.data(), static_cast<DWORD>(bytes));
                        self->imeComposition = std::move(buf);
                    } else {
                        self->imeComposition.clear();
                    }
                    ImmReleaseContext(hwnd, himc);
                    self->Invalidate();
                }
            }
            if (lparam & GCS_RESULTSTR) {
                if (HIMC himc = ImmGetContext(hwnd)) {
                    const LONG bytes = ImmGetCompositionStringW(himc, GCS_RESULTSTR, nullptr, 0);
                    if (bytes > 0) {
                        std::wstring committed(static_cast<std::size_t>(bytes) / sizeof(wchar_t), L'\0');
                        ImmGetCompositionStringW(himc, GCS_RESULTSTR, committed.data(), static_cast<DWORD>(bytes));
                        if (auto* ed = self->FocusedEditor(); ed && !committed.empty()) {
                            ed->Insert(committed);
                            self->lastImeCommitted = committed;
                            self->lastImeTick = GetTickCount64();
                            if (self->focus != FocusTarget::Search) self->MarkDirtyAndScheduleSave();
                        }
                    }
                    ImmReleaseContext(hwnd, himc);
                }
                self->imeComposition.clear();
                self->Invalidate();
                lparam &= ~static_cast<LPARAM>(GCS_RESULTSTR);
                if (lparam == 0) return 0;
            }
            break;
        }
        case WM_IME_ENDCOMPOSITION:
            self->imeComposition.clear();
            self->Invalidate();
            break;
        case WM_IME_CHAR: {
            const wchar_t ch = static_cast<wchar_t>(wparam);
            if (!self->lastImeCommitted.empty() && GetTickCount64() - self->lastImeTick <= 80 &&
                self->lastImeCommitted.find(ch) != std::wstring::npos) {
                return 0;
            }
            if (auto* ed = self->FocusedEditor(); ed && ch >= 0x20) {
                ed->Insert(std::wstring_view(&ch, 1));
                if (self->focus != FocusTarget::Search) self->MarkDirtyAndScheduleSave();
                self->Invalidate();
            }
            return 0;
        }
        case WM_CHAR: {
            const wchar_t ch = static_cast<wchar_t>(wparam);
            if (ch < 0x20) return 0;
            if (!self->lastImeCommitted.empty()) {
                if (GetTickCount64() - self->lastImeTick <= 80 &&
                    self->lastImeCommitted.find(ch) != std::wstring::npos) {
                    return 0;
                }
                self->lastImeCommitted.clear();
            }
            if (auto* ed = self->FocusedEditor()) {
                ed->Insert(std::wstring_view(&ch, 1));
                if (self->focus != FocusTarget::Search) self->MarkDirtyAndScheduleSave();
                self->caretVisible = true;
                self->Invalidate();
            }
            return 0;
        }
        case LumeMaterialStatusChangedMessage:
            self->Invalidate();
            return 0;
        case WM_CLOSE:
            if (self->ready && (self->dirty || self->saveInFlight)) {
                if (!self->closeRequested) {
                    self->closeRequested = true;
                    const bool armed = self->saveInFlight || self->FlushSave();
                    if (!armed) {
                        self->closeRequested = false;
                        self->Invalidate();
                        return 0;
                    }
                    SetTimer(hwnd, kCloseTimer, 2500, nullptr);
                }
                return 0;
            }
            DestroyWindow(hwnd);
            return 0;
        case WM_TIMER:
            if (wparam == kCloseTimer) {
                DestroyWindow(hwnd);
            } else if (wparam == kSaveTimer) {
                self->FlushSave();
            } else if (wparam == kCaretTimer && self->focus != FocusTarget::None) {
                self->caretVisible = !self->caretVisible;
                self->Invalidate();
            }
            return 0;
        case WM_DESTROY: {
            KillTimer(hwnd, kCloseTimer);
            KillTimer(hwnd, kSaveTimer);
            KillTimer(hwnd, kCaretTimer);
            self->Release();
            RemovePropW(hwnd, widget_snap::Capability);
            RemovePropW(hwnd, window_ids::DesktopWidgetProp);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            self->hwnd = nullptr;
            auto closed = std::move(self->closed);
            self->onMessage = {};
            if (closed) closed();
            return 0;
        }
        default:
            return DefWindowProcW(hwnd, message, wparam, lparam);
        }
        return DefWindowProcW(hwnd, message, wparam, lparam);
    }
};

NotesPageWindow::NotesPageWindow() = default;
NotesPageWindow::~NotesPageWindow() { Close(); }

bool NotesPageWindow::Open(HINSTANCE instance, MessageHandler onMessage, std::function<void()> closed,
                           NotesPageOptions options) {
    if (IsOpen()) {
        const auto hwnd = state_->hwnd;
        ShowWindow(hwnd, IsIconic(hwnd) ? SW_RESTORE : SW_SHOW);
        SetForegroundWindow(hwnd);
        return true;
    }
    auto state = std::make_shared<State>();
    state->onMessage = std::move(onMessage);
    state->closed = std::move(closed);
    state->options = std::move(options);
    state->compactEditing = state->options.edit;
    state->titleBox.multiLine = false;
    state->bodyBox.multiLine = true;
    state->searchBox.multiLine = false;
    state->LoadPreferencesFromDisk();
    if (!state->surface.InitializeFactories()) return false;

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_DBLCLKS;
    wc.hInstance = instance;
    wc.lpfnWndProc = State::Proc;
    wc.lpszClassName = state->Compact() ? kStickyClass : kClass;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(IDI_LUME_APP));
    wc.hIconSm = wc.hIcon;
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;

    POINT cursor{};
    GetCursorPos(&cursor);
    if (state->Compact() && state->options.preferences.placed)
        cursor = {state->options.preferences.x, state->options.preferences.y};
    MONITORINFO monitor{};
    monitor.cbSize = sizeof(monitor);
    GetMonitorInfoW(MonitorFromPoint(cursor, MONITOR_DEFAULTTOPRIMARY), &monitor);
    const auto area = monitor.rcWork;
    UINT dpiX = 96, dpiY = 96;
    using MonitorDpi = HRESULT(WINAPI*)(HMONITOR, int, UINT*, UINT*);
    if (const auto shcore = LoadLibraryExW(L"shcore.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)) {
        auto address = GetProcAddress(shcore, "GetDpiForMonitor");
        MonitorDpi query = nullptr;
        std::memcpy(&query, &address, sizeof(query));
        if (query) query(MonitorFromPoint(cursor, MONITOR_DEFAULTTOPRIMARY), 0, &dpiX, &dpiY);
        FreeLibrary(shcore);
    }

    const auto& preferences = state->options.preferences;
    const int width = std::min(MulDiv(state->Compact() ? preferences.width : 1100, static_cast<int>(dpiX), 96),
                               static_cast<int>(area.right - area.left));
    const int height = std::min(MulDiv(state->Compact() ? preferences.height : 720, static_cast<int>(dpiX), 96),
                                static_cast<int>(area.bottom - area.top));
    const bool placed = state->Compact() && preferences.placed;
    const int x = placed ? std::clamp(preferences.x, static_cast<int>(area.left), static_cast<int>(area.right) - width)
                         : area.left + (area.right - area.left - width) / 2;
    const int y = placed ? std::clamp(preferences.y, static_cast<int>(area.top), static_cast<int>(area.bottom) - height)
                         : area.top + (area.bottom - area.top - height) / 2;

    const HWND hwnd = CreateWindowExW(WS_EX_TOOLWINDOW, wc.lpszClassName, L"Lume 便签", WS_POPUP,
                                      x, y, width, height, nullptr, nullptr, instance, state.get());
    if (!hwnd) return false;

    window_layer::Register(hwnd, state->Compact() && !state->options.edit ? window_layer::Kind::Desktop
                                                                        : window_layer::Kind::Editor);
    SetPropW(hwnd, window_ids::DesktopWidgetProp, reinterpret_cast<HANDLE>(1));
    SetPropW(hwnd, widget_snap::Capability, reinterpret_cast<HANDLE>(1));
    state->snap.Bind(hwnd);
    ConfigureRoundedWindow(hwnd, kCornerRadius * static_cast<float>(GetDpiForWindow(hwnd)) / 96.f, true);

    const int noBackdrop = 1;
    DwmSetWindowAttribute(hwnd, 38, &noBackdrop, sizeof(noBackdrop));
    const MARGINS margins{-1, -1, -1, -1};
    const bool frameReady = SUCCEEDED(DwmExtendFrameIntoClientArea(hwnd, &margins));
    const HRGN alphaRegion = CreateRectRgn(0, 0, -1, -1);
    DWM_BLURBEHIND alpha{};
    alpha.dwFlags = DWM_BB_ENABLE | DWM_BB_BLURREGION;
    alpha.fEnable = TRUE;
    alpha.hRgnBlur = alphaRegion;
    state->transparentHost = alphaRegion && frameReady && SUCCEEDED(DwmEnableBlurBehindWindow(hwnd, &alpha));
    if (alphaRegion) DeleteObject(alphaRegion);

    state_ = state;
    state->UpdateMaterial();
    SetTimer(hwnd, kCaretTimer, 530, nullptr);
    ShowWindow(hwnd, state->Compact() && !state->options.edit ? SW_SHOWNOACTIVATE : SW_SHOW);
    if (!state->Compact() || state->options.edit) SetForegroundWindow(hwnd);
    else DesktopLevel(hwnd);
    PostMessageW(hwnd, kReadySnapshotMsg, 0, 0);
    return true;
}

void NotesPageWindow::RequestClose() {
    if (IsOpen()) PostMessageW(state_->hwnd, WM_CLOSE, 0, 0);
}

void NotesPageWindow::CancelClose() {
    if (!IsOpen()) return;
    state_->closeRequested = false;
    KillTimer(state_->hwnd, kCloseTimer);
    MSG message{};
    while (PeekMessageW(&message, state_->hwnd, WM_CLOSE, WM_CLOSE, PM_REMOVE)) {}
}

void NotesPageWindow::Close() {
    if (!state_) return;
    const auto state = std::move(state_);
    state->closed = {};
    state->onMessage = {};
    if (state->hwnd) DestroyWindow(state->hwnd);
    else state->Release();
}

void NotesPageWindow::Post(const std::wstring& json) {
    if (state_) state_->Post(json);
}

bool NotesPageWindow::IsOpen() const { return state_ && state_->hwnd; }
HWND NotesPageWindow::Handle() const { return state_ ? state_->hwnd : nullptr; }
widget::Preferences NotesPageWindow::Bounds() const { return state_ ? state_->Bounds() : widget::Preferences{}; }

void NotesPageWindow::Configure(const widget::Preferences& value) {
    if (!state_ || !state_->Compact()) return;
    state_->options.preferences = value;
    state_->UpdateMaterial();
    if (state_->hwnd) {
        const auto dpi = static_cast<int>(GetDpiForWindow(state_->hwnd));
        SetWindowPos(state_->hwnd, nullptr, value.x, value.y,
                     MulDiv(value.width, dpi, 96), MulDiv(value.height, dpi, 96),
                     SWP_NOZORDER | SWP_NOACTIVATE | (value.placed ? 0 : SWP_NOMOVE));
    }
}

} // namespace lume::platform::windows
