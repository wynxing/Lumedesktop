#include "material_api.h"
#include "material_diagnostics.h"
#include "context_mutex.h"
#include "../lume_window_ids.h"
#include "../widget_ui/desktop_peek.h"
#include "annular_region.h"
#include "capture_compatibility.h"
#include "capture_access.h"
#include "capture_retirement.h"
#include "presentation_recovery.h"
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <dxgi1_3.h>
#include <dcomp.h>
#include <wrl/client.h>
#include <dwmapi.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Metadata.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <chrono>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <deque>
#include <fstream>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>

#include "material-shader-bytecode.h"
#include "desktop-window.h"
#include "glass-wake.h"
#include "glass-interaction.h"
#include "studio-shape.h"

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "dcomp.lib")

using Microsoft::WRL::ComPtr;

namespace {

constexpr DWORD kIdleWakeFallbackMs = 64;
constexpr DWORD kHiddenResumeWaitMs = 250;

struct GlassOverlay { float x, y, width, height, radius; };
struct GlassCanvas;
void LogNative(const char* stage, HRESULT result = S_OK);
}  // namespace

#include "glass-capture.h"
#include "glass-scene.h"
#include "shared_backdrop.h"
#include "dwm_backdrop.h"

namespace {

struct GlassConstants {
  float surfaceOrigin[2];
  float surfaceSize[2];
  float outputOrigin[2];
  float outputSize[2];
  float lensOrigin[2];
  float lensSize[2];
  float effect[4];
  float sampleBoundsMin[2];
  float sampleBoundsMax[2];
  float interaction[4];
  float motion[4];
  float readability[4];
  float optical[4];
  lume_studio_shape::ShaderConstants studio;
  lume_studio_shape::ControlConstants controls;
};
static_assert(sizeof(GlassConstants) == 2368, "HLSL cbuffer packing");

struct OutputCapture {
  ComPtr<ID3D11ShaderResourceView> desktopView;
  RECT bounds = {};
};

struct GlassInstance {
  HWND owner = nullptr;
  std::atomic<HWND> sceneAnchor{nullptr};
  std::atomic<HWND> surface{nullptr};
  std::atomic<bool> stop{false};
  std::atomic<int> lensX{0};
  std::atomic<int> lensY{0};
  std::atomic<int> lensWidth{1};
  std::atomic<int> lensHeight{1};
  std::atomic<int> bottomInset{0};
  std::atomic<bool> frosted{false};
  std::atomic<bool> studio{false};
  std::atomic<uint32_t> studioScope{0};
  std::atomic<bool> panelSurface{false};
  std::atomic<uint32_t> backdropPreference{LumeMaterialBackdropAuto};
  std::atomic<float> cornerRadius{0};
  std::atomic<float> innerRadius{0};
  std::atomic<float> opacity{1};
  std::atomic<float> islandShape{1};
  std::vector<float> islandShapeTimeline;
  std::atomic<uint32_t> opticalProfile{0};
  std::atomic<UINT> effectiveDpi{96};

  std::atomic<unsigned> frames{0};
  std::atomic<unsigned> sceneChecks{0};
  std::atomic<unsigned> sources{0};
  std::atomic<unsigned> readySources{0};
  std::atomic<unsigned> desktopIconSources{0};
  std::atomic<unsigned> desktopIconReady{0};
  std::atomic<unsigned> captureFrames{0};
  std::atomic<unsigned> deferredScenes{0};
  std::atomic<unsigned> surfaceHides{0};
  std::atomic<unsigned> scenePixels{0};
  std::atomic<unsigned> surfacePixels{0};
  std::atomic<uint32_t> instanceScenePixels{0};
  std::atomic<bool> usingDwmPopup{false};
  std::atomic<unsigned> revision{0};
  std::atomic<std::uint64_t> displayGeneration{0};
  std::atomic<HRESULT> lastError{S_OK};
  std::atomic<bool> sampleRequested{false};
  std::atomic<unsigned> samples{0};
  std::atomic<uint32_t> sampleColor{0};
  std::atomic<bool> outputSampleRequested{false};
  std::atomic<unsigned> outputSamples{0};
  std::atomic<uint32_t> outputSampleColor{0};
  std::atomic<bool> initialized{false};
  std::atomic<bool> frameReady{false};
  std::atomic<bool> failed{false};
  std::atomic<int> publishedState{-1};

  std::mutex discsMutex;
  std::mutex interactionMutex;
  lume_glass::InteractionInput interactionInput;
  lume_glass::GlassInteraction interaction;
  std::atomic<float> interactionPressure{0};
  std::atomic<float> interactionMotion{0};
  std::atomic<bool> readabilityEnabled{true};
  std::atomic<bool> lightForeground{true};
  std::vector<GlassOverlay> discs;
  std::vector<GlassOverlay> panels;

  std::mutex contentMutex;
  bool lensOverride = false, contentEnabled = false;
  float contentOpacity = 1;
  std::atomic<int> stageWidth{0}, stageHeight{0};
  std::atomic<int> stageX{0}, stageY{0};
  bool anchored = false;
  POINT anchor{};
  RECT anchorStage{};
  std::atomic<bool> lensPrecise{false};
  std::atomic<float> lensXf{0}, lensYf{0}, lensWidthf{1}, lensHeightf{1};
  float lensRect[4]{}, contentRect[4]{};
  std::vector<uint32_t> contentPixels;
  uint32_t contentPixelWidth = 0, contentPixelHeight = 0, contentGeneration = 0;
  unsigned contentRevision = 0;
  std::vector<LumeMaterialKeyframe> timeline;
  float timelineStep = 0;
  int64_t timelineStart = 0;

  // Scheduler-thread-only rendering state.
  lume_studio_shape::ShaderConstants studioShape{};
  float studioShapeKey[4]{};

  enum class Phase { Init, Active, Dormant, Cooldown };
  Phase phase = Phase::Init;
  ULONGLONG cooldownUntil = 0;
  ULONGLONG hiddenWarmupUntil = 0;
  ULONGLONG motionUntil = 0;
  bool wasVisible = false;
  bool keepCanvasOrigin = false;
  bool keepMovedLensOrigin = false;
  bool regionExact = false;
  RECT surfaceCanvas{};
  RECT previousRegion{};
  RECT previousScreenRegion{};
  RECT publishedRegion{};
  float previousInnerRadius = -1.f;
  float presentedOpacity = -1.f;
  POINT presentedOrigin{};
  POINT renderOrigin{};
  unsigned presentedFrames = 0;
  unsigned renderedRevision = 0;
  uint64_t renderedBackdropRevision = 0;
  int bufferWidth = 0;
  int bufferHeight = 0;
  std::chrono::steady_clock::time_point interactionTime{std::chrono::steady_clock::now()};
  int interactionX = 0;
  int interactionY = 0;
  bool interactionDirty = false;
  bool timelineActive = false;

  std::unique_ptr<GlassCanvas> activeCanvas;
  std::unique_ptr<GlassCanvas> standbyCanvas;
  std::unique_ptr<lume_glass::DwmPopupSurface> dwmPopup;
  std::unique_ptr<GlassScene> scene;
  ComPtr<ID3D11Texture2D> contentTexture;
  ComPtr<ID3D11ShaderResourceView> contentView;
  unsigned contentTextureWidth = 0;
  unsigned contentTextureHeight = 0;
  unsigned contentUploaded = ~0u;
  ComPtr<ID3D11Buffer> contentConstants;
};

bool UsesStudioShader(const GlassInstance* glass) {
  return glass->studio.load(std::memory_order_relaxed);
}

bool HasWideSurface(const GlassInstance* glass) {
  return UsesStudioShader(glass) && glass->innerRadius.load(std::memory_order_relaxed) <= 0;
}

bool WantsDwmPopup(const GlassInstance* glass) {
  if (glass->backdropPreference.load(std::memory_order_relaxed) != LumeMaterialBackdropPopupDwm)
    return false;
  if (glass->innerRadius.load(std::memory_order_relaxed) > 0) return false;
  // Content-bearing surfaces (ControlCenter / Launchpad) composite content in DComp.
  return !glass->contentEnabled;
}

std::mutex g_studioMutex;
std::unordered_map<uint32_t, LumeStudioSettings> g_studioSettings;

LumeStudioSettings StudioSettings(const GlassInstance* glass) {
  std::lock_guard<std::mutex> lock(g_studioMutex);
  const auto found = g_studioSettings.find(glass->studioScope.load(std::memory_order_relaxed));
  return found == g_studioSettings.end() ? LumeStudioSettingsDefaults : found->second;
}

using GetDpiForMonitorFn = HRESULT(WINAPI*)(HMONITOR, int, UINT*, UINT*);

UINT EffectiveOwnerDpi(HWND owner, GetDpiForMonitorFn cachedGetDpiForMonitor = nullptr) {
  UINT windowDpi = owner ? GetDpiForWindow(owner) : 0;
  if (!windowDpi) windowDpi = 96;
  UINT monitorDpi = 96;
  if (owner) {
    if (const HMONITOR monitor = MonitorFromWindow(owner, MONITOR_DEFAULTTONEAREST)) {
      if (cachedGetDpiForMonitor) {
        UINT dx = 96, dy = 96;
        if (SUCCEEDED(cachedGetDpiForMonitor(monitor, 0, &dx, &dy)) && dx) monitorDpi = dx;
      } else if (const HMODULE shcore = LoadLibraryExW(L"shcore.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)) {
        const auto proc = GetProcAddress(shcore, "GetDpiForMonitor");
        GetDpiForMonitorFn fn = nullptr;
        static_assert(sizeof(fn) == sizeof(proc));
        std::memcpy(&fn, &proc, sizeof(fn));
        UINT dx = 96, dy = 96;
        if (fn && SUCCEEDED(fn(monitor, 0, &dx, &dy)) && dx) monitorDpi = dx;
        FreeLibrary(shcore);
      }
    }
  }
  return (std::max)(windowDpi, monitorDpi);
}

int SurfaceExtent(const GlassInstance* glass) {
  if (!HasWideSurface(glass)) return 24;
  const float reach = lume_studio_shape::ShadowReach(StudioSettings(glass));
  return (std::max)(24, static_cast<int>(std::ceil(reach * glass->effectiveDpi.load(std::memory_order_relaxed) / 96.0f)) + 2);
}

std::mutex g_mutex;
std::unordered_map<uint32_t, std::shared_ptr<GlassInstance>> g_glasses;
uint32_t g_nextId = 1;

void LogNative(const char* stage, HRESULT result) {
  if (std::strncmp(stage, "T ", 2) != 0 && std::strncmp(stage, "Frames=", 7) != 0)
    lume::platform::windows::material_diagnostics::Write(stage, result);
  char buffer[256] = {};
  std::snprintf(buffer, sizeof(buffer), "%s hr=0x%08lx\n", stage, static_cast<unsigned long>(result));
  OutputDebugStringA(buffer);
  char logPath[MAX_PATH]{};
  const DWORD length = GetEnvironmentVariableA("LUME_GLASS_LOG", logPath, ARRAYSIZE(logPath));
  if (length > 0 && length < ARRAYSIZE(logPath)) {
    if (stage[0] == 'T' && stage[1] == ' ')
      std::snprintf(logPath + length, ARRAYSIZE(logPath) - length, ".%lu", GetCurrentThreadId());
    std::ofstream file(logPath, std::ios::app);
    if (file) file << buffer;
  }
}

HWND SurfaceInsertAfter(HWND owner, HWND surface) {
  for (HWND below = GetWindow(owner, GW_HWNDNEXT); below; below = GetWindow(below, GW_HWNDNEXT)) {
    if (below == surface || !IsWindowVisible(below)) continue;
    if (GetPropW(below, lume::window_ids::DesktopCompanionOwnerProp) == owner &&
        GetWindowThreadProcessId(below, nullptr) == GetWindowThreadProcessId(owner, nullptr)) return below;
    break;
  }
  return owner;
}

std::shared_ptr<lume_glass::WakeSignal> SchedulerWake();
std::atomic<uint64_t> g_globalDisplayGeneration{0};
std::atomic<uint32_t> g_sharedBackdropPixels{0};
std::atomic<uint32_t> g_renderThreads{0};

lume_glass::SharedDesktopBackdrop& GlobalBackdrop() {
  static auto* backdrop = new lume_glass::SharedDesktopBackdrop;
  return *backdrop;
}

LRESULT CALLBACK SurfaceWindowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
  if (message == WM_NCCREATE) {
    SetWindowLongPtrW(hwnd, GWLP_USERDATA,
                      reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW*>(lParam)->lpCreateParams));
  }
  if (message == WM_DISPLAYCHANGE || message == WM_SETTINGCHANGE || message == WM_DPICHANGED ||
      (message == WM_POWERBROADCAST && (wParam == PBT_APMRESUMEAUTOMATIC || wParam == PBT_APMRESUMESUSPEND))) {
    auto* glass = reinterpret_cast<GlassInstance*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    ++g_globalDisplayGeneration;
    if (glass) {
      ++glass->displayGeneration;
      ++glass->revision;
    }
    SchedulerWake()->Notify();
  }
  if (message == lume::window_ids::GlassRestackMessage) {
    RemovePropW(hwnd, lume::window_ids::GlassRestackPendingProp);
    auto* glass = reinterpret_cast<GlassInstance*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (glass && glass->surface != hwnd) hwnd = glass->surface;
    if (glass && !glass->stop && glass->frameReady && IsWindowVisible(glass->owner) && !IsIconic(glass->owner) &&
        !GetPropW(glass->owner, lume::window_ids::LayerSuppressedProp)) {
      lume::platform::windows::desktop_peek::SyncFromOwner(hwnd, glass->owner);
      SetWindowPos(hwnd, SurfaceInsertAfter(glass->owner, hwnd), 0, 0, 0, 0,
                   SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW | SWP_NOOWNERZORDER);
    } else if (hwnd && IsWindow(hwnd)) {
      ShowWindow(hwnd, SW_HIDE);
    }
    return 0;
  }
  if (message == WM_NCHITTEST) return HTTRANSPARENT;
  if (message == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
  if (message == WM_ERASEBKGND) return 1;
  return DefWindowProcW(hwnd, message, wParam, lParam);
}

LRESULT CALLBACK DwmPopupWindowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
  if (message == WM_NCCREATE) {
    SetWindowLongPtrW(hwnd, GWLP_USERDATA,
                      reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW*>(lParam)->lpCreateParams));
  }
  if (message == WM_DISPLAYCHANGE || message == WM_SETTINGCHANGE || message == WM_DPICHANGED ||
      (message == WM_POWERBROADCAST && (wParam == PBT_APMRESUMEAUTOMATIC || wParam == PBT_APMRESUMESUSPEND))) {
    auto* glass = reinterpret_cast<GlassInstance*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    ++g_globalDisplayGeneration;
    if (glass) {
      ++glass->displayGeneration;
      ++glass->revision;
    }
    SchedulerWake()->Notify();
  }
  if (message == lume::window_ids::GlassRestackMessage) {
    RemovePropW(hwnd, lume::window_ids::GlassRestackPendingProp);
    auto* glass = reinterpret_cast<GlassInstance*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (glass && glass->surface != hwnd) hwnd = glass->surface;
    if (glass && !glass->stop && glass->frameReady && IsWindowVisible(glass->owner) && !IsIconic(glass->owner) &&
        !GetPropW(glass->owner, lume::window_ids::LayerSuppressedProp)) {
      lume::platform::windows::desktop_peek::SyncFromOwner(hwnd, glass->owner);
      SetWindowPos(hwnd, SurfaceInsertAfter(glass->owner, hwnd), 0, 0, 0, 0,
                   SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW | SWP_NOOWNERZORDER);
    } else if (hwnd && IsWindow(hwnd)) {
      ShowWindow(hwnd, SW_HIDE);
    }
    return 0;
  }
  return lume_glass::DwmPopupSurface::DefaultWindowProc(hwnd, message, wParam, lParam);
}

HMODULE MaterialModule() {
  HMODULE module = nullptr;
  GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                     reinterpret_cast<LPCWSTR>(&SurfaceWindowProc), &module);
  return module;
}

HRESULT ResolvePresentationOutput(HMONITOR monitor, ComPtr<IDXGIFactory1>& factory, ComPtr<IDXGIOutput>& output) {
  output.Reset();
  if (!factory || !factory->IsCurrent()) {
    factory.Reset();
    const auto result = CreateDXGIFactory1(IID_PPV_ARGS(factory.GetAddressOf()));
    if (FAILED(result)) return result;
  }
  for (UINT a = 0;; ++a) {
    ComPtr<IDXGIAdapter1> adapter;
    const auto adapterResult = factory->EnumAdapters1(a, adapter.GetAddressOf());
    if (adapterResult == DXGI_ERROR_NOT_FOUND) break;
    if (FAILED(adapterResult)) return adapterResult;
    for (UINT o = 0;; ++o) {
      ComPtr<IDXGIOutput> candidate;
      const auto outputResult = adapter->EnumOutputs(o, candidate.GetAddressOf());
      if (outputResult == DXGI_ERROR_NOT_FOUND) break;
      if (FAILED(outputResult)) return outputResult;
      DXGI_OUTPUT_DESC description{};
      if (SUCCEEDED(candidate->GetDesc(&description)) && description.AttachedToDesktop && description.Monitor == monitor) {
        output = std::move(candidate);
        return S_OK;
      }
    }
  }
  return DXGI_ERROR_NOT_FOUND;
}

bool RegisterSurfaceClass() {
  WNDCLASSW windowClass{};
  windowClass.lpfnWndProc = SurfaceWindowProc;
  windowClass.hInstance = MaterialModule();
  windowClass.lpszClassName = lume::window_ids::GlassSurfaceClass;
  return RegisterClassW(&windowClass) != 0 || GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
}

void NotifyStatus(GlassInstance* glass) {
  if (glass->stop) return;
  const int state = glass->failed ? 3 : glass->frameReady ? 2 : glass->initialized ? 3 : 1;
  if (glass->publishedState.exchange(state) != state)
    PostMessageW(glass->owner, LumeMaterialStatusChangedMessage, 0, 0);
}

void SignalInitialization(GlassInstance* glass, bool succeeded) {
  glass->initialized = succeeded;
  glass->failed = !succeeded;
  if (!succeeded && SUCCEEDED(glass->lastError.load())) glass->lastError = E_FAIL;
  NotifyStatus(glass);
}

RECT OwnerMonitorBounds(HWND owner, const RECT& fallback) {
  MONITORINFO info = {sizeof(MONITORINFO)};
  const HMONITOR monitor = MonitorFromWindow(owner, MONITOR_DEFAULTTONEAREST);
  if (monitor && GetMonitorInfoW(monitor, &info)) return info.rcMonitor;
  return fallback;
}

void RefreshLiveLens(GlassInstance* glass) {
  if (!glass->owner || !IsWindow(glass->owner)) return;
  RECT client = {};
  POINT origin = {0, 0};
  if (!GetClientRect(glass->owner, &client) || !ClientToScreen(glass->owner, &origin)) return;
  glass->lensPrecise.store(false, std::memory_order_relaxed);
  {
    std::lock_guard<std::mutex> lock(glass->contentMutex);
    if (!glass->lensOverride) glass->stageWidth.store(0, std::memory_order_relaxed);
    if (glass->lensOverride) {
      const float scale = glass->effectiveDpi.load(std::memory_order_relaxed) / 96.0f;
      if (glass->anchored) {
        origin = glass->anchor;
        glass->stageWidth.store(glass->anchorStage.right - glass->anchorStage.left, std::memory_order_relaxed);
        glass->stageHeight.store(glass->anchorStage.bottom - glass->anchorStage.top, std::memory_order_relaxed);
        glass->stageX.store(glass->anchorStage.left, std::memory_order_relaxed);
        glass->stageY.store(glass->anchorStage.top, std::memory_order_relaxed);
      } else {
        glass->stageWidth.store(client.right - client.left, std::memory_order_relaxed);
        glass->stageHeight.store(client.bottom - client.top, std::memory_order_relaxed);
        glass->stageX.store(origin.x, std::memory_order_relaxed);
        glass->stageY.store(origin.y, std::memory_order_relaxed);
      }
      const auto px = [scale](float dip) { return static_cast<int>(std::lround(dip * scale)); };
      glass->lensX.store(origin.x + px(glass->lensRect[0]), std::memory_order_relaxed);
      glass->lensY.store(origin.y + px(glass->lensRect[1]), std::memory_order_relaxed);
      glass->lensWidth.store((std::max)(1, px(glass->lensRect[2])), std::memory_order_relaxed);
      glass->lensHeight.store((std::max)(1, px(glass->lensRect[3])), std::memory_order_relaxed);
      glass->lensXf.store(origin.x + glass->lensRect[0] * scale, std::memory_order_relaxed);
      glass->lensYf.store(origin.y + glass->lensRect[1] * scale, std::memory_order_relaxed);
      glass->lensWidthf.store((std::max)(1.0f, glass->lensRect[2] * scale), std::memory_order_relaxed);
      glass->lensHeightf.store((std::max)(1.0f, glass->lensRect[3] * scale), std::memory_order_relaxed);
      glass->lensPrecise.store(true, std::memory_order_relaxed);
      return;
    }
  }
  glass->lensX.store(origin.x, std::memory_order_relaxed);
  glass->lensY.store(origin.y, std::memory_order_relaxed);
  glass->lensWidth.store((std::max)(1, static_cast<int>(client.right - client.left)), std::memory_order_relaxed);
  const int inset = MulDiv(glass->bottomInset.load(std::memory_order_relaxed),
                         static_cast<int>(glass->effectiveDpi.load(std::memory_order_relaxed)), 96);
  glass->lensHeight.store((std::max)(1, static_cast<int>(client.bottom - client.top) - inset), std::memory_order_relaxed);
}

RECT DockFrostedStage(const GlassInstance* glass) {
  if (!glass->frosted) return {};
  auto icons = static_cast<HWND>(GetPropW(glass->owner, lume::window_ids::DockVerticalStageProp));
  const bool vertical = icons != nullptr;
  if (!icons) icons = static_cast<HWND>(GetPropW(glass->owner, lume::window_ids::DockHorizontalStageProp));
  RECT stage{};
  if (!icons || !GetWindowRect(icons, &stage)) return {};
  if (vertical) {
    stage.left = glass->lensX;
    stage.right = stage.left + glass->lensWidth;
  } else {
    stage.top = glass->lensY;
    stage.bottom = stage.top + glass->lensHeight;
  }
  return stage;
}

RECT SurfaceCanvasBounds(GlassInstance* glass, const RECT& desktop, const RECT& dockStage,
                         const RECT* existing = nullptr) {
  RECT body{glass->lensX.load(), glass->lensY.load(),
      glass->lensX.load() + glass->lensWidth.load(), glass->lensY.load() + glass->lensHeight.load()};
  const auto include = [&body](const RECT& value) {
    if (!IsRectEmpty(&value)) UnionRect(&body, &body, &value);
  };
  if (const int width = glass->stageWidth.load(); width > 0) {
    const int x = glass->stageX.load(), y = glass->stageY.load();
    include({x, y, x + width, y + glass->stageHeight.load()});
  }
  include(dockStage);
  {
    std::lock_guard<std::mutex> lock(glass->contentMutex);
    const float scale = glass->effectiveDpi.load(std::memory_order_relaxed) / 96.f;
    POINT origin{};
    if (glass->anchored) origin = glass->anchor;
    else ClientToScreen(glass->owner, &origin);
    const auto rectangle = [origin, scale](float x, float y, float width, float height) {
      return RECT{origin.x + static_cast<LONG>(std::floor(x * scale)),
          origin.y + static_cast<LONG>(std::floor(y * scale)),
          origin.x + static_cast<LONG>(std::ceil((x + width) * scale)),
          origin.y + static_cast<LONG>(std::ceil((y + height) * scale))};
    };
    for (const auto& frame : glass->timeline) {
      include(rectangle(frame.lensX, frame.lensY, frame.lensWidth, frame.lensHeight));
      if (glass->contentEnabled)
        include(rectangle(frame.lensX + frame.contentX, frame.lensY + frame.contentY,
            frame.contentWidth, frame.contentHeight));
    }
    if (glass->contentEnabled) {
      const float x = glass->lensPrecise ? glass->lensXf.load() : static_cast<float>(glass->lensX.load());
      const float y = glass->lensPrecise ? glass->lensYf.load() : static_cast<float>(glass->lensY.load());
      include({static_cast<LONG>(std::floor(x + glass->contentRect[0] * scale)),
          static_cast<LONG>(std::floor(y + glass->contentRect[1] * scale)),
          static_cast<LONG>(std::ceil(x + (glass->contentRect[0] + glass->contentRect[2]) * scale)),
          static_cast<LONG>(std::ceil(y + (glass->contentRect[1] + glass->contentRect[3]) * scale))});
    }
  }
  const int extent = SurfaceExtent(glass);
  const int headroomPx = MulDiv(40, static_cast<int>(glass->effectiveDpi.load(std::memory_order_relaxed)), 96);
  RECT envelope = body;
  InflateRect(&envelope, extent + headroomPx, extent + headroomPx);
  RECT clipped{};
  if (!IntersectRect(&clipped, &envelope, &desktop))
    return {desktop.left, desktop.top, desktop.left + 1, desktop.top + 1};
  const auto covers = [](const RECT& a, const RECT& b) {
    return a.left <= b.left && a.top <= b.top && a.right >= b.right && a.bottom >= b.bottom;
  };
  const RECT monitor = OwnerMonitorBounds(glass->owner, desktop);
  if (covers(clipped, monitor)) {
    RECT exact = body;
    InflateRect(&exact, extent, extent);
    RECT exactClipped{};
    if (!covers(exact, monitor) && IntersectRect(&exactClipped, &exact, &desktop)) clipped = exactClipped;
  }
  const auto sameExtent = [](LONG have, LONG now, LONG unclipped, bool atEdge) {
    return have == now || (atEdge && have <= unclipped);
  };
  if (existing && !covers(*existing, monitor) &&
      sameExtent(existing->right - existing->left, clipped.right - clipped.left, envelope.right - envelope.left,
                 existing->left == desktop.left || existing->right == desktop.right) &&
      sameExtent(existing->bottom - existing->top, clipped.bottom - clipped.top, envelope.bottom - envelope.top,
                 existing->top == desktop.top || existing->bottom == desktop.bottom)) {
    InflateRect(&body, extent, extent);
    RECT visible{};
    if (IntersectRect(&visible, &body, &desktop) && covers(*existing, visible)) return *existing;
  }
  return clipped;
}

bool DrawLens(GlassInstance* glass, ID3D11DeviceContext* context, const OutputCapture& output,
              ID3D11Buffer* constantBuffer, int surfaceLeft, int surfaceTop,
              int surfaceWidth, int surfaceHeight, const RECT& sampleBounds,
              const GlassOverlay* disc = nullptr) {
  if (!output.desktopView) return true;
  const float dpi = static_cast<float>(glass->effectiveDpi.load(std::memory_order_relaxed)) / 96.0f;
  const bool precise = glass->lensPrecise.load(std::memory_order_relaxed);
  const float baseX = precise ? glass->lensXf.load(std::memory_order_relaxed) : static_cast<float>(glass->lensX.load(std::memory_order_relaxed));
  const float baseY = precise ? glass->lensYf.load(std::memory_order_relaxed) : static_cast<float>(glass->lensY.load(std::memory_order_relaxed));
  const float lensX = baseX + (disc ? disc->x * dpi : 0);
  const float lensY = baseY + (disc ? disc->y * dpi : 0);
  const float lensWidth = disc ? disc->width * dpi : precise ? glass->lensWidthf.load(std::memory_order_relaxed)
      : static_cast<float>((std::max)(1, glass->lensWidth.load(std::memory_order_relaxed)));
  const float lensHeight = disc ? disc->height * dpi : precise ? glass->lensHeightf.load(std::memory_order_relaxed)
      : static_cast<float>((std::max)(1, glass->lensHeight.load(std::memory_order_relaxed)));
  const int padding = !disc && HasWideSurface(glass) ? (std::max)(34, SurfaceExtent(glass)) : 34;
  RECT scissor = {
    (std::max)(static_cast<int>(output.bounds.left), static_cast<int>(std::floor(lensX)) - padding) - surfaceLeft,
    (std::max)(static_cast<int>(output.bounds.top), static_cast<int>(std::floor(lensY)) - padding) - surfaceTop,
    (std::min)(static_cast<int>(output.bounds.right), static_cast<int>(std::ceil(lensX + lensWidth)) + padding) - surfaceLeft,
    (std::min)(static_cast<int>(output.bounds.bottom), static_cast<int>(std::ceil(lensY + lensHeight)) + padding) - surfaceTop,
  };
  if (scissor.left >= scissor.right || scissor.top >= scissor.bottom) return true;
  GlassConstants values = {};
  values.surfaceOrigin[0] = static_cast<float>(surfaceLeft);
  values.surfaceOrigin[1] = static_cast<float>(surfaceTop);
  values.surfaceSize[0] = static_cast<float>(surfaceWidth);
  values.surfaceSize[1] = static_cast<float>(surfaceHeight);
  values.outputOrigin[0] = static_cast<float>(output.bounds.left);
  values.outputOrigin[1] = static_cast<float>(output.bounds.top);
  values.outputSize[0] = static_cast<float>(output.bounds.right - output.bounds.left);
  values.outputSize[1] = static_cast<float>(output.bounds.bottom - output.bounds.top);
  values.lensOrigin[0] = static_cast<float>(lensX);
  values.lensOrigin[1] = static_cast<float>(lensY);
  values.lensSize[0] = static_cast<float>(lensWidth);
  values.lensSize[1] = static_cast<float>(lensHeight);
  values.effect[0] = 0.69f;
  values.effect[1] = 0.18f;
  values.effect[2] = disc && disc->radius >= 0 ? -(std::max)(0.001f, disc->radius * dpi) : 1.10f;
  if (!disc && glass->frosted) {
    values.effect[0] = glass->panelSurface ? 0.69f : -1.0f;
    const float radius = glass->cornerRadius.load(std::memory_order_relaxed);
    values.effect[2] = -(radius > 0 ? radius : 22.0f) * dpi;
  }
  values.effect[3] = dpi;
  values.sampleBoundsMin[0] = static_cast<float>(sampleBounds.left);
  values.sampleBoundsMin[1] = static_cast<float>(sampleBounds.top);
  values.sampleBoundsMax[0] = static_cast<float>(sampleBounds.right - 1);
  values.sampleBoundsMax[1] = static_cast<float>(sampleBounds.bottom - 1);
  if (!disc && !glass->frosted) {
    const auto& state = glass->interaction;
    values.interaction[0] = state.pressure.value;
    values.interaction[1] = state.x.value;
    values.interaction[2] = state.y.value;
    values.interaction[3] = state.light;
    values.motion[0] = state.motionX.value;
    values.motion[1] = state.motionY.value;
    values.motion[2] = state.lightX.value;
    values.motion[3] = state.lightY.value;
    values.readability[0] = glass->readabilityEnabled ? 1.0f : 0.0f;
    values.readability[1] = glass->lightForeground ? 1.0f : 0.0f;
  }
  if (glass->frosted && !glass->panelSurface) {
    const auto frost = StudioSettings(glass);
    values.motion[0] = frost.frostTint / 100.0f;
    values.motion[1] = frost.frostBlur / 100.0f;
    values.motion[2] = frost.frostBrightness / 100.0f;
    values.motion[3] = 1.0f;
  }
  values.optical[0] = disc ? 0 : glass->innerRadius.load(std::memory_order_relaxed) * dpi;
  const auto requestedProfile = glass->opticalProfile.load(std::memory_order_relaxed);
  const auto profile = requestedProfile == 6 && (disc || glass->frosted) ? 1u : requestedProfile;
  values.optical[1] = profile == 5 ? -(1.f + glass->islandShape.load(std::memory_order_relaxed))
                                   : static_cast<float>(profile);
  values.optical[2] = profile == 5 || profile == 6 ? 1.f
      : values.optical[1] > 2.5f ? 0.55f : values.optical[1] > 1.5f ? 0.92f : values.optical[1] > 0.5f ? 1.0f : 0.0f;
  values.optical[3] = glass->cornerRadius.load(std::memory_order_relaxed) * dpi;
  if (!disc && UsesStudioShader(glass)) {
    const float radius = lume_studio_shape::LensRadius(lensWidth, lensHeight,
        glass->cornerRadius.load(std::memory_order_relaxed), dpi);
    if (profile == 5 || values.optical[0] > 0) {
      values.studio.contourInfo[1] = radius;
    } else {
      const float key[4] = {lensWidth, lensHeight, radius, dpi};
      if (std::memcmp(key, glass->studioShapeKey, sizeof(key)) != 0) {
        glass->studioShape = lume_studio_shape::BuildShaderConstants(lensWidth, lensHeight, radius, dpi);
        std::memcpy(glass->studioShapeKey, key, sizeof(key));
      }
      values.studio = glass->studioShape;
    }
    values.controls = lume_studio_shape::BuildControlConstants(StudioSettings(glass));
    if (!HasWideSurface(glass)) values.controls.blur[2] = values.controls.blur[3] = 0;
  }
  D3D11_MAPPED_SUBRESOURCE mapped = {};
  if (FAILED(context->Map(constantBuffer, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) return false;
  std::memcpy(mapped.pData, &values, sizeof(values));
  context->Unmap(constantBuffer, 0);
  context->RSSetScissorRects(1, &scissor);
  context->PSSetShaderResources(0, 1, output.desktopView.GetAddressOf());
  context->Draw(3, 0);
  ID3D11ShaderResourceView* empty = nullptr;
  context->PSSetShaderResources(0, 1, &empty);
  return true;
}

uint32_t SampleTexturePixel(ID3D11Device* device, ID3D11DeviceContext* context,
                            ID3D11Texture2D* source, int x, int y) {
  if (!device || !context || !source || x < 0 || y < 0) return 0;
  D3D11_TEXTURE2D_DESC sourceDesc{};
  source->GetDesc(&sourceDesc);
  if (static_cast<UINT>(x) >= sourceDesc.Width || static_cast<UINT>(y) >= sourceDesc.Height ||
      sourceDesc.Format != DXGI_FORMAT_B8G8R8A8_UNORM) return 0;
  D3D11_TEXTURE2D_DESC stagingDesc = {};
  stagingDesc.Width = stagingDesc.Height = stagingDesc.ArraySize = stagingDesc.MipLevels = 1;
  stagingDesc.Format = sourceDesc.Format;
  stagingDesc.SampleDesc.Count = 1;
  stagingDesc.Usage = D3D11_USAGE_STAGING;
  stagingDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  ComPtr<ID3D11Texture2D> staging;
  if (FAILED(device->CreateTexture2D(&stagingDesc, nullptr, staging.GetAddressOf()))) return 0;
  const D3D11_BOX region = {static_cast<UINT>(x), static_cast<UINT>(y), 0,
      static_cast<UINT>(x + 1), static_cast<UINT>(y + 1), 1};
  context->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0, source, 0, &region);
  D3D11_MAPPED_SUBRESOURCE mapped{};
  if (FAILED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped))) return 0;
  const auto* pixel = static_cast<const uint8_t*>(mapped.pData);
  const uint32_t color = static_cast<uint32_t>(pixel[2]) << 16 |
      static_cast<uint32_t>(pixel[1]) << 8 | pixel[0] |
      static_cast<uint32_t>(pixel[3]) << 24;
  context->Unmap(staging.Get(), 0);
  return color;
}

struct GlassCanvas {
  HWND window = nullptr;
  ComPtr<IDXGISwapChain3> swapChain;
  ComPtr<IDCompositionTarget> target;
  ComPtr<IDCompositionVisual> visual;
  ComPtr<IDCompositionEffectGroup> opacityEffect;
  winrt::handle latency;
  int width = 0, height = 0;
  ComPtr<ID3D11Texture2D> backbuffer, feedTexture;
  ComPtr<ID3D11RenderTargetView> renderTarget;
  ComPtr<ID3D11ShaderResourceView> feedView;
  bool fixedOrigin = false;
  bool clickThrough = false;

  void SetClickThrough(bool enabled) {
    if (clickThrough == enabled) return;
    const LONG_PTR style = GetWindowLongPtrW(window, GWL_EXSTYLE);
    SetWindowLongPtrW(window, GWL_EXSTYLE, enabled ? style | WS_EX_LAYERED : style & ~static_cast<LONG_PTR>(WS_EX_LAYERED));
    if (enabled) SetLayeredWindowAttributes(window, 0, 255, LWA_ALPHA);
    clickThrough = enabled;
  }

  ~GlassCanvas() {
    if (window) {
      g_glassCaptureRegistry.UnregisterSurface(window);
      DestroyWindow(window);
    }
  }

  bool Place(const RECT& bounds) const {
    return SetWindowPos(window, nullptr, bounds.left, bounds.top, bounds.right - bounds.left,
        bounds.bottom - bounds.top, SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOOWNERZORDER) != FALSE;
  }
  void Register(HWND owner) const {
    SetPropW(window, lume::window_ids::GlassSurfaceOwnerProp, owner);
    g_glassCaptureRegistry.RegisterSurface(window, owner);
  }
  void Unregister() const {
    RemovePropW(window, lume::window_ids::GlassSurfaceOwnerProp);
    g_glassCaptureRegistry.UnregisterSurface(window);
  }

  HRESULT PrepareBuffers(ID3D11Device* device, int w, int h) {
    const bool resize = width != w || height != h;
    if (!resize && renderTarget && feedView) return S_OK;
    renderTarget.Reset();
    backbuffer.Reset();
    feedView.Reset();
    feedTexture.Reset();
    HRESULT hr = resize ? swapChain->ResizeBuffers(2, w, h, DXGI_FORMAT_UNKNOWN,
        DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT) : S_OK;
    if (SUCCEEDED(hr)) hr = swapChain->GetBuffer(0, IID_PPV_ARGS(backbuffer.GetAddressOf()));
    if (SUCCEEDED(hr)) hr = device->CreateRenderTargetView(backbuffer.Get(), nullptr, renderTarget.GetAddressOf());
    D3D11_TEXTURE2D_DESC description{};
    description.Width = w;
    description.Height = h;
    description.ArraySize = description.MipLevels = 1;
    description.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    description.SampleDesc.Count = 1;
    description.Usage = D3D11_USAGE_DEFAULT;
    description.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    if (SUCCEEDED(hr)) hr = device->CreateTexture2D(&description, nullptr, feedTexture.GetAddressOf());
    if (SUCCEEDED(hr)) hr = device->CreateShaderResourceView(feedTexture.Get(), nullptr, feedView.GetAddressOf());
    if (SUCCEEDED(hr)) { width = w; height = h; }
    return hr;
  }

  HRESULT Initialize(GlassInstance* glass, const RECT& bounds, IDXGIFactory2* factory,
                     ID3D11Device* device, IDCompositionDevice* composition, int w, int h) {
    const bool topmost = (GetWindowLongPtrW(glass->owner, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
    window = CreateWindowExW(WS_EX_NOREDIRECTIONBITMAP | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT |
        WS_EX_TOOLWINDOW | (topmost ? WS_EX_TOPMOST : 0), lume::window_ids::GlassSurfaceClass,
        L"Lume Liquid Glass", WS_POPUP, bounds.left, bounds.top, bounds.right - bounds.left,
        bounds.bottom - bounds.top, nullptr, nullptr, MaterialModule(), glass);
    if (!window) return E_FAIL;
    // Newly created top-level popups start at the top of the non-topmost Z-order
    // (above the manager window). Anchor below the owner immediately so it can
    // never be observed above its ceiling before its first frame or handoff.
    SetWindowPos(window, SurfaceInsertAfter(glass->owner, window), 0, 0, 0, 0,
                 SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOSIZE | SWP_NOOWNERZORDER);
    if (!SetPropW(window, L"NonRudeHWND", reinterpret_cast<HANDLE>(TRUE)) ||
        !lume::platform::windows::PublishRegion(window, CreateRectRgn(0, 0, 0, 0))) return E_FAIL;
    lume::platform::windows::desktop_peek::SyncFromOwner(window, glass->owner);
    SetWindowDisplayAffinity(window, WDA_NONE);
    DXGI_SWAP_CHAIN_DESC1 description{};
    description.Width = w;
    description.Height = h;
    description.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    description.SampleDesc.Count = 1;
    description.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    description.BufferCount = 2;
    description.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    description.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
    description.Scaling = DXGI_SCALING_STRETCH;
    description.Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
    ComPtr<IDXGISwapChain1> chain;
    HRESULT hr = factory->CreateSwapChainForComposition(device, &description, nullptr, chain.GetAddressOf());
    if (SUCCEEDED(hr)) hr = chain.As(&swapChain);
    if (SUCCEEDED(hr)) hr = swapChain->SetMaximumFrameLatency(1);
    if (SUCCEEDED(hr)) hr = composition->CreateTargetForHwnd(window, TRUE, target.GetAddressOf());
    if (SUCCEEDED(hr)) hr = composition->CreateVisual(visual.GetAddressOf());
    if (SUCCEEDED(hr)) hr = composition->CreateEffectGroup(opacityEffect.GetAddressOf());
    if (SUCCEEDED(hr)) hr = visual->SetContent(swapChain.Get());
    if (SUCCEEDED(hr)) hr = target->SetRoot(visual.Get());
    if (FAILED(hr)) return hr;
    const HANDLE event = swapChain->GetFrameLatencyWaitableObject();
    if (!event || event == INVALID_HANDLE_VALUE) return E_FAIL;
    latency.attach(event);
    width = w;
    height = h;
    return PrepareBuffers(device, w, h);
  }
};

std::mutex g_apartmentMutex;
unsigned g_apartmentUsers = 0;
struct MaterialApartment {
  MaterialApartment() {
    std::lock_guard<std::mutex> lock(g_apartmentMutex);
    winrt::init_apartment(winrt::apartment_type::multi_threaded);
    ++g_apartmentUsers;
  }
  ~MaterialApartment() {
    std::lock_guard<std::mutex> lock(g_apartmentMutex);
    if (--g_apartmentUsers == 0) winrt::clear_factory_cache();
    winrt::uninit_apartment();
  }
};
}  // namespace

bool InitializeCaptureCleanupApartment() noexcept {
  try {
    static thread_local auto* apartment = new MaterialApartment;
    (void)apartment;
    return true;
  } catch (...) { return false; }
}

namespace {

void RetireInstanceSurface(GlassInstance* glass) {
  glass->surface = nullptr;
  glass->activeCanvas.reset();
  glass->standbyCanvas.reset();
  glass->dwmPopup.reset();
  glass->scene.reset();
  glass->contentView.Reset();
  glass->contentTexture.Reset();
  glass->contentConstants.Reset();
  glass->contentTextureWidth = 0;
  glass->contentTextureHeight = 0;
  glass->contentUploaded = ~0u;
  glass->bufferWidth = 0;
  glass->bufferHeight = 0;
  glass->surfaceCanvas = {};
  glass->previousRegion = {};
  glass->previousScreenRegion = {};
  glass->publishedRegion = {};
  glass->previousInnerRadius = -1.f;
  glass->presentedOpacity = -1.f;
  glass->presentedFrames = 0;
  glass->keepCanvasOrigin = false;
  glass->keepMovedLensOrigin = false;
  glass->regionExact = false;
  glass->frameReady = false;
  glass->wasVisible = false;
  glass->scenePixels = 0;
  glass->surfacePixels = 0;
  glass->instanceScenePixels = 0;
  glass->sources = 0;
  glass->readySources = 0;
  glass->desktopIconSources = 0;
  glass->desktopIconReady = 0;
}

class GlassScheduler {
 public:
  std::shared_ptr<lume_glass::WakeSignal> Wake() const { return wake_; }

  void EnqueueAttach(const std::shared_ptr<GlassInstance>& instance) {
    std::thread joinPrevious;
    {
      std::lock_guard<std::mutex> lock(queueMutex_);
      pendingAttach_.push_back(instance);
      if (!running_) {
        if (thread_.joinable()) joinPrevious = std::move(thread_);
      }
    }
    if (joinPrevious.joinable()) joinPrevious.join();
    std::lock_guard<std::mutex> lock(queueMutex_);
    if (!running_) {
      running_ = true;
      g_renderThreads.store(1, std::memory_order_relaxed);
      try {
        thread_ = std::thread([this] { ThreadMain(); });
      } catch (...) {
        running_ = false;
        g_renderThreads.store(0, std::memory_order_relaxed);
        throw;
      }
    }
    wake_->Notify();
  }

  void EnqueueDetach(std::shared_ptr<GlassInstance> instance) {
    std::lock_guard<std::mutex> lock(queueMutex_);
    if (running_) {
      pendingDetach_.push_back(std::move(instance));
      wake_->Notify();
    }
  }

 private:
  struct SharedGpu {
    bool initialized = false;
    bool captureAllowed = false;
    bool captureUnsupportedPermanent = false;
    HRESULT initError = S_OK;
    int virtualLeft = 0, virtualTop = 0, virtualWidth = 1, virtualHeight = 1;
    ComPtr<IDXGIFactory1> factory;
    ComPtr<IDXGIFactory2> factory2;
    ComPtr<IDXGIAdapter> adapter;
    std::shared_ptr<GlassCaptureRegistry::Graphics> graphics;
    ComPtr<IDCompositionDevice> composition;
    ComPtr<ID3D11VertexShader> vertexShader;
    ComPtr<ID3D11PixelShader> liquidShader, frostedShader, studioShader, contentShader;
    ComPtr<ID3D11BlendState> overlayBlend;
    ComPtr<ID3D11Buffer> constantBuffer;
    ComPtr<ID3D11SamplerState> sampler;
    ComPtr<ID3D11RasterizerState> rasterizer;

    ComPtr<IDXGIFactory1> presentationFactory;
    ComPtr<IDXGIOutput> presentationOutput;
    lume_glass::DisplayTimingRefresh displayTiming;
    double refreshMs = 1000.0 / 60.0;
    int64_t vblankQpc = 0;
    std::chrono::steady_clock::time_point vblankAt{std::chrono::steady_clock::now()};
    LARGE_INTEGER qpcFrequency{};
    bool shcoreChecked = false;
    HMODULE shcoreModule = nullptr;
    GetDpiForMonitorFn getDpiForMonitor = nullptr;

    UINT EffectiveDpi(HWND owner) {
      if (!shcoreChecked) {
        shcoreChecked = true;
        shcoreModule = LoadLibraryExW(L"shcore.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (shcoreModule) {
          const auto proc = GetProcAddress(shcoreModule, "GetDpiForMonitor");
          static_assert(sizeof(getDpiForMonitor) == sizeof(proc));
          std::memcpy(&getDpiForMonitor, &proc, sizeof(getDpiForMonitor));
        }
      }
      return EffectiveOwnerDpi(owner, getDpiForMonitor);
    }

    void Reset() {
      if (shcoreModule) {
        FreeLibrary(shcoreModule);
        shcoreModule = nullptr;
      }
      getDpiForMonitor = nullptr;
      shcoreChecked = false;
      GlobalBackdrop().ResetGpu();
      presentationOutput.Reset();
      presentationFactory.Reset();
      constantBuffer.Reset();
      sampler.Reset();
      rasterizer.Reset();
      overlayBlend.Reset();
      contentShader.Reset();
      studioShader.Reset();
      frostedShader.Reset();
      liquidShader.Reset();
      vertexShader.Reset();
      composition.Reset();
      if (graphics) {
        g_glassCaptureRegistry.ReleaseGraphics();
        graphics.reset();
      }
      adapter.Reset();
      factory2.Reset();
      factory.Reset();
      initialized = false;
      captureAllowed = false;
      captureUnsupportedPermanent = false;
      initError = S_OK;
      vblankQpc = 0;
      g_sharedBackdropPixels.store(0, std::memory_order_relaxed);
    }

    bool EnsureInitialized() {
      const int vl = GetSystemMetrics(SM_XVIRTUALSCREEN);
      const int vt = GetSystemMetrics(SM_YVIRTUALSCREEN);
      const int vw = (std::max)(1, GetSystemMetrics(SM_CXVIRTUALSCREEN));
      const int vh = (std::max)(1, GetSystemMetrics(SM_CYVIRTUALSCREEN));
      if (initialized) {
        if (FAILED(graphics->device->GetDeviceRemovedReason()) ||
            vl != virtualLeft || vt != virtualTop || vw != virtualWidth || vh != virtualHeight) {
          Reset();
        } else {
          return true;
        }
      }
      if (captureUnsupportedPermanent) return false;
      virtualLeft = vl;
      virtualTop = vt;
      virtualWidth = vw;
      virtualHeight = vh;
      QueryPerformanceFrequency(&qpcFrequency);
      LogNative("InitializeAndRun");
      try {
        lume_glass::ResetMaterialCaptureAccess();
        lume_glass::RequireMaterialCaptureAccess(true);
        lume_glass::RequireCaptureBorderControl([] {
          return winrt::Windows::Foundation::Metadata::ApiInformation::IsPropertyPresent(
              L"Windows.Graphics.Capture.GraphicsCaptureSession", L"IsBorderRequired");
        }, [] { return static_cast<HRESULT>(winrt::to_hresult()); });
      } catch (const lume_glass::CaptureCompatibilityFailure& error) {
        LogNative("CaptureBorderControlUnavailable", error.error);
        initError = error.error;
        if (lume_glass::PersistentCaptureFailureDetails(error.error)) {
          lume::platform::windows::material_diagnostics::Write(
              "CaptureUnavailable", error.error,
              lume_glass::PersistentCaptureFailureDetails(error.error));
          captureUnsupportedPermanent = true;
        }
        return false;
      }
      try {
        if (!winrt::Windows::Graphics::Capture::GraphicsCaptureSession::IsSupported()) {
          LogNative("SceneInitialize", E_FAIL);
          initError = E_FAIL;
          return false;
        }
      } catch (const winrt::hresult_error& error) {
        lume_glass::StopOnPersistentCaptureFailure(error.code());
        LogNative("SceneInit", error.code());
        initError = error.code();
        if (lume_glass::PersistentCaptureFailureDetails(error.code())) {
          lume::platform::windows::material_diagnostics::Write(
              "CaptureUnavailable", error.code(),
              lume_glass::PersistentCaptureFailureDetails(error.code()));
          captureUnsupportedPermanent = true;
        }
        return false;
      }

      HRESULT hr = CreateDXGIFactory1(IID_PPV_ARGS(factory.GetAddressOf()));
      if (FAILED(hr)) { LogNative("CreateDXGIFactory1", hr); initError = hr; Reset(); return false; }
      hr = factory->EnumAdapters(0, adapter.GetAddressOf());
      if (FAILED(hr)) { LogNative("EnumAdapters", hr); initError = hr; Reset(); return false; }
      LogNative("FactoryAndAdapter");
      DXGI_ADAPTER_DESC adapterDescription{};
      if (SUCCEEDED(adapter->GetDesc(&adapterDescription))) {
        char details[128]{};
        std::snprintf(details, sizeof(details), "vendor=0x%04x device=0x%04x luid=%08lx:%08lx",
            adapterDescription.VendorId, adapterDescription.DeviceId,
            static_cast<unsigned long>(adapterDescription.AdapterLuid.HighPart),
            adapterDescription.AdapterLuid.LowPart);
        lume::platform::windows::material_diagnostics::Write("GraphicsAdapter", S_OK, details);
      }
      try {
        graphics = g_glassCaptureRegistry.AcquireGraphics(adapter.Get());
      } catch (const winrt::hresult_error& error) {
        LogNative("D3D11CreateDevice", error.code());
        initError = error.code();
        Reset();
        return false;
      }
      LogNative("D3D11CreateDevice");
      ComPtr<IDXGIDevice> dxgiDevice;
      hr = graphics->device.As(&dxgiDevice);
      if (SUCCEEDED(hr)) hr = factory.As(&factory2);
      if (FAILED(hr)) { LogNative("QueryDCompInterfaces", hr); initError = hr; Reset(); return false; }
      hr = DCompositionCreateDevice(dxgiDevice.Get(), IID_PPV_ARGS(composition.GetAddressOf()));
      if (FAILED(hr)) { LogNative("DCompInit", hr); initError = hr; Reset(); return false; }
      LogNative("DCompInit");

      namespace shaders = lume_material_bytecode;
      auto* device = graphics->device.Get();
      if (FAILED(graphics->VertexProgram(shaders::vertex, vertexShader.GetAddressOf())) ||
          FAILED(graphics->PixelProgram(graphics->Liquid, shaders::liquid, liquidShader.GetAddressOf())) ||
          FAILED(graphics->PixelProgram(graphics->Frosted, shaders::frosted, frostedShader.GetAddressOf())) ||
          FAILED(graphics->PixelProgram(graphics->Studio, shaders::liquidStudio, studioShader.GetAddressOf())) ||
          FAILED(graphics->PixelProgram(graphics->Content, shaders::contentBlit, contentShader.GetAddressOf()))) {
        LogNative("ShaderInit", E_FAIL);
        initError = E_FAIL;
        Reset();
        return false;
      }
      D3D11_BLEND_DESC blendDesc{};
      auto& b = blendDesc.RenderTarget[0];
      b.BlendEnable = TRUE;
      b.SrcBlend = b.SrcBlendAlpha = D3D11_BLEND_ONE;
      b.DestBlend = b.DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
      b.BlendOp = b.BlendOpAlpha = D3D11_BLEND_OP_ADD;
      b.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
      if (FAILED(device->CreateBlendState(&blendDesc, overlayBlend.GetAddressOf()))) {
        LogNative("ShaderInit", E_FAIL);
        initError = E_FAIL;
        Reset();
        return false;
      }
      LogNative("ShaderInit");

      D3D11_BUFFER_DESC constantDesc{};
      constantDesc.ByteWidth = sizeof(GlassConstants);
      constantDesc.Usage = D3D11_USAGE_DYNAMIC;
      constantDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
      constantDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
      D3D11_SAMPLER_DESC samplerDesc{};
      samplerDesc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
      samplerDesc.AddressU = samplerDesc.AddressV = samplerDesc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
      samplerDesc.MaxLOD = D3D11_FLOAT32_MAX;
      D3D11_RASTERIZER_DESC rasterDesc{};
      rasterDesc.FillMode = D3D11_FILL_SOLID;
      rasterDesc.CullMode = D3D11_CULL_NONE;
      rasterDesc.ScissorEnable = TRUE;
      rasterDesc.DepthClipEnable = TRUE;
      if (FAILED(device->CreateBuffer(&constantDesc, nullptr, constantBuffer.GetAddressOf())) ||
          FAILED(device->CreateSamplerState(&samplerDesc, sampler.GetAddressOf())) ||
          FAILED(device->CreateRasterizerState(&rasterDesc, rasterizer.GetAddressOf()))) {
        LogNative("PipelineResources", E_FAIL);
        initError = E_FAIL;
        Reset();
        return false;
      }
      LogNative("ResourceInit");
      presentationFactory = factory;
      initialized = true;
      captureAllowed = true;
      initError = S_OK;
      return true;
    }

    void UpdateDisplayTiming(HWND referenceWindow, uint64_t displayGeneration) {
      if (!referenceWindow || !IsWindow(referenceWindow)) return;
      const HMONITOR monitor = MonitorFromWindow(referenceWindow, MONITOR_DEFAULTTONEAREST);
      const auto monitorKey = reinterpret_cast<std::uintptr_t>(monitor);
      const auto timingNow = GetTickCount64();
      if (!displayTiming.Due(monitorKey, displayGeneration, timingNow)) return;
      const bool rebind = !presentationOutput || displayTiming.NeedsRebind(
          monitorKey, displayGeneration, presentationFactory && presentationFactory->IsCurrent());
      HRESULT result = S_OK;
      if (rebind) {
        vblankQpc = 0;
        result = ResolvePresentationOutput(monitor, presentationFactory, presentationOutput);
      }
      DXGI_OUTPUT_DESC description{};
      if (SUCCEEDED(result))
        result = presentationOutput ? presentationOutput->GetDesc(&description) : DXGI_ERROR_NOT_FOUND;
      if (SUCCEEDED(result) && (!description.AttachedToDesktop || description.Monitor != monitor))
        result = DXGI_ERROR_NOT_FOUND;
      if (SUCCEEDED(result)) {
        DEVMODEW mode{};
        mode.dmSize = sizeof(mode);
        const double period = EnumDisplaySettingsW(description.DeviceName, ENUM_CURRENT_SETTINGS, &mode) &&
            mode.dmDisplayFrequency > 1 ? 1000.0 / mode.dmDisplayFrequency : 1000.0 / 60.0;
        const bool changed = std::abs(period - refreshMs) > .0001;
        if (changed) { refreshMs = period; vblankQpc = 0; }
        if (rebind || changed) {
          char detail[128]{};
          std::snprintf(detail, sizeof(detail), "generation=%llu refreshHz=%.2f rebind=%u",
              static_cast<unsigned long long>(displayGeneration), 1000.0 / refreshMs, rebind ? 1u : 0u);
          lume::platform::windows::material_diagnostics::Write("DisplayTimingReady", S_OK, detail);
        }
      } else {
        presentationOutput.Reset();
        presentationFactory.Reset();
        vblankQpc = 0;
        LogNative("DisplayTimingResolve", result);
      }
      displayTiming.Checked(monitorKey, displayGeneration, timingNow, SUCCEEDED(result));
    }
  };

  void DrainQueues(std::vector<std::shared_ptr<GlassInstance>>& active) {
    std::vector<std::shared_ptr<GlassInstance>> toAttach;
    std::vector<std::shared_ptr<GlassInstance>> toDetach;
    {
      std::lock_guard<std::mutex> lock(queueMutex_);
      toAttach.swap(pendingAttach_);
      toDetach.swap(pendingDetach_);
    }
    for (auto& g : toAttach) {
      if (!g->stop) {
        g->hiddenWarmupUntil = GetTickCount64() + 2000;
        active.push_back(std::move(g));
      }
    }
    for (auto& g : toDetach) {
      RetireInstanceSurface(g.get());
      active.erase(std::remove(active.begin(), active.end(), g), active.end());
    }
  }

  void StepDwmPopup(GlassInstance* glass) {
    glass->usingDwmPopup = true;
    const bool suppressed = GetPropW(glass->owner, lume::window_ids::LayerSuppressedProp) != nullptr;
    const bool occluded = GetPropW(glass->owner, lume::window_ids::ContentOccludedProp) != nullptr;
    const bool ownerVisible = IsWindowVisible(glass->owner) && !IsIconic(glass->owner) && !suppressed;
    if (glass->phase == GlassInstance::Phase::Dormant) {
      if (!ownerVisible || occluded) return;
      glass->phase = GlassInstance::Phase::Active;
    }
    if (ownerVisible) {
      glass->wasVisible = true;
      glass->phase = GlassInstance::Phase::Active;
    }
    if (suppressed || (glass->wasVisible && !ownerVisible) || occluded) {
      if (glass->dwmPopup || glass->frameReady || glass->initialized || glass->wasVisible) {
        RetireInstanceSurface(glass);
        glass->phase = GlassInstance::Phase::Dormant;
        NotifyStatus(glass);
      }
      return;
    }

    RefreshLiveLens(glass);
    const RECT bounds{glass->lensX.load(), glass->lensY.load(),
                      glass->lensX.load() + glass->lensWidth.load(),
                      glass->lensY.load() + glass->lensHeight.load()};
    if (!glass->dwmPopup) {
      glass->dwmPopup = std::make_unique<lume_glass::DwmPopupSurface>();
      if (!glass->dwmPopup->EnsureCreated(MaterialModule(), glass->owner, bounds,
                                          glass->lightForeground.load(), glass, DwmPopupWindowProc)) {
        glass->dwmPopup.reset();
        glass->lastError = E_FAIL;
        SignalInitialization(glass, false);
        glass->phase = GlassInstance::Phase::Cooldown;
        glass->cooldownUntil = GetTickCount64() + 2000;
        return;
      }
      glass->surface = glass->dwmPopup->Window();
      SignalInitialization(glass, true);
    }

    const unsigned rev = glass->revision.load();
    if (glass->presentedFrames >= 2 && rev == glass->renderedRevision &&
        glass->phase == GlassInstance::Phase::Active && !ownerVisible) {
      return;
    }
    const HWND anchor = SurfaceInsertAfter(glass->owner, glass->surface);
    glass->dwmPopup->Update(glass->owner, bounds, glass->cornerRadius.load(),
                            glass->lightForeground.load(), ownerVisible, anchor);
    glass->renderedRevision = rev;
    ++glass->presentedFrames;
    ++glass->frames;
    glass->frameReady = true;
    glass->phase = GlassInstance::Phase::Active;
    NotifyStatus(glass);
  }

  void ThreadMain() {
    MaterialApartment apartment;
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    lume_glass::WindowEvents windowEvents(wake_);
    SharedGpu gpu;
    std::vector<std::shared_ptr<GlassInstance>> active;
    const bool frameTiming = GetEnvironmentVariableA("LUME_GLASS_TIMING", nullptr, 0) > 0;
    ULONGLONG gpuRetryAt = 0;

    for (;;) {
      DrainQueues(active);

      if (active.empty()) {
        gpu.Reset();
        bool shouldExit = false;
        {
          std::lock_guard<std::mutex> lock(queueMutex_);
          if (pendingAttach_.empty() && pendingDetach_.empty()) {
            running_ = false;
            g_renderThreads.store(0, std::memory_order_relaxed);
            shouldExit = true;
          }
        }
        if (shouldExit) break;
        continue;
      }

      MSG msg{};
      while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
      }

      bool needD3D = false;
      bool anyAnimating = false;
      bool anyNeedGpuCommit = false;
      HWND timingReferenceOwner = nullptr;
      uint64_t maxDisplayGen = g_globalDisplayGeneration.load();

      std::vector<GlassInstance*> destroyedOwners;
      for (auto it = active.begin(); it != active.end();) {
        GlassInstance* g = it->get();
        if (g->stop || !IsWindow(g->owner)) {
          const bool ownerGone = !IsWindow(g->owner);
          g->stop = true;
          RetireInstanceSurface(g);
          {
            std::lock_guard<std::mutex> contentLock(g->contentMutex);
            g->contentPixels.clear();
            g->contentPixels.shrink_to_fit();
            g->timeline.clear();
            g->islandShapeTimeline.clear();
          }
          if (ownerGone) destroyedOwners.push_back(g);
          it = active.erase(it);
          continue;
        }
        if (WantsDwmPopup(g)) {
          StepDwmPopup(g);
          ++it;
          continue;
        }
        g->usingDwmPopup = false;
        needD3D = true;
        maxDisplayGen = (std::max)(maxDisplayGen, g->displayGeneration.load());
        if (!timingReferenceOwner && IsWindowVisible(g->owner)) timingReferenceOwner = g->owner;
        ++it;
      }
      if (!destroyedOwners.empty()) {
        std::lock_guard<std::mutex> lock(g_mutex);
        for (auto it = g_glasses.begin(); it != g_glasses.end();) {
          if (std::find(destroyedOwners.begin(), destroyedOwners.end(), it->second.get()) != destroyedOwners.end()) {
            it = g_glasses.erase(it);
          } else {
            ++it;
          }
        }
      }
      if (active.empty()) continue;
      if (!timingReferenceOwner) {
        for (const auto& sp : active) {
          if (!sp->stop && !WantsDwmPopup(sp.get()) && IsWindow(sp->owner)) {
            timingReferenceOwner = sp->owner;
            break;
          }
        }
      }

      if (needD3D) {
        const ULONGLONG now = GetTickCount64();
        if (!gpu.initialized && now >= gpuRetryAt) {
          if (!gpu.EnsureInitialized()) {
            gpuRetryAt = now + 2000;
            for (const auto& sp : active) {
              GlassInstance* g = sp.get();
              if (g->stop || WantsDwmPopup(g)) continue;
              g->lastError = gpu.initError;
              SignalInitialization(g, false);
              RetireInstanceSurface(g);
            }
          }
        }

        if (gpu.initialized) {
          const HRESULT deviceState = gpu.graphics->device->GetDeviceRemovedReason();
          if (FAILED(deviceState)) {
            for (const auto& sp : active) {
              if (!WantsDwmPopup(sp.get())) {
                sp->lastError = deviceState;
                sp->failed = true;
                RetireInstanceSurface(sp.get());
                NotifyStatus(sp.get());
              }
            }
            gpu.Reset();
            gpuRetryAt = GetTickCount64() + 2000;
          }
        }

        if (gpu.initialized) {
          if (timingReferenceOwner) gpu.UpdateDisplayTiming(timingReferenceOwner, maxDisplayGen);

          const RECT desktopBounds{gpu.virtualLeft, gpu.virtualTop,
                                   gpu.virtualLeft + gpu.virtualWidth,
                                   gpu.virtualTop + gpu.virtualHeight};

          struct PendingHandoff {
            GlassInstance* glass;
            RECT feedBounds;
            ID3D11ShaderResourceView* feedView;
            RECT nextCanvas;
          };
          std::vector<PendingHandoff> handoffs;

          for (const auto& sp : active) {
            GlassInstance* glass = sp.get();
            if (glass->stop || WantsDwmPopup(glass)) continue;

            lume_glass::RequireMaterialCaptureAccess();
            ++glass->sceneChecks;

            const bool suppressed = GetPropW(glass->owner, lume::window_ids::LayerSuppressedProp) != nullptr;
            const bool occluded = GetPropW(glass->owner, lume::window_ids::ContentOccludedProp) != nullptr;
            const bool ownerVisible = IsWindowVisible(glass->owner) && !IsIconic(glass->owner) && !suppressed;
            if (glass->phase == GlassInstance::Phase::Dormant) {
              if (!ownerVisible || occluded) {
                glass->interactionTime = std::chrono::steady_clock::now();
                continue;
              }
              glass->phase = GlassInstance::Phase::Active;
            }
            if (ownerVisible) {
              glass->wasVisible = true;
              glass->phase = GlassInstance::Phase::Active;
            }

            if (suppressed || (glass->wasVisible && !ownerVisible)) {
              if (glass->activeCanvas || glass->frameReady || glass->initialized || glass->wasVisible) {
                RetireInstanceSurface(glass);
                glass->phase = GlassInstance::Phase::Dormant;
                NotifyStatus(glass);
              }
              continue;
            }
            if (occluded) {
              glass->interactionTime = std::chrono::steady_clock::now();
              continue;
            }

            if (!ownerVisible && glass->presentedFrames >= 2 &&
                (glass->frameReady || GetTickCount64() >= glass->hiddenWarmupUntil) &&
                glass->revision.load() == glass->renderedRevision) {
              glass->interactionTime = std::chrono::steady_clock::now();
              continue;
            }

            // Timeline evaluation.
            glass->timelineActive = false;
            {
              std::lock_guard<std::mutex> lock(glass->contentMutex);
              if (!glass->timeline.empty() && glass->timelineStep > 0) {
                LARGE_INTEGER nowQpc{};
                QueryPerformanceCounter(&nowQpc);
                const double ticksPerMs = static_cast<double>(gpu.qpcFrequency.QuadPart) / 1000.0;
                double display = static_cast<double>(nowQpc.QuadPart);
                if (gpu.vblankQpc) {
                  const double period = gpu.refreshMs * ticksPerMs;
                  const double since = display - static_cast<double>(gpu.vblankQpc);
                  display = static_cast<double>(gpu.vblankQpc) + period * (std::max)(1.0, std::ceil(since / period));
                }
                const double t = (display - static_cast<double>(glass->timelineStart)) / ticksPerMs / glass->timelineStep;
                const size_t last = glass->timeline.size() - 1;
                const double clamped = (std::max)(0.0, (std::min)(static_cast<double>(last), t));
                const size_t index = static_cast<size_t>(clamped);
                const auto& a = glass->timeline[index];
                const auto& b = glass->timeline[(std::min)(last, index + 1)];
                const float f = static_cast<float>(clamped - static_cast<double>(index));
                const auto mix = [f](float x, float y) { return x + (y - x) * f; };
                glass->lensOverride = true;
                glass->lensRect[0] = mix(a.lensX, b.lensX);
                glass->lensRect[1] = mix(a.lensY, b.lensY);
                glass->lensRect[2] = mix(a.lensWidth, b.lensWidth);
                glass->lensRect[3] = mix(a.lensHeight, b.lensHeight);
                glass->contentRect[0] = mix(a.contentX, b.contentX);
                glass->contentRect[1] = mix(a.contentY, b.contentY);
                glass->contentRect[2] = mix(a.contentWidth, b.contentWidth);
                glass->contentRect[3] = mix(a.contentHeight, b.contentHeight);
                glass->opacity = mix(a.opacity, b.opacity);
                glass->contentOpacity = mix(a.contentOpacity, b.contentOpacity);
                glass->cornerRadius = mix(a.cornerRadius, b.cornerRadius);
                if (glass->islandShapeTimeline.size() == glass->timeline.size()) {
                  glass->islandShape = mix(glass->islandShapeTimeline[index],
                                           glass->islandShapeTimeline[(std::min)(last, index + 1)]);
                }
                {
                  std::lock_guard<std::mutex> panelsLock(glass->discsMutex);
                  glass->panels.clear();
                  for (uint32_t i = 0; i < a.panelCount && i < b.panelCount; ++i) {
                    const auto& p = a.panels[i];
                    const auto& q = b.panels[i];
                    glass->panels.push_back({mix(p.x, q.x), mix(p.y, q.y), mix(p.width, q.width),
                        mix(p.height, q.height), p.radius < 0 ? p.radius : mix(p.radius, q.radius)});
                  }
                }
                glass->timelineActive = t <= static_cast<double>(last) + 1.0 / glass->timelineStep * gpu.refreshMs + 1;
              }
            }
            if (glass->timelineActive) {
              glass->motionUntil = GetTickCount64() + 120;
              glass->interactionDirty = true;
            }

            glass->effectiveDpi.store(gpu.EffectiveDpi(glass->owner), std::memory_order_relaxed);
            RefreshLiveLens(glass);
            int surfaceExtent = SurfaceExtent(glass);
            const auto bufferSize = [&surfaceExtent](int lens, int canvas = 0) {
              return (((std::max)(lens + 2 * surfaceExtent, canvas) + 63) / 64) * 64;
            };
            const RECT dockStage = DockFrostedStage(glass);
            const bool dockFixed = !IsRectEmpty(&dockStage);

            if (!glass->activeCanvas) {
              glass->surfaceCanvas = SurfaceCanvasBounds(glass, desktopBounds, dockStage);
              glass->keepCanvasOrigin = dockFixed;
              glass->bufferWidth = dockFixed
                  ? bufferSize(0, glass->surfaceCanvas.right - glass->surfaceCanvas.left)
                  : bufferSize(glass->lensWidth);
              glass->bufferHeight = dockFixed
                  ? bufferSize(0, glass->surfaceCanvas.bottom - glass->surfaceCanvas.top)
                  : bufferSize(glass->lensHeight);
              glass->activeCanvas = std::make_unique<GlassCanvas>();
              const HRESULT hr = glass->activeCanvas->Initialize(
                  glass, glass->surfaceCanvas, gpu.factory2.Get(), gpu.graphics->device.Get(),
                  gpu.composition.Get(), glass->bufferWidth, glass->bufferHeight);
              if (FAILED(hr)) {
                glass->lastError = hr;
                SignalInitialization(glass, false);
                RetireInstanceSurface(glass);
                continue;
              }
              glass->activeCanvas->Register(glass->owner);
              glass->surface = glass->activeCanvas->window;
              anyNeedGpuCommit = true;
              SignalInitialization(glass, true);
              glass->hiddenWarmupUntil = GetTickCount64() + 2000;
            }

            const int stageWidth = glass->stageWidth.load(std::memory_order_relaxed);
            const float innerRadius = glass->innerRadius.load(std::memory_order_relaxed);
            const RECT currentRegion = {
                glass->lensX - gpu.virtualLeft - surfaceExtent,
                glass->lensY - gpu.virtualTop - surfaceExtent,
                glass->lensX + glass->lensWidth - gpu.virtualLeft + surfaceExtent,
                glass->lensY + glass->lensHeight - gpu.virtualTop + surfaceExtent};
            const bool translated = !IsRectEmpty(&glass->previousScreenRegion) &&
                (currentRegion.left != glass->previousScreenRegion.left ||
                 currentRegion.top != glass->previousScreenRegion.top);
            glass->keepMovedLensOrigin = stageWidth == 0 && innerRadius <= 0 &&
                (glass->keepMovedLensOrigin || translated);
            glass->keepCanvasOrigin = dockFixed || glass->keepMovedLensOrigin;
            const RECT nextCanvas = SurfaceCanvasBounds(
                glass, desktopBounds, dockStage,
                glass->keepCanvasOrigin ? &glass->surfaceCanvas : nullptr);
            const int canvasWidth = glass->keepCanvasOrigin ? nextCanvas.right - nextCanvas.left : 0;
            const int canvasHeight = glass->keepCanvasOrigin ? nextCanvas.bottom - nextCanvas.top : 0;
            const bool boundsChanged = !EqualRect(&glass->surfaceCanvas, &nextCanvas);
            const bool replacingCanvas = glass->keepCanvasOrigin &&
                (boundsChanged || !glass->activeCanvas->fixedOrigin) &&
                IsWindowVisible(glass->activeCanvas->window);

            GlassCanvas* frameCanvas = glass->activeCanvas.get();
            if (replacingCanvas) {
              if (!glass->standbyCanvas) {
                glass->standbyCanvas = std::make_unique<GlassCanvas>();
                const HRESULT hr = glass->standbyCanvas->Initialize(
                    glass, nextCanvas, gpu.factory2.Get(), gpu.graphics->device.Get(), gpu.composition.Get(),
                    bufferSize(dockFixed ? 0 : glass->lensWidth.load(), canvasWidth),
                    bufferSize(dockFixed ? 0 : glass->lensHeight.load(), canvasHeight));
                if (FAILED(hr)) {
                  glass->lastError = hr;
                  RetireInstanceSurface(glass);
                  continue;
                }
              } else if (!glass->standbyCanvas->Place(nextCanvas)) {
                glass->lastError = E_FAIL;
                RetireInstanceSurface(glass);
                continue;
              }
              frameCanvas = glass->standbyCanvas.get();
            } else if (boundsChanged) {
              if (!glass->activeCanvas->Place(nextCanvas)) {
                glass->lastError = E_FAIL;
                RetireInstanceSurface(glass);
                continue;
              }
              glass->surfaceCanvas = nextCanvas;
            }
            frameCanvas->SetClickThrough(HasWideSurface(glass));

            const auto lensRead = std::chrono::steady_clock::now();
            const auto interactionNow = std::chrono::steady_clock::now();
            lume_glass::InteractionInput input;
            {
              std::lock_guard<std::mutex> lock(glass->interactionMutex);
              input = glass->interactionInput;
            }
            if (glass->frosted) input = {};
            const int nextInteractionX = glass->lensX, nextInteractionY = glass->lensY;
            glass->interactionDirty |= glass->interaction.Step(
                input, std::chrono::duration<float>(interactionNow - glass->interactionTime).count(),
                static_cast<float>(nextInteractionX - glass->interactionX),
                static_cast<float>(nextInteractionY - glass->interactionY),
                glass->effectiveDpi.load(std::memory_order_relaxed) / 96.f);
            glass->interactionTime = interactionNow;
            glass->interactionX = nextInteractionX;
            glass->interactionY = nextInteractionY;
            glass->interactionPressure = glass->interaction.pressure.value;
            glass->interactionMotion = std::hypot(glass->interaction.motionX.value, glass->interaction.motionY.value);

            RECT localRegion = currentRegion;
            OffsetRect(&localRegion, gpu.virtualLeft - nextCanvas.left, gpu.virtualTop - nextCanvas.top);
            const bool geometryChanged = !EqualRect(&localRegion, &glass->previousRegion) ||
                innerRadius != glass->previousInnerRadius;
            if (!EqualRect(&currentRegion, &glass->previousScreenRegion) || geometryChanged)
              glass->motionUntil = GetTickCount64() + 120;
            glass->previousScreenRegion = currentRegion;

            const bool plain = innerRadius <= 0;
            RECT regionTarget = localRegion;
            bool publish = false;
            if (replacingCanvas) {
              publish = true;
            } else if (!plain) {
              publish = geometryChanged;
            } else if (geometryChanged && glass->presentedFrames > 0 && !IsRectEmpty(&glass->publishedRegion)) {
              RECT grown{};
              UnionRect(&grown, &glass->publishedRegion, &localRegion);
              if (!EqualRect(&grown, &glass->publishedRegion)) {
                InflateRect(&grown, (localRegion.right - localRegion.left) / 8,
                            (localRegion.bottom - localRegion.top) / 8);
                regionTarget = grown;
                publish = true;
              }
            } else if (geometryChanged) {
              publish = true;
            } else if (!glass->regionExact && GetTickCount64() >= glass->motionUntil) {
              publish = true;
            }
            if (publish) {
              HRGN region = CreateRectRgn(regionTarget.left, regionTarget.top, regionTarget.right, regionTarget.bottom);
              if (!plain) {
                DeleteObject(region);
                const float ownerDpi = glass->effectiveDpi.load(std::memory_order_relaxed) / 96.0f;
                const int l = glass->lensX - glass->surfaceCanvas.left;
                const int t = glass->lensY - glass->surfaceCanvas.top;
                const int w = glass->lensWidth, h = glass->lensHeight;
                const int edge = static_cast<int>(std::lround(8 * ownerDpi));
                const int hole = static_cast<int>(std::lround(innerRadius * ownerDpi));
                region = lume::platform::windows::CreateAnnularRegion(
                    {l + edge, t + edge, l + w - edge, t + h - edge},
                    {l + w / 2 - hole, t + h / 2 - hole, l + w / 2 + hole, t + h / 2 + hole});
              }
              if (!lume::platform::windows::PublishRegion(frameCanvas->window, region)) {
                glass->lastError = E_FAIL;
                glass->frameReady = false;
                RetireInstanceSurface(glass);
                continue;
              }
              glass->publishedRegion = regionTarget;
              glass->regionExact = EqualRect(&regionTarget, &localRegion) != FALSE;
            }
            if (geometryChanged) {
              glass->previousRegion = localRegion;
              glass->previousInnerRadius = innerRadius;
            }

            std::unique_lock<lume::material::ContextMutex> contextLock(gpu.graphics->contextMutex, std::defer_lock);
            lume::material::LockDispatching(contextLock, lume::window_ids::GlassRestackMessage);
            auto* device = gpu.graphics->device.Get();
            auto* context = gpu.graphics->context.Get();
            struct ClearBindingsOnExit {
              ID3D11DeviceContext* ctx;
              std::unique_lock<lume::material::ContextMutex>& lk;
              ~ClearBindingsOnExit() { if (lk.owns_lock()) ctx->ClearState(); }
            } clearBindings{context, contextLock};

            const bool lensMoving = GetTickCount64() < glass->motionUntil;
            const auto nextSize = [&](int lens, int current, int limit, int canvas) {
              const int exact = bufferSize(lens, canvas);
              if (exact > current) {
                return lensMoving
                    ? (std::min)((std::max)(exact, bufferSize(lens + lens / 4)), bufferSize(limit))
                    : exact;
              }
              return lensMoving ? current : exact;
            };
            const int stageHeight = glass->stageHeight.load(std::memory_order_relaxed);
            const int nextWidth = dockFixed ? bufferSize(0, canvasWidth) : stageWidth
                ? (std::max)(glass->bufferWidth, bufferSize(stageWidth + stageWidth / 5))
                : nextSize(glass->lensWidth, glass->bufferWidth, gpu.virtualWidth, canvasWidth);
            const int nextHeight = dockFixed ? bufferSize(0, canvasHeight) : stageWidth
                ? (std::max)(glass->bufferHeight, bufferSize(stageHeight + stageHeight / 5))
                : nextSize(glass->lensHeight, glass->bufferHeight, gpu.virtualHeight, canvasHeight);
            const bool resized = nextWidth != frameCanvas->width || nextHeight != frameCanvas->height;
            if (resized) context->OMSetRenderTargets(0, nullptr, nullptr);
            const HRESULT buffers = frameCanvas->PrepareBuffers(device, nextWidth, nextHeight);
            if (FAILED(buffers)) {
              glass->lastError = buffers;
              RetireInstanceSurface(glass);
              continue;
            }
            glass->bufferWidth = nextWidth;
            glass->bufferHeight = nextHeight;
            if (resized && !replacingCanvas) glass->presentedFrames = 0;
            glass->surfacePixels = glass->bufferWidth * glass->bufferHeight;

            glass->renderOrigin = {currentRegion.left, currentRegion.top};
            if (glass->keepCanvasOrigin) {
              glass->renderOrigin = {nextCanvas.left - gpu.virtualLeft, nextCanvas.top - gpu.virtualTop};
            } else if (stageWidth) {
              const POINT stage{glass->stageX.load(std::memory_order_relaxed) - gpu.virtualLeft -
                                    (glass->bufferWidth - stageWidth) / 2,
                                glass->stageY.load(std::memory_order_relaxed) - gpu.virtualTop -
                                    (glass->bufferHeight - stageHeight) / 2};
              if (currentRegion.left >= stage.x && currentRegion.top >= stage.y &&
                  currentRegion.right <= stage.x + glass->bufferWidth &&
                  currentRegion.bottom <= stage.y + glass->bufferHeight) {
                glass->renderOrigin = stage;
              }
            }
            const int renderLeft = gpu.virtualLeft + glass->renderOrigin.x;
            const int renderTop = gpu.virtualTop + glass->renderOrigin.y;
            ID3D11RenderTargetView* target = frameCanvas->renderTarget.Get();
            D3D11_VIEWPORT viewport = {0, 0, static_cast<float>(glass->bufferWidth),
                                       static_cast<float>(glass->bufferHeight), 0, 1};
            const auto bindPipeline = [&] {
              context->OMSetRenderTargets(1, &target, nullptr);
              context->OMSetBlendState(nullptr, nullptr, 0xffffffff);
              context->RSSetState(gpu.rasterizer.Get());
              context->RSSetViewports(1, &viewport);
              context->IASetInputLayout(nullptr);
              context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
              context->VSSetShader(gpu.vertexShader.Get(), nullptr, 0);
              context->PSSetShader(gpu.liquidShader.Get(), nullptr, 0);
              context->VSSetConstantBuffers(0, 1, gpu.constantBuffer.GetAddressOf());
              context->PSSetConstantBuffers(0, 1, gpu.constantBuffer.GetAddressOf());
              context->PSSetSamplers(0, 1, gpu.sampler.GetAddressOf());
            };

            const float dpi = glass->effectiveDpi.load(std::memory_order_relaxed) / 96.0f;
            const float materialZoom = (std::max)(1.0f, (std::min)(glass->lensWidth / (340.0f * dpi),
                                                                   glass->lensHeight / (360.0f * dpi)));
            const int blurMargin = static_cast<int>(std::ceil(32.0f * dpi * materialZoom)) + 1;
            const int captureMargin = (std::max)(blurMargin,
                HasWideSurface(glass) ? surfaceExtent + 2 : 0);
            RECT region = {glass->lensX.load() - captureMargin, glass->lensY.load() - captureMargin,
                           glass->lensX.load() + glass->lensWidth.load() + captureMargin,
                           glass->lensY.load() + glass->lensHeight.load() + captureMargin};
            bool anchoredStage = false;
            if (std::lock_guard<std::mutex> lock(glass->contentMutex); glass->lensOverride) {
              if (glass->anchored && !IsRectEmpty(&glass->anchorStage)) {
                RECT stage = glass->anchorStage;
                InflateRect(&stage, captureMargin, captureMargin);
                UnionRect(&region, &region, &stage);
                anchoredStage = true;
              }
              if (!anchoredStage) {
                RECT client{};
                POINT origin{};
                if (GetClientRect(glass->owner, &client) && ClientToScreen(glass->owner, &origin)) {
                  const int w = client.right - client.left, h = client.bottom - client.top;
                  const float zoom = (std::max)(1.0f, (std::min)(w / (340.0f * dpi), h / (360.0f * dpi)));
                  const int margin = static_cast<int>(std::ceil(32.0f * dpi * zoom)) + 1;
                  const RECT stage = {origin.x - w / 10 - margin, origin.y - h / 10 - margin,
                                      origin.x + w + w / 10 + margin, origin.y + h + h / 10 + margin};
                  UnionRect(&region, &region, &stage);
                }
              }
            }
            const RECT sampleBounds = OwnerMonitorBounds(glass->owner, desktopBounds);
            RECT monitorRegion{};
            OutputCapture output{};
            bool sceneChanged = false;
            bool scenePresentable = false;
            uint64_t nextBackdropRevision = glass->renderedBackdropRevision;

            if (IntersectRect(&monitorRegion, &region, &sampleBounds)) {
              const HWND anchor = glass->sceneAnchor.load(std::memory_order_relaxed);
              const HWND effectiveOwner = anchor && IsWindow(anchor) ? anchor : glass->owner;
              RECT probeBounds = {glass->lensX.load() - blurMargin, glass->lensY.load() - blurMargin,
                                  glass->lensX.load() + glass->lensWidth.load() + blurMargin,
                                  glass->lensY.load() + glass->lensHeight.load() + blurMargin};
              RECT probeRegion{};
              IntersectRect(&probeRegion, &probeBounds, &sampleBounds);
              const auto probe = lume_glass::SharedDesktopBackdrop::ProbeDesktopOnly(
                  effectiveOwner, glass->surface, probeRegion);
              const bool preferShared = probe.desktopOnly &&
                  glass->backdropPreference.load(std::memory_order_relaxed) != LumeMaterialBackdropPopupDwm;

              if (preferShared) {
                if (glass->scene) {
                  glass->scene.reset();
                  glass->instanceScenePixels = 0;
                }
                context->ClearState();
                contextLock.unlock();
                const auto sharedOut = GlobalBackdrop().AcquireForMonitor(
                    gpu.graphics, wake_, sampleBounds, probe.desktopHost, probe.hasDesktopIcons);
                lume::material::LockDispatching(contextLock, lume::window_ids::GlassRestackMessage);
                output.desktopView = sharedOut.view;
                output.bounds = sharedOut.bounds;
                scenePresentable = sharedOut.ready;
                nextBackdropRevision = sharedOut.revision;
                sceneChanged = sharedOut.ready &&
                    (sharedOut.revision != glass->renderedBackdropRevision || !glass->frameReady);
                glass->sources = 1;
                glass->readySources = sharedOut.ready ? 1 : 0;
                glass->desktopIconSources = probe.hasDesktopIcons ? 1 : 0;
                glass->desktopIconReady = (probe.hasDesktopIcons && sharedOut.ready) ? 1 : 0;
                glass->scenePixels = sharedOut.pixels;
                glass->instanceScenePixels = 0;
                if (glass->sampleRequested.exchange(false) && sharedOut.texture) {
                  D3D11_TEXTURE2D_DESC qDesc{};
                  sharedOut.texture->GetDesc(&qDesc);
                  const int monW = (std::max)(1L, sampleBounds.right - sampleBounds.left);
                  const int monH = (std::max)(1L, sampleBounds.bottom - sampleBounds.top);
                  const int sx = std::clamp(
                      static_cast<int>((glass->lensX + glass->lensWidth / 2 - sampleBounds.left) *
                                       static_cast<int>(qDesc.Width) / monW),
                      0, static_cast<int>(qDesc.Width) - 1);
                  const int sy = std::clamp(
                      static_cast<int>((glass->lensY + glass->lensHeight / 2 - sampleBounds.top) *
                                       static_cast<int>(qDesc.Height) / monH),
                      0, static_cast<int>(qDesc.Height) - 1);
                  glass->sampleColor = SampleTexturePixel(device, context, sharedOut.texture, sx, sy);
                  ++glass->samples;
                }
              } else {
                if (!glass->scene) {
                  glass->scene = std::make_unique<GlassScene>();
                  if (!glass->scene->Initialize(gpu.graphics, wake_, gpu.virtualLeft, gpu.virtualTop,
                                                gpu.virtualWidth, gpu.virtualHeight)) {
                    glass->scene.reset();
                    glass->lastError = E_FAIL;
                    RetireInstanceSurface(glass);
                    continue;
                  }
                }
                bindPipeline();
                glass->scene->SetBackdropScale(
                    glass->opticalProfile.load(std::memory_order_relaxed) == 4 ? 4 : 1);
                sceneChanged = glass->scene->Render(effectiveOwner, glass->surface, monitorRegion,
                                                    device, context, contextLock, bindPipeline);
                output.desktopView = glass->scene->View();
                output.bounds = glass->scene->PresentationBounds(monitorRegion);
                scenePresentable = glass->scene->Presentable();
                glass->scenePixels = glass->scene->Pixels();
                glass->instanceScenePixels = glass->scenePixels.load();
                glass->sources = glass->scene->sourceCount;
                glass->readySources = glass->scene->readyCount;
                glass->desktopIconSources = glass->scene->desktopIconSources;
                glass->desktopIconReady = glass->scene->desktopIconReady;
                glass->captureFrames = glass->scene->captureFrames;
                glass->deferredScenes = glass->scene->deferredScenes;
                if (glass->sampleRequested.exchange(false)) {
                  glass->sampleColor = glass->scene->Sample(
                      device, context, glass->lensX + glass->lensWidth / 2,
                      glass->lensY + glass->lensHeight / 2);
                  ++glass->samples;
                }
              }
            }

            if (replacingCanvas && !scenePresentable) {
              context->ClearState();
              contextLock.unlock();
              continue;
            }
            if (!replacingCanvas && GetTickCount64() >= glass->motionUntil)
              glass->standbyCanvas.reset();

            const unsigned revision = glass->revision.load();
            const bool isAnimating = glass->timelineActive || GetTickCount64() < glass->motionUntil ||
                glass->presentedFrames < 2 || glass->interactionDirty;
            if (isAnimating) anyAnimating = true;

            if (!isAnimating && !sceneChanged && revision == glass->renderedRevision &&
                !glass->outputSampleRequested.load()) {
              context->ClearState();
              contextLock.unlock();
              continue;
            }

            // Wait for this swap-chain's latency object outside the shared context lock.
            if (frameCanvas->latency) {
              context->ClearState();
              contextLock.unlock();
              WaitForSingleObject(frameCanvas->latency.get(), 16);
              lume::material::LockDispatching(contextLock, lume::window_ids::GlassRestackMessage);
            }

            bindPipeline();
            const float transparent[4] = {};
            context->ClearRenderTargetView(target, transparent);
            context->PSSetShader(UsesStudioShader(glass) ? gpu.studioShader.Get()
                : glass->frosted ? gpu.frostedShader.Get() : gpu.liquidShader.Get(), nullptr, 0);
            if (!DrawLens(glass, context, output, gpu.constantBuffer.Get(), renderLeft, renderTop,
                          glass->bufferWidth, glass->bufferHeight, sampleBounds)) {
              RetireInstanceSurface(glass);
              continue;
            }

            std::vector<GlassOverlay> discs;
            {
              std::lock_guard<std::mutex> lock(glass->discsMutex);
              discs = glass->discs;
              discs.insert(discs.end(), glass->panels.begin(), glass->panels.end());
            }
            context->PSSetShader(gpu.frostedShader.Get(), nullptr, 0);
            context->OMSetBlendState(gpu.overlayBlend.Get(), nullptr, 0xffffffff);
            bool discsDrawn = true;
            for (const auto& disc : discs) {
              if (!DrawLens(glass, context, output, gpu.constantBuffer.Get(), renderLeft, renderTop,
                            glass->bufferWidth, glass->bufferHeight, sampleBounds, &disc)) {
                discsDrawn = false;
                break;
              }
            }
            context->OMSetBlendState(nullptr, nullptr, 0xffffffff);
            if (!discsDrawn) {
              RetireInstanceSurface(glass);
              continue;
            }

            // V7 content layer.
            {
              std::unique_lock<std::mutex> contentLock(glass->contentMutex);
              if (glass->contentEnabled && glass->contentPixelWidth && glass->contentPixelHeight) {
                if (!glass->contentView || glass->contentRevision != glass->contentUploaded) {
                  if (!glass->contentView || glass->contentTextureWidth != glass->contentPixelWidth ||
                      glass->contentTextureHeight != glass->contentPixelHeight) {
                    glass->contentView.Reset();
                    glass->contentTexture.Reset();
                    D3D11_TEXTURE2D_DESC contentDesc{};
                    contentDesc.Width = glass->contentPixelWidth;
                    contentDesc.Height = glass->contentPixelHeight;
                    contentDesc.MipLevels = 0;
                    contentDesc.ArraySize = 1;
                    contentDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
                    contentDesc.SampleDesc.Count = 1;
                    contentDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
                    contentDesc.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
                    if (SUCCEEDED(device->CreateTexture2D(&contentDesc, nullptr, glass->contentTexture.GetAddressOf())) &&
                        SUCCEEDED(device->CreateShaderResourceView(glass->contentTexture.Get(), nullptr,
                                                                   glass->contentView.GetAddressOf()))) {
                      glass->contentTextureWidth = contentDesc.Width;
                      glass->contentTextureHeight = contentDesc.Height;
                    } else {
                      glass->contentView.Reset();
                      glass->contentTexture.Reset();
                    }
                  }
                  if (glass->contentView) {
                    context->UpdateSubresource(glass->contentTexture.Get(), 0, nullptr,
                        glass->contentPixels.data(), glass->contentPixelWidth * 4, 0);
                    context->GenerateMips(glass->contentView.Get());
                    glass->contentUploaded = glass->contentRevision;
                  }
                }
                const float contentScale = glass->effectiveDpi.load(std::memory_order_relaxed) / 96.0f;
                const bool precise = glass->lensPrecise.load();
                const float contentLeft = (precise ? glass->lensXf.load() : static_cast<float>(glass->lensX.load())) +
                    glass->contentRect[0] * contentScale - renderLeft;
                const float contentTop = (precise ? glass->lensYf.load() : static_cast<float>(glass->lensY.load())) +
                    glass->contentRect[1] * contentScale - renderTop;
                const float contentWidth = glass->contentRect[2] * contentScale;
                const float contentHeight = glass->contentRect[3] * contentScale;
                const float frameOpacity = glass->opacity.load();
                const float contentAlpha = frameOpacity > .001f
                    ? (std::min)(1.f, glass->contentOpacity / frameOpacity) : 0.f;
                contentLock.unlock();
                if (!glass->contentConstants) {
                  D3D11_BUFFER_DESC desc = {};
                  desc.ByteWidth = 16;
                  desc.Usage = D3D11_USAGE_DYNAMIC;
                  desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
                  desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
                  device->CreateBuffer(&desc, nullptr, glass->contentConstants.GetAddressOf());
                }
                D3D11_MAPPED_SUBRESOURCE mapped{};
                const bool alphaSet = glass->contentConstants && SUCCEEDED(
                    context->Map(glass->contentConstants.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped));
                if (alphaSet) {
                  const float values[4] = {contentAlpha, 0, 0, 0};
                  std::memcpy(mapped.pData, values, sizeof(values));
                  context->Unmap(glass->contentConstants.Get(), 0);
                }
                if (alphaSet && contentAlpha > 0 && glass->contentView &&
                    contentWidth >= 1 && contentHeight >= 1) {
                  const D3D11_VIEWPORT contentViewport = {contentLeft, contentTop, contentWidth, contentHeight, 0, 1};
                  const D3D11_RECT contentScissor = {0, 0, glass->bufferWidth, glass->bufferHeight};
                  context->RSSetViewports(1, &contentViewport);
                  context->RSSetScissorRects(1, &contentScissor);
                  context->OMSetBlendState(gpu.overlayBlend.Get(), nullptr, 0xffffffff);
                  context->PSSetShader(gpu.contentShader.Get(), nullptr, 0);
                  context->PSSetConstantBuffers(1, 1, glass->contentConstants.GetAddressOf());
                  context->PSSetShaderResources(0, 1, glass->contentView.GetAddressOf());
                  context->Draw(3, 0);
                  ID3D11ShaderResourceView* none = nullptr;
                  context->PSSetShaderResources(0, 1, &none);
                  context->OMSetBlendState(nullptr, nullptr, 0xffffffff);
                  context->RSSetViewports(1, &viewport);
                }
              } else if (glass->contentView) {
                glass->contentView.Reset();
                glass->contentTexture.Reset();
              }
            }

            const RECT feedBounds = {renderLeft, renderTop,
                                     renderLeft + glass->bufferWidth, renderTop + glass->bufferHeight};
            context->OMSetRenderTargets(0, nullptr, nullptr);
            context->CopyResource(frameCanvas->feedTexture.Get(), frameCanvas->backbuffer.Get());
            if (!replacingCanvas)
              g_glassCaptureRegistry.PublishSurface(frameCanvas->window, feedBounds, frameCanvas->feedView.Get());
            if (glass->outputSampleRequested.exchange(false)) {
              const int sampleX = (std::max)(0, (std::min)(glass->bufferWidth - 1,
                  glass->lensX.load() - renderLeft + glass->lensWidth.load() / 2));
              const int sampleY = (std::max)(0, (std::min)(glass->bufferHeight - 1,
                  glass->lensY.load() - renderTop + glass->lensHeight.load() / 2));
              glass->outputSampleColor = SampleTexturePixel(
                  device, context, frameCanvas->backbuffer.Get(), sampleX, sampleY);
              ++glass->outputSamples;
            }

            const HRESULT presented = frameCanvas->swapChain->Present(0, 0);
            glass->lastError = presented;
            if (FAILED(presented)) {
              RetireInstanceSurface(glass);
              continue;
            }

            const float opacity = glass->opacity.load();
            const POINT visualOrigin{renderLeft - nextCanvas.left, renderTop - nextCanvas.top};
            if (replacingCanvas || visualOrigin.x != glass->presentedOrigin.x ||
                visualOrigin.y != glass->presentedOrigin.y || glass->presentedFrames == 0 ||
                opacity != glass->presentedOpacity) {
              frameCanvas->visual->SetOffsetX(static_cast<float>(visualOrigin.x));
              frameCanvas->visual->SetOffsetY(static_cast<float>(visualOrigin.y));
              frameCanvas->opacityEffect->SetOpacity(opacity);
              frameCanvas->visual->SetEffect(opacity < 1.f ? frameCanvas->opacityEffect.Get() : nullptr);
              anyNeedGpuCommit = true;
              glass->presentedOrigin = visualOrigin;
              glass->presentedOpacity = opacity;
            }
            ++glass->presentedFrames;
            frameCanvas->fixedOrigin = glass->keepCanvasOrigin;
            glass->interactionDirty = false;
            glass->renderedRevision = revision;
            glass->renderedBackdropRevision = nextBackdropRevision;
            glass->frameReady = scenePresentable;
            context->ClearState();
            contextLock.unlock();

            if (replacingCanvas) {
              handoffs.push_back({glass, feedBounds, frameCanvas->feedView.Get(), nextCanvas});
            } else {
              if (!glass->stop && glass->frameReady && IsWindowVisible(glass->owner) &&
                  !IsIconic(glass->owner) && !GetPropW(glass->owner, lume::window_ids::LayerSuppressedProp)) {
                lume::platform::windows::desktop_peek::SyncFromOwner(glass->surface, glass->owner);
                const HWND anchor = SurfaceInsertAfter(glass->owner, glass->surface);
                if (!IsWindowVisible(glass->surface) || GetWindow(anchor, GW_HWNDNEXT) != glass->surface) {
                  SetWindowPos(glass->surface, anchor, 0, 0, 0, 0,
                               SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW | SWP_NOOWNERZORDER);
                }
              } else if (IsWindowVisible(glass->surface)) {
                ++glass->surfaceHides;
                ShowWindow(glass->surface, SW_HIDE);
              }
            }

            if (++glass->frames == 120) {
              char stage[128]{};
              std::snprintf(stage, sizeof(stage), "Frames=120 Sources=%u Ready=%u DesktopIcons=%u/%u",
                  glass->sources.load(), glass->readySources.load(),
                  glass->desktopIconReady.load(), glass->desktopIconSources.load());
              LogNative(stage);
            }
            if (frameTiming) {
              const auto absolute = [](std::chrono::steady_clock::time_point at) {
                return std::chrono::duration<double, std::milli>(at.time_since_epoch()).count();
              };
              char line[128]{};
              bool content = false;
              unsigned contentRev = 0;
              {
                std::lock_guard<std::mutex> lock(glass->contentMutex);
                content = glass->contentEnabled;
                contentRev = glass->contentRevision;
              }
              std::snprintf(line, sizeof(line), "T t=%.2f read=%.2f lens=%dx%d at=%d,%d content=%d rev=%u opacity=%.2f",
                  absolute(std::chrono::steady_clock::now()), absolute(lensRead),
                  glass->lensWidth.load(), glass->lensHeight.load(),
                  glass->lensX.load(), glass->lensY.load(), content ? 1 : 0, contentRev, opacity);
              LogNative(line);
            }
            NotifyStatus(glass);
          }

          if (anyNeedGpuCommit) {
            gpu.composition->Commit();
          }
          if (!handoffs.empty()) {
            lume::material::DispatchQueued(lume::window_ids::GlassRestackMessage);
            gpu.composition->WaitForCommitCompletion();
            for (const auto& h : handoffs) {
              GlassInstance* glass = h.glass;
              if (glass->stop || !IsWindowVisible(glass->owner) || IsIconic(glass->owner) ||
                  GetPropW(glass->owner, lume::window_ids::LayerSuppressedProp) || !glass->standbyCanvas)
                continue;
              GlassCanvas* frameCanvas = glass->standbyCanvas.get();
              const HWND anchor = SurfaceInsertAfter(glass->owner, glass->activeCanvas->window);
              lume::platform::windows::desktop_peek::SyncFromOwner(frameCanvas->window, glass->owner);
              constexpr UINT flags = SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOSIZE | SWP_NOOWNERZORDER;
              SetWindowPos(frameCanvas->window, anchor, 0, 0, 0, 0, flags);
              auto batch = BeginDeferWindowPos(2);
              if (batch) batch = DeferWindowPos(batch, glass->activeCanvas->window, nullptr, 0, 0, 0, 0,
                  flags | SWP_HIDEWINDOW | SWP_NOZORDER);
              if (batch) batch = DeferWindowPos(batch, frameCanvas->window, anchor, 0, 0, 0, 0,
                  flags | SWP_SHOWWINDOW);
              frameCanvas->Register(glass->owner);
              g_glassCaptureRegistry.PublishSurface(frameCanvas->window, h.feedBounds, h.feedView);
              if (batch && EndDeferWindowPos(batch)) {
                bool aboveOwner = false;
                for (HWND next = GetWindow(frameCanvas->window, GW_HWNDNEXT); next; next = GetWindow(next, GW_HWNDNEXT)) {
                  if (next == glass->owner) { aboveOwner = true; break; }
                }
                if (aboveOwner) {
                  lume::platform::windows::material_diagnostics::Write("HandoffAboveOwner", S_OK);
                  SetWindowPos(frameCanvas->window, anchor, 0, 0, 0, 0, flags);
                }
                glass->activeCanvas->Unregister();
                glass->surface = frameCanvas->window;
                glass->activeCanvas.swap(glass->standbyCanvas);
                glass->surfaceCanvas = h.nextCanvas;
              }
            }
          }

          GlobalBackdrop().Prune();
          g_glassCaptureRegistry.Prune();
          g_sharedBackdropPixels.store(GlobalBackdrop().TotalSharedPixels(), std::memory_order_relaxed);
        }
      }

      if (gpu.initialized && anyAnimating) {
        const HRESULT vblankResult = gpu.presentationOutput ? gpu.presentationOutput->WaitForVBlank() : E_PENDING;
        if (SUCCEEDED(vblankResult)) {
          gpu.vblankAt = std::chrono::steady_clock::now();
          LARGE_INTEGER at{};
          QueryPerformanceCounter(&at);
          gpu.vblankQpc = at.QuadPart;
        } else {
          if (gpu.presentationOutput) {
            LogNative("DisplayVBlankFailed", vblankResult);
            gpu.presentationOutput.Reset();
            gpu.presentationFactory.Reset();
            gpu.displayTiming.WaitFailed(GetTickCount64());
          }
          gpu.vblankQpc = 0;
          Sleep(16);
        }
      } else {
        const HANDLE wakeHandle = wake_->Handle();
        MsgWaitForMultipleObjectsEx(1, &wakeHandle,
            windowEvents.Available() ? 250 : kIdleWakeFallbackMs,
            QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        for (const auto& sp : active) {
          sp->interactionTime = std::chrono::steady_clock::now() - std::chrono::milliseconds(8);
        }
      }
    }
  }

  std::mutex queueMutex_;
  bool running_ = false;
  std::thread thread_;
  std::shared_ptr<lume_glass::WakeSignal> wake_ = std::make_shared<lume_glass::WakeSignal>();
  std::vector<std::shared_ptr<GlassInstance>> pendingAttach_;
  std::vector<std::shared_ptr<GlassInstance>> pendingDetach_;
};

GlassScheduler& Scheduler() {
  static auto* scheduler = new GlassScheduler;
  return *scheduler;
}

std::shared_ptr<lume_glass::WakeSignal> SchedulerWake() {
  return Scheduler().Wake();
}

bool Valid(const LumeMaterialParameters* p) {
  return p && (p->size == LumeMaterialParametersV1Size || p->size == LumeMaterialParametersV2Size ||
               p->size == LumeMaterialParametersV3Size || p->size == LumeMaterialParametersV4Size ||
               p->size == LumeMaterialParametersV5Size || p->size == LumeMaterialParametersV6Size ||
               p->size == ((LumeMaterialParametersV6Size + 7) & ~7u) ||
               p->size == LumeMaterialParametersV7Size || p->size == LumeMaterialParametersV8Size ||
               p->size == LumeMaterialParametersV9Size || p->size == sizeof(*p))
      && p->owner && IsWindow(p->owner) && p->opticalProfile <= 6 && p->panelCount <= 8
      && (p->size == LumeMaterialParametersV1Size || (std::isfinite(p->cornerRadius) && p->cornerRadius >= 0))
      && (p->size < LumeMaterialParametersV3Size || !p->sceneAnchor || IsWindow(p->sceneAnchor))
      && (p->size < LumeMaterialParametersV4Size || p->bottomInset <= 4096)
      && (p->size < LumeMaterialParametersV5Size || (std::isfinite(p->innerRadius) && p->innerRadius >= 0 && p->innerRadius <= 4096))
      && (p->size < LumeMaterialParametersV6Size || !p->opacityEnabled || (std::isfinite(p->opacity) && p->opacity >= 0 && p->opacity <= 1))
      && (p->size < LumeMaterialParametersV7Size || !p->lensOverride || (std::isfinite(p->lensX) && std::isfinite(p->lensY) &&
          std::isfinite(p->lensWidth) && std::isfinite(p->lensHeight) && p->lensWidth >= 1 && p->lensHeight >= 1 &&
          p->lensWidth <= 32768 && p->lensHeight <= 32768))
      && (p->size < LumeMaterialParametersV7Size || !p->contentEnabled || (p->contentPixels && p->contentPixelWidth > 0 && p->contentPixelHeight > 0 &&
          p->contentPixelWidth <= 8192 && p->contentPixelHeight <= 8192 && std::isfinite(p->contentX) && std::isfinite(p->contentY) &&
          std::isfinite(p->contentWidth) && std::isfinite(p->contentHeight) && p->contentWidth >= 0 && p->contentHeight >= 0))
      && (p->size < LumeMaterialParametersV7Size || !p->timelineCount || (p->timeline && p->timelineCount <= 8192 &&
          std::isfinite(p->timelineStepMs) && p->timelineStepMs >= .5f && p->timelineStepMs <= 100))
      && (p->size < LumeMaterialParametersV8Size || (std::isfinite(p->islandShape) && p->islandShape >= 0 && p->islandShape <= 1))
      && (p->size < sizeof(*p) || p->backdropPreference <= LumeMaterialBackdropPopupDwm);
}

void AnchorStage(GlassInstance& g) {
  struct RestoreDpiAwareness {
    DPI_AWARENESS_CONTEXT prev = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    ~RestoreDpiAwareness() { if (prev) SetThreadDpiAwarenessContext(prev); }
  } dpiGuard;
  POINT origin{0, 0};
  ClientToScreen(g.owner, &origin);
  const UINT ownerDpi = EffectiveOwnerDpi(g.owner);
  g.effectiveDpi.store(ownerDpi, std::memory_order_relaxed);
  const float scale = ownerDpi / 96.0f;
  float left = 1e9f, top = 1e9f, right = -1e9f, bottom = -1e9f;
  for (const auto& k : g.timeline) {
    left = (std::min)(left, k.lensX);
    top = (std::min)(top, k.lensY);
    right = (std::max)(right, k.lensX + k.lensWidth);
    bottom = (std::max)(bottom, k.lensY + k.lensHeight);
  }
  g.anchor = origin;
  g.anchorStage = {origin.x + static_cast<LONG>(std::floor(left * scale)),
                   origin.y + static_cast<LONG>(std::floor(top * scale)),
                   origin.x + static_cast<LONG>(std::ceil(right * scale)),
                   origin.y + static_cast<LONG>(std::ceil(bottom * scale))};
}

void Configure(GlassInstance& g, const LumeMaterialParameters& p) {
  const bool timed = p.size >= LumeMaterialParametersV7Size && p.timelineCount > 0;
  const bool v8 = p.size >= LumeMaterialParametersV8Size;
  g.studio = p.frosted == 0 || p.frosted == 3;
  g.studioScope = p.size >= LumeMaterialParametersV9Size ? p.studioScope : 0u;
  g.backdropPreference = p.size == sizeof(p) ? p.backdropPreference : LumeMaterialBackdropAuto;
  g.frosted = p.frosted == 1 || p.frosted == 2;
  g.panelSurface = p.frosted == 2;
  g.opticalProfile = p.opticalProfile;
  g.lightForeground = p.lightForeground != 0;
  if (!timed) g.cornerRadius = p.size == LumeMaterialParametersV1Size ? 0 : p.cornerRadius;
  g.sceneAnchor = p.size >= LumeMaterialParametersV3Size ? p.sceneAnchor : nullptr;
  g.bottomInset = p.size >= LumeMaterialParametersV4Size ? static_cast<int>(p.bottomInset) : 0;
  g.innerRadius = p.size >= LumeMaterialParametersV5Size ? static_cast<float>(p.innerRadius) : 0;
  if (!timed) g.opacity = p.size >= LumeMaterialParametersV6Size && p.opacityEnabled ? p.opacity : 1.f;
  if (!timed) g.islandShape = v8 ? p.islandShape : 1.f;
  {
    std::lock_guard<std::mutex> lock(g.contentMutex);
    const bool v7 = p.size >= LumeMaterialParametersV7Size;
    g.lensOverride = v7 && p.lensOverride != 0;
    if (g.lensOverride && !timed) {
      g.lensRect[0] = p.lensX;
      g.lensRect[1] = p.lensY;
      g.lensRect[2] = p.lensWidth;
      g.lensRect[3] = p.lensHeight;
    }
    g.contentEnabled = v7 && p.contentEnabled != 0;
    if (!timed) g.contentOpacity = 1;
    if (g.contentEnabled) {
      if (!timed) {
        g.contentRect[0] = p.contentX;
        g.contentRect[1] = p.contentY;
        g.contentRect[2] = p.contentWidth;
        g.contentRect[3] = p.contentHeight;
      }
      if (p.contentGeneration != g.contentGeneration || p.contentPixelWidth != g.contentPixelWidth ||
          p.contentPixelHeight != g.contentPixelHeight) {
        g.contentPixels.assign(p.contentPixels,
                               p.contentPixels + static_cast<size_t>(p.contentPixelWidth) * p.contentPixelHeight);
        g.contentPixelWidth = p.contentPixelWidth;
        g.contentPixelHeight = p.contentPixelHeight;
        g.contentGeneration = p.contentGeneration;
        ++g.contentRevision;
      }
    }
    if (v7 && p.timelineCount) {
      if (p.timelineStart != g.timelineStart || p.timelineCount != g.timeline.size()) {
        g.timeline.assign(p.timeline, p.timeline + p.timelineCount);
        if (v8 && p.islandShapeTimeline)
          g.islandShapeTimeline.assign(p.islandShapeTimeline, p.islandShapeTimeline + p.timelineCount);
        else
          g.islandShapeTimeline.assign(p.timelineCount, v8 ? p.islandShape : 1.f);
        for (auto& frame : g.timeline) frame.panelCount = (std::min)(frame.panelCount, 8u);
        g.timelineStep = p.timelineStepMs;
        g.timelineStart = p.timelineStart;
        if (p.lensOverride == 2) AnchorStage(g);
        const auto& first = g.timeline.front();
        g.lensRect[0] = first.lensX;
        g.lensRect[1] = first.lensY;
        g.lensRect[2] = first.lensWidth;
        g.lensRect[3] = first.lensHeight;
        g.contentRect[0] = first.contentX;
        g.contentRect[1] = first.contentY;
        g.contentRect[2] = first.contentWidth;
        g.contentRect[3] = first.contentHeight;
        g.opacity = first.opacity;
        g.contentOpacity = first.contentOpacity;
        g.cornerRadius = first.cornerRadius;
        g.islandShape = g.islandShapeTimeline.front();
        std::lock_guard<std::mutex> panelsLock(g.discsMutex);
        g.panels.clear();
        for (uint32_t i = 0; i < first.panelCount; ++i) {
          const auto& r = first.panels[i];
          g.panels.push_back({r.x, r.y, r.width, r.height, r.radius});
        }
      }
    } else {
      g.timeline.clear();
      g.islandShapeTimeline.clear();
      g.timelineStart = 0;
    }
    g.anchored = v7 && p.lensOverride == 2 && !g.timeline.empty();
  }
  {
    std::lock_guard<std::mutex> lock(g.interactionMutex);
    g.interactionInput.pressed = p.pressed != 0;
    g.interactionInput.reducedMotion = p.reducedMotion != 0;
    g.interactionInput.x = p.contactX;
    g.interactionInput.y = p.contactY;
  }
  if (!timed) {
    std::lock_guard<std::mutex> lock(g.discsMutex);
    g.panels.clear();
    for (uint32_t i = 0; i < p.panelCount; ++i) {
      const auto& r = p.panels[i];
      g.panels.push_back({r.x, r.y, r.width, r.height, r.radius});
    }
  }
  ++g.revision;
  SchedulerWake()->Notify();
}
}  // namespace

extern "C" __declspec(dllexport) LumeMaterialHandle __cdecl LumeMaterialAttach(const LumeMaterialParameters* p) {
  try {
    if (!Valid(p)) return 0;
    std::lock_guard<std::mutex> lock(g_mutex);
    if (GetPropW(p->owner, lume::window_ids::GlassOwnerProp) || !RegisterSurfaceClass()) return 0;
    auto g = std::make_shared<GlassInstance>();
    g->owner = p->owner;
    g->effectiveDpi.store(EffectiveOwnerDpi(g->owner), std::memory_order_relaxed);
    Configure(*g, *p);
    RefreshLiveLens(g.get());
    const auto id = g_nextId++;
    g_glasses.emplace(id, g);
    SetPropW(g->owner, lume::window_ids::GlassOwnerProp, reinterpret_cast<HANDLE>(g.get()));
    try {
      Scheduler().EnqueueAttach(g);
    } catch (...) {
      RemovePropW(g->owner, lume::window_ids::GlassOwnerProp);
      g_glasses.erase(id);
      throw;
    }
    return id;
  } catch (...) { return 0; }
}

extern "C" __declspec(dllexport) int __cdecl LumeMaterialUpdate(LumeMaterialHandle id, const LumeMaterialParameters* p) {
  try {
    if (!Valid(p)) return 0;
    std::lock_guard<std::mutex> lock(g_mutex);
    auto i = g_glasses.find(static_cast<uint32_t>(id));
    if (i == g_glasses.end() || i->second->owner != p->owner) return 0;
    Configure(*i->second, *p);
    return 1;
  } catch (...) { return 0; }
}

extern "C" __declspec(dllexport) void __cdecl LumeMaterialDetach(LumeMaterialHandle id) {
  std::shared_ptr<GlassInstance> g;
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    auto i = g_glasses.find(static_cast<uint32_t>(id));
    if (i == g_glasses.end()) return;
    g = std::move(i->second);
    g_glasses.erase(i);
  }
  g->stop = true;
  if (GetPropW(g->owner, lume::window_ids::GlassOwnerProp) == reinterpret_cast<HANDLE>(g.get()))
    RemovePropW(g->owner, lume::window_ids::GlassOwnerProp);
  if (const auto surface = g->surface.load()) {
    ShowWindowAsync(surface, SW_HIDE);
    PostMessageW(surface, WM_NULL, 0, 0);
  }
  Scheduler().EnqueueDetach(std::move(g));
}

extern "C" __declspec(dllexport) int __cdecl LumeMaterialInspect(LumeMaterialHandle id, LumeMaterialStatus* s) {
  if (!s || s->size != sizeof(*s)) return 0;
  std::lock_guard<std::mutex> lock(g_mutex);
  auto i = g_glasses.find(static_cast<uint32_t>(id));
  if (i == g_glasses.end()) return 0;
  const auto& g = *i->second;
  s->initialized = g.initialized;
  s->frameReady = g.frameReady;
  s->failed = g.failed;
  s->frames = g.frames;
  s->lastError = g.lastError;
  s->sources = g.sources;
  s->readySources = g.readySources;
  s->scenePixels = g.scenePixels;
  s->surfacePixels = g.surfacePixels;
  return 1;
}

extern "C" __declspec(dllexport) int __cdecl LumeMaterialStatistics(LumeMaterialStatisticsData* s) {
  if (!s || (s->size != LumeMaterialStatisticsV1Size && s->size != sizeof(*s))) return 0;
  std::lock_guard<std::mutex> lock(g_mutex);
  s->users = static_cast<uint32_t>(g_glasses.size());
  s->devices = g_glassCaptureRegistry.DeviceCount();
  s->captures = g_glassCaptureRegistry.CaptureCount();
  if (s->size == sizeof(*s)) {
    s->renderThreads = g_renderThreads.load(std::memory_order_relaxed);
    s->sharedBackdropPixels = g_sharedBackdropPixels.load(std::memory_order_relaxed);
    uint32_t perScene = 0;
    uint32_t dwmUsers = 0;
    for (const auto& entry : g_glasses) {
      perScene += entry.second->instanceScenePixels.load(std::memory_order_relaxed);
      if (entry.second->usingDwmPopup.load(std::memory_order_relaxed)) ++dwmUsers;
    }
    s->perScenePixels = perScene;
    s->dwmAcrylicUsers = dwmUsers;
  }
  return 1;
}

extern "C" __declspec(dllexport) int __cdecl LumeMaterialSetStudioSettings(uint32_t scope, const LumeStudioSettings* s) {
  try {
    if (s && s->size != sizeof(*s)) return 0;
    {
      std::lock_guard<std::mutex> lock(g_studioMutex);
      if (!s) {
        if (!g_studioSettings.erase(scope)) return 1;
      } else {
        const auto next = lume_studio_shape::Sanitized(*s);
        auto& current = g_studioSettings[scope];
        if (std::memcmp(&current, &next, sizeof(next)) == 0) return 1;
        current = next;
      }
    }
    std::lock_guard<std::mutex> lock(g_mutex);
    for (auto& entry : g_glasses) {
      if (entry.second->studioScope == scope) {
        ++entry.second->revision;
      }
    }
    SchedulerWake()->Notify();
    return 1;
  } catch (...) { return 0; }
}

extern "C" __declspec(dllexport) int __cdecl LumeMaterialSetWallpaper(
    uint64_t displayId, const RECT* bounds, const uint32_t* pixels,
    uint32_t width, uint32_t height, uint32_t canvasWidth,
    uint32_t canvasHeight, uint32_t generation) {
  try {
    GlobalBackdrop().SetWallpaper(displayId, bounds, pixels, width, height,
                                  canvasWidth, canvasHeight, generation);
    std::lock_guard<std::mutex> lock(g_mutex);
    for (auto& entry : g_glasses) {
      ++entry.second->revision;
    }
    SchedulerWake()->Notify();
    return 1;
  } catch (...) { return 0; }
}
