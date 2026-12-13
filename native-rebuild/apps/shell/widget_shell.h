#pragma once
#include "apps/shell/material_selection_request.h"
#include "apps/shell/widget_session_common.h"
#include "core/ui/page_bridge.h"
#include "core/widget/widget_descriptor.h"
#include "core/widget/widget_preferences_store.h"
#include "platform/windows/local_settings_file_store.h"
#include "platform/windows/widget_ui/native_widget_window.h"
#include <functional>
#include <optional>
#include <string>
#include <utility>

namespace lume::shell {
// Shared Data-Driven D2D Widget Host for single-window desktop widgets:
// manages preferences persistence, window lifecycle, bounds/material actions,
// rollback on runtime/save errors, and page state projection from a
// WidgetDescriptor.
struct WidgetShellPorts {
    const widget::WidgetDescriptor* descriptor = nullptr;
    const char* type = "";            // Falls back to descriptor->id if empty.
    std::wstring windowTitle;         // Falls back to descriptor->windowTitle if empty.
    std::wstring createLabel;         // Used when menu is unset.
    ui::PageCommand enable{}, disable{}, liquid{}, frosted{}, solid{}, none{}, reset{};
    int squareSize = 190;
    uint32_t glassScope = 0;
    std::function<void(platform::windows::WidgetCanvas&, float, float)> draw;
    std::function<std::vector<LumeMaterialPanel>(float, float)> panels;
    std::function<UINT(HWND, POINT, const widget::Preferences&, bool canCreate)> menu;
    std::function<void(UINT)> command;
    std::function<std::optional<LRESULT>(HWND, UINT, WPARAM, LPARAM)> event;
    std::function<bool(float, float)> interactiveAt;
    std::function<bool()> square;
    std::function<void()> onBeforeStart;
    std::function<bool()> onStart;    // Optional checked startup hook (returns false on failure).
    // The window was started or stopped (timers belong to the widget).
    std::function<void(bool)> running;
    // JSON members of the widget's own, each starting with a comma.
    std::function<std::wstring()> extra;
    // Restore defaults on the page: the widget's own settings.
    std::function<bool()> resetOwn;
    std::function<void(widget::LoadedPreferences&)> postLoad;
    // NativeWidgetWindow::UpdateMessage arrived (posted by a worker thread).
    std::function<void()> update;
    // The widget came into view or went out of it (covered, another desktop).
    std::function<void(bool)> visible;
    // Files may be dropped on the widget; they arrive as WM_DROPFILES in event.
    bool dropFiles = false;
    bool supportsSolid = false;
    bool autoRefitOnSquare = true;
};

class WidgetShell final {
public:
    using Notify = std::function<void(const std::wstring&, bool)>;
    static constexpr int Square = 190;
    static constexpr widget::Limits Limits{400, 190, 152, 152, 720, 720};

    WidgetShell(HINSTANCE instance, std::string path, Notify notify, std::function<void()> settings,
                settings::IFileStore* files, WidgetShellPorts ports)
        : path_(std::move(path)), notify_(std::move(notify)), openSettings_(std::move(settings)), ports_(std::move(ports)),
          limits_(ports_.descriptor ? ports_.descriptor->limits : Limits),
          files_(files ? *files : localFiles_), store_(files_, limits_), loaded_(LoadInitial()), prefs_(loaded_.value),
          glassScope_(ports_.glassScope),
          window_(instance, Title(), limits_, WindowPorts()) {}
    ~WidgetShell() { Shutdown(); }
    WidgetShell(const WidgetShell&) = delete;
    WidgetShell& operator=(const WidgetShell&) = delete;

    settings::IFileStore& Files() { return files_; }
    const std::string& Path() const { return path_; }
    const widget::Preferences& Preferences() const { return prefs_; }
    const widget::Limits& EffectiveLimits() const { return limits_; }
    HWND Handle() const { return window_.Handle(); }
    bool Running() const { return window_.Handle() != nullptr; }
    bool Busy() const { return stopped_ || applying_; }
    void Paint() { if (window_.Handle()) window_.Paint(); }
    void SetGlassScope(uint32_t scope) { glassScope_ = scope; window_.SetGlassScope(scope); }
    uint32_t GlassScope() const { return glassScope_; }
    bool ContentVisible() const { return window_.ContentVisible(); }
    void SetMaterialSelectionHandler(MaterialSelectionHandler handler) { materialSelection_ = std::move(handler); }
    void SetCreateHandler(std::function<void()> handler) { create_ = std::move(handler); }
    void SetError(std::wstring error) { error_ = std::move(error); }
    void ClearError() { error_.clear(); }
    void Notify_(bool attention = false) { if (notify_ && !stopped_) notify_(State(), attention); }
    void OpenSettings() { if (openSettings_) openSettings_(); }

    bool Restore() {
        if (stopped_) return false;
        applying_ = true; const bool ok = Runtime(prefs_); applying_ = false;
        if (!ok) { const bool layer = window_.PlacementFailed(); Stop(); error_ = layer ? L"layer" : L"runtime"; }
        return ok;
    }
    void Shutdown() { if (stopped_) return; stopped_ = true; Stop(); }
    // The style now has another shape: the window takes that shape's size.
    bool Refit() { return Apply(Fitted(prefs_)); }
    std::wstring State(bool applied = false, bool saved = false) const {
        const char* material = prefs_.transparent ? "none" :
            (ports_.supportsSolid && prefs_.solid) ? "solid" :
            prefs_.frosted ? "frosted-glass" : "liquid-glass";
        auto json = widget_session::StateJson({TypeId(), prefs_.enabled, Running(), prefs_.locked,
            material, window_.MaterialState(), loaded_.state, error_,
            prefs_.width, prefs_.height, applied, saved});
        if (!ports_.extra) return json;
        json.pop_back();
        return json + ports_.extra() + L"}";
    }
    // The commands every widget has. Nothing for one that is not the shell's.
    std::optional<std::wstring> HandlePage(ui::PageCommand command) {
        if (Busy()) return {};
        if (command == ui::PageCommand::Ready) return State();
        auto next = prefs_;
        if (command == ports_.enable) next.enabled = true;
        else if (command == ports_.disable) next.enabled = false;
        else if (command == ports_.liquid) { next.frosted = false; next.transparent = false; if (ports_.supportsSolid) next.solid = false; }
        else if (command == ports_.frosted) { next.frosted = true; next.transparent = false; if (ports_.supportsSolid) next.solid = false; }
        else if (ports_.supportsSolid && command == ports_.solid) { next.solid = true; next.transparent = false; }
        else if (command == ports_.none) { next.frosted = false; next.transparent = true; if (ports_.supportsSolid) next.solid = false; }
        else if (command == ports_.reset) {
            next = ports_.autoRefitOnSquare ? Fitted(widget::Defaults(limits_)) : widget::Defaults(limits_);
            next.enabled = prefs_.enabled;
        } else return {};
        bool saved = Apply(next);
        if (command == ports_.reset && ports_.resetOwn) saved = ports_.resetOwn() && saved;
        return State(true, saved);
    }

private:
    widget::LoadedPreferences LoadInitial() {
        auto loaded = store_.Load(path_);
        if (ports_.postLoad) ports_.postLoad(loaded);
        return loaded;
    }
    const char* TypeId() const {
        if (ports_.type && ports_.type[0] != '\0') return ports_.type;
        return ports_.descriptor ? ports_.descriptor->id.data() : "";
    }
    std::wstring Title() const {
        if (!ports_.windowTitle.empty()) return ports_.windowTitle;
        return ports_.descriptor ? std::wstring(ports_.descriptor->windowTitle) : std::wstring{};
    }
    platform::windows::WidgetWindowPorts WindowPorts() {
        using namespace platform::windows;
        WidgetWindowPorts ports{
            [this](WidgetCanvas& canvas, float w, float h) { if (ports_.draw) ports_.draw(canvas, w, h); },
            [this](WidgetAction action, const widget::Preferences& bounds) { Native(action, bounds); },
            [this] { if (ports_.update) ports_.update(); },
            [this] { if (!stopped_ && !applying_) Notify_(); }
        };
        ports.canDropFiles = ports_.dropFiles;
        ports.glassScope = ports_.glassScope;
        ports.panels = ports_.panels;
        ports.createLabel = ports_.createLabel;
        ports.contentVisibilityChanged = [this](bool shown) { if (ports_.visible) ports_.visible(shown); };
        ports.event = [this](HWND hwnd, UINT message, WPARAM w, LPARAM l) -> std::optional<LRESULT> {
            return ports_.event ? ports_.event(hwnd, message, w, l) : std::nullopt;
        };
        ports.interactiveAt = [this](float x, float y) { return ports_.interactiveAt && ports_.interactiveAt(x, y); };
        ports.menu = [this](HWND owner, POINT point, const widget::Preferences& prefs) {
            return ports_.menu ? ports_.menu(owner, point, prefs, static_cast<bool>(create_)) : 0u;
        };
        ports.command = [this](UINT command, const widget::Preferences&) {
            if (stopped_ || applying_) return;
            if (ports_.command) ports_.command(command);
        };
        return ports;
    }
    widget::Preferences Fitted(widget::Preferences value) const {
        const bool square = ports_.square && ports_.square();
        if (square) { value.width = ports_.squareSize; value.height = ports_.squareSize; }
        else if (value.width < limits_.defaultWidth) { value.width = limits_.defaultWidth; value.height = limits_.defaultHeight; }
        return value;
    }
    void Stop() { if (ports_.running) ports_.running(false); window_.Stop(); }
    bool Runtime(const widget::Preferences& value) {
        if (!value.enabled) { Stop(); return window_.Configure(value); }
        if (ports_.onBeforeStart) ports_.onBeforeStart();
        if (!window_.Configure(value) || !window_.Start()) return false;
        if (ports_.onStart && !ports_.onStart()) { Stop(); return false; }
        if (ports_.running) ports_.running(true);
        return true;
    }
    bool Apply(widget::Preferences next) {
        if (stopped_ || applying_) return false;
        applying_ = true; const auto previous = prefs_;
        if (!Runtime(next)) {
            const bool layer = window_.PlacementFailed(); Runtime(previous);
            error_ = layer ? L"layer" : L"runtime"; applying_ = false; return false;
        }
        if (next.enabled) {
            const auto bounds = widget::Clamped(window_.PreferredBounds(), limits_);
            next.x = bounds.x; next.y = bounds.y; next.placed = bounds.placed; next.width = bounds.width; next.height = bounds.height;
        }
        if (!store_.Save(path_, next)) {
            const bool rollback = Runtime(previous); error_ = rollback ? L"save" : L"rollback"; applying_ = false; return false;
        }
        prefs_ = next; loaded_.state = widget::LoadState::Loaded; error_.clear(); applying_ = false; return true;
    }
    void Native(platform::windows::WidgetAction action, const widget::Preferences& bounds) {
        using platform::windows::WidgetAction;
        if (stopped_ || applying_) return;
        if (action == WidgetAction::Create) { if (const auto another = create_) another(); return; }
        const auto request = materialSelection_;
        if (request && (action == WidgetAction::Liquid || action == WidgetAction::Frosted || action == WidgetAction::Transparent)) {
            request(action == WidgetAction::Liquid ? ports_.liquid : action == WidgetAction::Frosted ? ports_.frosted : ports_.none, window_.Handle()); return;
        }
        if (action == WidgetAction::Settings) { OpenSettings(); return; }
        const auto next = widget_session::ActionPreferences(action, prefs_, bounds, limits_, ports_.supportsSolid);
        if (!next) return;
        const bool ok = Apply(action == WidgetAction::Reset && ports_.autoRefitOnSquare ? Fitted(*next) : *next);
        if (notify_) notify_(State(), !ok);
    }

    std::string path_; Notify notify_; std::function<void()> openSettings_; WidgetShellPorts ports_;
    widget::Limits limits_;
    MaterialSelectionHandler materialSelection_; std::function<void()> create_;
    platform::windows::LocalSettingsFileStore localFiles_; settings::IFileStore& files_;
    widget::PreferencesStore store_; widget::LoadedPreferences loaded_; widget::Preferences prefs_;
    bool stopped_ = false, applying_ = false; std::wstring error_;
    uint32_t glassScope_ = 0;
    platform::windows::NativeWidgetWindow window_;
};
}  // namespace lume::shell
