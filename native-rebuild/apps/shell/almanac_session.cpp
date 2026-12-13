#include "apps/shell/almanac_session.h"
#include "apps/shell/widget_shell.h"
#include "platform/windows/almanac/almanac_view.h"
#include <windowsx.h>
#include <algorithm>
#include <limits>
#include <utility>

namespace lume::shell {
using namespace platform::windows;
namespace {

constexpr UINT_PTR DateTimer = 0xA11;

SYSTEMTIME LocalNow() {
    SYSTEMTIME now{};
    GetLocalTime(&now);
    return now;
}

}  // namespace

struct AlmanacSession::Impl {
    Impl(HINSTANCE instance, std::string path, Notify notify, std::function<void()> settings,
         settings::IFileStore* files, Now clockNow)
        : now(clockNow ? std::move(clockNow) : Now{LocalNow}),
          shell(instance, std::move(path), std::move(notify), std::move(settings), files, Ports()) {}

    WidgetShellPorts Ports() {
        WidgetShellPorts ports;
        ports.descriptor = &widget::DescriptorFor(widget::WidgetKind::Almanac);
        ports.createLabel = L"新建黄历";
        ports.glassScope = lume::platform::windows::glass_scope::Almanac;
        ports.enable = ui::PageCommand::AlmanacEnable;
        ports.disable = ui::PageCommand::AlmanacDisable;
        ports.liquid = ui::PageCommand::AlmanacLiquidGlass;
        ports.frosted = ui::PageCommand::AlmanacFrostedGlass;
        ports.none = ui::PageCommand::AlmanacMaterialNone;
        ports.reset = ui::PageCommand::AlmanacReset;
        ports.autoRefitOnSquare = false;
        ports.draw = [this](WidgetCanvas& c, float w, float h) { view.Draw(c, w, h); };
        ports.panels = [this](float w, float h) { return view.Panels(w, h); };
        ports.event = [this](HWND hwnd, UINT message, WPARAM w, LPARAM l) { return Event(hwnd, message, w, l); };
        ports.onBeforeStart = [this] {
            const auto time = now();
            view.SetDate({time.wYear, time.wMonth, time.wDay});
        };
        ports.onStart = [this] { return CheckDate(); };
        ports.running = [this](bool on) {
            if (on) return;
            if (const auto hwnd = shell.Handle()) KillTimer(hwnd, DateTimer);
            timer = false;
            focused = -1;
            view = AlmanacView{};
        };
        return ports;
    }

    bool CheckDate() {
        const auto time = now();
        const auto revision = view.Revision();
        view.SetDate({time.wYear, time.wMonth, time.wDay});
        const unsigned elapsed = (static_cast<unsigned>(time.wHour) * 3600u +
                                  static_cast<unsigned>(time.wMinute) * 60u +
                                  static_cast<unsigned>(time.wSecond)) * 1000u +
                                 static_cast<unsigned>(time.wMilliseconds);
        const unsigned delay = std::clamp(86400000u - std::min(elapsed, 86400000u), 100u, 3600000u);
        timer = SetTimer(shell.Handle(), DateTimer, delay, nullptr) != 0;
        if (view.Revision() != revision) shell.Paint();
        return timer;
    }

    std::optional<LRESULT> Event(HWND hwnd, UINT message, WPARAM w, LPARAM l) {
        if (shell.Busy()) return {};
        if (message == WM_TIMER && w != DateTimer) return {};
        if (message == WM_TIMECHANGE || message == WM_SETTINGCHANGE ||
            message == WM_POWERBROADCAST || message == WM_TIMER) {
            if (timer && !CheckDate()) {
                shell.SetError(L"runtime");
                shell.Notify_(false);  // Timer wakeup: never steal focus.
            }
            return message == WM_POWERBROADCAST ? TRUE : 0;
        }
        if (message == WM_KILLFOCUS) {
            focused = -1;
            view.Focus(-1);
            shell.Paint();
            return 0;
        }
        if (message == WM_LBUTTONDOWN || message == WM_MOUSEWHEEL || message == WM_MOUSEHWHEEL) {
            POINT point{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
            if (message != WM_LBUTTONDOWN) ScreenToClient(hwnd, &point);
            const float scale = 96.f / std::max(96u, GetDpiForWindow(hwnd));
            const int row = view.ActivityAt(point.x * scale, point.y * scale);
            if (row < 0) return {};
            if (message == WM_LBUTTONDOWN) {
                focused = row;
                view.Focus(row);
                SetFocus(hwnd);
                shell.Paint();
            } else {
                const float direction = message == WM_MOUSEHWHEEL ? 1.f : -1.f;
                if (view.Scroll(row, GET_WHEEL_DELTA_WPARAM(w) * direction * 40.f / WHEEL_DELTA)) {
                    shell.Paint();
                }
            }
            return 0;
        }
        if (message == WM_KEYDOWN && focused >= 0) {
            bool changed = false;
            switch (w) {
                case VK_LEFT: case VK_UP: changed = view.Scroll(focused, -40); break;
                case VK_RIGHT: case VK_DOWN: changed = view.Scroll(focused, 40); break;
                case VK_HOME: changed = view.Scroll(focused, 0, true); break;
                case VK_END: changed = view.Scroll(focused, std::numeric_limits<float>::max(), true); break;
                default: return {};
            }
            if (changed) shell.Paint();
            return 0;
        }
        return {};
    }

    Now now;
    WidgetShell shell;
    AlmanacView view;
    bool timer = false;
    int focused = -1;
};

AlmanacSession::AlmanacSession(HINSTANCE instance, std::string path, Notify notify,
                               std::function<void()> settings, settings::IFileStore* files, Now now)
    : impl_(std::make_unique<Impl>(instance, std::move(path), std::move(notify), std::move(settings), files, std::move(now))) {}
AlmanacSession::~AlmanacSession() { impl_->shell.Shutdown(); }
bool AlmanacSession::Restore() { return impl_->shell.Restore(); }
void AlmanacSession::SetMaterialSelectionHandler(MaterialSelectionHandler handler) {
    impl_->shell.SetMaterialSelectionHandler(std::move(handler));
}
void AlmanacSession::SetCreateHandler(std::function<void()> handler) {
    impl_->shell.SetCreateHandler(std::move(handler));
}
void AlmanacSession::SetGlassScope(uint32_t scope) { impl_->shell.SetGlassScope(scope); }
std::optional<std::wstring> AlmanacSession::HandlePage(ui::PageCommand command) {
    return impl_->shell.HandlePage(command);
}
std::wstring AlmanacSession::State() const { return impl_->shell.State(); }
void AlmanacSession::Shutdown() { impl_->shell.Shutdown(); }
bool AlmanacSession::Running() const { return impl_->shell.Running() && impl_->timer; }
HWND AlmanacSession::Handle() const { return impl_->shell.Handle(); }
const widget::Preferences& AlmanacSession::Snapshot() const { return impl_->shell.Preferences(); }
calendar::Date AlmanacSession::DisplayedDate() const { return impl_->view.Date(); }
unsigned AlmanacSession::DataRevision() const { return impl_->view.Revision(); }

}  // namespace lume::shell
