#include "platform/windows/native_ui/native_ui_controls.h"
#include <wincrypt.h>
#include <winhttp.h>
#include <algorithm>
#include <cmath>
#include <cstring>

namespace lume::platform::windows::native_ui {

VisibleRowRange ComputeVirtualGridRange(std::size_t itemCount, std::size_t columns,
    float rowHeight, float rowGap, float scrollY, float viewportHeight, std::size_t bufferRows) noexcept {
    VisibleRowRange out{};
    if (itemCount == 0 || columns == 0 || rowHeight <= 0.f) return out;
    const std::size_t totalRows = (itemCount + columns - 1) / columns;
    const float stride = std::max(1.f, rowHeight + std::max(0.f, rowGap));
    out.totalHeight = static_cast<float>(totalRows) * stride - std::max(0.f, rowGap);
    if (viewportHeight <= 0.f) return out;

    const float clampedScroll = std::max(0.f, scrollY);
    const std::size_t firstVisible = static_cast<std::size_t>(std::floor(clampedScroll / stride));
    const std::size_t lastVisible = static_cast<std::size_t>(std::floor((clampedScroll + viewportHeight) / stride));
    const std::size_t firstRow = firstVisible > bufferRows ? firstVisible - bufferRows : 0;
    const std::size_t endRow = std::min(totalRows, lastVisible + 1 + bufferRows);

    out.firstIndex = std::min(itemCount, firstRow * columns);
    out.endIndex = std::min(itemCount, endRow * columns);
    return out;
}

ThemePalette MakeThemePalette(bool dark) noexcept {
    ThemePalette p{};
    p.dark = dark;
    if (dark) {
        p.backdropTint = D2D1::ColorF(0.075f, 0.078f, 0.105f, 0.84f);
        p.surface = D2D1::ColorF(0.114f, 0.118f, 0.153f, 0.92f);
        p.surfaceElevated = D2D1::ColorF(0.153f, 0.157f, 0.200f, 0.96f);
        p.controlBg = D2D1::ColorF(0.196f, 0.204f, 0.255f, 0.96f);
        p.controlHover = D2D1::ColorF(0.255f, 0.263f, 0.329f, 1.f);
        p.controlActive = D2D1::ColorF(0.302f, 0.314f, 0.388f, 1.f);
        p.border = D2D1::ColorF(1.f, 1.f, 1.f, 0.10f);
        p.accent = D2D1::ColorF(0.545f, 0.361f, 0.965f, 1.f);
        p.accentHover = D2D1::ColorF(0.620f, 0.451f, 0.980f, 1.f);
        p.textPrimary = D2D1::ColorF(0.957f, 0.957f, 0.965f, 1.f);
        p.textSecondary = D2D1::ColorF(0.631f, 0.635f, 0.678f, 1.f);
        p.success = D2D1::ColorF(0.180f, 0.800f, 0.443f, 1.f);
        p.danger = D2D1::ColorF(0.937f, 0.267f, 0.267f, 1.f);
    } else {
        p.backdropTint = D2D1::ColorF(0.961f, 0.961f, 0.969f, 0.94f);
        p.surface = D2D1::ColorF(0.980f, 0.980f, 0.988f, 0.97f);
        p.surfaceElevated = D2D1::ColorF(1.f, 1.f, 1.f, 1.f);
        p.controlBg = D2D1::ColorF(0.910f, 0.914f, 0.933f, 1.f);
        p.controlHover = D2D1::ColorF(0.859f, 0.867f, 0.898f, 1.f);
        p.controlActive = D2D1::ColorF(0.812f, 0.824f, 0.863f, 1.f);
        p.border = D2D1::ColorF(0.f, 0.f, 0.f, 0.08f);
        p.accent = D2D1::ColorF(0.039f, 0.518f, 1.f, 1.f);
        p.accentHover = D2D1::ColorF(0.165f, 0.584f, 1.f, 1.f);
        p.textPrimary = D2D1::ColorF(0.114f, 0.114f, 0.122f, 1.f);
        p.textSecondary = D2D1::ColorF(0.431f, 0.431f, 0.451f, 1.f);
        p.success = D2D1::ColorF(0.157f, 0.655f, 0.271f, 1.f);
        p.danger = D2D1::ColorF(0.863f, 0.149f, 0.149f, 1.f);
    }
    return p;
}

float SliderRatioForPoint(const UiRect& bounds, float x) noexcept {
    if (bounds.w <= 1.f) return 0.f;
    const float raw = (x - bounds.x) / bounds.w;
    return std::clamp(raw, 0.f, 1.f);
}

const UiControl* UiInteractionState::HitTest(const std::vector<UiControl>& controls, float x, float y) const noexcept {
    for (auto it = controls.rbegin(); it != controls.rend(); ++it) {
        if (!it->disabled && it->bounds.Contains(x, y)) return &*it;
    }
    return nullptr;
}

bool UiInteractionState::OnMouseMove(const std::vector<UiControl>& controls, float x, float y) {
    if (!draggingSliderId.empty()) {
        for (const auto& ctrl : controls) {
            if (ctrl.id == draggingSliderId && ctrl.kind == ControlKind::Slider && ctrl.onSlide) {
                const float ratio = SliderRatioForPoint(ctrl.bounds, x);
                ctrl.onSlide(ctrl.minVal + ratio * (ctrl.maxVal - ctrl.minVal));
                return true;
            }
        }
        return false;
    }
    const auto* hit = HitTest(controls, x, y);
    const std::string next = hit ? hit->id : std::string{};
    if (next == hoverId) return false;
    hoverId = std::move(next);
    return true;
}

bool UiInteractionState::OnMouseDown(const std::vector<UiControl>& controls, float x, float y) {
    const auto* hit = HitTest(controls, x, y);
    if (!hit) {
        const bool hadFocus = !focusedInputId.empty() || !activeId.empty();
        focusedInputId.clear();
        activeId.clear();
        return hadFocus;
    }
    activeId = hit->id;
    if (hit->kind == ControlKind::TextInput) {
        focusedInputId = hit->id;
        return true;
    }
    focusedInputId.clear();
    if (hit->kind == ControlKind::Slider && hit->onSlide) {
        draggingSliderId = hit->id;
        const float ratio = SliderRatioForPoint(hit->bounds, x);
        hit->onSlide(hit->minVal + ratio * (hit->maxVal - hit->minVal));
    }
    return true;
}

bool UiInteractionState::OnMouseUp(const std::vector<UiControl>& controls, float x, float y) {
    const bool wasDragging = !draggingSliderId.empty();
    draggingSliderId.clear();
    const std::string pressed = std::move(activeId);
    activeId.clear();
    if (pressed.empty()) return false;
    if (!wasDragging) {
        const auto* hit = HitTest(controls, x, y);
        if (hit && hit->id == pressed && hit->onClick) hit->onClick();
    }
    return true;
}

void UiInteractionState::ClearPointerStates() {
    hoverId.clear();
    activeId.clear();
    draggingSliderId.clear();
}

NativeSurface::~NativeSurface() {
    SetNotifyTarget(nullptr, 0);
    StopNetworkWorker();
    if (stopEvent_) {
        CloseHandle(stopEvent_);
        stopEvent_ = nullptr;
    }
    DiscardDeviceResources();
    wic_.Reset();
    dwrite_.Reset();
    d2dFactory_.Reset();
}

void NativeSurface::StopNetworkWorker() {
    {
        std::lock_guard lock(netMutex_);
        stopNetWorker_ = true;
        pendingUrls_.clear();
        queuedUrls_.clear();
        completedImages_.clear();
        completedBytes_ = 0;
    }
    if (stopEvent_) SetEvent(stopEvent_);
    netCv_.notify_all();
    if (netWorker_.joinable()) netWorker_.join();
}

void NativeSurface::SetNotifyTarget(HWND hwnd, UINT message) noexcept {
    std::lock_guard lock(netMutex_);
    notifyHwnd_ = hwnd;
    notifyMsg_ = message;
}

bool NativeSurface::InitializeFactories() {
    if (!d2dFactory_) {
        if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1),
            nullptr, reinterpret_cast<void**>(d2dFactory_.GetAddressOf())))) return false;
    }
    if (!dwrite_) {
        if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
            reinterpret_cast<IUnknown**>(dwrite_.GetAddressOf())))) return false;
    }
    if (!wic_) {
        CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
            IID_PPV_ARGS(wic_.GetAddressOf()));
    }
    return d2dFactory_ && dwrite_;
}

bool NativeSurface::CreateDCompChain(HWND hwnd, unsigned widthPx, unsigned heightPx, float dpi) {
    DiscardDeviceResources();
    constexpr UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0,
        D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0};
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags,
        levels, 4, D3D11_SDK_VERSION, d3dDevice_.GetAddressOf(), nullptr, d3dContext_.GetAddressOf());
    if (FAILED(hr)) {
        hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, flags,
            levels, 4, D3D11_SDK_VERSION, d3dDevice_.GetAddressOf(), nullptr, d3dContext_.GetAddressOf());
    }
    if (FAILED(hr) || FAILED(d3dDevice_.As(&dxgiDevice_))) return false;
    if (FAILED(d2dFactory_->CreateDevice(dxgiDevice_.Get(), d2dDevice_.GetAddressOf()))) return false;
    if (FAILED(d2dDevice_->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, d2dContext_.GetAddressOf())))
        return false;

    Microsoft::WRL::ComPtr<IDXGIAdapter> adapter;
    Microsoft::WRL::ComPtr<IDXGIFactory2> factory;
    if (FAILED(dxgiDevice_->GetAdapter(adapter.GetAddressOf())) ||
        FAILED(adapter->GetParent(IID_PPV_ARGS(factory.GetAddressOf())))) return false;

    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Width = std::max(1u, widthPx);
    desc.Height = std::max(1u, heightPx);
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 2;
    desc.Scaling = DXGI_SCALING_STRETCH;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    desc.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
    if (FAILED(factory->CreateSwapChainForComposition(dxgiDevice_.Get(), &desc, nullptr,
        swapChain_.GetAddressOf()))) return false;

    if (FAILED(DCompositionCreateDevice(dxgiDevice_.Get(), IID_PPV_ARGS(dcompDevice_.GetAddressOf()))) ||
        FAILED(dcompDevice_->CreateTargetForHwnd(hwnd, TRUE, dcompTarget_.GetAddressOf())) ||
        FAILED(dcompDevice_->CreateVisual(dcompVisual_.GetAddressOf())) ||
        FAILED(dcompVisual_->SetContent(swapChain_.Get())) ||
        FAILED(dcompTarget_->SetRoot(dcompVisual_.Get())) ||
        FAILED(dcompDevice_->Commit())) return false;

    Microsoft::WRL::ComPtr<ID3D11Texture2D> backbuffer;
    if (SUCCEEDED(swapChain_->GetBuffer(0, IID_PPV_ARGS(backbuffer.GetAddressOf())))) {
        d3dDevice_->CreateRenderTargetView(backbuffer.Get(), nullptr, backbufferRtv_.GetAddressOf());
    }
    Microsoft::WRL::ComPtr<IDXGISurface> surface;
    if (FAILED(swapChain_->GetBuffer(0, IID_PPV_ARGS(surface.GetAddressOf())))) return false;
    D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), dpi, dpi);
    if (FAILED(d2dContext_->CreateBitmapFromDxgiSurface(surface.Get(), &props,
        targetBitmap_.GetAddressOf()))) return false;
    d2dContext_->SetTarget(targetBitmap_.Get());
    d2dContext_->SetDpi(dpi, dpi);
    usingDComp_ = true;
    targetW_ = desc.Width;
    targetH_ = desc.Height;
    targetDpi_ = dpi;
    return true;
}

bool NativeSurface::CreateFallbackHwndTarget(HWND hwnd, unsigned widthPx, unsigned heightPx, float dpi) {
    DiscardDeviceResources();
    const D2D1_SIZE_U size = D2D1::SizeU(std::max(1u, widthPx), std::max(1u, heightPx));
    auto props = D2D1::RenderTargetProperties();
    props.dpiX = dpi;
    props.dpiY = dpi;
    if (FAILED(d2dFactory_->CreateHwndRenderTarget(props,
        D2D1::HwndRenderTargetProperties(hwnd, size), hwndTarget_.GetAddressOf()))) return false;
    usingDComp_ = false;
    targetW_ = size.width;
    targetH_ = size.height;
    targetDpi_ = dpi;
    return true;
}

bool NativeSurface::EnsureTarget(HWND hwnd, unsigned widthPx, unsigned heightPx, float dpi) {
    if (!hwnd || !InitializeFactories()) return false;
    if (d2dContext_ || hwndTarget_) return true;
    if (CreateDCompChain(hwnd, widthPx, heightPx, dpi)) return true;
    DiscardDeviceResources();
    return CreateFallbackHwndTarget(hwnd, widthPx, heightPx, dpi);
}

void NativeSurface::Resize(unsigned widthPx, unsigned heightPx, float dpi) {
    const unsigned w = std::max(1u, widthPx);
    const unsigned h = std::max(1u, heightPx);
    if (!d2dContext_ && !hwndTarget_) {
        targetW_ = w;
        targetH_ = h;
        targetDpi_ = dpi;
        return;
    }
    if (usingDComp_ && swapChain_ && d2dContext_) {
        if (w == targetW_ && h == targetH_) {
            if (std::abs(dpi - targetDpi_) > 0.5f) {
                d2dContext_->SetDpi(dpi, dpi);
                targetDpi_ = dpi;
            }
            return;
        }
        d2dContext_->SetTarget(nullptr);
        targetBitmap_.Reset();
        backbufferRtv_.Reset();
        if (FAILED(swapChain_->ResizeBuffers(0, w, h, DXGI_FORMAT_UNKNOWN, 0))) {
            DiscardDeviceResources();
            return;
        }
        Microsoft::WRL::ComPtr<ID3D11Texture2D> backbuffer;
        if (d3dDevice_ && SUCCEEDED(swapChain_->GetBuffer(0, IID_PPV_ARGS(backbuffer.GetAddressOf())))) {
            d3dDevice_->CreateRenderTargetView(backbuffer.Get(), nullptr, backbufferRtv_.GetAddressOf());
        }
        Microsoft::WRL::ComPtr<IDXGISurface> surface;
        if (FAILED(swapChain_->GetBuffer(0, IID_PPV_ARGS(surface.GetAddressOf())))) {
            DiscardDeviceResources();
            return;
        }
        D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(
            D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), dpi, dpi);
        if (FAILED(d2dContext_->CreateBitmapFromDxgiSurface(surface.Get(), &props,
            targetBitmap_.GetAddressOf()))) {
            DiscardDeviceResources();
            return;
        }
        d2dContext_->SetTarget(targetBitmap_.Get());
        d2dContext_->SetDpi(dpi, dpi);
        targetW_ = w;
        targetH_ = h;
        targetDpi_ = dpi;
    } else if (hwndTarget_) {
        if (FAILED(hwndTarget_->Resize(D2D1::SizeU(w, h)))) {
            DiscardDeviceResources();
            return;
        }
        hwndTarget_->SetDpi(dpi, dpi);
        targetW_ = w;
        targetH_ = h;
        targetDpi_ = dpi;
    }
}

void NativeSurface::DiscardDeviceResources() {
    ClearBitmapCache();
    brush_.Reset();
    if (d2dContext_) d2dContext_->SetTarget(nullptr);
    targetBitmap_.Reset();
    backbufferRtv_.Reset();
    swapChain_.Reset();
    dcompVisual_.Reset();
    dcompTarget_.Reset();
    dcompDevice_.Reset();
    d2dContext_.Reset();
    d2dDevice_.Reset();
    dxgiDevice_.Reset();
    d3dContext_.Reset();
    d3dDevice_.Reset();
    hwndTarget_.Reset();
    usingDComp_ = false;
}

ID2D1RenderTarget* NativeSurface::RenderTarget() const noexcept {
    if (d2dContext_) return d2dContext_.Get();
    return hwndTarget_.Get();
}

bool NativeSurface::BeginDraw(const ThemePalette& palette) {
    return BeginDraw(palette, true);
}

bool NativeSurface::BeginDraw(const ThemePalette& palette, bool clearTarget) {
    auto* rt = RenderTarget();
    if (!rt) return false;
    rt->BeginDraw();
    rt->SetTransform(D2D1::Matrix3x2F::Identity());
    if (clearTarget || !usingDComp_) {
        rt->Clear(usingDComp_ ? palette.backdropTint :
            D2D1::ColorF(palette.backdropTint.r, palette.backdropTint.g, palette.backdropTint.b, 1.f));
    }
    return true;
}

bool NativeSurface::EndDraw() {
    auto* rt = RenderTarget();
    if (!rt) return false;
    const HRESULT hr = rt->EndDraw();
    if (hr == D2DERR_RECREATE_TARGET) {
        DiscardDeviceResources();
        return false;
    }
    if (usingDComp_ && swapChain_) {
        const HRESULT presentHr = swapChain_->Present(1, 0);
        if (presentHr == DXGI_ERROR_DEVICE_REMOVED || presentHr == DXGI_ERROR_DEVICE_RESET) {
            DiscardDeviceResources();
            return false;
        }
        if (dcompDevice_) dcompDevice_->Commit();
    }
    return SUCCEEDED(hr);
}

ID2D1SolidColorBrush* NativeSurface::Brush(const D2D1_COLOR_F& color) {
    auto* rt = RenderTarget();
    if (!rt) return nullptr;
    if (!brush_) {
        if (FAILED(rt->CreateSolidColorBrush(color, brush_.GetAddressOf()))) return nullptr;
    } else {
        brush_->SetColor(color);
    }
    return brush_.Get();
}

IDWriteTextFormat* NativeSurface::TextFormat(float sizeDip, bool semibold,
    DWRITE_TEXT_ALIGNMENT align, bool ellipsis) {
    if (!dwrite_) return nullptr;
    const std::uint64_t quantized = static_cast<std::uint64_t>(std::lround(sizeDip * 10.f));
    const std::uint64_t key = (quantized << 8) | (semibold ? 1ULL : 0ULL) |
        (static_cast<std::uint64_t>(align) << 2) | (ellipsis ? 16ULL : 0ULL);
    if (const auto it = formats_.find(key); it != formats_.end()) return it->second.Get();

    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmt;
    const DWRITE_FONT_WEIGHT weight = semibold ? DWRITE_FONT_WEIGHT_SEMI_BOLD : DWRITE_FONT_WEIGHT_NORMAL;
    if (FAILED(dwrite_->CreateTextFormat(L"Segoe UI Variable Text", nullptr, weight,
        DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, sizeDip, L"zh-CN", fmt.GetAddressOf()))) {
        if (FAILED(dwrite_->CreateTextFormat(L"Microsoft YaHei UI", nullptr, weight,
            DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, sizeDip, L"zh-CN", fmt.GetAddressOf()))) {
            return nullptr;
        }
    }
    fmt->SetTextAlignment(align);
    fmt->SetParagraphAlignment(ellipsis ? DWRITE_PARAGRAPH_ALIGNMENT_CENTER : DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    fmt->SetWordWrapping(ellipsis ? DWRITE_WORD_WRAPPING_NO_WRAP : DWRITE_WORD_WRAPPING_WRAP);
    if (ellipsis) {
        Microsoft::WRL::ComPtr<IDWriteInlineObject> sign;
        if (SUCCEEDED(dwrite_->CreateEllipsisTrimmingSign(fmt.Get(), sign.GetAddressOf()))) {
            DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
            fmt->SetTrimming(&trim, sign.Get());
        }
    }
    auto* raw = fmt.Get();
    formats_.emplace(key, std::move(fmt));
    return raw;
}

namespace {

constexpr std::uint64_t kFailureRetryCooldownMs = 30000;
constexpr std::size_t kMaxCompletedImages = 16;
constexpr std::size_t kMaxCompletedBytes = 16 * 1024 * 1024;

bool IsHttpUrl(std::wstring_view value) noexcept {
    return value.rfind(L"https://", 0) == 0 || value.rfind(L"http://", 0) == 0;
}

struct WinHttpAsyncContext {
    HANDLE doneEvent = nullptr;
    HANDLE closedEvent = nullptr;
    std::atomic<bool> failed{false};
    std::atomic<DWORD> bytesValue{0};
};

void CALLBACK WinHttpAsyncCallback(HINTERNET, DWORD_PTR contextValue, DWORD status,
    LPVOID statusInfo, DWORD statusInfoLength) {
    auto* ctx = reinterpret_cast<WinHttpAsyncContext*>(contextValue);
    if (!ctx) return;
    switch (status) {
    case WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE:
    case WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE:
        if (ctx->doneEvent) SetEvent(ctx->doneEvent);
        break;
    case WINHTTP_CALLBACK_STATUS_DATA_AVAILABLE:
        if (statusInfo && statusInfoLength >= sizeof(DWORD)) {
            ctx->bytesValue.store(*static_cast<const DWORD*>(statusInfo));
        }
        if (ctx->doneEvent) SetEvent(ctx->doneEvent);
        break;
    case WINHTTP_CALLBACK_STATUS_READ_COMPLETE:
        ctx->bytesValue.store(statusInfoLength);
        if (ctx->doneEvent) SetEvent(ctx->doneEvent);
        break;
    case WINHTTP_CALLBACK_STATUS_REQUEST_ERROR:
        ctx->failed.store(true);
        if (ctx->doneEvent) SetEvent(ctx->doneEvent);
        break;
    case WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING:
        if (ctx->closedEvent) SetEvent(ctx->closedEvent);
        break;
    default:
        break;
    }
}

std::vector<std::uint8_t> FetchImageBytesHttp(const std::wstring& url,
    HANDLE stopEvent, const std::atomic<bool>& stopFlag) {
    constexpr std::size_t kMaxImageBytes = 4 * 1024 * 1024;
    if (url.empty() || url.size() > 2048 || stopFlag.load()) return {};

    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t host[256]{};
    wchar_t path[1536]{};
    wchar_t extra[1536]{};
    uc.lpszHostName = host;
    uc.dwHostNameLength = 255;
    uc.lpszUrlPath = path;
    uc.dwUrlPathLength = 1535;
    uc.lpszExtraInfo = extra;
    uc.dwExtraInfoLength = 1535;
    if (!WinHttpCrackUrl(url.c_str(), static_cast<DWORD>(url.size()), 0, &uc)) return {};
    if (!host[0]) return {};

    const bool useTls = (uc.nScheme == INTERNET_SCHEME_HTTPS);
    if (uc.nScheme != INTERNET_SCHEME_HTTP && !useTls) return {};
    std::wstring reqPath = path[0] ? std::wstring(path) : std::wstring(L"/");
    reqPath += extra;

    WinHttpAsyncContext ctx{};
    ctx.doneEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    ctx.closedEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!ctx.doneEvent || !ctx.closedEvent) {
        if (ctx.doneEvent) CloseHandle(ctx.doneEvent);
        if (ctx.closedEvent) CloseHandle(ctx.closedEvent);
        return {};
    }

    struct AsyncHandles {
        WinHttpAsyncContext& ctx;
        HINTERNET session = nullptr;
        HINTERNET conn = nullptr;
        HINTERNET req = nullptr;
        ~AsyncHandles() {
            if (req) {
                WinHttpCloseHandle(req);
                WaitForSingleObject(ctx.closedEvent, 2000);
            }
            if (conn) WinHttpCloseHandle(conn);
            if (session) WinHttpCloseHandle(session);
            CloseHandle(ctx.closedEvent);
            CloseHandle(ctx.doneEvent);
        }
    } handles{ctx};

    handles.session = WinHttpOpen(L"LumeNativeUi/1.1", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
        WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, WINHTTP_FLAG_ASYNC);
    if (!handles.session) return {};
    WinHttpSetTimeouts(handles.session, 4000, 4000, 4000, 6000);

    handles.conn = WinHttpConnect(handles.session, host, uc.nPort, 0);
    if (!handles.conn) return {};

    const DWORD flags = useTls ? WINHTTP_FLAG_SECURE : 0;
    handles.req = WinHttpOpenRequest(handles.conn, L"GET", reqPath.c_str(), nullptr,
        WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
    if (!handles.req) return {};
    if (WinHttpSetStatusCallback(handles.req, WinHttpAsyncCallback,
        WINHTTP_CALLBACK_FLAG_ALL_COMPLETIONS | WINHTTP_CALLBACK_FLAG_HANDLES, 0) == WINHTTP_INVALID_STATUS_CALLBACK) {
        return {};
    }
    DWORD_PTR ctxPtr = reinterpret_cast<DWORD_PTR>(&ctx);
    WinHttpSetOption(handles.req, WINHTTP_OPTION_CONTEXT_VALUE, &ctxPtr, sizeof(ctxPtr));
    DWORD redirectPolicy = WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
    WinHttpSetOption(handles.req, WINHTTP_OPTION_REDIRECT_POLICY, &redirectPolicy, sizeof(redirectPolicy));

    const auto waitAsync = [&]() -> bool {
        HANDLE waitHandles[2] = {stopEvent ? stopEvent : ctx.doneEvent, ctx.doneEvent};
        const DWORD waitCount = stopEvent ? 2u : 1u;
        const DWORD res = WaitForMultipleObjects(waitCount, waitHandles, FALSE, 6000);
        if (stopEvent && res == WAIT_OBJECT_0) return false;
        return res == (stopEvent ? WAIT_OBJECT_0 + 1 : WAIT_OBJECT_0) && !ctx.failed.load() && !stopFlag.load();
    };

    ResetEvent(ctx.doneEvent);
    if (!WinHttpSendRequest(handles.req, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
        WINHTTP_NO_REQUEST_DATA, 0, 0, reinterpret_cast<DWORD_PTR>(&ctx)) || !waitAsync()) {
        return {};
    }
    ResetEvent(ctx.doneEvent);
    if (!WinHttpReceiveResponse(handles.req, nullptr) || !waitAsync()) {
        return {};
    }

    DWORD status = 0;
    DWORD statusLen = sizeof(status);
    if (!WinHttpQueryHeaders(handles.req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
        WINHTTP_HEADER_NAME_BY_INDEX, &status, &statusLen, WINHTTP_NO_HEADER_INDEX) ||
        status < 200 || status >= 300) {
        return {};
    }

    std::vector<std::uint8_t> out;
    std::vector<std::uint8_t> chunk;
    for (;;) {
        if (stopFlag.load()) return {};
        ResetEvent(ctx.doneEvent);
        ctx.bytesValue.store(0);
        if (!WinHttpQueryDataAvailable(handles.req, nullptr) || !waitAsync()) return {};
        const DWORD avail = ctx.bytesValue.load();
        if (!avail) break;
        if (out.size() + avail > kMaxImageBytes) return {};
        chunk.resize(avail);
        ResetEvent(ctx.doneEvent);
        ctx.bytesValue.store(0);
        if (!WinHttpReadData(handles.req, chunk.data(), avail, nullptr) || !waitAsync()) return {};
        const DWORD read = ctx.bytesValue.load();
        if (!read) break;
        out.insert(out.end(), chunk.begin(), chunk.begin() + static_cast<std::ptrdiff_t>(read));
    }
    return out;
}

bool DecodeBytesToPbgra(IWICImagingFactory* wic, const std::uint8_t* data, std::size_t size,
    unsigned& outW, unsigned& outH, std::vector<std::uint8_t>& outPixels) {
    if (!wic || !data || !size || size > 4 * 1024 * 1024) return false;
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, size);
    if (!mem) return false;
    void* ptr = GlobalLock(mem);
    if (!ptr) {
        GlobalFree(mem);
        return false;
    }
    std::memcpy(ptr, data, size);
    GlobalUnlock(mem);

    Microsoft::WRL::ComPtr<IStream> stream;
    if (FAILED(CreateStreamOnHGlobal(mem, TRUE, stream.GetAddressOf()))) {
        GlobalFree(mem);
        return false;
    }
    Microsoft::WRL::ComPtr<IWICBitmapDecoder> decoder;
    if (FAILED(wic->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand,
        decoder.GetAddressOf()))) return false;
    Microsoft::WRL::ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(decoder->GetFrame(0, frame.GetAddressOf()))) return false;
    UINT w = 0, h = 0;
    if (FAILED(frame->GetSize(&w, &h)) || !w || !h || w > 4096 || h > 4096) return false;
    const std::size_t byteSize = static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4u;
    if (byteSize > 16 * 1024 * 1024) return false;

    Microsoft::WRL::ComPtr<IWICFormatConverter> converter;
    if (FAILED(wic->CreateFormatConverter(converter.GetAddressOf()))) return false;
    if (FAILED(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppPBGRA,
        WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom))) return false;
    outPixels.resize(byteSize);
    if (FAILED(converter->CopyPixels(nullptr, w * 4u, static_cast<UINT>(byteSize), outPixels.data()))) {
        outPixels.clear();
        return false;
    }
    outW = w;
    outH = h;
    return true;
}

Microsoft::WRL::ComPtr<ID2D1Bitmap> ConvertDecoderToBitmap(IWICImagingFactory* wic,
    IWICBitmapDecoder* decoder, ID2D1RenderTarget* rt) {
    if (!wic || !decoder || !rt) return {};
    Microsoft::WRL::ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(decoder->GetFrame(0, frame.GetAddressOf()))) return {};
    Microsoft::WRL::ComPtr<IWICFormatConverter> converter;
    if (FAILED(wic->CreateFormatConverter(converter.GetAddressOf()))) return {};
    if (FAILED(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppPBGRA,
        WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom))) return {};
    Microsoft::WRL::ComPtr<ID2D1Bitmap> bmp;
    if (FAILED(rt->CreateBitmapFromWicBitmap(converter.Get(), nullptr, bmp.GetAddressOf()))) return {};
    return bmp;
}

}  // namespace

Microsoft::WRL::ComPtr<ID2D1Bitmap> NativeSurface::DecodeBitmapFromFile(const std::wstring& path) {
    auto* rt = RenderTarget();
    if (!wic_ || !rt || path.empty()) return {};
    Microsoft::WRL::ComPtr<IWICBitmapDecoder> decoder;
    if (FAILED(wic_->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ,
        WICDecodeMetadataCacheOnDemand, decoder.GetAddressOf()))) return {};
    return ConvertDecoderToBitmap(wic_.Get(), decoder.Get(), rt);
}

Microsoft::WRL::ComPtr<ID2D1Bitmap> NativeSurface::DecodeBitmapFromBytes(
    const std::uint8_t* data, std::size_t size) {
    auto* rt = RenderTarget();
    if (!wic_ || !rt) return {};
    unsigned w = 0, h = 0;
    std::vector<std::uint8_t> pixels;
    if (!DecodeBytesToPbgra(wic_.Get(), data, size, w, h, pixels)) return {};
    Microsoft::WRL::ComPtr<ID2D1Bitmap> bmp;
    if (FAILED(rt->CreateBitmap(D2D1::SizeU(w, h), pixels.data(), w * 4u,
        D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED)),
        bmp.GetAddressOf()))) return {};
    return bmp;
}

Microsoft::WRL::ComPtr<ID2D1Bitmap> NativeSurface::DecodeBitmapFromDataUri(std::wstring_view dataUri) {
    if (!wic_ || !RenderTarget()) return {};
    const auto comma = dataUri.find(L",");
    if (comma == dataUri.npos || comma + 1 >= dataUri.size()) return {};
    const auto b64Wide = dataUri.substr(comma + 1);
    if (b64Wide.size() > 512 * 1024) return {};
    std::string b64;
    b64.reserve(b64Wide.size());
    for (wchar_t ch : b64Wide) {
        if (ch < 32 || ch > 126) return {};
        b64.push_back(static_cast<char>(ch));
    }
    DWORD size = 0;
    if (!CryptStringToBinaryA(b64.data(), static_cast<DWORD>(b64.size()),
        CRYPT_STRING_BASE64, nullptr, &size, nullptr, nullptr) || !size || size > 512 * 1024) return {};
    std::vector<std::uint8_t> raw(size);
    if (!CryptStringToBinaryA(b64.data(), static_cast<DWORD>(b64.size()),
        CRYPT_STRING_BASE64, raw.data(), &size, nullptr, nullptr)) return {};
    return DecodeBitmapFromBytes(raw.data(), size);
}

void NativeSurface::ImageWorkerLoop() {
    const HRESULT comHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    Microsoft::WRL::ComPtr<IWICImagingFactory> workerWic;
    if (SUCCEEDED(comHr) || comHr == RPC_E_CHANGED_MODE) {
        CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
            IID_PPV_ARGS(workerWic.GetAddressOf()));
    }
    for (;;) {
        std::wstring url;
        {
            std::unique_lock lock(netMutex_);
            netCv_.wait(lock, [&] { return stopNetWorker_ || !pendingUrls_.empty(); });
            if (stopNetWorker_) break;
            url = std::move(pendingUrls_.front());
            pendingUrls_.pop_front();
        }
        auto bytes = FetchImageBytesHttp(url, stopEvent_, stopNetWorker_);
        DecodedImage result;
        result.key = url;
        if (!bytes.empty() && workerWic && !stopNetWorker_) {
            DecodeBytesToPbgra(workerWic.Get(), bytes.data(), bytes.size(),
                result.width, result.height, result.bgraPixels);
        }

        HWND targetHwnd = nullptr;
        UINT targetMsg = 0;
        {
            std::lock_guard lock(netMutex_);
            queuedUrls_.erase(url);
            if (!stopNetWorker_) {
                const std::size_t payloadBytes = result.bgraPixels.size();
                if (completedImages_.size() < kMaxCompletedImages &&
                    completedBytes_ + payloadBytes <= kMaxCompletedBytes) {
                    completedBytes_ += payloadBytes;
                    completedImages_.push_back(std::move(result));
                } else if (payloadBytes == 0 && completedImages_.size() < kMaxCompletedImages) {
                    completedImages_.push_back(std::move(result));
                }
                targetHwnd = notifyHwnd_;
                targetMsg = notifyMsg_;
            }
        }
        if (targetHwnd && targetMsg) PostMessageW(targetHwnd, targetMsg, 0, 0);
    }
    workerWic.Reset();
    if (SUCCEEDED(comHr)) CoUninitialize();
}

void NativeSurface::EnqueueRemoteImage(const std::wstring& url) {
    std::lock_guard lock(netMutex_);
    if (stopNetWorker_ || queuedUrls_.count(url) || pendingUrls_.size() >= 64) return;
    if (!stopEvent_) stopEvent_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    queuedUrls_.insert(url);
    pendingUrls_.push_back(url);
    if (!netWorker_.joinable()) {
        netWorker_ = std::thread([this] { ImageWorkerLoop(); });
    }
    netCv_.notify_one();
}

bool NativeSurface::DrainCompletedDownloads() {
    std::vector<DecodedImage> items;
    {
        std::lock_guard lock(netMutex_);
        if (completedImages_.empty()) return false;
        items.swap(completedImages_);
        completedBytes_ = 0;
    }
    auto* rt = RenderTarget();
    bool updated = false;
    const auto now = GetTickCount64();
    for (const auto& item : items) {
        if (item.bgraPixels.empty() || !rt || !item.width || !item.height) {
            if (failedImages_.size() > 128) failedImages_.clear();
            failedImages_[item.key] = now;
            continue;
        }
        Microsoft::WRL::ComPtr<ID2D1Bitmap> decoded;
        if (FAILED(rt->CreateBitmap(D2D1::SizeU(item.width, item.height), item.bgraPixels.data(),
            item.width * 4u, D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED)),
            decoded.GetAddressOf()))) {
            if (failedImages_.size() > 128) failedImages_.clear();
            failedImages_[item.key] = now;
            continue;
        }
        failedImages_.erase(item.key);
        TrimBitmapCache(47);
        bitmapLru_.push_front(item.key);
        bitmaps_.emplace(item.key, BitmapEntry{std::move(decoded), bitmapLru_.begin()});
        updated = true;
    }
    return updated;
}

ID2D1Bitmap* NativeSurface::LoadCachedBitmap(std::wstring_view keyOrPath) {
    if (keyOrPath.empty() || !RenderTarget()) return nullptr;
    const std::wstring key(keyOrPath);
    if (const auto it = bitmaps_.find(key); it != bitmaps_.end()) {
        bitmapLru_.splice(bitmapLru_.begin(), bitmapLru_, it->second.lruIt);
        return it->second.bitmap.Get();
    }
    const auto now = GetTickCount64();
    if (const auto fit = failedImages_.find(key); fit != failedImages_.end()) {
        if (now - fit->second < kFailureRetryCooldownMs) return nullptr;
        failedImages_.erase(fit);
    }

    if (IsHttpUrl(key)) {
        EnqueueRemoteImage(key);
        return nullptr;
    }
    Microsoft::WRL::ComPtr<ID2D1Bitmap> decoded = key.rfind(L"data:image/", 0) == 0
        ? DecodeBitmapFromDataUri(key)
        : DecodeBitmapFromFile(key);
    if (!decoded) {
        if (failedImages_.size() > 128) failedImages_.clear();
        failedImages_[key] = now;
        return nullptr;
    }
    TrimBitmapCache(47);
    bitmapLru_.push_front(key);
    auto* raw = decoded.Get();
    bitmaps_.emplace(key, BitmapEntry{std::move(decoded), bitmapLru_.begin()});
    return raw;
}

void NativeSurface::TrimBitmapCache(std::size_t maxEntries) {
    while (bitmaps_.size() > maxEntries && !bitmapLru_.empty()) {
        const auto oldest = std::move(bitmapLru_.back());
        bitmapLru_.pop_back();
        bitmaps_.erase(oldest);
    }
}

void NativeSurface::ClearBitmapCache() {
    bitmaps_.clear();
    bitmapLru_.clear();
}

void NativeSurface::FillRounded(const UiRect& rect, float radius, const D2D1_COLOR_F& color) {
    auto* rt = RenderTarget();
    auto* br = Brush(color);
    if (!rt || !br || rect.w <= 0.f || rect.h <= 0.f) return;
    rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(rect.x, rect.y, rect.x + rect.w, rect.y + rect.h),
        radius, radius), br);
}

void NativeSurface::StrokeRounded(const UiRect& rect, float radius, const D2D1_COLOR_F& color, float width) {
    auto* rt = RenderTarget();
    auto* br = Brush(color);
    if (!rt || !br || rect.w <= 0.f || rect.h <= 0.f) return;
    rt->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(rect.x, rect.y, rect.x + rect.w, rect.y + rect.h),
        radius, radius), br, width);
}

void NativeSurface::DrawTextLine(std::wstring_view text, const UiRect& rect, float sizeDip,
    const D2D1_COLOR_F& color, bool semibold, DWRITE_TEXT_ALIGNMENT align) {
    auto* rt = RenderTarget();
    auto* br = Brush(color);
    auto* fmt = TextFormat(sizeDip, semibold, align, true);
    if (!rt || !br || !fmt || text.empty() || rect.w <= 0.f || rect.h <= 0.f) return;
    rt->DrawTextW(text.data(), static_cast<UINT32>(text.size()), fmt,
        D2D1::RectF(rect.x, rect.y, rect.x + rect.w, rect.y + rect.h), br, D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

void NativeSurface::DrawTextWrapped(std::wstring_view text, const UiRect& rect, float sizeDip,
    const D2D1_COLOR_F& color, bool semibold) {
    auto* rt = RenderTarget();
    auto* br = Brush(color);
    auto* fmt = TextFormat(sizeDip, semibold, DWRITE_TEXT_ALIGNMENT_LEADING, false);
    if (!rt || !br || !fmt || text.empty() || rect.w <= 0.f || rect.h <= 0.f) return;
    fmt->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    rt->DrawTextW(text.data(), static_cast<UINT32>(text.size()), fmt,
        D2D1::RectF(rect.x, rect.y, rect.x + rect.w, rect.y + rect.h), br, D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

void NativeSurface::DrawQrCode(std::string_view utf8Text, const UiRect& rect) {
    if (utf8Text.empty() || rect.w <= 16.f || rect.h <= 16.f) return;
    auto* rt = RenderTarget();
    if (!rt) return;

    const std::string key(utf8Text);
    auto it = qrCache_.find(key);
    if (it == qrCache_.end()) {
        auto encoded = EncodeQrMatrix(utf8Text);
        if (!encoded) return;
        if (qrCache_.size() >= 8) qrCache_.clear();
        it = qrCache_.emplace(key, std::move(*encoded)).first;
    }
    const auto& qr = it->second;
    if (qr.size <= 0) return;

    FillRounded(rect, 8.f, D2D1::ColorF(1.f, 1.f, 1.f, 1.f));
    auto* br = Brush(D2D1::ColorF(0.06f, 0.06f, 0.08f, 1.f));
    if (!br) return;

    constexpr int quiet = 4;
    const int grid = qr.size + quiet * 2;
    const float side = std::min(rect.w, rect.h);
    const float cell = side / static_cast<float>(grid);
    const float ox = rect.x + (rect.w - side) * 0.5f;
    const float oy = rect.y + (rect.h - side) * 0.5f;

    for (int r = 0; r < qr.size; ++r) {
        for (int c = 0; c < qr.size; ++c) {
            if (!qr.At(r, c)) continue;
            const float x0 = ox + static_cast<float>(c + quiet) * cell;
            const float y0 = oy + static_cast<float>(r + quiet) * cell;
            rt->FillRectangle(D2D1::RectF(x0, y0, x0 + cell + 0.35f, y0 + cell + 0.35f), br);
        }
    }
}

void NativeSurface::DrawControl(const UiControl& ctrl, const ThemePalette& palette,
    const UiInteractionState& interaction, std::wstring_view inputBuffer) {
    const bool hovered = !ctrl.disabled && interaction.hoverId == ctrl.id;
    const bool pressed = !ctrl.disabled && interaction.activeId == ctrl.id;
    const bool focused = !ctrl.disabled && interaction.focusedInputId == ctrl.id;

    switch (ctrl.kind) {
    case ControlKind::NavTab: {
        D2D1_COLOR_F bg = ctrl.active ? palette.surfaceElevated :
            hovered ? palette.controlBg : D2D1::ColorF(0, 0, 0, 0);
        if (bg.a > 0.f) FillRounded(ctrl.bounds, ctrl.cornerRadius, bg);
        if (ctrl.active) StrokeRounded(ctrl.bounds, ctrl.cornerRadius, palette.border, 1.f);
        DrawTextLine(ctrl.label, ctrl.bounds, 13.5f,
            ctrl.active ? palette.textPrimary : (hovered ? palette.textPrimary : palette.textSecondary),
            ctrl.active, DWRITE_TEXT_ALIGNMENT_CENTER);
        break;
    }
    case ControlKind::SidebarTab: {
        D2D1_COLOR_F bg = ctrl.active ? D2D1::ColorF(palette.accent.r, palette.accent.g, palette.accent.b, 0.20f) :
            hovered ? palette.controlBg : D2D1::ColorF(0, 0, 0, 0);
        if (bg.a > 0.f) FillRounded(ctrl.bounds, 8.f, bg);
        if (ctrl.active) {
            FillRounded({ctrl.bounds.x + 2.f, ctrl.bounds.y + 7.f, 3.f, std::max(4.f, ctrl.bounds.h - 14.f)},
                1.5f, palette.accent);
        }
        UiRect textRect{ctrl.bounds.x + 14.f, ctrl.bounds.y, std::max(0.f, ctrl.bounds.w - 22.f), ctrl.bounds.h};
        DrawTextLine(ctrl.label, textRect, 13.f,
            ctrl.active ? palette.textPrimary : palette.textSecondary, ctrl.active, DWRITE_TEXT_ALIGNMENT_LEADING);
        break;
    }
    case ControlKind::Button:
    case ControlKind::Segmented: {
        D2D1_COLOR_F bg = ctrl.primary || (ctrl.kind == ControlKind::Segmented && ctrl.active)
            ? (pressed ? palette.accent : (hovered ? palette.accentHover : palette.accent))
            : (pressed ? palette.controlActive : (hovered ? palette.controlHover : palette.controlBg));
        if (ctrl.danger && !ctrl.primary) bg = D2D1::ColorF(palette.danger.r, palette.danger.g, palette.danger.b, hovered ? 0.30f : 0.18f);
        FillRounded(ctrl.bounds, ctrl.cornerRadius, bg);
        if (!ctrl.primary && !(ctrl.kind == ControlKind::Segmented && ctrl.active)) {
            StrokeRounded(ctrl.bounds, ctrl.cornerRadius, palette.border, 1.f);
        }
        const D2D1_COLOR_F fg = (ctrl.primary || (ctrl.kind == ControlKind::Segmented && ctrl.active))
            ? D2D1::ColorF(1.f, 1.f, 1.f, 1.f)
            : (ctrl.danger ? palette.danger : palette.textPrimary);
        DrawTextLine(ctrl.label, {ctrl.bounds.x + 8.f, ctrl.bounds.y, std::max(0.f, ctrl.bounds.w - 16.f), ctrl.bounds.h},
            13.f, fg, ctrl.primary || ctrl.active, DWRITE_TEXT_ALIGNMENT_CENTER);
        break;
    }
    case ControlKind::CaptionButton: {
        if (hovered || pressed) {
            const D2D1_COLOR_F bg = ctrl.danger
                ? D2D1::ColorF(0.86f, 0.15f, 0.15f, pressed ? 0.95f : 0.85f)
                : (pressed ? palette.controlActive : palette.controlHover);
            FillRounded(ctrl.bounds, 6.f, bg);
        }
        const D2D1_COLOR_F fg = (ctrl.danger && (hovered || pressed))
            ? D2D1::ColorF(1.f, 1.f, 1.f, 1.f) : palette.textPrimary;
        DrawTextLine(ctrl.label, ctrl.bounds, 13.f, fg, false, DWRITE_TEXT_ALIGNMENT_CENTER);
        break;
    }
    case ControlKind::Toggle: {
        const UiRect pill{ctrl.bounds.x + ctrl.bounds.w - 44.f, ctrl.bounds.y + (ctrl.bounds.h - 24.f) * 0.5f, 44.f, 24.f};
        const D2D1_COLOR_F track = ctrl.checked
            ? (hovered ? palette.accentHover : palette.accent)
            : (hovered ? palette.controlHover : palette.controlBg);
        FillRounded(pill, 12.f, track);
        if (!ctrl.checked) StrokeRounded(pill, 12.f, palette.border, 1.f);
        const float thumbX = ctrl.checked ? (pill.x + pill.w - 20.f) : (pill.x + 4.f);
        FillRounded({thumbX, pill.y + 4.f, 16.f, 16.f}, 8.f, D2D1::ColorF(1.f, 1.f, 1.f, 1.f));
        if (!ctrl.label.empty()) {
            DrawTextLine(ctrl.label, {ctrl.bounds.x, ctrl.bounds.y, std::max(0.f, ctrl.bounds.w - 54.f), ctrl.bounds.h},
                13.5f, palette.textPrimary, false, DWRITE_TEXT_ALIGNMENT_LEADING);
        }
        break;
    }
    case ControlKind::Slider: {
        const float range = std::max(0.0001f, ctrl.maxVal - ctrl.minVal);
        const float ratio = std::clamp((ctrl.value - ctrl.minVal) / range, 0.f, 1.f);
        const float midY = ctrl.bounds.y + ctrl.bounds.h * 0.5f;
        FillRounded({ctrl.bounds.x, midY - 2.5f, ctrl.bounds.w, 5.f}, 2.5f, palette.controlBg);
        const float fillW = std::max(5.f, ctrl.bounds.w * ratio);
        FillRounded({ctrl.bounds.x, midY - 2.5f, fillW, 5.f}, 2.5f, palette.accent);
        const float knobX = std::clamp(ctrl.bounds.x + ctrl.bounds.w * ratio - 7.f, ctrl.bounds.x, ctrl.bounds.x + ctrl.bounds.w - 14.f);
        FillRounded({knobX, midY - 7.f, 14.f, 14.f}, 7.f, D2D1::ColorF(1.f, 1.f, 1.f, 1.f));
        StrokeRounded({knobX, midY - 7.f, 14.f, 14.f}, 7.f, palette.accent, 1.5f);
        break;
    }
    case ControlKind::TextInput: {
        FillRounded(ctrl.bounds, 8.f, palette.surfaceElevated);
        StrokeRounded(ctrl.bounds, 8.f, focused ? palette.accent : palette.border, focused ? 1.5f : 1.f);
        const std::wstring shown = !inputBuffer.empty() ? std::wstring(inputBuffer)
            : (!ctrl.sublabel.empty() ? ctrl.sublabel : ctrl.label);
        const bool placeholder = inputBuffer.empty();
        UiRect tr{ctrl.bounds.x + 12.f, ctrl.bounds.y, std::max(0.f, ctrl.bounds.w - 24.f), ctrl.bounds.h};
        DrawTextLine(focused ? (shown + L"|") : shown, tr, 13.f,
            placeholder ? palette.textSecondary : palette.textPrimary, false, DWRITE_TEXT_ALIGNMENT_LEADING);
        break;
    }
    case ControlKind::Card: {
        FillRounded(ctrl.bounds, ctrl.cornerRadius, hovered ? palette.surfaceElevated : palette.surface);
        StrokeRounded(ctrl.bounds, ctrl.cornerRadius, ctrl.active ? palette.accent : palette.border,
            ctrl.active ? 1.6f : 1.f);
        if (!ctrl.imageKey.empty()) {
            if (auto* bmp = LoadCachedBitmap(ctrl.imageKey)) {
                const float imgH = std::max(0.f, ctrl.bounds.h - 56.f);
                if (imgH > 12.f) {
                    const UiRect imgRect{ctrl.bounds.x + 8.f, ctrl.bounds.y + 8.f,
                        std::max(0.f, ctrl.bounds.w - 16.f), imgH};
                    auto* rt = RenderTarget();
                    rt->PushAxisAlignedClip(D2D1::RectF(imgRect.x, imgRect.y, imgRect.x + imgRect.w, imgRect.y + imgRect.h),
                        D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
                    rt->DrawBitmap(bmp, D2D1::RectF(imgRect.x, imgRect.y, imgRect.x + imgRect.w, imgRect.y + imgRect.h));
                    rt->PopAxisAlignedClip();
                }
            }
        }
        const float textTop = ctrl.imageKey.empty() ? ctrl.bounds.y + 12.f : (ctrl.bounds.y + ctrl.bounds.h - 44.f);
        DrawTextLine(ctrl.label, {ctrl.bounds.x + 12.f, textTop, std::max(0.f, ctrl.bounds.w - 24.f), 20.f},
            13.5f, palette.textPrimary, true, DWRITE_TEXT_ALIGNMENT_LEADING);
        if (!ctrl.sublabel.empty()) {
            DrawTextLine(ctrl.sublabel, {ctrl.bounds.x + 12.f, textTop + 20.f, std::max(0.f, ctrl.bounds.w - 24.f), 18.f},
                12.f, palette.textSecondary, false, DWRITE_TEXT_ALIGNMENT_LEADING);
        }
        break;
    }
    }
}

}  // namespace lume::platform::windows::native_ui
