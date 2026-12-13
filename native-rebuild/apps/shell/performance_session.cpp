#include "apps/shell/performance_session.h"
#include "apps/shell/picker_graphics.h"
#include "apps/shell/widget_shell.h"
#include "platform/windows/performance/performance_monitor.h"
#include "platform/windows/performance/performance_view.h"
#include "platform/windows/widget_ui/LumeWidgetMenu.h"
#include "vendor/nlohmann/json.hpp"
#include <atomic>
#include <utility>

namespace lume::shell {
using namespace platform::windows;
namespace {

// The style and its colour live beside the window preferences.
PerformanceLook LoadLook(settings::IFileStore& files, const std::string& path) {
    PerformanceLook look;
    std::string text;
    if (path.empty() || !files.ReadBounded(path, 4096, text)) return look;
    const auto json = nlohmann::json::parse(text, nullptr, false);
    if (!json.is_object()) return look;
    const auto number = [&](const char* key, int low, int high, int& out) {
        const auto found = json.find(key);
        if (found != json.end() && found->is_number_integer() && *found >= low && *found <= high) {
            out = found->get<int>();
        }
    };
    number("style", 1, kPerformanceStyles, look.style);
    number("color", 0, 0xffffff, look.color);
    number("alpha", 0, 255, look.alpha);
    return look;
}

bool SaveLook(settings::IFileStore& files, const std::string& path, const PerformanceLook& look) {
    if (path.empty()) return true;
    const nlohmann::json json{{"version", 1}, {"style", look.style}, {"color", look.color}, {"alpha", look.alpha}};
    const auto pending = path + ".tmp";
    if (files.Write(pending, json.dump()) && files.Rename(pending, path)) return true;
    files.Remove(pending);
    return false;
}

}  // namespace

struct PerformanceSession::Impl {
    Impl(HINSTANCE instance, std::string path, Notify notify, std::function<void()> settings,
         settings::IFileStore* files)
        : shell(instance, std::move(path), std::move(notify), std::move(settings), files, Ports()),
          lookPath(shell.Path().empty() ? std::string{} : shell.Path() + ".look"),
          look(LoadLook(shell.Files(), lookPath)),
          monitor([this] {
              const auto hwnd = target.load();
              if (hwnd && !pending.exchange(true) &&
                  !PostMessageW(hwnd, NativeWidgetWindow::UpdateMessage, 0, 0)) {
                  pending = false;
              }
          }) {}

    WidgetShellPorts Ports() {
        WidgetShellPorts ports;
        ports.descriptor = &widget::DescriptorFor(widget::WidgetKind::Performance);
        ports.glassScope = lume::platform::windows::glass_scope::Performance;
        ports.enable = ui::PageCommand::PerformanceEnable;
        ports.disable = ui::PageCommand::PerformanceDisable;
        ports.liquid = ui::PageCommand::PerformanceLiquidGlass;
        ports.frosted = ui::PageCommand::PerformanceFrostedGlass;
        ports.none = ui::PageCommand::PerformanceMaterialNone;
        ports.reset = ui::PageCommand::PerformanceReset;
        ports.squareSize = kPerformanceSquare;
        ports.postLoad = [](widget::LoadedPreferences& loaded) {
            // Preserve the result of the 1.1.5 migration for the older default size.
            if (loaded.value.width == 340 && loaded.value.height == 216) {
                loaded.value.width = 320;
                loaded.value.height = 152;
            }
        };
        ports.draw = [this](WidgetCanvas& c, float w, float h) {
            DrawPerformance(c, w, h, sample, sampleFailed, 1.f, look);
        };
        ports.menu = [this](HWND owner, POINT point, const widget::Preferences& appearance, bool canCreate) {
            return LumeWidgetMenu::ShowPerformance(owner, point, look.style, appearance.frosted, appearance.locked,
                                                   canCreate ? L"新建性能" : nullptr, appearance.transparent);
        };
        ports.command = [this](UINT command) {
            if (command < LumeWidgetMenu::PerformanceStyleCommand ||
                command >= LumeWidgetMenu::PerformanceStyleCommand + kPerformanceStyles) {
                return;
            }
            const bool ok = ApplyStyle(static_cast<int>(command - LumeWidgetMenu::PerformanceStyleCommand) + 1);
            shell.Notify_(!ok);
        };
        ports.square = [this] { return PerformanceIsSquare(look.style); };
        ports.onStart = [this] {
            target = shell.Handle();
            if (!monitor.Start()) {
                target = nullptr;
                return false;
            }
            return true;
        };
        ports.running = [this](bool on) {
            if (on) return;
            target = nullptr;
            monitor.Stop();
            pending = false;
            sample.reset();
            sampleFailed = false;
            if (const auto hwnd = shell.Handle()) {
                MSG message{};
                while (PeekMessageW(&message, hwnd, NativeWidgetWindow::UpdateMessage,
                                    NativeWidgetWindow::UpdateMessage, PM_REMOVE)) {}
            }
        };
        ports.visible = [this](bool visible) { monitor.SetActive(visible); };
        ports.update = [this] { Updated(); };
        ports.extra = [this] {
            return L",\"style\":\"" + std::to_wstring(look.style) + L"\",\"color\":\"" +
                   widget_session::ColorText(look.color) + L"\"";
        };
        ports.resetOwn = [this] {
            auto plain = PerformanceLook{};
            plain.style = look.style;
            return ApplyLook(plain);
        };
        return ports;
    }

    bool ApplyLook(const PerformanceLook& next) {
        if (!SaveLook(shell.Files(), lookPath, next)) {
            shell.SetError(L"save");
            return false;
        }
        look = next;
        shell.ClearError();
        shell.Paint();
        return true;
    }

    bool ApplyStyle(int style) {
        if (style == look.style) return true;
        auto next = look;
        next.style = style;
        const bool changesShape = PerformanceIsSquare(style) != PerformanceIsSquare(look.style);
        if (!ApplyLook(next)) return false;
        return !changesShape || shell.Refit();
    }

    std::wstring EditColor(HWND owner) {
        if (shell.Busy() || !owner || !IsWindow(owner)) return shell.State();
        int rgb = look.color;
        int alpha = look.alpha;
        if (!PickWidgetColor(owner, rgb, alpha, RGB(255, 255, 255)) || shell.Busy()) return shell.State();
        auto next = look;
        next.color = rgb;
        next.alpha = alpha;
        const bool saved = ApplyLook(next);
        return shell.State(true, saved);
    }

    std::optional<std::wstring> HandlePage(ui::PageCommand command) {
        if (shell.Busy()) return {};
        if (command == ui::PageCommand::PerformanceStyle1 || command == ui::PageCommand::PerformanceStyle2 ||
            command == ui::PageCommand::PerformanceStyle3) {
            const int style = command == ui::PageCommand::PerformanceStyle1 ? 1 :
                              command == ui::PageCommand::PerformanceStyle2 ? 2 : 3;
            const bool saved = ApplyStyle(style);
            return shell.State(true, saved);
        }
        return shell.HandlePage(command);
    }

    void Updated() {
        pending = false;
        if (shell.Busy() || !shell.ContentVisible()) return;
        sample = monitor.Latest();
        const bool failed = !sample;
        const bool changed = failed != sampleFailed;
        sampleFailed = failed;
        shell.Paint();
        if (changed) shell.Notify_(false);
    }

    WidgetShell shell;
    std::string lookPath;
    PerformanceLook look;
    std::optional<performance::Snapshot> sample;
    bool sampleFailed = false;
    std::atomic<HWND> target{nullptr};
    std::atomic<bool> pending{false};
    PerformanceMonitor monitor;
};

PerformanceSession::PerformanceSession(HINSTANCE instance, std::string path, Notify notify,
                                       std::function<void()> settings, settings::IFileStore* files)
    : impl_(std::make_unique<Impl>(instance, std::move(path), std::move(notify), std::move(settings), files)) {}
PerformanceSession::~PerformanceSession() { impl_->shell.Shutdown(); }
bool PerformanceSession::Restore() { return impl_->shell.Restore(); }
void PerformanceSession::SetMaterialSelectionHandler(MaterialSelectionHandler handler) {
    impl_->shell.SetMaterialSelectionHandler(std::move(handler));
}
void PerformanceSession::SetCreateHandler(std::function<void()> handler) {
    impl_->shell.SetCreateHandler(std::move(handler));
}
void PerformanceSession::SetGlassScope(uint32_t scope) { impl_->shell.SetGlassScope(scope); }
std::optional<std::wstring> PerformanceSession::HandlePage(ui::PageCommand command) {
    return impl_->HandlePage(command);
}
std::wstring PerformanceSession::EditColor(HWND owner) { return impl_->EditColor(owner); }
std::wstring PerformanceSession::State() const { return impl_->shell.State(); }
void PerformanceSession::Shutdown() { impl_->shell.Shutdown(); }
bool PerformanceSession::Running() const { return impl_->shell.Running() && impl_->monitor.Running(); }
HWND PerformanceSession::Handle() const { return impl_->shell.Handle(); }
const widget::Preferences& PerformanceSession::Snapshot() const { return impl_->shell.Preferences(); }
std::optional<performance::Snapshot> PerformanceSession::Sample() const { return impl_->sample; }

}  // namespace lume::shell
