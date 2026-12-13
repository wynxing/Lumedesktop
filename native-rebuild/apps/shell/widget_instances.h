#pragma once
#include <windows.h>
#include "apps/shell/material_selection_request.h"
#include "core/settings/file_store.h"
#include "core/ui/page_bridge.h"
#include "platform/windows/local_settings_file_store.h"
#include "platform/windows/material/glass_scope.h"
#include <array>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace lume::shell {
// The widgets of one kind on the desktop. The first is the one the component
// list switches on and off; the others are added with 新建 in a widget's
// right-click menu and are gone again once closed. Each keeps its own
// preferences entry: the first at the kind's path, the others at
// "<path>.instance-<n>.json". A closed slot is reused by the next 新建.
//
// When a shared settings::IFileStore* (such as WidgetBundleStore) is supplied,
// instance existence checks, paused-slots markers, and cleanup operate cleanly
// through the bundle store as well as cleaning any legacy sidecar files.
template<class Session> class WidgetInstances final {
public:
    using Notify = std::function<void(const std::wstring&, bool)>;
    using Make = std::function<std::unique_ptr<Session>(std::string path, Notify notify)>;
    using Enabled = std::function<bool(const Session&)>;
    // The page's "instance|1..Limit" commands are selectFirst and the Limit - 1 after it.
    static constexpr std::size_t Limit = 16;

    WidgetInstances(std::string path, ui::PageCommand selectFirst, ui::PageCommand enable, Notify notify, Make make, Enabled enabled,
                    settings::IFileStore* files = nullptr)
        : path_(std::move(path)), selectFirst_(selectFirst), enable_(enable), notify_(std::move(notify)),
          make_(std::move(make)), enabled_(std::move(enabled)), files_(files ? *files : localFiles_) {
        items_[0] = Created(0);
    }
    WidgetInstances(const WidgetInstances&) = delete;
    WidgetInstances& operator=(const WidgetInstances&) = delete;

    Session* operator->() { return items_[0].get(); }
    const Session* operator->() const { return items_[0].get(); }

    void SetGlassKind(uint32_t kind, std::function<void(uint32_t)> reset, std::function<void()> changed) {
        glassKind_ = kind; resetScope_ = std::move(reset); changed_ = std::move(changed);
        for (std::size_t index = 0; index < Limit; ++index)
            if (items_[index]) items_[index]->SetGlassScope(platform::windows::glass_scope::ForInstance(kind, static_cast<uint32_t>(index)));
    }
    uint32_t SelectedGlassScope() const {
        return platform::windows::glass_scope::ForInstance(glassKind_, static_cast<uint32_t>(Shown()));
    }
    void SetOwner(std::function<HWND()> owner) { owner_ = std::move(owner); }
    template<class Visit> void ForEach(Visit&& visit) { for (auto& item : items_) if (item) visit(*item); }
    Session& Selected() { return *items_[Shown()]; }
    const Session& Selected() const { return *items_[Shown()]; }
    HWND Handle() const { return items_[0]->Handle(); }

    bool Restore() {
        const bool ok = items_[0]->Restore();
        if (!loaded_) {
            loaded_ = true;
            LoadPaused();
            for (std::size_t index = 1; index < Limit; ++index) {
                if (path_.empty() || !files_.Exists(Path(index))) continue;
                items_[index] = Created(index);
                items_[index]->Restore();
                if (!enabled_(*items_[index])) items_[index].reset();
            }
        } else {
            for (std::size_t index = 1; index < Limit; ++index) if (items_[index]) items_[index]->Restore();
        }
        return ok;
    }
    void Shutdown() { for (auto& item : items_) if (item) item->Shutdown(); }
    void SetMaterialSelectionHandler(MaterialSelectionHandler handler) {
        material_ = std::move(handler);
        for (auto& item : items_) if (item) item->SetMaterialSelectionHandler(material_);
    }
    std::wstring State() const { return Tagged(Selected().State()); }

    void Show(const std::string& path) {
        for (std::size_t index = 0; index < Limit; ++index) {
            if (!Active(index) || Path(index) != path) continue;
            if (index == selected_) return;
            selected_ = index;
            Announce();
            if (notify_) notify_(State(), false);
            return;
        }
    }

    std::optional<std::wstring> HandlePage(ui::PageCommand command, HWND source = nullptr) {
        const int choice = static_cast<int>(command) - static_cast<int>(selectFirst_);
        if (choice >= 0 && choice < static_cast<int>(Limit)) {
            int seen = 0;
            for (std::size_t index = 0; index < Limit; ++index) {
                if (!Active(index)) continue;
                if (seen++ == choice) { selected_ = index; break; }
            }
            Announce();
            return State();
        }
        Session* target = &Selected();
        if (source) for (auto& item : items_) if (item && item->Handle() == source) { target = item.get(); break; }
        const bool shown = target == &Selected();
        const bool wasOn = enabled_(*target);
        auto reply = Page(*target, command, owner_ ? owner_() : nullptr, 0);
        if (!reply) return {};
        if (!source) {
            if (command == enable_) ResumeAll();
            else if (wasOn && !enabled_(*target)) PauseAll(command, target);
        }
        if (shown && target == &Selected()) { Announce(); return Tagged(*reply); }
        Announce();
        auto state = State();
        if (shown) Replace(state, L"\"result\":\"snapshot\"", L"\"result\":\"applied\"");
        return state;
    }

    void Create() {
        for (std::size_t index = 1; index < Limit; ++index) {
            // A paused widget keeps its slot: it comes back with the kind.
            if (Active(index) || paused_[index]) continue;
            items_[index].reset();
            Forget(index);
            items_[index] = Created(index);
            items_[index]->Restore();
            Page(*items_[index], enable_, nullptr, 0);
            if (!enabled_(*items_[index])) items_[index].reset();
            if (notify_) notify_(State(), false);
            return;
        }
    }

private:
    template<class Target> static auto Page(Target& target, ui::PageCommand command, HWND owner, int)
        -> decltype(target.HandlePage(command, owner)) { return target.HandlePage(command, owner); }
    template<class Target> static auto Page(Target& target, ui::PageCommand command, HWND, long)
        -> decltype(target.HandlePage(command)) { return target.HandlePage(command); }

    void Forget(std::size_t index) const {
        if (!index || path_.empty()) return;
        const std::string base = Path(index);
        if (resetScope_ && glassKind_) resetScope_(platform::windows::glass_scope::ForInstance(glassKind_, static_cast<uint32_t>(index)));
        for (const char* suffix : {"", ".bak", ".tmp", ".bak.tmp", ".look", ".timer", ".event", ".album", ".media", ".location", ".location.bak", ".list"}) {
            files_.Remove(base + suffix);
        }
        std::error_code error;
        const auto file = std::filesystem::u8path(base);
        const auto name = file.filename().wstring();
        std::vector<std::filesystem::path> stale;
        for (std::filesystem::directory_iterator entry(file.parent_path(), error), end; !error && entry != end; entry.increment(error))
            if (entry->path().filename().wstring().rfind(name, 0) == 0) stale.push_back(entry->path());
        for (const auto& path : stale) std::filesystem::remove_all(path, error);
    }
    std::string Path(std::size_t index) const {
        return index ? path_ + ".instance-" + std::to_string(index) + ".json" : path_;
    }
    bool Active(std::size_t index) const {
        return index < Limit && items_[index] && enabled_(*items_[index]);
    }
    std::size_t Shown() const {
        if (Active(selected_)) return selected_;
        for (std::size_t index = 0; index < Limit; ++index)
            if (items_[index] && enabled_(*items_[index])) return index;
        return 0;
    }
    void PauseAll(ui::PageCommand command, const Session* done) {
        for (std::size_t index = 0; index < Limit; ++index) {
            if (!items_[index] || !enabled_(*items_[index])) {
                if (index && items_[index].get() == done) paused_[index] = true;
                continue;
            }
            if (items_[index].get() != done) Page(*items_[index], command, owner_ ? owner_() : nullptr, 0);
            if (index && !enabled_(*items_[index])) paused_[index] = true;
        }
        SavePaused();
    }
    void ResumeAll() {
        if (!enabled_(*items_[0])) Page(*items_[0], enable_, owner_ ? owner_() : nullptr, 0);
        bool any = false;
        for (std::size_t index = 1; index < Limit; ++index) {
            if (!paused_[index]) continue;
            any = true; paused_[index] = false;
            if (!items_[index]) { items_[index] = Created(index); items_[index]->Restore(); }
            Page(*items_[index], enable_, owner_ ? owner_() : nullptr, 0);
            if (!enabled_(*items_[index])) items_[index].reset();
        }
        if (any) SavePaused();
    }
    std::string PausedKey() const { return path_ + ".paused"; }
    void LoadPaused() {
        paused_.fill(false);
        if (path_.empty()) return;
        std::string raw;
        if (!files_.ReadBounded(PausedKey(), 4096, raw)) return;
        std::istringstream in(raw);
        for (std::size_t index = 0; in >> index;)
            if (index >= 1 && index < Limit && files_.Exists(Path(index))) paused_[index] = true;
    }
    void SavePaused() const {
        if (path_.empty()) return;
        std::string payload;
        for (std::size_t index = 1; index < Limit; ++index) {
            if (paused_[index]) payload += std::to_string(index) + '\n';
        }
        if (payload.empty()) { files_.Remove(PausedKey()); return; }
        files_.Write(PausedKey(), payload);
    }
    std::unique_ptr<Session> Created(std::size_t index) {
        auto session = make_(Path(index), [this, index](const std::wstring& state, bool attention) { Notified(index, state, attention); });
        session->SetCreateHandler([this] { Create(); });
        if (glassKind_) session->SetGlassScope(platform::windows::glass_scope::ForInstance(glassKind_, static_cast<uint32_t>(index)));
        if (material_) session->SetMaterialSelectionHandler(material_);
        return session;
    }
    void Notified(std::size_t index, const std::wstring& state, bool attention) {
        if (!notify_) return;
        if (index == selected_ && Active(index)) notify_(Tagged(state), attention);
        else { Announce(); notify_(State(), false); }
    }
    void Announce() {
        const std::size_t shown = Shown();
        if (shown == announced_) return;
        announced_ = shown;
        if (changed_) changed_();
    }
    static void Replace(std::wstring& text, std::wstring_view from, std::wstring_view to) {
        const auto at = text.find(from);
        if (at != std::wstring::npos) text.replace(at, from.size(), to);
    }
    std::wstring Tagged(std::wstring state) const {
        if (state.empty() || state.back() != L'}') return state;
        int count = 0, position = 1;
        const std::size_t shown = Shown();
        for (std::size_t index = 0; index < Limit; ++index) {
            if (!Active(index)) continue;
            ++count;
            if (index == shown) position = count;
        }
        if (count == 0) count = 1;
        state.pop_back();
        return state + L",\"instance\":" + std::to_wstring(position) + L",\"instances\":" + std::to_wstring(count) + L"}";
    }

    std::string path_;
    ui::PageCommand selectFirst_, enable_;
    Notify notify_;
    Make make_;
    Enabled enabled_;
    platform::windows::LocalSettingsFileStore localFiles_;
    settings::IFileStore& files_;
    MaterialSelectionHandler material_;
    std::function<HWND()> owner_;
    uint32_t glassKind_ = 0;
    std::function<void(uint32_t)> resetScope_;
    std::function<void()> changed_;
    std::size_t announced_ = 0;
    std::array<std::unique_ptr<Session>, Limit> items_;
    std::array<bool, Limit> paused_{};
    std::size_t selected_ = 0;
    bool loaded_ = false;
};
}  // namespace lume::shell
