#pragma once
#include "platform/windows/native_ui/qr_encode.h"

#include <windows.h>
#include <d2d1_1.h>
#include <d3d11.h>
#include <dcomp.h>
#include <dwrite.h>
#include <dxgi1_2.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <list>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace lume::platform::windows::native_ui {

struct UiRect {
    float x = 0.f;
    float y = 0.f;
    float w = 0.f;
    float h = 0.f;

    bool Contains(float px, float py) const noexcept {
        return w > 0.f && h > 0.f && px >= x && px < x + w && py >= y && py < y + h;
    }
};

struct VisibleRowRange {
    std::size_t firstIndex = 0;
    std::size_t endIndex = 0;
    float totalHeight = 0.f;
};

VisibleRowRange ComputeVirtualGridRange(std::size_t itemCount, std::size_t columns,
    float rowHeight, float rowGap, float scrollY, float viewportHeight, std::size_t bufferRows = 1) noexcept;

struct ThemePalette {
    bool dark = true;
    D2D1_COLOR_F backdropTint{};
    D2D1_COLOR_F surface{};
    D2D1_COLOR_F surfaceElevated{};
    D2D1_COLOR_F controlBg{};
    D2D1_COLOR_F controlHover{};
    D2D1_COLOR_F controlActive{};
    D2D1_COLOR_F border{};
    D2D1_COLOR_F accent{};
    D2D1_COLOR_F accentHover{};
    D2D1_COLOR_F textPrimary{};
    D2D1_COLOR_F textSecondary{};
    D2D1_COLOR_F success{};
    D2D1_COLOR_F danger{};
};

ThemePalette MakeThemePalette(bool dark) noexcept;

enum class ControlKind {
    Button,
    NavTab,
    SidebarTab,
    Toggle,
    Slider,
    Segmented,
    TextInput,
    Card,
    CaptionButton
};

struct UiControl {
    std::string id;
    ControlKind kind = ControlKind::Button;
    UiRect bounds{};
    std::wstring label;
    std::wstring sublabel;
    std::wstring badge;
    std::wstring imageKey;
    bool checked = false;
    bool active = false;
    bool primary = false;
    bool disabled = false;
    bool danger = false;
    float value = 0.f;
    float minVal = 0.f;
    float maxVal = 1.f;
    float cornerRadius = 8.f;
    std::function<void()> onClick;
    std::function<void(float)> onSlide;
};

class UiInteractionState {
public:
    std::string hoverId;
    std::string activeId;
    std::string draggingSliderId;
    std::string focusedInputId;

    const UiControl* HitTest(const std::vector<UiControl>& controls, float x, float y) const noexcept;
    bool OnMouseMove(const std::vector<UiControl>& controls, float x, float y);
    bool OnMouseDown(const std::vector<UiControl>& controls, float x, float y);
    bool OnMouseUp(const std::vector<UiControl>& controls, float x, float y);
    void ClearPointerStates();
};

float SliderRatioForPoint(const UiRect& bounds, float x) noexcept;

class NativeSurface {
public:
    NativeSurface() = default;
    ~NativeSurface();
    NativeSurface(const NativeSurface&) = delete;
    NativeSurface& operator=(const NativeSurface&) = delete;

    void SetNotifyTarget(HWND hwnd, UINT message) noexcept;
    bool DrainCompletedDownloads();

    bool InitializeFactories();
    bool EnsureTarget(HWND hwnd, unsigned widthPx, unsigned heightPx, float dpi);
    void Resize(unsigned widthPx, unsigned heightPx, float dpi);
    void DiscardDeviceResources();

    bool BeginDraw(const ThemePalette& palette);
    bool BeginDraw(const ThemePalette& palette, bool clearTarget);
    bool EndDraw();

    ID3D11Device* D3DDevice() const noexcept { return d3dDevice_.Get(); }
    ID3D11DeviceContext* D3DContext() const noexcept { return d3dContext_.Get(); }
    ID3D11RenderTargetView* BackbufferRtv() const noexcept { return backbufferRtv_.Get(); }
    IDXGISwapChain1* SwapChain() const noexcept { return swapChain_.Get(); }
    unsigned TargetWidthPx() const noexcept { return targetW_; }
    unsigned TargetHeightPx() const noexcept { return targetH_; }
    ID2D1DeviceContext* Context() const noexcept { return d2dContext_.Get(); }
    ID2D1HwndRenderTarget* HwndTarget() const noexcept { return hwndTarget_.Get(); }
    ID2D1RenderTarget* RenderTarget() const noexcept;
    IDWriteFactory* WriteFactory() const noexcept { return dwrite_.Get(); }
    ID2D1SolidColorBrush* Brush(const D2D1_COLOR_F& color);
    IDWriteTextFormat* TextFormat(float sizeDip, bool semibold = false,
        DWRITE_TEXT_ALIGNMENT align = DWRITE_TEXT_ALIGNMENT_LEADING, bool ellipsis = true);
    ID2D1Bitmap* LoadCachedBitmap(std::wstring_view keyOrPath);
    void TrimBitmapCache(std::size_t maxEntries = 48);
    void ClearBitmapCache();
    std::size_t CachedBitmapCount() const noexcept { return bitmaps_.size(); }
    bool UsesDirectComposition() const noexcept { return usingDComp_; }

    void FillRounded(const UiRect& rect, float radius, const D2D1_COLOR_F& color);
    void StrokeRounded(const UiRect& rect, float radius, const D2D1_COLOR_F& color, float width = 1.f);
    void DrawTextLine(std::wstring_view text, const UiRect& rect, float sizeDip,
        const D2D1_COLOR_F& color, bool semibold = false,
        DWRITE_TEXT_ALIGNMENT align = DWRITE_TEXT_ALIGNMENT_LEADING);
    void DrawTextWrapped(std::wstring_view text, const UiRect& rect, float sizeDip,
        const D2D1_COLOR_F& color, bool semibold = false);
    void DrawQrCode(std::string_view utf8Text, const UiRect& rect);
    void DrawControl(const UiControl& ctrl, const ThemePalette& palette,
        const UiInteractionState& interaction, std::wstring_view inputBuffer = {});

private:
    bool CreateDCompChain(HWND hwnd, unsigned widthPx, unsigned heightPx, float dpi);
    bool CreateFallbackHwndTarget(HWND hwnd, unsigned widthPx, unsigned heightPx, float dpi);
    void EnqueueRemoteImage(const std::wstring& url);
    void ImageWorkerLoop();
    void StopNetworkWorker();
    Microsoft::WRL::ComPtr<ID2D1Bitmap> DecodeBitmapFromFile(const std::wstring& path);
    Microsoft::WRL::ComPtr<ID2D1Bitmap> DecodeBitmapFromBytes(const std::uint8_t* data, std::size_t size);
    Microsoft::WRL::ComPtr<ID2D1Bitmap> DecodeBitmapFromDataUri(std::wstring_view dataUri);

    HWND notifyHwnd_ = nullptr;
    UINT notifyMsg_ = 0;

    bool usingDComp_ = false;
    unsigned targetW_ = 0;
    unsigned targetH_ = 0;
    float targetDpi_ = 96.f;

    Microsoft::WRL::ComPtr<ID2D1Factory1> d2dFactory_;
    Microsoft::WRL::ComPtr<IDWriteFactory> dwrite_;
    Microsoft::WRL::ComPtr<IWICImagingFactory> wic_;

    Microsoft::WRL::ComPtr<ID3D11Device> d3dDevice_;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> d3dContext_;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> backbufferRtv_;
    Microsoft::WRL::ComPtr<IDXGIDevice> dxgiDevice_;
    Microsoft::WRL::ComPtr<ID2D1Device> d2dDevice_;
    Microsoft::WRL::ComPtr<ID2D1DeviceContext> d2dContext_;
    Microsoft::WRL::ComPtr<IDXGISwapChain1> swapChain_;
    Microsoft::WRL::ComPtr<ID2D1Bitmap1> targetBitmap_;
    Microsoft::WRL::ComPtr<IDCompositionDevice> dcompDevice_;
    Microsoft::WRL::ComPtr<IDCompositionTarget> dcompTarget_;
    Microsoft::WRL::ComPtr<IDCompositionVisual> dcompVisual_;

    Microsoft::WRL::ComPtr<ID2D1HwndRenderTarget> hwndTarget_;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> brush_;
    std::unordered_map<std::uint64_t, Microsoft::WRL::ComPtr<IDWriteTextFormat>> formats_;

    struct BitmapEntry {
        Microsoft::WRL::ComPtr<ID2D1Bitmap> bitmap;
        std::list<std::wstring>::iterator lruIt;
    };
    std::list<std::wstring> bitmapLru_;
    std::unordered_map<std::wstring, BitmapEntry> bitmaps_;
    std::unordered_map<std::wstring, std::uint64_t> failedImages_;
    std::unordered_map<std::string, QrMatrix> qrCache_;

    struct DecodedImage {
        std::wstring key;
        unsigned width = 0;
        unsigned height = 0;
        std::vector<std::uint8_t> bgraPixels;
    };
    std::mutex netMutex_;
    HANDLE stopEvent_ = nullptr;
    std::condition_variable netCv_;
    std::deque<std::wstring> pendingUrls_;
    std::unordered_set<std::wstring> queuedUrls_;
    std::vector<DecodedImage> completedImages_;
    std::size_t completedBytes_ = 0;
    std::thread netWorker_;
    std::atomic<bool> stopNetWorker_{false};
};

}  // namespace lume::platform::windows::native_ui
