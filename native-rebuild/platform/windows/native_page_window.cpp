#include "platform/windows/native_page_window.h"

#include "core/ui/original_window_layout.h"
#include "platform/windows/diagnostics/runtime_log.h"
#include "platform/windows/lume_resource.h"
#include "platform/windows/lume_window_ids.h"
#include "platform/windows/music/visualizer_renderer.h"
#include "platform/windows/native_ui/native_page_model.h"
#include "platform/windows/native_ui/native_ui_controls.h"
#include "platform/windows/rounded_window_surface.h"
#include "platform/windows/widget_ui/desktop_level.h"

#include <dwmapi.h>
#include <imm.h>
#include <shellapi.h>
#include <shellscalingapi.h>
#include <windowsx.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <iostream>
#include <numeric>
#include <thread>
#include <utility>

namespace lume::platform::windows {
namespace {

constexpr const wchar_t* kClassName = lume::window_ids::ManagerClass;
constexpr UINT kPageCommandMessage = WM_APP + 0x6ea;
constexpr UINT kImageReadyMessage = WM_APP + 0x6eb;
constexpr UINT kVisualizerTickMessage = WM_APP + 0x6ec;
constexpr UINT kRenderTickTimer = 1;
constexpr DWORD kDwmUseImmersiveDarkMode = 20;
constexpr DWORD kDwmWindowCornerPreference = 33;
constexpr DWORD kDwmSystemBackdropType = 38;
constexpr DWORD kDwmsbtMainWindow = 2;
constexpr DWORD kDwmwcpRound = 2;

std::wstring FormatSeconds(double sec) {
    if (!std::isfinite(sec) || sec < 0.0) sec = 0.0;
    const int total = static_cast<int>(sec);
    wchar_t buf[32]{};
    swprintf(buf, 32, L"%d:%02d", total / 60, total % 60);
    return buf;
}

std::wstring FormatBytes(std::uint64_t bytes) {
    wchar_t buf[32]{};
    if (bytes >= (1ull << 20)) {
        swprintf(buf, 32, L"%.1f MB", static_cast<double>(bytes) / (1024.0 * 1024.0));
    } else if (bytes >= 1024ull) {
        swprintf(buf, 32, L"%.0f KB", static_cast<double>(bytes) / 1024.0);
    } else {
        swprintf(buf, 32, L"%llu B", static_cast<unsigned long long>(bytes));
    }
    return buf;
}

std::wstring ProviderDisplayName(const native_ui::NativePageModel& model, std::string_view p) {
    if (p == "netease") return std::wstring(model.Tr(L"网易云", L"NetEase"));
    if (p == "qq") return std::wstring(model.Tr(L"QQ 音乐", L"QQ Music"));
    if (p == "kugou") return std::wstring(model.Tr(L"酷狗", L"Kugou"));
    if (p == "qishui") return std::wstring(model.Tr(L"汽水", L"Qishui"));
    return native_ui::NativePageModel::Utf8ToWide(p);
}

ui::PageCommand WidgetToggleCommand(std::string_view id, bool enable) noexcept {
    using C = ui::PageCommand;
    if (id == "clock") return enable ? C::ClockEnable : C::ClockDisable;
    if (id == "calendar") return enable ? C::CalendarEnable : C::CalendarDisable;
    if (id == "todayTodo") return enable ? C::TodayTodoEnable : C::TodayTodoDisable;
    if (id == "performance") return enable ? C::PerformanceEnable : C::PerformanceDisable;
    if (id == "spectrum") return enable ? C::SpectrumEnable : C::SpectrumDisable;
    if (id == "pomodoro") return enable ? C::PomodoroEnable : C::PomodoroDisable;
    if (id == "countdown") return enable ? C::CountdownEnable : C::CountdownDisable;
    if (id == "moments") return enable ? C::MomentsEnable : C::MomentsDisable;
    if (id == "almanac") return enable ? C::AlmanacEnable : C::AlmanacDisable;
    if (id == "weather") return enable ? C::WeatherEnable : C::WeatherDisable;
    if (id == "organizer") return enable ? C::OrganizerEnable : C::OrganizerDisable;
    if (id == "dock") return enable ? C::DockEnable : C::DockDisable;
    if (id == "dynamicIsland") return enable ? C::IslandEnable : C::IslandDisable;
    if (id == "icons") return enable ? C::IconsEnable : C::IconsDisable;
    if (id == "taskbar") return enable ? C::TaskbarEnable : C::TaskbarDisable;
    if (id == "minimize") return enable ? C::MinimizeEnable : C::MinimizeDisable;
    if (id == "radial") return enable ? C::RadialEnable : C::RadialDisable;
    return C::Invalid;
}

ui::PageCommand WidgetLockCommand(std::string_view id, bool locked) noexcept {
    using C = ui::PageCommand;
    // Only the island protocol exposes Lock/Unlock enumerators on PageCommand.
    if (id == "dynamicIsland") return locked ? C::IslandLock : C::IslandUnlock;
    return C::Invalid;
}

ui::PageCommand WidgetMaterialCommand(std::string_view id, std::string_view mat) noexcept {
    using C = ui::PageCommand;
    const bool liquid = mat == "liquid-glass";
    const bool frosted = mat == "frosted-glass";
    if (id == "clock") return liquid ? C::ClockMaterialLiquid : (frosted ? C::ClockMaterialFrosted : C::ClockMaterialNone);
    if (id == "calendar") return liquid ? C::CalendarLiquidGlass : (frosted ? C::CalendarFrostedGlass : C::CalendarMaterialNone);
    if (id == "todayTodo") return liquid ? C::TodayTodoLiquidGlass : (frosted ? C::TodayTodoFrostedGlass : C::TodayTodoMaterialNone);
    if (id == "performance") return liquid ? C::PerformanceLiquidGlass : (frosted ? C::PerformanceFrostedGlass : C::PerformanceMaterialNone);
    if (id == "pomodoro") return liquid ? C::PomodoroLiquidGlass : (frosted ? C::PomodoroFrostedGlass : C::PomodoroMaterialNone);
    if (id == "countdown") return liquid ? C::CountdownLiquidGlass : (frosted ? C::CountdownFrostedGlass : C::CountdownMaterialNone);
    if (id == "moments") return liquid ? C::MomentsLiquidGlass : (frosted ? C::MomentsFrostedGlass : C::MomentsMaterialNone);
    if (id == "almanac") return liquid ? C::AlmanacLiquidGlass : (frosted ? C::AlmanacFrostedGlass : C::AlmanacMaterialNone);
    if (id == "weather") return liquid ? C::WeatherLiquidGlass : (frosted ? C::WeatherFrostedGlass : C::WeatherMaterialNone);
    if (id == "organizer") return liquid ? C::OrganizerLiquidGlass : (frosted ? C::OrganizerFrostedGlass : C::OrganizerMaterialNone);
    if (id == "dock") return liquid ? C::DockLiquidGlass : (frosted ? C::DockFrostedGlass : C::DockNoMaterial);
    if (id == "dynamicIsland") return liquid ? C::IslandMaterialLiquid : (frosted ? C::IslandMaterialFrosted : C::IslandMaterialNone);
    if (id == "radial") return liquid ? C::RadialLiquidGlass : (frosted ? C::RadialFrostedGlass : C::RadialMaterialNone);
    return C::Invalid;
}

ui::PageCommand WidgetResetCommand(std::string_view id) noexcept {
    using C = ui::PageCommand;
    if (id == "clock") return C::ClockReset;
    if (id == "calendar") return C::CalendarReset;
    if (id == "todayTodo") return C::TodayTodoReset;
    if (id == "performance") return C::PerformanceReset;
    if (id == "spectrum") return C::SpectrumReset;
    if (id == "pomodoro") return C::PomodoroReset;
    if (id == "countdown") return C::CountdownReset;
    if (id == "moments") return C::MomentsReset;
    if (id == "almanac") return C::AlmanacReset;
    if (id == "weather") return C::WeatherReset;
    if (id == "organizer") return C::OrganizerReset;
    if (id == "dock") return C::DockReset;
    if (id == "dynamicIsland") return C::IslandReset;
    if (id == "icons") return C::IconsReset;
    if (id == "taskbar") return C::TaskbarReset;
    if (id == "minimize") return C::MinimizeReset;
    if (id == "radial") return C::RadialReset;
    return C::Invalid;
}

}  // namespace

struct NativePageWindow::State final : std::enable_shared_from_this<State> {
    ~State() { StopVisualizerThread(); }
    HWND hwnd = nullptr;
    CommandHandler handler;
    WallpaperHandler wallpaperHandler;
    WallpaperDropHandler wallpaperDropHandler;
    MusicDropHandler musicDropHandler;
    ApplicationCommandHandler applicationHandler;
    VisibilityHandler visibilityHandler;
    std::wstring wallpaperMediaDirectory;
    std::wstring musicBackgroundMediaDirectory;
    std::wstring musicFontDirectory;
    MusicFontAssetLookup musicFontAssetLookup;

    bool closing = false;
    bool ready = false;
    bool fullscreen = false;
    bool verification = false;
    bool ending = false;
    bool activeVisible = false;
    bool gameCovered = false;
    bool resizingInterface = false;
    bool layoutDirty = true;
    int result = 0;
    int interfaceScale = 75;
    int referenceWidth = 0;
    int referenceHeight = 0;
    int referenceDpi = 96;
    int windowedDpi = 96;
    unsigned verificationRasterDpi = 0;
    RECT windowed{};
    std::uint64_t startupAt = GetTickCount64();

    native_ui::NativePageModel model;
    native_ui::NativeSurface surface;
    native_ui::UiInteractionState interaction;
    MusicVisualizerRenderer visualizer;
    native_ui::UiRect musicStageRect{};
    bool musicPageNotifiedOpen = false;
    bool musicPageNotifiedVisible = false;
    std::string lastAutoLyricsTrackId;
    std::string lastAutoScoreTrackId;
    std::thread visualizerThread;
    std::atomic<bool> visualizerStop{true};
    std::atomic<bool> visualizerTickPending{false};
    std::chrono::steady_clock::time_point lastVisualizerFrame{};
    std::vector<native_ui::UiControl> controls;
    float scrollY = 0.f;
    float maxScrollY = 0.f;
    float contentWidthDip = 1000.f;
    float contentHeightDip = 640.f;

    struct DecorRect {
        native_ui::UiRect rect{};
        D2D1_COLOR_F fill{};
        D2D1_COLOR_F stroke{};
        float radius = 10.f;
        float strokeWidth = 0.f;
    };
    struct TextItem {
        std::wstring text;
        native_ui::UiRect rect{};
        float size = 13.f;
        D2D1_COLOR_F color{};
        bool semibold = false;
        bool wrapped = false;
        DWRITE_TEXT_ALIGNMENT align = DWRITE_TEXT_ALIGNMENT_LEADING;
    };
    struct ImageItem {
        std::wstring key;
        native_ui::UiRect rect{};
    };
    struct QrItem {
        std::string utf8Text;
        native_ui::UiRect rect{};
    };
    std::vector<DecorRect> decors;
    std::vector<TextItem> labels;
    std::vector<ImageItem> images;
    std::vector<QrItem> qrCodes;
    std::wstring imeComposition;
    std::wstring lastImeCommitText;
    ULONGLONG lastImeCommitTick = 0;

    float EffectiveDpi() const noexcept {
        if (verificationRasterDpi) return static_cast<float>(verificationRasterDpi);
        const UINT d = hwnd ? GetDpiForWindow(hwnd) : 96u;
        return d ? static_cast<float>(d) : 96.f;
    }

    void ApplyDwmBackdrop() {
        if (!hwnd) return;
        const BOOL dark = model.IsDarkTheme() ? TRUE : FALSE;
        DwmSetWindowAttribute(hwnd, kDwmUseImmersiveDarkMode, &dark, sizeof(dark));
        const DWORD backdrop = kDwmsbtMainWindow;
        DwmSetWindowAttribute(hwnd, kDwmSystemBackdropType, &backdrop, sizeof(backdrop));
        const DWORD corner = kDwmwcpRound;
        DwmSetWindowAttribute(hwnd, kDwmWindowCornerPreference, &corner, sizeof(corner));
        const MARGINS margins{-1, -1, -1, -1};
        DwmExtendFrameIntoClientArea(hwnd, &margins);
        ConfigureRoundedWindow(hwnd, fullscreen ? 0.f : 12.f, false);
    }

    void RememberScaleReference(int width, int height, int dpi) {
        referenceWidth = MulDiv(width, 75, interfaceScale);
        referenceHeight = MulDiv(height, 75, interfaceScale);
        referenceDpi = dpi > 0 ? dpi : 96;
    }

    bool SetScale(int percent) {
        if (percent < 50 || percent > 75 || closing) return false;
        if (percent == interfaceScale) return true;
        if (fullscreen) {
            const auto restored = ui::ScaleManagerWindowBounds({windowed.left, windowed.top,
                MulDiv(referenceWidth, windowedDpi, referenceDpi),
                MulDiv(referenceHeight, windowedDpi, referenceDpi)}, percent);
            windowed = {restored.x, restored.y, restored.x + restored.width, restored.y + restored.height};
            interfaceScale = percent;
            return true;
        }
        const int dpi = static_cast<int>(EffectiveDpi());
        const auto bounds = ui::ScaleManagerWindowBounds({0, 0,
            MulDiv(referenceWidth, dpi, referenceDpi), MulDiv(referenceHeight, dpi, referenceDpi)}, percent);
        const int previous = interfaceScale;
        interfaceScale = percent;
        resizingInterface = true;
        const bool applied = SetWindowPos(hwnd, nullptr, 0, 0, bounds.width, bounds.height,
            SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOOWNERZORDER) != FALSE;
        resizingInterface = false;
        if (!applied) interfaceScale = previous;
        MarkDirtyAndRedraw();
        return applied;
    }

    void ToggleFullscreen() {
        if (!hwnd || closing) return;
        if (!fullscreen) {
            GetWindowRect(hwnd, &windowed);
            windowedDpi = static_cast<int>(EffectiveDpi());
            const HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
            MONITORINFO mi{};
            mi.cbSize = sizeof(mi);
            GetMonitorInfoW(mon, &mi);
            fullscreen = true;
            SetWindowPos(hwnd, nullptr, mi.rcMonitor.left, mi.rcMonitor.top,
                mi.rcMonitor.right - mi.rcMonitor.left, mi.rcMonitor.bottom - mi.rcMonitor.top,
                SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
        } else {
            fullscreen = false;
            SetWindowPos(hwnd, nullptr, windowed.left, windowed.top,
                windowed.right - windowed.left, windowed.bottom - windowed.top,
                SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
        }
        ApplyDwmBackdrop();
        MarkDirtyAndRedraw();
    }

    void UpdateVisibility(bool minimized) {
        const bool nowVisible = hwnd && !closing && !minimized && !gameCovered && IsWindowVisible(hwnd);
        if (nowVisible == activeVisible) return;
        activeVisible = nowVisible;
        if (!nowVisible) {
            StopVisualizerThread();
            visualizer.Shutdown();
            surface.DiscardDeviceResources();
        } else {
            MarkDirtyAndRedraw();
        }
        SyncMusicSessionLifecycle();
        UpdateVisualizerThread();
        if (visibilityHandler) visibilityHandler(nowVisible);
    }

    bool VisualizerStageActive() const noexcept {
        return !closing && activeVisible &&
               model.activePage == native_ui::NavPage::Music &&
               model.musicTab == native_ui::MusicSubTab::Lyrics;
    }

    void StopVisualizerThread() {
        visualizerStop.store(true, std::memory_order_release);
        if (visualizerThread.joinable()) visualizerThread.join();
        visualizerTickPending.store(false, std::memory_order_release);
    }

    void UpdateVisualizerThread() {
        const bool shouldRun = !verification && VisualizerStageActive() && hwnd;
        if (shouldRun) {
            if (visualizerThread.joinable()) return;
            visualizerStop.store(false, std::memory_order_release);
            visualizerTickPending.store(false, std::memory_order_release);
            lastVisualizerFrame = std::chrono::steady_clock::now();
            HWND targetHwnd = hwnd;
            visualizerThread = std::thread([this, targetHwnd] {
                Microsoft::WRL::ComPtr<IDXGIFactory1> factory;
                CreateDXGIFactory1(IID_PPV_ARGS(factory.GetAddressOf()));
                while (!visualizerStop.load(std::memory_order_acquire)) {
                    bool waitedVBlank = false;
                    if (factory) {
                        const HMONITOR mon = MonitorFromWindow(targetHwnd, MONITOR_DEFAULTTONEAREST);
                        Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
                        for (UINT ai = 0; !waitedVBlank && factory->EnumAdapters1(ai, adapter.GetAddressOf()) != DXGI_ERROR_NOT_FOUND; ++ai) {
                            Microsoft::WRL::ComPtr<IDXGIOutput> output;
                            for (UINT oi = 0; adapter->EnumOutputs(oi, output.GetAddressOf()) != DXGI_ERROR_NOT_FOUND; ++oi) {
                                DXGI_OUTPUT_DESC od{};
                                if (SUCCEEDED(output->GetDesc(&od)) && od.Monitor == mon) {
                                    waitedVBlank = SUCCEEDED(output->WaitForVBlank());
                                    break;
                                }
                                output.Reset();
                            }
                            adapter.Reset();
                        }
                    }
                    if (!waitedVBlank) Sleep(8);
                    if (visualizerStop.load(std::memory_order_acquire)) break;
                    if (!visualizerTickPending.exchange(true, std::memory_order_acq_rel)) {
                        PostMessageW(targetHwnd, kVisualizerTickMessage, 0, 0);
                    }
                }
            });
        } else {
            StopVisualizerThread();
        }
    }

    void SyncMusicSessionLifecycle() {
        if (closing) return;
        const bool wantOpen = (model.activePage == native_ui::NavPage::Music);
        if (wantOpen && !musicPageNotifiedOpen) {
            DispatchAppCommand(model.BuildMusicCommand("open"));
            musicPageNotifiedOpen = true;
            musicPageNotifiedVisible = activeVisible;
            if (!activeVisible) DispatchAppCommand(model.BuildMusicBoolCommand("visibility", false));
        } else if (!wantOpen && musicPageNotifiedOpen) {
            DispatchAppCommand(model.BuildMusicCommand("close"));
            musicPageNotifiedOpen = false;
            musicPageNotifiedVisible = false;
            lastAutoLyricsTrackId.clear();
            lastAutoScoreTrackId.clear();
        } else if (musicPageNotifiedOpen && musicPageNotifiedVisible != activeVisible) {
            musicPageNotifiedVisible = activeVisible;
            DispatchAppCommand(model.BuildMusicBoolCommand("visibility", activeVisible));
        }

        if (wantOpen && activeVisible && model.musicTab == native_ui::MusicSubTab::Lyrics && model.music.current) {
            const auto& id = model.music.current->id;
            const auto sess = model.music.session ? model.music.session : 1;
            if (model.music.lyricsTrackId != id && lastAutoLyricsTrackId != id) {
                lastAutoLyricsTrackId = id;
                DispatchAppCommand(model.BuildMusicTrackCommand("loadLyrics", id, sess));
            }
            if (model.music.preferences.mode == "motif" &&
                model.music.melodyTrackId != id && lastAutoScoreTrackId != id) {
                lastAutoScoreTrackId = id;
                DispatchAppCommand(model.BuildMusicTrackCommand("loadScore", id, sess));
            }
        }
    }

    void MarkDirtyAndRedraw() {
        layoutDirty = true;
        if (hwnd && !closing && activeVisible) InvalidateRect(hwnd, nullptr, FALSE);
    }

    void DispatchPageCommand(ui::PageCommand cmd) {
        if (!closing && handler && cmd != ui::PageCommand::Invalid) {
            const auto reply = handler(cmd);
            if (!reply.empty()) Post(reply);
        }
    }

    void DispatchAppCommand(std::wstring_view json) {
        if (!closing && applicationHandler && !json.empty()) applicationHandler(json);
    }

    void DispatchWallpaperCommand(const ui::WallpaperPageCommand& cmd) {
        if (!closing && wallpaperHandler) wallpaperHandler(cmd);
    }

    void Post(const std::wstring& message) {
        if (closing || message.empty()) return;
        const bool wasDark = model.IsDarkTheme();
        const int prevScale = model.appSettings.interfaceScale;
        if (model.ApplyMessage(message)) {
            if (model.IsDarkTheme() != wasDark) ApplyDwmBackdrop();
            if (model.appSettings.interfaceScale != prevScale && !resizingInterface) {
                SetScale(model.appSettings.interfaceScale);
            }
            SyncMusicSessionLifecycle();
            UpdateVisualizerThread();
            MarkDirtyAndRedraw();
        }
    }

    void Initialize() {
        const auto elapsed = GetTickCount64() - startupAt;
        diag::Log("native-startup", "ready elapsedMs=" + std::to_string(elapsed));
        if (verification) std::cout << "native-startup ready elapsedMs=" << elapsed << '\n';
        ApplyDwmBackdrop();
        ready = true;
        if (verification) {
            // Render one offscreen composition frame so verification tests cover D3D/D2D/DComp setup.
            Paint();
            const std::string dcompMsg = std::string("dcomp=") + (surface.UsesDirectComposition() ? "1" : "0");
            diag::Log("native-startup", dcompMsg);
            std::cout << "native-startup " << dcompMsg << '\n';
        } else if (hwnd) {
            ShowWindow(hwnd, SW_SHOWNORMAL);
            UpdateWindow(hwnd);
            desktop_level::ManagerSelected();
            UpdateVisibility(IsIconic(hwnd) != FALSE);
            const std::string dcompMsg = std::string("dcomp=") + (surface.UsesDirectComposition() ? "1" : "0");
            diag::Log("native-startup", dcompMsg);
        }
        DispatchPageCommand(ui::PageCommand::Ready);
        if (verification && hwnd) PostMessageW(hwnd, WM_CLOSE, 0, 0);
    }

    void Close() {
        if (closing) return;
        StopVisualizerThread();
        if (musicPageNotifiedOpen && applicationHandler) {
            applicationHandler(model.BuildMusicCommand("close"));
            musicPageNotifiedOpen = false;
            musicPageNotifiedVisible = false;
        }
        closing = true;
        if (hwnd) KillTimer(hwnd, kRenderTickTimer);
        surface.SetNotifyTarget(nullptr, 0);
        visualizer.Shutdown();
        surface.DiscardDeviceResources();
        handler = {};
        wallpaperHandler = {};
        wallpaperDropHandler = {};
        musicDropHandler = {};
        applicationHandler = {};
        visibilityHandler = {};
        musicFontAssetLookup = {};
    }

    void AppendCommittedText(std::wstring_view text) {
        auto* buf = ActiveInputBuffer();
        if (!buf) return;
        for (wchar_t ch : text) {
            if (ch >= 32 && buf->size() < 120) buf->push_back(ch);
        }
    }

    std::wstring* ActiveInputBuffer() noexcept {
        if (interaction.focusedInputId == "wallpaper.search") return &model.wallpaperSearch;
        if (interaction.focusedInputId == "music.search") return &model.musicSearch;
        if (interaction.focusedInputId == "account.name") return &model.accountNameDraft;
        return nullptr;
    }

    void HandleChar(wchar_t ch) {
        auto* buf = ActiveInputBuffer();
        if (!buf) return;
        if (ch == L'\b') {
            if (!buf->empty()) buf->pop_back();
            MarkDirtyAndRedraw();
            return;
        }
        if (ch == L'\r') {
            if (interaction.focusedInputId == "music.search" && !model.musicSearch.empty()) {
                DispatchAppCommand(model.BuildMusicOnlineCommand(
                    model.NextRequestId(), model.music.activeProvider, "search", model.musicSearch));
            } else if (interaction.focusedInputId == "account.name" && !model.accountNameDraft.empty()) {
                DispatchAppCommand(model.BuildAccountCommand("updateName", model.accountNameDraft));
            }
            return;
        }
        if (ch >= 32 && buf->size() < 120) {
            buf->push_back(ch);
            MarkDirtyAndRedraw();
        }
    }

    void RebuildLayout() {
        using namespace native_ui;
        controls.clear();
        decors.clear();
        labels.clear();
        images.clear();
        qrCodes.clear();
        musicStageRect = {};

        RECT rc{};
        if (hwnd) GetClientRect(hwnd, &rc);
        const float dpi = EffectiveDpi();
        const float w = std::max(720.f, (rc.right - rc.left) * 96.f / dpi);
        const float h = std::max(480.f, (rc.bottom - rc.top) * 96.f / dpi);
        contentWidthDip = w;
        contentHeightDip = h;

        const ThemePalette pal = MakeThemePalette(model.IsDarkTheme());

        // Top navigation bar (52 DIP)
        constexpr float kTopH = 52.f;
        decors.push_back({{0.f, 0.f, w, kTopH}, pal.surface, pal.border, 0.f, 1.f});
        const bool compactNav = w < 860.f;
        labels.push_back({L"Lume", {18.f, 14.f, compactNav ? 54.f : 70.f, 24.f}, 17.f, pal.textPrimary, true});

        struct NavDef { NavPage page; std::wstring_view zh; std::wstring_view en; };
        const NavDef navs[] = {
            {NavPage::Home, L"主页", L"Home"},
            {NavPage::Wallpapers, L"壁纸", L"Wallpapers"},
            {NavPage::Widgets, L"组件", L"Widgets"},
            {NavPage::Music, L"音乐", L"Music"},
            {NavPage::Settings, L"设置", L"Settings"},
        };
        float nx = compactNav ? 78.f : 104.f;
        const float tabW = compactNav ? 66.f : 88.f;
        const float tabStep = compactNav ? 70.f : 94.f;
        for (const auto& n : navs) {
            UiControl tab;
            tab.id = "nav." + std::to_string(static_cast<int>(n.page));
            tab.kind = ControlKind::NavTab;
            tab.bounds = {nx, 9.f, tabW, 34.f};
            tab.label = std::wstring(model.Tr(n.zh, n.en));
            tab.active = (model.activePage == n.page);
            const NavPage target = n.page;
            tab.onClick = [this, target] {
                model.activePage = target;
                scrollY = 0.f;
                interaction.focusedInputId.clear();
                SyncMusicSessionLifecycle();
                UpdateVisualizerThread();
                MarkDirtyAndRedraw();
            };
            controls.push_back(std::move(tab));
            nx += tabStep;
        }

        // Caption controls: theme toggle, fullscreen, minimize, close
        {
            UiControl themeBtn;
            themeBtn.id = "cap.theme";
            themeBtn.kind = ControlKind::Button;
            themeBtn.bounds = {w - 208.f, 11.f, 76.f, 30.f};
            themeBtn.label = model.IsDarkTheme() ? std::wstring(model.Tr(L"浅色", L"Light")) : std::wstring(model.Tr(L"深色", L"Dark"));
            themeBtn.cornerRadius = 7.f;
            themeBtn.onClick = [this] {
                DispatchAppCommand(model.BuildAppSettingsStringCommand("uiTheme", model.IsDarkTheme() ? "light-blue" : "dark-violet"));
            };
            controls.push_back(std::move(themeBtn));

            UiControl fsBtn{"cap.full", ControlKind::CaptionButton, {w - 122.f, 11.f, 34.f, 30.f}, fullscreen ? L"❐" : L"□"};
            fsBtn.onClick = [this] { ToggleFullscreen(); };
            controls.push_back(std::move(fsBtn));

            UiControl minBtn{"cap.min", ControlKind::CaptionButton, {w - 84.f, 11.f, 34.f, 30.f}, L"—"};
            minBtn.onClick = [this] { if (hwnd) ShowWindow(hwnd, SW_MINIMIZE); };
            controls.push_back(std::move(minBtn));

            UiControl clsBtn{"cap.close", ControlKind::CaptionButton, {w - 46.f, 11.f, 34.f, 30.f}, L"✕"};
            clsBtn.danger = true;
            clsBtn.onClick = [this] { if (hwnd) PostMessageW(hwnd, WM_CLOSE, 0, 0); };
            controls.push_back(std::move(clsBtn));
        }

        // Bottom music mini-bar (60 DIP)
        constexpr float kPlayerH = 60.f;
        const UiRect body{0.f, kTopH, w, std::max(120.f, h - kTopH - kPlayerH)};
        BuildBodyLayout(body, pal);
        BuildMiniPlayer({0.f, h - kPlayerH, w, kPlayerH}, pal);
        layoutDirty = false;
    }

    void BuildBodyLayout(const native_ui::UiRect& body, const native_ui::ThemePalette& pal) {
        switch (model.activePage) {
        case native_ui::NavPage::Home: BuildHomeLayout(body, pal); break;
        case native_ui::NavPage::Wallpapers: BuildWallpapersLayout(body, pal); break;
        case native_ui::NavPage::Widgets: BuildWidgetsLayout(body, pal); break;
        case native_ui::NavPage::Music: BuildMusicLayout(body, pal); break;
        case native_ui::NavPage::Settings: BuildSettingsLayout(body, pal); break;
        }
    }

    void BuildHomeLayout(const native_ui::UiRect& body, const native_ui::ThemePalette& pal) {
        using namespace native_ui;
        constexpr float pad = 24.f;
        const float cw = body.w - pad * 2.f;
        float y = body.y + pad - scrollY;

        // Hero card
        decors.push_back({{pad, y, cw, 112.f}, pal.surfaceElevated, pal.border, 12.f, 1.f});
        const std::wstring greet = model.account.status == L"signed-in"
            ? std::wstring(model.Tr(L"欢迎回来，", L"Welcome back, ")) + model.account.displayName
            : std::wstring(model.Tr(L"欢迎使用 Lume 原生桌面工作室", L"Welcome to Lume Native Studio"));
        labels.push_back({greet, {pad + 20.f, y + 18.f, cw - 260.f, 28.f}, 20.f, pal.textPrimary, true});
        labels.push_back({std::wstring(model.Tr(L"DirectComposition 硬件合成 · 零 WebView2 子进程 · Win11 Dark Mica",
            L"DirectComposition GPU Compositor · Zero WebView2 · Win11 Dark Mica")),
            {pad + 20.f, y + 52.f, cw - 260.f, 20.f}, 12.5f, pal.textSecondary});

        UiControl wallBtn{"home.wall", ControlKind::Button, {pad + cw - 224.f, y + 36.f, 96.f, 36.f},
            std::wstring(model.Tr(L"浏览壁纸", L"Wallpapers"))};
        wallBtn.primary = true;
        wallBtn.onClick = [this] { model.activePage = NavPage::Wallpapers; scrollY = 0.f; MarkDirtyAndRedraw(); };
        controls.push_back(std::move(wallBtn));

        UiControl widBtn{"home.wid", ControlKind::Button, {pad + cw - 118.f, y + 36.f, 98.f, 36.f},
            std::wstring(model.Tr(L"桌面组件", L"Widgets"))};
        widBtn.onClick = [this] { model.activePage = NavPage::Widgets; scrollY = 0.f; MarkDirtyAndRedraw(); };
        controls.push_back(std::move(widBtn));
        y += 130.f;

        // 4 Quick metric cards
        int enabledWidgets = 0;
        for (const auto& w : model.widgets) if (w.enabled) ++enabledWidgets;
        const float statW = (cw - 36.f) / 4.f;
        struct Stat { std::wstring t; std::wstring v; };
        const Stat stats[] = {
            {std::wstring(model.Tr(L"已启用组件", L"Active Widgets")), std::to_wstring(enabledWidgets) + L" / " + std::to_wstring(model.widgets.size())},
            {std::wstring(model.Tr(L"壁纸库数量", L"Wallpapers")), std::to_wstring(model.MergedWallpapers().size())},
            {std::wstring(model.Tr(L"当前缩放", L"UI Scale")), std::to_wstring(model.appSettings.interfaceScale) + L"%"},
            {std::wstring(model.Tr(L"平衡模式", L"Game Balance")), std::wstring(model.appSettings.balancedMode ? model.Tr(L"已开启", L"On") : model.Tr(L"已关闭", L"Off"))},
        };
        for (int i = 0; i < 4; ++i) {
            const float sx = pad + static_cast<float>(i) * (statW + 12.f);
            decors.push_back({{sx, y, statW, 74.f}, pal.surface, pal.border, 10.f, 1.f});
            labels.push_back({stats[i].t, {sx + 14.f, y + 12.f, statW - 28.f, 18.f}, 12.f, pal.textSecondary});
            labels.push_back({stats[i].v, {sx + 14.f, y + 36.f, statW - 28.f, 26.f}, 18.f, pal.textPrimary, true});
        }
        y += 92.f;

        // Featured widget quick toggles (first 6)
        labels.push_back({std::wstring(model.Tr(L"常用桌面组件快速开关", L"Quick Widget Controls")), {pad, y, cw, 24.f}, 15.f, pal.textPrimary, true});
        y += 34.f;
        const float cardW = (cw - 24.f) / 3.f;
        const std::size_t quickCount = std::min<std::size_t>(6, model.widgets.size());
        for (std::size_t i = 0; i < quickCount; ++i) {
            const auto& wg = model.widgets[i];
            const float cx = pad + static_cast<float>(i % 3) * (cardW + 12.f);
            const float cy = y + static_cast<float>(i / 3) * 86.f;
            decors.push_back({{cx, cy, cardW, 74.f}, pal.surface, pal.border, 10.f, 1.f});
            labels.push_back({model.appSettings.language == L"en" ? wg.titleEn : wg.titleZh,
                {cx + 14.f, cy + 12.f, cardW - 84.f, 22.f}, 14.f, pal.textPrimary, true});
            labels.push_back({model.appSettings.language == L"en" ? wg.descEn : wg.descZh,
                {cx + 14.f, cy + 38.f, cardW - 84.f, 20.f}, 11.5f, pal.textSecondary});
            UiControl tgl{"home.tgl." + wg.id, ControlKind::Toggle, {cx + cardW - 58.f, cy + 24.f, 44.f, 24.f}};
            tgl.checked = wg.enabled;
            const std::string idCopy = wg.id;
            const bool next = !wg.enabled;
            tgl.onClick = [this, idCopy, next] { DispatchPageCommand(WidgetToggleCommand(idCopy, next)); };
            controls.push_back(std::move(tgl));
        }
        y += 190.f;
        maxScrollY = std::max(0.f, (y + scrollY) - (body.y + body.h));
    }

    void BuildWallpapersLayout(const native_ui::UiRect& body, const native_ui::ThemePalette& pal) {
        using namespace native_ui;
        constexpr float pad = 20.f;
        const float cw = body.w - pad * 2.f;
        float topY = body.y + 14.f;

        const bool narrow = body.w < 860.f;
        const float headerH = narrow ? 124.f : 88.f;
        decors.push_back({{body.x, body.y, body.w, headerH}, pal.surface, pal.border, 0.f, 1.f});
        struct Filt { WallpaperFilter f; std::wstring_view zh; std::wstring_view en; };
        const Filt filts[] = {
            {WallpaperFilter::All, L"全部", L"All"},
            {WallpaperFilter::Video, L"动态视频", L"Video"},
            {WallpaperFilter::Image, L"静态图", L"Image"},
            {WallpaperFilter::Local, L"本地已装", L"Local"},
            {WallpaperFilter::Liked, L"收藏", L"Liked"},
        };
        float fx = pad;
        for (const auto& fl : filts) {
            UiControl btn{"wp.f." + std::to_string(static_cast<int>(fl.f)), ControlKind::Segmented,
                {fx, topY, 76.f, 30.f}, std::wstring(model.Tr(fl.zh, fl.en))};
            btn.active = (model.wallpaperFilter == fl.f);
            const WallpaperFilter tf = fl.f;
            btn.onClick = [this, tf] { model.wallpaperFilter = tf; scrollY = 0.f; MarkDirtyAndRedraw(); };
            controls.push_back(std::move(btn));
            fx += 82.f;
        }

        const float searchY = narrow ? (topY + 38.f) : topY;
        const float searchX = narrow ? pad : (fx + 6.f);
        const float searchW = narrow ? std::max(140.f, cw - 174.f) : std::max(140.f, cw - fx - 180.f);
        UiControl searchInput{"wallpaper.search", ControlKind::TextInput, {searchX, searchY, searchW, 30.f},
            std::wstring(model.Tr(L"搜索壁纸标题...", L"Search wallpapers..."))};
        searchInput.onClick = [this] { MarkDirtyAndRedraw(); };
        controls.push_back(std::move(searchInput));

        UiControl importBtn{"wp.import", ControlKind::Button, {body.w - pad - 166.f, searchY, 78.f, 30.f},
            std::wstring(model.Tr(L"导入", L"Import"))};
        importBtn.onClick = [this] { DispatchWallpaperCommand(model.BuildWallpaperCommand(ui::WallpaperAction::Import)); };
        controls.push_back(std::move(importBtn));

        UiControl refreshBtn{"wp.refresh", ControlKind::Button, {body.w - pad - 80.f, searchY, 80.f, 30.f},
            std::wstring(model.Tr(L"刷新", L"Refresh"))};
        refreshBtn.onClick = [this] { DispatchWallpaperCommand(model.BuildWallpaperCommand(ui::WallpaperAction::Refresh)); };
        controls.push_back(std::move(refreshBtn));

        // Display selector + status + stop row
        const float row2Y = narrow ? (topY + 76.f) : (topY + 40.f);
        if (!model.wallpaper.displays.empty()) {
            float dx = pad;
            for (const auto& d : model.wallpaper.displays) {
                if (dx + 124.f > body.w - pad - 210.f) break;
                UiControl dBtn{"wp.disp." + d.idText, ControlKind::Segmented, {dx, row2Y, 124.f, 26.f},
                    d.name.empty() ? NativePageModel::Utf8ToWide(d.idText) : d.name};
                dBtn.active = (model.wallpaper.selectedDisplayId == d.id);
                const std::uint64_t did = d.id;
                dBtn.onClick = [this, did] { model.wallpaper.selectedDisplayId = did; MarkDirtyAndRedraw(); };
                controls.push_back(std::move(dBtn));
                dx += 130.f;
            }
        }
        std::wstring statusText;
        if (!model.wallpaper.error.empty()) statusText = model.wallpaper.error;
        else if (model.wallpaper.download.active) {
            statusText = std::wstring(model.Tr(L"下载中 ", L"Downloading ")) +
                std::to_wstring(model.wallpaper.download.progress) + L"%";
        }
        if (!statusText.empty()) {
            labels.push_back({statusText, {body.w - pad - 290.f, row2Y + 3.f, 184.f, 22.f},
                12.f, model.wallpaper.error.empty() ? pal.accent : pal.danger, false, false, DWRITE_TEXT_ALIGNMENT_TRAILING});
        }
        UiControl stopAll{"wp.stopAll", ControlKind::Button, {body.w - pad - 96.f, row2Y, 96.f, 26.f},
            std::wstring(model.Tr(L"停止全部", L"Stop All"))};
        stopAll.onClick = [this] { DispatchWallpaperCommand(model.BuildWallpaperCommand(ui::WallpaperAction::StopAll)); };
        controls.push_back(std::move(stopAll));

        // Virtual scrolling grid below header
        const float gridTop = body.y + headerH + 10.f;
        const float viewH = std::max(80.f, (body.y + body.h) - gridTop);
        const auto items = model.MergedWallpapers();
        const std::size_t cols = cw >= 860.f ? 4 : (cw >= 580.f ? 3 : 2);
        constexpr float gap = 14.f;
        constexpr float cardH = 190.f;
        const float cardW = (cw - gap * static_cast<float>(cols - 1)) / static_cast<float>(cols);

        const auto range = ComputeVirtualGridRange(items.size(), cols, cardH, gap, scrollY, viewH, 1);
        maxScrollY = std::max(0.f, range.totalHeight - viewH);
        scrollY = std::clamp(scrollY, 0.f, maxScrollY);

        for (std::size_t idx = range.firstIndex; idx < range.endIndex; ++idx) {
            const auto& item = items[idx];
            const std::size_t r = idx / cols;
            const std::size_t c = idx % cols;
            const float x = pad + static_cast<float>(c) * (cardW + gap);
            const float y = gridTop + static_cast<float>(r) * (cardH + gap) - scrollY;
            if (y + cardH < gridTop - 20.f || y > body.y + body.h + 20.f) continue;

            decors.push_back({{x, y, cardW, cardH}, pal.surface, pal.border, 10.f, 1.f});
            const UiRect thumb{x + 6.f, y + 6.f, cardW - 12.f, 118.f};
            decors.push_back({thumb, pal.controlBg, pal.border, 8.f, 0.f});
            if (!item.thumbnail.empty()) images.push_back({item.thumbnail, thumb});
            else if (!item.heroThumbnail.empty()) images.push_back({item.heroThumbnail, thumb});

            const std::wstring badge = item.kind == "video" ? L"VIDEO" : L"IMAGE";
            labels.push_back({item.title.empty() ? NativePageModel::Utf8ToWide(item.id) : item.title,
                {x + 10.f, y + 130.f, cardW - 72.f, 20.f}, 13.f, pal.textPrimary, true});
            labels.push_back({badge + (item.local ? L" · Local" : L""),
                {x + 10.f, y + 150.f, cardW - 72.f, 16.f}, 11.f, pal.textSecondary});

            const std::string itemId = item.id;
            const std::uint64_t targetDisp = model.wallpaper.selectedDisplayId ? model.wallpaper.selectedDisplayId : 1;
            UiControl applyBtn{"wp.apply." + itemId, ControlKind::Button, {x + cardW - 68.f, y + 154.f, 58.f, 26.f},
                item.local ? std::wstring(model.Tr(L"应用", L"Apply")) : std::wstring(model.Tr(L"下载", L"Get"))};
            applyBtn.primary = true;
            applyBtn.onClick = [this, itemId, targetDisp, isLocal = item.local] {
                if (isLocal) {
                    DispatchWallpaperCommand(model.BuildWallpaperCommand(ui::WallpaperAction::Apply, itemId, targetDisp));
                } else {
                    DispatchWallpaperCommand(model.BuildWallpaperCommand(ui::WallpaperAction::Download, itemId));
                }
            };
            controls.push_back(std::move(applyBtn));
        }

        if (items.empty()) {
            labels.push_back({std::wstring(model.Tr(L"暂无符合条件的壁纸", L"No wallpapers match the current filter")),
                {pad, gridTop + 40.f, cw, 28.f}, 14.f, pal.textSecondary, false, false, DWRITE_TEXT_ALIGNMENT_CENTER});
        }
    }

    void BuildWidgetsLayout(const native_ui::UiRect& body, const native_ui::ThemePalette& pal) {
        using namespace native_ui;
        constexpr float sideW = 216.f;
        decors.push_back({{body.x, body.y, sideW, body.h}, pal.surface, pal.border, 0.f, 1.f});

        float sy = body.y + 10.f - scrollY;
        const float itemH = 34.f;
        for (const auto& wg : model.widgets) {
            if (sy + itemH >= body.y && sy <= body.y + body.h) {
                UiControl row{"wid.sel." + wg.id, ControlKind::SidebarTab, {10.f, sy, sideW - 20.f, 30.f},
                    model.appSettings.language == L"en" ? wg.titleEn : wg.titleZh};
                row.active = (wg.id == model.selectedWidgetId);
                row.badge = wg.enabled ? L"ON" : L"";
                const std::string idCopy = wg.id;
                row.onClick = [this, idCopy] { model.selectedWidgetId = idCopy; MarkDirtyAndRedraw(); };
                controls.push_back(std::move(row));
            }
            sy += itemH;
        }
        maxScrollY = std::max(0.f, static_cast<float>(model.widgets.size()) * itemH + 20.f - body.h);

        // Inspector panel on the right
        const auto* sel = model.FindWidget(model.selectedWidgetId);
        if (!sel && !model.widgets.empty()) sel = &model.widgets.front();
        if (!sel) return;

        const float ix = sideW + 24.f;
        const float iw = body.w - sideW - 48.f;
        float iy = body.y + 24.f;
        labels.push_back({model.appSettings.language == L"en" ? sel->titleEn : sel->titleZh,
            {ix, iy, iw - 120.f, 30.f}, 22.f, pal.textPrimary, true});
        labels.push_back({model.appSettings.language == L"en" ? sel->descEn : sel->descZh,
            {ix, iy + 32.f, iw - 120.f, 20.f}, 13.f, pal.textSecondary});

        const std::string idCopy = sel->id;
        UiControl enableTgl{"wid.en." + idCopy, ControlKind::Toggle, {ix + iw - 54.f, iy + 8.f, 46.f, 26.f}};
        enableTgl.checked = sel->enabled;
        enableTgl.onClick = [this, idCopy, next = !sel->enabled] { DispatchPageCommand(WidgetToggleCommand(idCopy, next)); };
        controls.push_back(std::move(enableTgl));
        iy += 72.f;

        // Status card
        decors.push_back({{ix, iy, iw, 160.f}, pal.surface, pal.border, 10.f, 1.f});
        labels.push_back({std::wstring(model.Tr(L"运行状态：", L"Status: ")) +
            std::wstring(sel->running ? model.Tr(L"运行中", L"Running") : model.Tr(L"未运行", L"Stopped")) +
            (sel->materialStatus.empty() ? L"" : L" · " + NativePageModel::Utf8ToWide(sel->materialStatus)),
            {ix + 16.f, iy + 16.f, iw - 32.f, 22.f}, 13.5f, pal.textPrimary});

        const auto lockCmd = WidgetLockCommand(idCopy, !sel->locked);
        if (lockCmd != ui::PageCommand::Invalid) {
            labels.push_back({std::wstring(model.Tr(L"锁定桌面位置", L"Lock Position")),
                {ix + 16.f, iy + 54.f, 200.f, 24.f}, 13.5f, pal.textPrimary});
            UiControl lckTgl{"wid.lck." + idCopy, ControlKind::Toggle, {ix + iw - 62.f, iy + 52.f, 46.f, 24.f}};
            lckTgl.checked = sel->locked;
            lckTgl.onClick = [this, lockCmd] { DispatchPageCommand(lockCmd); };
            controls.push_back(std::move(lckTgl));
        }

        if (WidgetMaterialCommand(idCopy, "liquid-glass") != ui::PageCommand::Invalid) {
            labels.push_back({std::wstring(model.Tr(L"窗口材质", L"Material")),
                {ix + 16.f, iy + 96.f, 120.f, 24.f}, 13.5f, pal.textPrimary});
            struct Mat { const char* key; std::wstring_view zh; std::wstring_view en; };
            const Mat mats[] = {
                {"liquid-glass", L"液态玻璃", L"Liquid"},
                {"frosted-glass", L"磨砂玻璃", L"Frosted"},
                {"none", L"透明", L"Clear"},
            };
            float mx = ix + 150.f;
            for (const auto& m : mats) {
                UiControl mBtn{"wid.mat." + std::string(m.key), ControlKind::Segmented, {mx, iy + 92.f, 88.f, 28.f},
                    std::wstring(model.Tr(m.zh, m.en))};
                mBtn.active = (sel->material == m.key);
                const auto cmd = WidgetMaterialCommand(idCopy, m.key);
                mBtn.onClick = [this, cmd] { DispatchPageCommand(cmd); };
                controls.push_back(std::move(mBtn));
                mx += 94.f;
            }
        }

        const auto resetCmd = WidgetResetCommand(idCopy);
        if (resetCmd != ui::PageCommand::Invalid) {
            UiControl rstBtn{"wid.rst." + idCopy, ControlKind::Button, {ix, iy + 180.f, 128.f, 32.f},
                std::wstring(model.Tr(L"恢复默认设置", L"Reset Defaults"))};
            rstBtn.onClick = [this, resetCmd] { DispatchPageCommand(resetCmd); };
            controls.push_back(std::move(rstBtn));
        }
    }

    void BuildMusicLayout(const native_ui::UiRect& body, const native_ui::ThemePalette& pal) {
        using namespace native_ui;
        constexpr float pad = 20.f;
        const float cw = body.w - pad * 2.f;
        float topY = body.y + 12.f;

        decors.push_back({{body.x, body.y, body.w, 88.f}, pal.surface, pal.border, 0.f, 1.f});
        float px = pad;
        for (const char* prov : {"netease", "qq", "kugou", "qishui"}) {
            UiControl pBtn{"mus.prov." + std::string(prov), ControlKind::Segmented, {px, topY, 82.f, 30.f},
                ProviderDisplayName(model, prov)};
            pBtn.active = (model.music.activeProvider == prov);
            const std::string pCopy = prov;
            pBtn.onClick = [this, pCopy] {
                model.music.activeProvider = pCopy;
                DispatchAppCommand(model.BuildMusicOnlineCommand(model.NextRequestId(), pCopy, "home"));
                MarkDirtyAndRedraw();
            };
            controls.push_back(std::move(pBtn));
            px += 88.f;
        }

        UiControl searchBox{"music.search", ControlKind::TextInput, {px + 6.f, topY, std::max(140.f, cw - px - 80.f), 30.f},
            std::wstring(model.Tr(L"搜索歌曲 / 歌手...", L"Search songs or artists..."))};
        searchBox.onClick = [this] { MarkDirtyAndRedraw(); };
        controls.push_back(std::move(searchBox));

        UiControl searchBtn{"mus.go", ControlKind::Button, {body.w - pad - 72.f, topY, 72.f, 30.f},
            std::wstring(model.Tr(L"搜索", L"Search"))};
        searchBtn.primary = true;
        searchBtn.onClick = [this] {
            if (!model.musicSearch.empty()) {
                DispatchAppCommand(model.BuildMusicOnlineCommand(
                    model.NextRequestId(), model.music.activeProvider, "search", model.musicSearch));
            }
        };
        controls.push_back(std::move(searchBtn));

        const float row2Y = topY + 40.f;
        struct TabDef { MusicSubTab t; std::wstring_view zh; std::wstring_view en; };
        const TabDef tabs[] = {
            {MusicSubTab::Discover, L"发现", L"Discover"},
            {MusicSubTab::Library, L"本地曲库", L"Library"},
            {MusicSubTab::Playlists, L"歌单", L"Playlists"},
            {MusicSubTab::Likes, L"我喜欢", L"Likes"},
            {MusicSubTab::Lyrics, L"歌词", L"Lyrics"},
        };
        float tx = pad;
        for (const auto& t : tabs) {
            UiControl tBtn{"mus.tab." + std::to_string(static_cast<int>(t.t)), ControlKind::Segmented,
                {tx, row2Y, 82.f, 28.f}, std::wstring(model.Tr(t.zh, t.en))};
            tBtn.active = (model.musicTab == t.t);
            const MusicSubTab target = t.t;
            tBtn.onClick = [this, target] {
                model.musicTab = target;
                scrollY = 0.f;
                if (target == MusicSubTab::Library) {
                    DispatchAppCommand(model.BuildMusicLibraryCommand("snapshot"));
                } else if (target == MusicSubTab::Playlists) {
                    DispatchAppCommand(model.BuildMusicOnlineCommand(model.NextRequestId(), model.music.activeProvider, "playlists"));
                } else if (target == MusicSubTab::Likes) {
                    DispatchAppCommand(model.BuildMusicOnlineCommand(model.NextRequestId(), model.music.activeProvider, "likes"));
                } else if (target == MusicSubTab::Lyrics) {
                    SyncMusicSessionLifecycle();
                }
                UpdateVisualizerThread();
                MarkDirtyAndRedraw();
            };
            controls.push_back(std::move(tBtn));
            tx += 88.f;
        }

        // Provider login pill on right
        const auto* acc = model.ActiveProviderAccount();
        const bool signedIn = acc && acc->status == "signed-in";
        UiControl authBtn{"mus.auth", ControlKind::Button, {body.w - pad - 110.f, row2Y, 110.f, 28.f},
            signedIn ? (acc->displayName.empty() ? std::wstring(model.Tr(L"已登录", L"Signed In")) : acc->displayName)
                     : std::wstring(model.Tr(L"扫码登录", L"QR Sign In"))};
        authBtn.onClick = [this, signedIn] {
            DispatchAppCommand(model.BuildMusicProviderAccountCommand(
                model.NextRequestId(), model.music.activeProvider, signedIn ? "logout" : "begin"));
        };
        controls.push_back(std::move(authBtn));

        const float listTop = body.y + 98.f;
        const float viewH = std::max(80.f, (body.y + body.h) - listTop);
        float y = listTop - scrollY;

        if (acc && (acc->status == "authorizing" || acc->status == "loading") &&
            (!acc->qrImage.empty() || !acc->qrText.empty())) {
            decors.push_back({{pad, y, cw, 160.f}, pal.surfaceElevated, pal.accent, 10.f, 1.5f});
            const UiRect qrRect{pad + 14.f, y + 14.f, 132.f, 132.f};
            if (!acc->qrImage.empty()) images.push_back({acc->qrImage, qrRect});
            else qrCodes.push_back({NativePageModel::WideToUtf8(acc->qrText), qrRect});

            labels.push_back({std::wstring(model.Tr(L"请使用对应音乐 App 扫描二维码登录", L"Scan QR code with provider app")),
                {pad + 162.f, y + 32.f, cw - 200.f, 26.f}, 15.f, pal.textPrimary, true});
            const std::wstring phaseText = acc->phase == "scanned"
                ? std::wstring(model.Tr(L"已扫码，请在手机端确认", L"Scanned, confirm on your phone"))
                : (acc->error.empty() ? ProviderDisplayName(model, model.music.activeProvider) : acc->error);
            labels.push_back({phaseText, {pad + 162.f, y + 60.f, cw - 200.f, 20.f}, 12.5f,
                acc->error.empty() ? pal.textSecondary : pal.danger});
            UiControl cancelQr{"mus.qr.cancel", ControlKind::Button, {pad + 162.f, y + 92.f, 96.f, 30.f},
                std::wstring(model.Tr(L"取消登录", L"Cancel"))};
            cancelQr.onClick = [this] {
                DispatchAppCommand(model.BuildMusicProviderAccountCommand(
                    model.NextRequestId(), model.music.activeProvider, "cancel"));
            };
            controls.push_back(std::move(cancelQr));
            y += 174.f;
        }
        if (!model.music.onlineError.empty() || !model.music.error.empty()) {
            const std::wstring& err = !model.music.onlineError.empty() ? model.music.onlineError : model.music.error;
            labels.push_back({err, {pad, y, cw, 22.f}, 12.5f, pal.danger});
            y += 26.f;
        }

        if (model.musicTab == MusicSubTab::Lyrics) {
            struct StageModeDef { const char* id; std::wstring_view zh; std::wstring_view en; };
            const StageModeDef modes[] = {
                {"partita", L"云阶", L"Partita"},
                {"3d", L"3D 曲线", L"3D Curve"},
                {"lumiere", L"绘光", L"Lumiere"},
                {"motif", L"音符律动", L"Motif"},
            };
            float mx = pad;
            for (const auto& m : modes) {
                UiControl mBtn{"mus.vis." + std::string(m.id), ControlKind::Segmented,
                    {mx, y, 76.f, 28.f}, std::wstring(model.Tr(m.zh, m.en))};
                mBtn.active = (model.music.preferences.mode == m.id);
                const std::string modeId = m.id;
                mBtn.onClick = [this, modeId] {
                    auto next = model.music.preferences;
                    next.mode = modeId;
                    model.music.preferences = next;
                    DispatchAppCommand(model.BuildMusicPreferencesApplyCommand(
                        model.NextRequestId(), model.music.preferencesRevision, next));
                    SyncMusicSessionLifecycle();
                    MarkDirtyAndRedraw();
                };
                controls.push_back(std::move(mBtn));
                mx += 82.f;
            }

            const bool starRiverOn = (model.music.preferences.effectMode == "star-river");
            UiControl starBtn{"mus.vis.star", ControlKind::Segmented, {mx, y, 76.f, 28.f},
                std::wstring(model.Tr(L"星河", L"StarRiver"))};
            starBtn.active = starRiverOn;
            starBtn.onClick = [this, starRiverOn] {
                auto next = model.music.preferences;
                next.effectMode = starRiverOn ? "none" : "star-river";
                model.music.preferences = next;
                DispatchAppCommand(model.BuildMusicPreferencesApplyCommand(
                    model.NextRequestId(), model.music.preferencesRevision, next));
                MarkDirtyAndRedraw();
            };
            controls.push_back(std::move(starBtn));

            const auto& subMode = model.music.preferences.subtitleContentMode;
            std::wstring subLabel = std::wstring(model.Tr(L"字幕: 译", L"Sub: Trans"));
            std::string nextSub = "romanization";
            if (subMode == "romanization") {
                subLabel = std::wstring(model.Tr(L"字幕: 音", L"Sub: Rom"));
                nextSub = "both";
            } else if (subMode == "both") {
                subLabel = std::wstring(model.Tr(L"字幕: 双", L"Sub: Both"));
                nextSub = "none";
            } else if (subMode == "none") {
                subLabel = std::wstring(model.Tr(L"字幕: 关", L"Sub: Off"));
                nextSub = "translation";
            }
            UiControl subBtn{"mus.vis.sub", ControlKind::Button, {pad + cw - 96.f, y, 96.f, 28.f}, std::move(subLabel)};
            subBtn.onClick = [this, nextSub] {
                auto next = model.music.preferences;
                next.subtitleContentMode = nextSub;
                model.music.preferences = next;
                DispatchAppCommand(model.BuildMusicPreferencesApplyCommand(
                    model.NextRequestId(), model.music.preferencesRevision, next));
                MarkDirtyAndRedraw();
            };
            controls.push_back(std::move(subBtn));

            y += 36.f;
            const float stageH = std::max(100.f, (body.y + body.h) - y - 10.f);
            musicStageRect = {pad, y, cw, stageH};
            if (surface.UsesDirectComposition()) {
                decors.push_back({musicStageRect, D2D1::ColorF(0.f, 0.f, 0.f, 0.f), pal.border, 12.f, 1.f});
                if (model.music.lyrics.empty()) {
                    labels.push_back({std::wstring(model.Tr(L"暂无歌词（播放歌曲后自动加载）", L"No lyrics loaded yet")),
                        {pad + 16.f, y + stageH - 36.f, cw - 32.f, 24.f}, 12.5f, pal.textSecondary,
                        false, false, DWRITE_TEXT_ALIGNMENT_CENTER});
                }
            } else if (model.music.lyrics.empty()) {
                labels.push_back({std::wstring(model.Tr(L"暂无歌词（播放歌曲后自动加载）", L"No lyrics loaded yet")),
                    {pad, y + 30.f, cw, 28.f}, 14.f, pal.textSecondary, false, false, DWRITE_TEXT_ALIGNMENT_CENTER});
            } else {
                for (const auto& line : model.music.lyrics) {
                    if (y + 34.f >= listTop && y <= body.y + body.h) {
                        const bool currentLine = model.music.position >= line.startTime &&
                            (line.endTime <= line.startTime || model.music.position <= line.endTime);
                        labels.push_back({line.fullText, {pad + 20.f, y, cw - 40.f, 24.f},
                            currentLine ? 16.f : 13.5f, currentLine ? pal.accent : pal.textPrimary, currentLine,
                            false, DWRITE_TEXT_ALIGNMENT_CENTER});
                    }
                    y += 32.f;
                }
            }
            maxScrollY = 0.f;
            return;
        }

        if (model.musicTab == MusicSubTab::Playlists) {
            for (const auto& col : model.music.playlists) {
                if (y + 52.f >= listTop && y <= body.y + body.h) {
                    decors.push_back({{pad, y, cw, 46.f}, pal.surface, pal.border, 8.f, 1.f});
                    labels.push_back({col.title, {pad + 14.f, y + 12.f, cw - 120.f, 22.f}, 14.f, pal.textPrimary, true});
                    UiControl openBtn{"mus.col." + col.id, ControlKind::Button, {pad + cw - 92.f, y + 9.f, 80.f, 28.f},
                        std::wstring(model.Tr(L"打开", L"Open"))};
                    const std::string cid = col.id;
                    openBtn.onClick = [this, cid] {
                        model.musicTab = MusicSubTab::Discover;
                        DispatchAppCommand(model.BuildMusicOnlineCommand(model.NextRequestId(), model.music.activeProvider, "playlist", {}, cid));
                    };
                    controls.push_back(std::move(openBtn));
                }
                y += 54.f;
            }
            maxScrollY = std::max(0.f, (y + scrollY) - (body.y + body.h));
            return;
        }

        const auto& tracks = model.musicTab == MusicSubTab::Library ? model.music.libraryTracks
            : (model.musicTab == MusicSubTab::Likes ? model.music.likes
                : (!model.music.searchResults.empty() ? model.music.searchResults : model.music.recommendations));

        const float extraY = (y + scrollY) - listTop;
        const std::size_t rowH = 52;
        const auto range = ComputeVirtualGridRange(tracks.size(), 1, static_cast<float>(rowH), 6.f,
            std::max(0.f, scrollY - extraY), viewH, 2);
        maxScrollY = std::max(0.f, extraY + range.totalHeight - viewH);
        scrollY = std::clamp(scrollY, 0.f, maxScrollY);
        const bool isLib = (model.musicTab == MusicSubTab::Library);

        for (std::size_t i = range.firstIndex; i < range.endIndex; ++i) {
            const auto& t = tracks[i];
            const float ty = y + static_cast<float>(i) * 58.f;
            if (ty + 52.f < listTop - 10.f || ty > body.y + body.h + 10.f) continue;
            decors.push_back({{pad, ty, cw, 50.f}, pal.surface, pal.border, 8.f, 1.f});
            labels.push_back({t.title, {pad + 14.f, ty + 7.f, cw - 200.f, 20.f}, 13.5f, pal.textPrimary, true});
            labels.push_back({t.artist + (t.album.empty() ? L"" : L" · " + t.album),
                {pad + 14.f, ty + 27.f, cw - 200.f, 16.f}, 11.5f, pal.textSecondary});
            labels.push_back({FormatSeconds(t.duration), {pad + cw - 166.f, ty + 16.f, 60.f, 18.f},
                12.f, pal.textSecondary, false, false, DWRITE_TEXT_ALIGNMENT_TRAILING});

            const std::string tid = t.id;
            UiControl playBtn{"mus.play." + tid, ControlKind::Button, {pad + cw - 92.f, ty + 10.f, 80.f, 30.f},
                std::wstring(model.Tr(L"播放", L"Play"))};
            playBtn.primary = true;
            playBtn.onClick = [this, tid, isLib] {
                if (isLib) DispatchAppCommand(model.BuildMusicLibraryCommand("play", tid));
                else DispatchAppCommand(model.BuildMusicOnlineCommand(model.NextRequestId(), model.music.activeProvider, "play", {}, tid));
            };
            controls.push_back(std::move(playBtn));
        }

        if (tracks.empty()) {
            labels.push_back({std::wstring(model.Tr(L"暂无曲目，可先选择平台或拖放本地音频导入", L"No tracks yet. Select a provider or drop audio files.")),
                {pad, y + 36.f, cw, 28.f}, 14.f, pal.textSecondary, false, false, DWRITE_TEXT_ALIGNMENT_CENTER});
        }
    }

    void BuildSettingsLayout(const native_ui::UiRect& body, const native_ui::ThemePalette& pal) {
        using namespace native_ui;
        constexpr float sideW = 200.f;
        decors.push_back({{body.x, body.y, sideW, body.h}, pal.surface, pal.border, 0.f, 1.f});
        struct Tab { SettingsSubTab t; std::wstring_view zh; std::wstring_view en; };
        const Tab tabs[] = {
            {SettingsSubTab::General, L"通用设置", L"General"},
            {SettingsSubTab::Account, L"账号与会员", L"Account"},
            {SettingsSubTab::Appearance, L"界面与主题", L"Appearance"},
            {SettingsSubTab::BalancedMode, L"游戏平衡模式", L"Game Balance"},
            {SettingsSubTab::Diagnostics, L"诊断与更新", L"Diagnostics"},
            {SettingsSubTab::About, L"关于 Lume", L"About"},
        };
        float sy = body.y + 14.f;
        for (const auto& t : tabs) {
            UiControl btn{"set.tab." + std::to_string(static_cast<int>(t.t)), ControlKind::SidebarTab,
                {10.f, sy, sideW - 20.f, 34.f}, std::wstring(model.Tr(t.zh, t.en))};
            btn.active = (model.settingsTab == t.t);
            const SettingsSubTab target = t.t;
            btn.onClick = [this, target] { model.settingsTab = target; scrollY = 0.f; MarkDirtyAndRedraw(); };
            controls.push_back(std::move(btn));
            sy += 40.f;
        }

        const float ix = sideW + 26.f;
        const float iw = body.w - sideW - 52.f;
        float y = body.y + 24.f - scrollY;
        const auto rowCard = [&](std::wstring_view title, std::wstring_view sub, float cardH = 64.f) {
            decors.push_back({{ix, y, iw, cardH}, pal.surface, pal.border, 10.f, 1.f});
            labels.push_back({std::wstring(title), {ix + 16.f, y + 12.f, iw - 220.f, 22.f}, 14.f, pal.textPrimary, true});
            if (!sub.empty()) labels.push_back({std::wstring(sub), {ix + 16.f, y + 36.f, iw - 220.f, 18.f}, 12.f, pal.textSecondary});
        };

        if (model.settingsTab == SettingsSubTab::General) {
            rowCard(model.Tr(L"界面语言", L"Language"), model.appSettings.language);
            struct Lang { const char* code; std::wstring_view label; };
            const Lang langs[] = {{"zh-CN", L"简体"}, {"zh-TW", L"繁體"}, {"en", L"EN"}};
            float lx = ix + iw - 220.f;
            for (const auto& l : langs) {
                UiControl lb{"set.lang." + std::string(l.code), ControlKind::Segmented, {lx, y + 16.f, 64.f, 30.f}, std::wstring(l.label)};
                lb.active = (model.appSettings.language == NativePageModel::Utf8ToWide(l.code));
                const std::string c = l.code;
                lb.onClick = [this, c] { DispatchAppCommand(model.BuildAppSettingsStringCommand("language", c)); };
                controls.push_back(std::move(lb));
                lx += 70.f;
            }
            y += 76.f;

            rowCard(model.Tr(L"开机自启动", L"Launch at Startup"), {});
            UiControl autoTgl{"set.auto", ControlKind::Toggle, {ix + iw - 62.f, y + 20.f, 44.f, 24.f}};
            autoTgl.checked = model.appSettings.autostart;
            autoTgl.onClick = [this] { DispatchAppCommand(model.BuildAppSettingsBoolCommand("autostart", !model.appSettings.autostart)); };
            controls.push_back(std::move(autoTgl));
            y += 76.f;

            rowCard(model.Tr(L"壁纸下载目录", L"Wallpaper Folder"), model.appSettings.wallpaperDirectory);
            UiControl wpDir{"set.wpdir", ControlKind::Button, {ix + iw - 108.f, y + 16.f, 92.f, 32.f},
                std::wstring(model.Tr(L"更改目录", L"Browse"))};
            wpDir.onClick = [this] { DispatchAppCommand(model.BuildAppSettingsCommand("chooseWallpaperDirectory")); };
            controls.push_back(std::move(wpDir));
            y += 76.f;

            rowCard(model.Tr(L"数据存储目录", L"Data Directory"), model.appSettings.dataDirectory);
            UiControl dtDir{"set.dtdir", ControlKind::Button, {ix + iw - 108.f, y + 16.f, 92.f, 32.f},
                std::wstring(model.Tr(L"更改目录", L"Browse"))};
            dtDir.onClick = [this] { DispatchAppCommand(model.BuildAppSettingsCommand("chooseDataDirectory")); };
            controls.push_back(std::move(dtDir));
            y += 76.f;
        } else if (model.settingsTab == SettingsSubTab::Account) {
            const bool signedIn = (model.account.status == L"signed-in");
            rowCard(signedIn ? model.account.displayName : model.Tr(L"未登录 Lume 账号", L"Not Signed In"),
                signedIn ? (model.account.vip ? L"VIP · " + model.account.vipExpiresAt : model.account.id)
                         : model.Tr(L"登录后可云同步壁纸收藏与统计", L"Sign in to sync likes & stats"), 84.f);
            UiControl authBtn{"acc.auth", ControlKind::Button, {ix + iw - 116.f, y + 24.f, 100.f, 34.f},
                signedIn ? std::wstring(model.Tr(L"退出登录", L"Sign Out")) : std::wstring(model.Tr(L"浏览器登录", L"Sign In"))};
            authBtn.primary = !signedIn;
            authBtn.onClick = [this, signedIn] { DispatchAppCommand(model.BuildAccountCommand(signedIn ? "logout" : "login")); };
            controls.push_back(std::move(authBtn));
            y += 96.f;

            if (signedIn) {
                rowCard(model.Tr(L"修改昵称", L"Display Name"), {}, 68.f);
                UiControl nameInput{"account.name", ControlKind::TextInput, {ix + iw - 280.f, y + 18.f, 170.f, 30.f}, L"Nickname"};
                controls.push_back(std::move(nameInput));
                UiControl saveName{"acc.save", ControlKind::Button, {ix + iw - 102.f, y + 18.f, 86.f, 30.f},
                    std::wstring(model.Tr(L"保存", L"Save"))};
                saveName.onClick = [this] {
                    if (!model.accountNameDraft.empty()) {
                        DispatchAppCommand(model.BuildAccountCommand("updateName", model.accountNameDraft));
                    }
                };
                controls.push_back(std::move(saveName));
                y += 80.f;
            }
        } else if (model.settingsTab == SettingsSubTab::Appearance) {
            rowCard(model.Tr(L"窗口主题", L"Window Theme"), L"Windows 11 Dark Mica");
            UiControl darkBtn{"set.dark", ControlKind::Segmented, {ix + iw - 180.f, y + 16.f, 80.f, 30.f},
                std::wstring(model.Tr(L"深色", L"Dark"))};
            darkBtn.active = model.IsDarkTheme();
            darkBtn.onClick = [this] { DispatchAppCommand(model.BuildAppSettingsStringCommand("uiTheme", "dark-violet")); };
            controls.push_back(std::move(darkBtn));

            UiControl lightBtn{"set.light", ControlKind::Segmented, {ix + iw - 94.f, y + 16.f, 80.f, 30.f},
                std::wstring(model.Tr(L"浅色", L"Light"))};
            lightBtn.active = !model.IsDarkTheme();
            lightBtn.onClick = [this] { DispatchAppCommand(model.BuildAppSettingsStringCommand("uiTheme", "light-blue")); };
            controls.push_back(std::move(lightBtn));
            y += 76.f;

            rowCard(model.Tr(L"窗口缩放比例 (50% – 75%)", L"Interface Scale (50% – 75%)"),
                std::to_wstring(model.appSettings.interfaceScale) + L"%");
            UiControl slider{"set.scale", ControlKind::Slider, {ix + iw - 210.f, y + 18.f, 194.f, 28.f}};
            slider.minVal = 50.f;
            slider.maxVal = 75.f;
            slider.value = static_cast<float>(model.appSettings.interfaceScale);
            slider.onSlide = [this](float val) {
                const int pct = std::clamp(static_cast<int>(std::lround(val)), 50, 75);
                if (pct != model.appSettings.interfaceScale) {
                    model.appSettings.interfaceScale = pct;
                    SetScale(pct);
                    DispatchAppCommand(model.BuildAppSettingsIntCommand("interfaceScale", pct));
                }
            };
            controls.push_back(std::move(slider));
            y += 76.f;
        } else if (model.settingsTab == SettingsSubTab::BalancedMode) {
            rowCard(model.Tr(L"游戏全屏/前台自动省流", L"Balanced Game Mode"),
                model.Tr(L"前台存在指定全屏游戏时自动暂停动态壁纸与组件渲染", L"Pause wallpapers/widgets while games run in foreground"));
            UiControl balTgl{"set.bal", ControlKind::Toggle, {ix + iw - 62.f, y + 20.f, 44.f, 24.f}};
            balTgl.checked = model.appSettings.balancedMode;
            balTgl.onClick = [this] { DispatchAppCommand(model.BuildAppSettingsBoolCommand("balancedMode", !model.appSettings.balancedMode)); };
            controls.push_back(std::move(balTgl));
            y += 76.f;

            UiControl addGame{"set.addgame", ControlKind::Button, {ix, y, 130.f, 32.f},
                std::wstring(model.Tr(L"添加游戏程序", L"Add Game .exe"))};
            addGame.onClick = [this] { DispatchAppCommand(model.BuildAppSettingsCommand("chooseGame")); };
            controls.push_back(std::move(addGame));
            y += 44.f;
            for (unsigned idx = 0; idx < model.appSettings.gamePrograms.size(); ++idx) {
                rowCard(model.appSettings.gamePrograms[idx], {}, 46.f);
                UiControl rem{"set.rmg." + std::to_string(idx), ControlKind::Button, {ix + iw - 82.f, y + 8.f, 68.f, 28.f},
                    std::wstring(model.Tr(L"移除", L"Remove"))};
                rem.danger = true;
                rem.onClick = [this, idx] { DispatchAppCommand(model.BuildAppSettingsUintCommand("removeGame", idx)); };
                controls.push_back(std::move(rem));
                y += 54.f;
            }
        } else if (model.settingsTab == SettingsSubTab::Diagnostics) {
            rowCard(model.Tr(L"检查应用更新", L"Check Updates"),
                model.appSettings.updateStatus + (model.appSettings.updateVersion.empty() ? L"" : L" · " + model.appSettings.updateVersion));
            UiControl chkBtn{"set.upd", ControlKind::Button, {ix + iw - 118.f, y + 16.f, 102.f, 32.f},
                std::wstring(model.Tr(L"检查更新", L"Check"))};
            chkBtn.onClick = [this] { DispatchAppCommand(model.BuildAppSettingsCommand("checkUpdate")); };
            controls.push_back(std::move(chkBtn));
            y += 76.f;

            rowCard(model.Tr(L"诊断与日志自检", L"Diagnostics & Logs"),
                std::wstring(model.Tr(L"事件: ", L"Events: ")) + std::to_wstring(model.diagnostics.eventCount));
            UiControl logBtn{"set.logs", ControlKind::Button, {ix + iw - 216.f, y + 16.f, 96.f, 32.f},
                std::wstring(model.Tr(L"打开日志", L"Open Logs"))};
            logBtn.onClick = [this] { DispatchAppCommand(model.BuildDiagnosticReportCommand("open-logs")); };
            controls.push_back(std::move(logBtn));
            UiControl chkDiag{"set.diag", ControlKind::Button, {ix + iw - 112.f, y + 16.f, 96.f, 32.f},
                std::wstring(model.Tr(L"运行自检", L"Self-Check"))};
            chkDiag.onClick = [this] { DispatchAppCommand(model.BuildDiagnosticReportCommand("self-check")); };
            controls.push_back(std::move(chkDiag));
            y += 76.f;
        } else {
            rowCard(L"Lume Desktop", model.Tr(L"原生 Win32 + DirectComposition + Direct2D / DirectWrite 架构",
                L"Native Win32 + DirectComposition + Direct2D / DirectWrite UI"), 92.f);
            y += 104.f;
        }
        maxScrollY = std::max(0.f, (y + scrollY) - (body.y + body.h));
    }

    void BuildMiniPlayer(const native_ui::UiRect& bar, const native_ui::ThemePalette& pal) {
        using namespace native_ui;
        decors.push_back({bar, pal.surfaceElevated, pal.border, 0.f, 1.f});
        const auto& m = model.music;
        const std::wstring title = m.current ? m.current->title : std::wstring(model.Tr(L"未在播放音乐", L"Not Playing"));
        const std::wstring sub = m.current ? m.current->artist : std::wstring(model.Tr(L"前往音乐页点播", L"Pick a track in Music"));
        labels.push_back({title, {20.f, bar.y + 11.f, 240.f, 20.f}, 13.5f, pal.textPrimary, true});
        labels.push_back({sub, {20.f, bar.y + 32.f, 240.f, 16.f}, 11.5f, pal.textSecondary});

        const float cx = bar.w * 0.5f;
        UiControl prevBtn{"bar.prev", ControlKind::Button, {cx - 86.f, bar.y + 14.f, 40.f, 32.f}, L"⏮"};
        prevBtn.onClick = [this] { DispatchAppCommand(model.BuildMusicCommand("previous")); };
        controls.push_back(std::move(prevBtn));

        UiControl playBtn{"bar.toggle", ControlKind::Button, {cx - 38.f, bar.y + 12.f, 76.f, 36.f},
            m.playing ? L"⏸" : L"▶"};
        playBtn.primary = true;
        playBtn.onClick = [this] { DispatchAppCommand(model.BuildMusicCommand("toggle")); };
        controls.push_back(std::move(playBtn));

        UiControl nextBtn{"bar.next", ControlKind::Button, {cx + 46.f, bar.y + 14.f, 40.f, 32.f}, L"⏭"};
        nextBtn.onClick = [this] { DispatchAppCommand(model.BuildMusicCommand("next")); };
        controls.push_back(std::move(nextBtn));

        // Progress label & volume slider on right
        labels.push_back({FormatSeconds(m.position) + L" / " + FormatSeconds(m.duration),
            {bar.w - 280.f, bar.y + 20.f, 100.f, 20.f}, 11.5f, pal.textSecondary, false, false, DWRITE_TEXT_ALIGNMENT_TRAILING});

        UiControl volSlider{"bar.vol", ControlKind::Slider, {bar.w - 166.f, bar.y + 16.f, 140.f, 28.f}};
        volSlider.minVal = 0.f;
        volSlider.maxVal = 1.f;
        volSlider.value = static_cast<float>(m.volume);
        volSlider.onSlide = [this](float v) {
            model.music.volume = v;
            DispatchAppCommand(model.BuildMusicVolumeCommand(v));
        };
        controls.push_back(std::move(volSlider));
    }

    void Paint() {
        if (!hwnd || closing) return;
        RECT rc{};
        GetClientRect(hwnd, &rc);
        const unsigned pxW = static_cast<unsigned>(std::max<LONG>(1, rc.right - rc.left));
        const unsigned pxH = static_cast<unsigned>(std::max<LONG>(1, rc.bottom - rc.top));
        const float dpi = EffectiveDpi();
        if (!surface.EnsureTarget(hwnd, pxW, pxH, dpi)) return;
        surface.Resize(pxW, pxH, dpi);
        if (layoutDirty) RebuildLayout();

        const auto pal = native_ui::MakeThemePalette(model.IsDarkTheme());
        bool d3dRendered = false;
        if (model.activePage == native_ui::NavPage::Music &&
            model.musicTab == native_ui::MusicSubTab::Lyrics &&
            musicStageRect.w > 8.f && musicStageRect.h > 8.f &&
            surface.UsesDirectComposition() && surface.BackbufferRtv()) {
            if (!visualizer.Initialized()) {
                visualizer.Initialize(surface.D3DDevice(), surface.D3DContext(), surface.WriteFactory());
                lastVisualizerFrame = std::chrono::steady_clock::now();
            }
            if (visualizer.Initialized()) {
                const auto now = std::chrono::steady_clock::now();
                const float dt = lastVisualizerFrame.time_since_epoch().count() > 0
                    ? std::chrono::duration<float>(now - lastVisualizerFrame).count()
                    : 0.f;
                lastVisualizerFrame = now;

                const std::string trackId = model.music.current ? model.music.current->id : std::string{};
                const auto& subMode = model.music.preferences.subtitleContentMode;
                std::vector<VisualizerLyricInput> visLines;
                visLines.reserve(model.music.lyrics.size());
                for (const auto& l : model.music.lyrics) {
                    VisualizerLyricInput item;
                    item.startTime = l.startTime;
                    item.endTime = l.endTime;
                    item.text = l.fullText;
                    if (subMode == "translation") item.subtitle = l.translation;
                    else if (subMode == "romanization") item.subtitle = l.romanization;
                    else if (subMode == "both") {
                        item.subtitle = l.romanization;
                        if (!l.translation.empty()) {
                            if (!item.subtitle.empty()) item.subtitle += L" · ";
                            item.subtitle += l.translation;
                        }
                    }
                    visLines.push_back(std::move(item));
                }
                visualizer.SetTrack(trackId, visLines, model.music.melody, subMode);

                double effectivePos = model.music.position;
                if (model.music.playing && model.music.stateTickMs > 0) {
                    const double elapsedSec = static_cast<double>(GetTickCount64() - model.music.stateTickMs) / 1000.0;
                    const double cap = model.music.duration > 0.0 ? model.music.duration : 86400.0;
                    effectivePos = std::min(cap, effectivePos + std::min(elapsedSec, 1.0));
                }

                const float scale = dpi / 96.f;
                const LONG maxW = static_cast<LONG>(surface.TargetWidthPx());
                const LONG maxH = static_cast<LONG>(surface.TargetHeightPx());
                const LONG sL = std::clamp(static_cast<LONG>(std::floor(musicStageRect.x * scale)), 0L, maxW);
                const LONG sT = std::clamp(static_cast<LONG>(std::floor(musicStageRect.y * scale)), 0L, maxH);
                const LONG sR = std::clamp(static_cast<LONG>(std::ceil((musicStageRect.x + musicStageRect.w) * scale)), sL + 1L, maxW);
                const LONG sB = std::clamp(static_cast<LONG>(std::ceil((musicStageRect.y + musicStageRect.h) * scale)), sT + 1L, maxH);
                const D3D11_RECT scissor{sL, sT, sR, sB};
                const float bgPremul[4]{
                    pal.backdropTint.r * pal.backdropTint.a,
                    pal.backdropTint.g * pal.backdropTint.a,
                    pal.backdropTint.b * pal.backdropTint.a,
                    pal.backdropTint.a,
                };
                d3dRendered = visualizer.Render(surface.BackbufferRtv(), scissor,
                    static_cast<float>(sR - sL), static_cast<float>(sB - sT), scale,
                    effectivePos, dt, model.music.playing, model.music.analysis,
                    model.music.preferences, model.IsDarkTheme(), bgPremul);
            }
        }

        if (!surface.BeginDraw(pal, !d3dRendered)) {
            visualizer.Shutdown();
            surface.DiscardDeviceResources();
            return;
        }
        auto* rt = surface.RenderTarget();
        for (const auto& d : decors) {
            if (d.fill.a > 0.f) surface.FillRounded(d.rect, d.radius, d.fill);
            if (d.strokeWidth > 0.f) surface.StrokeRounded(d.rect, d.radius, d.stroke, d.strokeWidth);
        }
        for (const auto& img : images) {
            if (auto* bmp = surface.LoadCachedBitmap(img.key); bmp && rt) {
                rt->DrawBitmap(bmp, D2D1::RectF(img.rect.x, img.rect.y,
                    img.rect.x + img.rect.w, img.rect.y + img.rect.h),
                    1.f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
            }
        }
        for (const auto& qr : qrCodes) {
            surface.DrawQrCode(qr.utf8Text, qr.rect);
        }
        for (const auto& lb : labels) {
            if (lb.wrapped) surface.DrawTextWrapped(lb.text, lb.rect, lb.size, lb.color, lb.semibold);
            else surface.DrawTextLine(lb.text, lb.rect, lb.size, lb.color, lb.semibold, lb.align);
        }
        for (const auto& ctrl : controls) {
            std::wstring inputBuf;
            if (ctrl.id == "wallpaper.search") inputBuf = model.wallpaperSearch;
            else if (ctrl.id == "music.search") inputBuf = model.musicSearch;
            else if (ctrl.id == "account.name") inputBuf = model.accountNameDraft;
            if (interaction.focusedInputId == ctrl.id && !imeComposition.empty()) {
                inputBuf += imeComposition;
            }
            surface.DrawControl(ctrl, pal, interaction, inputBuf);
        }
        if (!surface.EndDraw()) {
            visualizer.Shutdown();
            surface.DiscardDeviceResources();
        }
    }
};

namespace {

LRESULT CALLBACK WindowProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
    auto* state = reinterpret_cast<NativePageWindow::State*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
        const auto* cs = reinterpret_cast<const CREATESTRUCTW*>(lparam);
        state = static_cast<NativePageWindow::State*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(state));
        if (state) state->hwnd = hwnd;
        return TRUE;
    }
    if (!state) return DefWindowProcW(hwnd, message, wparam, lparam);

    switch (message) {
    case WM_CREATE:
        DragAcceptFiles(hwnd, TRUE);
        state->surface.SetNotifyTarget(hwnd, kImageReadyMessage);
        return 0;
    case WM_NCCALCSIZE:
        if (wparam == TRUE && !state->fullscreen && IsZoomed(hwnd)) {
            auto* params = reinterpret_cast<NCCALCSIZE_PARAMS*>(lparam);
            const HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
            MONITORINFO mi{};
            mi.cbSize = sizeof(mi);
            if (GetMonitorInfoW(mon, &mi)) params->rgrc[0] = mi.rcWork;
        }
        return 0;
    case WM_GETMINMAXINFO: {
        auto* mmi = reinterpret_cast<MINMAXINFO*>(lparam);
        const float dpi = state->EffectiveDpi();
        mmi->ptMinTrackSize.x = static_cast<LONG>(std::lround(720.f * dpi / 96.f));
        mmi->ptMinTrackSize.y = static_cast<LONG>(std::lround(480.f * dpi / 96.f));
        return 0;
    }
    case WM_NCHITTEST: {
        POINT pt{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
        ScreenToClient(hwnd, &pt);
        RECT rc{};
        GetClientRect(hwnd, &rc);
        const float dpi = state->EffectiveDpi();
        const float xDip = pt.x * 96.f / dpi;
        const float yDip = pt.y * 96.f / dpi;
        if (!state->fullscreen && !IsZoomed(hwnd)) {
            constexpr int b = 6;
            const bool L = pt.x < b, R = pt.x >= rc.right - b, T = pt.y < b, B = pt.y >= rc.bottom - b;
            if (T && L) return HTTOPLEFT;
            if (T && R) return HTTOPRIGHT;
            if (B && L) return HTBOTTOMLEFT;
            if (B && R) return HTBOTTOMRIGHT;
            if (L) return HTLEFT;
            if (R) return HTRIGHT;
            if (T) return HTTOP;
            if (B) return HTBOTTOM;
        }
        if (yDip < 52.f && !state->interaction.HitTest(state->controls, xDip, yDip)) return HTCAPTION;
        return HTCLIENT;
    }
    case WM_SIZE:
        state->MarkDirtyAndRedraw();
        if (wparam == SIZE_MINIMIZED) state->UpdateVisibility(true);
        else state->UpdateVisibility(false);
        return 0;
    case WM_SHOWWINDOW:
        state->UpdateVisibility(IsIconic(hwnd) != FALSE);
        return 0;
    case WM_DPICHANGED: {
        const auto* suggested = reinterpret_cast<const RECT*>(lparam);
        SetWindowPos(hwnd, nullptr, suggested->left, suggested->top,
            suggested->right - suggested->left, suggested->bottom - suggested->top,
            SWP_NOZORDER | SWP_NOACTIVATE);
        RECT rc{};
        GetClientRect(hwnd, &rc);
        state->RememberScaleReference(rc.right - rc.left, rc.bottom - rc.top, HIWORD(wparam));
        state->MarkDirtyAndRedraw();
        return 0;
    }
    case WM_MOUSEMOVE: {
        const float dpi = state->EffectiveDpi();
        const float x = GET_X_LPARAM(lparam) * 96.f / dpi;
        const float y = GET_Y_LPARAM(lparam) * 96.f / dpi;
        if (state->interaction.OnMouseMove(state->controls, x, y)) state->MarkDirtyAndRedraw();
        TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd, 0};
        TrackMouseEvent(&tme);
        return 0;
    }
    case WM_MOUSELEAVE:
        state->interaction.ClearPointerStates();
        state->MarkDirtyAndRedraw();
        return 0;
    case WM_LBUTTONDOWN: {
        SetFocus(hwnd);
        SetCapture(hwnd);
        const float dpi = state->EffectiveDpi();
        const float x = GET_X_LPARAM(lparam) * 96.f / dpi;
        const float y = GET_Y_LPARAM(lparam) * 96.f / dpi;
        if (state->interaction.OnMouseDown(state->controls, x, y)) state->MarkDirtyAndRedraw();
        return 0;
    }
    case WM_LBUTTONUP: {
        ReleaseCapture();
        const float dpi = state->EffectiveDpi();
        const float x = GET_X_LPARAM(lparam) * 96.f / dpi;
        const float y = GET_Y_LPARAM(lparam) * 96.f / dpi;
        if (state->interaction.OnMouseUp(state->controls, x, y)) state->MarkDirtyAndRedraw();
        return 0;
    }
    case WM_MOUSEWHEEL: {
        const short delta = GET_WHEEL_DELTA_WPARAM(wparam);
        const float next = std::clamp(state->scrollY - static_cast<float>(delta) * 0.45f, 0.f, state->maxScrollY);
        if (std::abs(next - state->scrollY) > 0.5f) {
            state->scrollY = next;
            state->MarkDirtyAndRedraw();
        }
        return 0;
    }
    case WM_IME_STARTCOMPOSITION:
        state->imeComposition.clear();
        break;
    case WM_IME_COMPOSITION: {
        if (lparam & GCS_RESULTSTR) {
            HIMC himc = ImmGetContext(hwnd);
            if (himc) {
                const LONG bytes = ImmGetCompositionStringW(himc, GCS_RESULTSTR, nullptr, 0);
                if (bytes > 0 && bytes <= 1024) {
                    std::wstring committed(static_cast<std::size_t>(bytes) / sizeof(wchar_t), L'\0');
                    ImmGetCompositionStringW(himc, GCS_RESULTSTR, committed.data(), static_cast<DWORD>(bytes));
                    state->AppendCommittedText(committed);
                    state->lastImeCommitText = std::move(committed);
                    state->lastImeCommitTick = GetTickCount64();
                }
                ImmReleaseContext(hwnd, himc);
            }
            state->imeComposition.clear();
            state->MarkDirtyAndRedraw();
            lparam &= ~static_cast<LPARAM>(GCS_RESULTSTR);
            if (!lparam) return 0;
        }
        if (lparam & GCS_COMPSTR) {
            HIMC himc = ImmGetContext(hwnd);
            if (himc) {
                const LONG bytes = ImmGetCompositionStringW(himc, GCS_COMPSTR, nullptr, 0);
                if (bytes > 0 && bytes <= 1024) {
                    std::wstring comp(static_cast<std::size_t>(bytes) / sizeof(wchar_t), L'\0');
                    ImmGetCompositionStringW(himc, GCS_COMPSTR, comp.data(), static_cast<DWORD>(bytes));
                    state->imeComposition = std::move(comp);
                } else {
                    state->imeComposition.clear();
                }
                ImmReleaseContext(hwnd, himc);
                state->MarkDirtyAndRedraw();
            }
        }
        break;
    }
    case WM_IME_ENDCOMPOSITION:
        state->imeComposition.clear();
        state->MarkDirtyAndRedraw();
        break;
    case WM_IME_CHAR: {
        state->imeComposition.clear();
        const wchar_t ch = static_cast<wchar_t>(wparam);
        const bool recentIme = (GetTickCount64() - state->lastImeCommitTick < 100) &&
            state->lastImeCommitText.find(ch) != std::wstring::npos;
        if (!recentIme) state->HandleChar(ch);
        return 0;
    }
    case WM_CHAR: {
        state->imeComposition.clear();
        const wchar_t ch = static_cast<wchar_t>(wparam);
        const bool recentIme = (GetTickCount64() - state->lastImeCommitTick < 50) &&
            !state->lastImeCommitText.empty() && state->lastImeCommitText.find(ch) != std::wstring::npos;
        if (!recentIme) state->HandleChar(ch);
        return 0;
    }
    case kImageReadyMessage:
        if (state->surface.DrainCompletedDownloads()) state->MarkDirtyAndRedraw();
        return 0;
    case kVisualizerTickMessage:
        state->visualizerTickPending.store(false, std::memory_order_release);
        if (state->VisualizerStageActive()) InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    case WM_DROPFILES: {
        HDROP drop = reinterpret_cast<HDROP>(wparam);
        const UINT count = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
        std::vector<std::wstring> paths;
        paths.reserve(count);
        for (UINT i = 0; i < count; ++i) {
            const UINT len = DragQueryFileW(drop, i, nullptr, 0);
            if (!len || len > 32760) continue;
            std::wstring p(len + 1, L'\0');
            if (DragQueryFileW(drop, i, p.data(), len + 1)) {
                p.resize(len);
                paths.push_back(std::move(p));
            }
        }
        DragFinish(drop);
        if (!paths.empty()) {
            if (state->model.activePage == native_ui::NavPage::Wallpapers && state->wallpaperDropHandler) {
                state->wallpaperDropHandler(std::move(paths));
            } else if (state->musicDropHandler) {
                state->musicDropHandler(std::move(paths));
            }
        }
        return 0;
    }
    case WM_WINDOWPOSCHANGED: {
        const auto* position = reinterpret_cast<const WINDOWPOS*>(lparam);
        if (!(position->flags & SWP_NOZORDER) || (position->flags & SWP_SHOWWINDOW)) desktop_level::RequestAll();
        break;
    }
    case kPageCommandMessage:
        state->DispatchPageCommand(static_cast<ui::PageCommand>(wparam));
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps{};
        BeginPaint(hwnd, &ps);
        state->Paint();
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        state->Close();
        if (!state->ending) PostQuitMessage(state->result);
        return 0;
    case WM_NCDESTROY:
        state->hwnd = nullptr;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        break;
    }
    return DefWindowProcW(hwnd, message, wparam, lparam);
}

}  // namespace

void NativePageWindow::ConfigureThreadWake(UINT message, std::function<void()> handler) {
    wakeMessage_ = message;
    wakeHandler_ = std::move(handler);
}

void NativePageWindow::ConfigureWallpaper(WallpaperHandler handler, std::wstring mediaDirectory,
    WallpaperDropHandler dropHandler) {
    wallpaperHandler_ = std::move(handler);
    wallpaperMediaDirectory_ = std::move(mediaDirectory);
    wallpaperDropHandler_ = std::move(dropHandler);
}

void NativePageWindow::ConfigureMusicDrop(MusicDropHandler handler) {
    musicDropHandler_ = std::move(handler);
}

void NativePageWindow::ConfigureMusicBackground(std::wstring mediaDirectory) {
    musicBackgroundMediaDirectory_ = std::move(mediaDirectory);
}

void NativePageWindow::ConfigureMusicFonts(std::wstring fontDirectory, MusicFontAssetLookup lookup) {
    musicFontDirectory_ = std::move(fontDirectory);
    musicFontAssetLookup_ = std::move(lookup);
}

void NativePageWindow::ConfigureApplicationCommands(ApplicationCommandHandler handler) {
    applicationHandler_ = std::move(handler);
}

void NativePageWindow::ConfigureVisibility(VisibilityHandler handler) {
    visibilityHandler_ = std::move(handler);
}

bool NativePageWindow::SetInterfaceScale(int percent) {
    if (percent < 50 || percent > 75) return false;
    if (state_ && state_->hwnd && !state_->SetScale(percent)) return false;
    interfaceScale_ = percent;
    return true;
}

void NativePageWindow::SetGameCovered(bool covered) {
    if (!state_ || !state_->hwnd || state_->gameCovered == covered) return;
    state_->gameCovered = covered;
    state_->UpdateVisibility(IsIconic(state_->hwnd) != FALSE);
}

void NativePageWindow::RequestClose() {
    if (state_ && state_->hwnd) PostMessageW(state_->hwnd, WM_CLOSE, 0, 0);
}

HWND NativePageWindow::Handle() const {
    return state_ ? state_->hwnd : nullptr;
}

void NativePageWindow::Post(const std::wstring& message) {
    if (state_) state_->Post(message);
}

void NativePageWindow::Present() {
    if (!state_ || !state_->hwnd || !state_->ready) return;
    ShowWindow(state_->hwnd, IsIconic(state_->hwnd) ? SW_RESTORE : SW_SHOW);
    SetForegroundWindow(state_->hwnd);
    desktop_level::ManagerSelected();
    state_->UpdateVisibility(IsIconic(state_->hwnd) != FALSE);
}

int NativePageWindow::Run(HINSTANCE instance, CommandHandler handler, bool verification,
    unsigned verificationRasterDpi) {
    const auto initialized = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (FAILED(initialized)) return 1;

    state_ = std::make_shared<State>();
    state_->handler = std::move(handler);
    state_->verification = verification;
    state_->wallpaperHandler = wallpaperHandler_;
    state_->wallpaperDropHandler = wallpaperDropHandler_;
    state_->musicDropHandler = musicDropHandler_;
    state_->wallpaperMediaDirectory = wallpaperMediaDirectory_;
    state_->musicBackgroundMediaDirectory = musicBackgroundMediaDirectory_;
    state_->musicFontDirectory = musicFontDirectory_;
    state_->musicFontAssetLookup = musicFontAssetLookup_;
    state_->applicationHandler = applicationHandler_;
    state_->visibilityHandler = visibilityHandler_;

    if (verification && verificationRasterDpi) {
            if (verificationRasterDpi != 96 && verificationRasterDpi != 120 &&
                verificationRasterDpi != 144 && verificationRasterDpi != 192) {
                state_.reset();
                CoUninitialize();
                return 1;
            }
            state_->verificationRasterDpi = verificationRasterDpi;
    }

    WNDCLASSEXW windowClass{};
    windowClass.cbSize = sizeof(windowClass);
    windowClass.hInstance = instance;
    windowClass.lpfnWndProc = WindowProc;
    windowClass.lpszClassName = kClassName;
    windowClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    windowClass.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(IDI_LUME_APP));
    windowClass.hIconSm = windowClass.hIcon;
    if (!RegisterClassExW(&windowClass) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        state_.reset();
        CoUninitialize();
        return 1;
    }

    const HMONITOR primary = MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO monitor{};
    monitor.cbSize = sizeof(monitor);
    GetMonitorInfoW(primary, &monitor);
    UINT monitorDpi = 96, unusedDpi = 96;
    if (FAILED(GetDpiForMonitor(primary, MDT_EFFECTIVE_DPI, &monitorDpi, &unusedDpi)) || !monitorDpi) {
        monitorDpi = GetDpiForSystem();
    }
    const unsigned openDpi = state_->verificationRasterDpi ? state_->verificationRasterDpi : monitorDpi;
    const double scale = static_cast<double>(openDpi) / 96.0;
    const auto& area = monitor.rcWork;
    auto bounds = ui::CalculateManagerWindowBounds({0, 0,
        static_cast<int>(std::lround((area.right - area.left) / scale)),
        static_cast<int>(std::lround((area.bottom - area.top) / scale))});
    if (state_->verificationRasterDpi) {
        bounds.width = 960;
        bounds.height = 540;
        bounds.x = static_cast<int>(std::lround(((area.right - area.left) / scale - bounds.width) / 2));
        bounds.y = static_cast<int>(std::lround(((area.bottom - area.top) / scale - bounds.height) / 2));
    }
    {
        const int dpi = static_cast<int>(openDpi);
        const int step = dpi > 0 ? 96 / std::gcd(96, dpi) : 1;
        const int width = bounds.width - bounds.width % step;
        const int height = bounds.height - bounds.height % step;
        bounds.x += (bounds.width - width) / 2;
        bounds.y += (bounds.height - height) / 2;
        bounds.width = width;
        bounds.height = height;
    }

    state_->interfaceScale = interfaceScale_;
    state_->referenceWidth = static_cast<int>(std::lround(bounds.width * scale));
    state_->referenceHeight = static_cast<int>(std::lround(bounds.height * scale));
    state_->referenceDpi = static_cast<int>(openDpi);
    const auto scaled = ui::ScaleManagerWindowBounds({0, 0, state_->referenceWidth, state_->referenceHeight}, interfaceScale_);

    HWND hwnd = CreateWindowExW(WS_EX_APPWINDOW, kClassName, L"Lume",
        WS_POPUP | WS_THICKFRAME | WS_SYSMENU | WS_MINIMIZEBOX | WS_MAXIMIZEBOX,
        area.left + static_cast<int>(std::lround(bounds.x * scale)),
        area.top + static_cast<int>(std::lround(bounds.y * scale)),
        scaled.width, scaled.height, nullptr, nullptr, instance, state_.get());
    if (!hwnd) {
        state_.reset();
        CoUninitialize();
        return 1;
    }

    state_->Initialize();
    MSG message{};
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        if (!message.hwnd && wakeMessage_ && message.message == wakeMessage_ && wakeHandler_) {
            wakeHandler_();
            continue;
        }
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }

    const int exitResult = state_->result;
    state_->ending = true;
    if (state_->hwnd) DestroyWindow(state_->hwnd);
    state_->Close();
    state_.reset();
    CoUninitialize();
    return exitResult;
}

}  // namespace lume::platform::windows
