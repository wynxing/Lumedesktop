#pragma once

#include "glass-capture.h"
#include "desktop-window.h"
#include "material-shader-bytecode.h"
#include "../lume_window_ids.h"

#include <windows.h>
#include <d3d11.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace lume_glass {

// Holds optional direct wallpaper pixel feeds from LumeShell and maintains a
// single shared 1/4-resolution Dual Kawase Blur backdrop per physical monitor.
// Desktop widgets that sit directly over the desktop sample this shared output
// instead of allocating per-widget mipmapped GlassScene textures.
class SharedDesktopBackdrop {
 public:
  using ComPtrDevice = Microsoft::WRL::ComPtr<ID3D11Device>;
  using ComPtrContext = Microsoft::WRL::ComPtr<ID3D11DeviceContext>;

  struct WallpaperFeed {
    uint64_t displayId = 0;
    RECT bounds{};
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t canvasWidth = 0;
    uint32_t canvasHeight = 0;
    uint32_t generation = 0;
    std::vector<uint32_t> pixels;
  };

  struct DesktopProbeResult {
    bool desktopOnly = false;
    HWND desktopHost = nullptr;
    bool hasDesktopIcons = false;
  };

  static HWND FindDesktopHost() {
    const HWND shell = GetShellWindow();
    const auto hasDesktopView = [](HWND hwnd) {
      return hwnd && FindWindowExW(hwnd, nullptr, L"SHELLDLL_DefView", nullptr) != nullptr;
    };
    const HWND progman = shell && lume::IsDesktopHost(shell) ? shell : FindWindowW(L"Progman", nullptr);
    if (progman && lume::IsDesktopHost(progman) && hasDesktopView(progman)) return progman;
    HWND result = nullptr;
    EnumWindows([](HWND hwnd, LPARAM data) -> BOOL {
      auto* found = reinterpret_cast<HWND*>(data);
      if (lume::IsDesktopHost(hwnd) && FindWindowExW(hwnd, nullptr, L"SHELLDLL_DefView", nullptr) != nullptr) {
        *found = hwnd;
        return FALSE;
      }
      return TRUE;
    }, reinterpret_cast<LPARAM>(&result));
    if (result) return result;
    return progman && lume::IsDesktopHost(progman) ? progman : nullptr;
  }

  static HWND FindDesktopIconView(HWND host) {
    if (!host) return nullptr;
    HWND view = FindWindowExW(host, nullptr, L"SHELLDLL_DefView", nullptr);
    if (view) return view;
    HWND result = nullptr;
    EnumChildWindows(host, [](HWND hwnd, LPARAM data) -> BOOL {
      wchar_t name[64]{};
      GetClassNameW(hwnd, name, ARRAYSIZE(name));
      if (wcscmp(name, L"SHELLDLL_DefView") == 0) {
        *reinterpret_cast<HWND*>(data) = hwnd;
        return FALSE;
      }
      return TRUE;
    }, reinterpret_cast<LPARAM>(&result));
    return result;
  }

  // Returns true only when no non-desktop window or lower native glass surface
  // overlaps `lens`. Those cases keep using per-instance GlassScene so local
  // app windows and stacked glass layers still composite accurately.
  static DesktopProbeResult ProbeDesktopOnly(HWND owner, HWND surface, const RECT& lens) {
    DesktopProbeResult out{};
    out.desktopHost = FindDesktopHost();
    const HWND iconView = FindDesktopIconView(out.desktopHost);
    out.hasDesktopIcons = iconView && IsWindowVisible(iconView);
    for (HWND hwnd = GetWindow(owner, GW_HWNDNEXT); hwnd; hwnd = GetWindow(hwnd, GW_HWNDNEXT)) {
      if (hwnd == out.desktopHost) continue;
      if (hwnd == surface || !IsWindow(hwnd) || IsIconic(hwnd) || !IsWindowVisible(hwnd)) continue;
      const LONG extended = GetWindowLongW(hwnd, GWL_EXSTYLE);
      const bool glassOwner = GetPropW(hwnd, lume::window_ids::GlassOwnerProp) != nullptr;
      const HWND surfaceOwner = reinterpret_cast<HWND>(GetPropW(hwnd, lume::window_ids::GlassSurfaceOwnerProp));
      if (surfaceOwner) continue;
      if (!glassOwner &&
          (extended & (WS_EX_TRANSPARENT | WS_EX_NOACTIVATE)) == (WS_EX_TRANSPARENT | WS_EX_NOACTIVATE)) continue;
      if (extended & WS_EX_LAYERED) {
        COLORREF key = 0;
        BYTE alpha = 255;
        DWORD flags = 0;
        if (GetLayeredWindowAttributes(hwnd, &key, &alpha, &flags) && (flags & LWA_ALPHA) && alpha == 0) continue;
      }
      DWORD cloaked = 0;
      if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked) continue;
      RECT bounds{};
      if (FAILED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &bounds, sizeof(bounds)))) {
        if (!GetWindowRect(hwnd, &bounds)) continue;
      }
      if (IsRectEmpty(&bounds)) continue;
      RECT overlap{};
      if (IntersectRect(&overlap, &bounds, &lens)) {
        out.desktopOnly = false;
        return out;
      }
    }
    out.desktopOnly = true;
    return out;
  }

  void SetWallpaper(uint64_t displayId, const RECT* bounds, const uint32_t* pixels,
                    uint32_t width, uint32_t height, uint32_t canvasWidth,
                    uint32_t canvasHeight, uint32_t generation) {
    if (!pixels || !bounds || !width || !height || !canvasWidth || !canvasHeight) {
      std::lock_guard<std::mutex> lock(feedMutex_);
      if (feeds_.erase(displayId)) ++feedEpoch_;
      return;
    }
    {
      std::lock_guard<std::mutex> lock(feedMutex_);
      const auto existing = feeds_.find(displayId);
      if (existing != feeds_.end() && generation != 0 &&
          existing->second->generation == generation &&
          existing->second->width == width && existing->second->height == height &&
          existing->second->canvasWidth == canvasWidth &&
          existing->second->canvasHeight == canvasHeight &&
          EqualRect(&existing->second->bounds, bounds)) {
        return;
      }
    }
    auto entry = std::make_shared<WallpaperFeed>();
    entry->displayId = displayId;
    entry->bounds = *bounds;
    entry->width = width;
    entry->height = height;
    entry->canvasWidth = canvasWidth;
    entry->canvasHeight = canvasHeight;
    entry->generation = generation;
    const size_t count = static_cast<size_t>(width) * height;
    entry->pixels.assign(pixels, pixels + count);
    std::lock_guard<std::mutex> lock(feedMutex_);
    feeds_[displayId] = std::move(entry);
    ++feedEpoch_;
  }

  bool HasMatchingWallpaper(const RECT& monitorBounds) const {
    std::lock_guard<std::mutex> lock(feedMutex_);
    for (const auto& kv : feeds_) {
      if (kv.second && EqualRect(&kv.second->bounds, &monitorBounds) && !kv.second->pixels.empty()) return true;
    }
    return false;
  }

  struct Output {
    ID3D11ShaderResourceView* view = nullptr;
    ID3D11Texture2D* texture = nullptr;
    RECT bounds{};
    uint64_t revision = 0;
    uint32_t pixels = 0;
    bool ready = false;
    bool usedWgc = false;
  };

  Output AcquireForMonitor(const std::shared_ptr<GlassCaptureRegistry::Graphics>& graphics,
                           const std::shared_ptr<WakeSignal>& wake,
                           const RECT& monitorBounds,
                           HWND desktopHost,
                           bool hasDesktopIcons) {
    Output out{};
    out.bounds = monitorBounds;
    if (!graphics || !graphics->device || !graphics->context) return out;
    if (!EnsureShaders(graphics)) return out;

    const ULONGLONG now = GetTickCount64();
    const MonitorKey key{monitorBounds.left, monitorBounds.top, monitorBounds.right, monitorBounds.bottom};
    auto& cache = monitors_[key];
    cache.lastUsed = now;

    const UINT monW = static_cast<UINT>((std::max)(1L, monitorBounds.right - monitorBounds.left));
    const UINT monH = static_cast<UINT>((std::max)(1L, monitorBounds.bottom - monitorBounds.top));
    const UINT targetQuarterW = (std::max)(1u, (monW + 3u) / 4u);
    const UINT targetQuarterH = (std::max)(1u, (monH + 3u) / 4u);

    // 1. Prefer direct LumeShell static wallpaper feed when desktop icons are hidden
    //    or absent, avoiding a WGC capture session altogether.
    std::shared_ptr<const WallpaperFeed> matchedFeed;
    {
      std::lock_guard<std::mutex> lock(feedMutex_);
      for (const auto& kv : feeds_) {
        if (kv.second && EqualRect(&kv.second->bounds, &monitorBounds) && !kv.second->pixels.empty()) {
          matchedFeed = kv.second;
          break;
        }
      }
    }
    const bool preferDirectWallpaper = matchedFeed && (!desktopHost || !hasDesktopIcons);

    if (preferDirectWallpaper) {
      const uint64_t expectedRev = (1ULL << 62) | static_cast<uint64_t>(matchedFeed->generation);
      cache.desktopCapture.reset();
      cache.desktopSubscription.reset();
      if (cache.quarterView && cache.quarterW == targetQuarterW &&
          cache.quarterH == targetQuarterH && cache.blurredRevision == expectedRev) {
        out.view = cache.quarterView.Get();
        out.texture = cache.quarterTex.Get();
        out.revision = cache.outputRevision;
        out.pixels = cache.quarterW * cache.quarterH;
        out.ready = true;
        out.usedWgc = false;
        return out;
      }
    }

    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> sourceView;
    UINT sourceWidth = 0;
    UINT sourceHeight = 0;
    uint64_t sourceRevision = 0;
    bool usingWgc = false;

    const auto useDirectWallpaper = [&] {
      if (!matchedFeed) return;
      if (cache.wallpaperGen != matchedFeed->generation ||
          cache.wallpaperTexW != matchedFeed->canvasWidth ||
          cache.wallpaperTexH != matchedFeed->canvasHeight ||
          !cache.wallpaperView) {
        UploadWallpaper(*graphics->device.Get(), cache, *matchedFeed);
      }
      if (cache.wallpaperView) {
        sourceView = cache.wallpaperView;
        sourceWidth = cache.wallpaperTexW;
        sourceHeight = cache.wallpaperTexH;
        sourceRevision = (1ULL << 62) | static_cast<uint64_t>(matchedFeed->generation);
        cache.desktopCapture.reset();
        cache.desktopSubscription.reset();
      }
    };

    if (preferDirectWallpaper) {
      useDirectWallpaper();
    }

    // 2. Otherwise acquire the single shared WGC capture on desktopHost.
    if (!sourceView && desktopHost) {
      if (!cache.desktopCapture && cache.captureRetryAfter <= now) {
        auto capture = g_glassCaptureRegistry.AcquireCapture(desktopHost, graphics);
        if (capture) {
          cache.desktopCapture = std::move(capture);
          cache.desktopSubscription = cache.desktopCapture->notifications->Subscribe(wake);
        } else {
          cache.captureRetryAfter = now + 1000;
        }
      }
      if (cache.desktopCapture) {
        g_glassCaptureRegistry.Update(cache.desktopCapture, graphics);
        if (cache.desktopCapture->failed) {
          cache.desktopCapture.reset();
          cache.desktopSubscription.reset();
          cache.captureRetryAfter = now + 1000;
        } else if (cache.desktopCapture->view && cache.desktopCapture->size.Width > 0 &&
                   cache.desktopCapture->size.Height > 0) {
          sourceView = cache.desktopCapture->view;
          sourceWidth = static_cast<UINT>(cache.desktopCapture->size.Width);
          sourceHeight = static_cast<UINT>(cache.desktopCapture->size.Height);
          sourceRevision = cache.desktopCapture->revision;
          usingWgc = true;
        }
      }
    }

    // 3. Fall back to pushed wallpaper if desktopHost WGC is unavailable/not ready yet.
    if (!sourceView && matchedFeed) {
      useDirectWallpaper();
    }

    if (!sourceView || sourceWidth == 0 || sourceHeight == 0) {
      return out;
    }

    const bool needRebuild = !cache.quarterView || cache.quarterW != targetQuarterW ||
                             cache.quarterH != targetQuarterH ||
                             cache.blurredRevision != sourceRevision;

    if (needRebuild) {
      const bool built = RunDualKawaseBlur(*graphics, cache, sourceView.Get(), sourceWidth, sourceHeight,
                                           targetQuarterW, targetQuarterH);
      // Release the full-resolution static wallpaper GPU texture immediately after
      // building the 1/4-res shared Kawase mip chain.
      cache.wallpaperView.Reset();
      cache.wallpaperTex.Reset();
      if (!built) return out;
      cache.blurredRevision = sourceRevision;
      ++cache.outputRevision;
    }

    out.view = cache.quarterView.Get();
    out.texture = cache.quarterTex.Get();
    out.revision = cache.outputRevision;
    out.pixels = cache.quarterW * cache.quarterH;
    out.ready = out.view != nullptr;
    out.usedWgc = usingWgc;
    return out;
  }

  void Prune(ULONGLONG maxIdleMs = 5000) {
    const ULONGLONG now = GetTickCount64();
    for (auto it = monitors_.begin(); it != monitors_.end();) {
      if (now - it->second.lastUsed > maxIdleMs) it = monitors_.erase(it);
      else ++it;
    }
  }

  uint32_t TotalSharedPixels() const {
    uint32_t total = 0;
    for (const auto& kv : monitors_) {
      if (kv.second.quarterView) total += kv.second.quarterW * kv.second.quarterH;
    }
    return total;
  }

  void ResetGpu() {
    monitors_.clear();
    kawaseDown_.Reset();
    kawaseUp_.Reset();
    kawaseConstants_.Reset();
    vertexShader_.Reset();
    sampler_.Reset();
    rasterizer_.Reset();
  }

 private:
  struct MonitorKey {
    LONG left, top, right, bottom;
    bool operator==(const MonitorKey& o) const {
      return left == o.left && top == o.top && right == o.right && bottom == o.bottom;
    }
  };
  struct MonitorKeyHash {
    size_t operator()(const MonitorKey& k) const {
      size_t h = std::hash<LONG>{}(k.left);
      h ^= std::hash<LONG>{}(k.top) + 0x9e3779b9 + (h << 6) + (h >> 2);
      h ^= std::hash<LONG>{}(k.right) + 0x9e3779b9 + (h << 6) + (h >> 2);
      h ^= std::hash<LONG>{}(k.bottom) + 0x9e3779b9 + (h << 6) + (h >> 2);
      return h;
    }
  };

  struct MonitorCache {
    ULONGLONG lastUsed = 0;
    ULONGLONG captureRetryAfter = 0;
    std::shared_ptr<GlassCaptureRegistry::Capture> desktopCapture;
    std::shared_ptr<FrameNotifications::Subscription> desktopSubscription;

    uint32_t wallpaperGen = 0;
    UINT wallpaperTexW = 0, wallpaperTexH = 0;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> wallpaperTex;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> wallpaperView;

    UINT halfW = 0, halfH = 0;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> halfTex;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> halfView;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> halfRtv;

    UINT quarterW = 0, quarterH = 0;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> quarterTex;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> quarterView;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> quarterRtv;

    Microsoft::WRL::ComPtr<ID3D11Texture2D> quarterTempTex;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> quarterTempView;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> quarterTempRtv;

    uint64_t blurredRevision = 0;
    uint64_t outputRevision = 0;
  };

  struct KawaseConstants {
    float halfPixel[2];
    float pad[2];
  };

  bool EnsureShaders(const std::shared_ptr<GlassCaptureRegistry::Graphics>& graphics) {
    if (kawaseDown_ && kawaseUp_ && kawaseConstants_ && vertexShader_ && sampler_ && rasterizer_)
      return true;
    namespace shaders = lume_material_bytecode;
    auto* device = graphics->device.Get();
    if (FAILED(graphics->VertexProgram(shaders::vertex, vertexShader_.GetAddressOf())) ||
        FAILED(graphics->PixelProgram(GlassCaptureRegistry::Graphics::KawaseDown,
                                      shaders::kawaseDown, kawaseDown_.GetAddressOf())) ||
        FAILED(graphics->PixelProgram(GlassCaptureRegistry::Graphics::KawaseUp,
                                      shaders::kawaseUp, kawaseUp_.GetAddressOf()))) {
      return false;
    }
    if (!kawaseConstants_) {
      D3D11_BUFFER_DESC desc{};
      desc.ByteWidth = sizeof(KawaseConstants);
      desc.Usage = D3D11_USAGE_DYNAMIC;
      desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
      desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
      if (FAILED(device->CreateBuffer(&desc, nullptr, kawaseConstants_.GetAddressOf()))) return false;
    }
    if (!sampler_) {
      D3D11_SAMPLER_DESC desc{};
      desc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
      desc.AddressU = desc.AddressV = desc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
      desc.MaxLOD = D3D11_FLOAT32_MAX;
      if (FAILED(device->CreateSamplerState(&desc, sampler_.GetAddressOf()))) return false;
    }
    if (!rasterizer_) {
      D3D11_RASTERIZER_DESC desc{};
      desc.FillMode = D3D11_FILL_SOLID;
      desc.CullMode = D3D11_CULL_NONE;
      desc.ScissorEnable = FALSE;
      desc.DepthClipEnable = TRUE;
      if (FAILED(device->CreateRasterizerState(&desc, rasterizer_.GetAddressOf()))) return false;
    }
    return true;
  }

  void UploadWallpaper(ID3D11Device& device, MonitorCache& cache, const WallpaperFeed& feed) {
    cache.wallpaperView.Reset();
    cache.wallpaperTex.Reset();
    cache.wallpaperTexW = cache.wallpaperTexH = 0;

    const UINT cw = feed.canvasWidth;
    const UINT ch = feed.canvasHeight;
    std::vector<uint32_t> canvas(static_cast<size_t>(cw) * ch, 0xFF000000u);
    const UINT offX = cw > feed.width ? (cw - feed.width) / 2u : 0u;
    const UINT offY = ch > feed.height ? (ch - feed.height) / 2u : 0u;
    const UINT copyW = (std::min)(feed.width, cw);
    const UINT copyH = (std::min)(feed.height, ch);
    for (UINT y = 0; y < copyH; ++y) {
      const uint32_t* srcRow = feed.pixels.data() + static_cast<size_t>(y) * feed.width;
      uint32_t* dstRow = canvas.data() + static_cast<size_t>(offY + y) * cw + offX;
      for (UINT x = 0; x < copyW; ++x) dstRow[x] = srcRow[x] | 0xFF000000u;
    }

    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = cw;
    desc.Height = ch;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_IMMUTABLE;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init{canvas.data(), cw * 4u, 0};
    if (SUCCEEDED(device.CreateTexture2D(&desc, &init, cache.wallpaperTex.GetAddressOf())) &&
        SUCCEEDED(device.CreateShaderResourceView(cache.wallpaperTex.Get(), nullptr,
                                                  cache.wallpaperView.GetAddressOf()))) {
      cache.wallpaperTexW = cw;
      cache.wallpaperTexH = ch;
      cache.wallpaperGen = feed.generation;
    } else {
      cache.wallpaperView.Reset();
      cache.wallpaperTex.Reset();
    }
  }

  static bool EnsureTarget(ID3D11Device& device, UINT w, UINT h, bool mipmapped,
                           Microsoft::WRL::ComPtr<ID3D11Texture2D>& tex,
                           Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>& srv,
                           Microsoft::WRL::ComPtr<ID3D11RenderTargetView>& rtv,
                           UINT& curW, UINT& curH) {
    if (tex && srv && rtv && curW == w && curH == h) return true;
    rtv.Reset();
    srv.Reset();
    tex.Reset();
    curW = curH = 0;
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = w;
    desc.Height = h;
    desc.ArraySize = 1;
    desc.MipLevels = mipmapped ? 0u : 1u;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (mipmapped) desc.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
    if (FAILED(device.CreateTexture2D(&desc, nullptr, tex.GetAddressOf())) ||
        FAILED(device.CreateShaderResourceView(tex.Get(), nullptr, srv.GetAddressOf())) ||
        FAILED(device.CreateRenderTargetView(tex.Get(), nullptr, rtv.GetAddressOf()))) {
      rtv.Reset();
      srv.Reset();
      tex.Reset();
      return false;
    }
    curW = w;
    curH = h;
    return true;
  }

  bool DrawKawasePass(ID3D11DeviceContext* context, ID3D11PixelShader* shader,
                      ID3D11ShaderResourceView* src, ID3D11RenderTargetView* dst,
                      UINT dstW, UINT dstH, float halfPxX, float halfPxY) {
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(context->Map(kawaseConstants_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
      return false;
    const KawaseConstants c{{halfPxX, halfPxY}, {0.0f, 0.0f}};
    std::memcpy(mapped.pData, &c, sizeof(c));
    context->Unmap(kawaseConstants_.Get(), 0);

    ID3D11ShaderResourceView* empty = nullptr;
    context->PSSetShaderResources(0, 1, &empty);
    context->OMSetRenderTargets(1, &dst, nullptr);
    D3D11_VIEWPORT vp{0.0f, 0.0f, static_cast<float>(dstW), static_cast<float>(dstH), 0.0f, 1.0f};
    context->RSSetViewports(1, &vp);
    context->PSSetShader(shader, nullptr, 0);
    context->PSSetShaderResources(0, 1, &src);
    context->Draw(3, 0);
    context->PSSetShaderResources(0, 1, &empty);
    return true;
  }

  bool RunDualKawaseBlur(GlassCaptureRegistry::Graphics& graphics, MonitorCache& cache,
                         ID3D11ShaderResourceView* sourceSrv, UINT srcW, UINT srcH,
                         UINT quarterW, UINT quarterH) {
    auto* device = graphics.device.Get();
    auto* context = graphics.context.Get();
    const UINT halfW = (std::max)(1u, quarterW * 2u);
    const UINT halfH = (std::max)(1u, quarterH * 2u);
    UINT tempW = cache.quarterW;
    UINT tempH = cache.quarterH;

    if (!EnsureTarget(*device, halfW, halfH, false, cache.halfTex, cache.halfView, cache.halfRtv,
                      cache.halfW, cache.halfH)) return false;
    if (!EnsureTarget(*device, quarterW, quarterH, true, cache.quarterTex, cache.quarterView,
                      cache.quarterRtv, cache.quarterW, cache.quarterH)) return false;
    if (!EnsureTarget(*device, quarterW, quarterH, false, cache.quarterTempTex,
                      cache.quarterTempView, cache.quarterTempRtv, tempW, tempH)) return false;

    context->ClearState();
    context->IASetInputLayout(nullptr);
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->VSSetShader(vertexShader_.Get(), nullptr, 0);
    context->PSSetConstantBuffers(0, 1, kawaseConstants_.GetAddressOf());
    context->PSSetSamplers(0, 1, sampler_.GetAddressOf());
    context->RSSetState(rasterizer_.Get());

    const bool ok =
        DrawKawasePass(context, kawaseDown_.Get(), sourceSrv, cache.halfRtv.Get(), halfW, halfH,
                       0.5f / static_cast<float>(srcW), 0.5f / static_cast<float>(srcH)) &&
        DrawKawasePass(context, kawaseDown_.Get(), cache.halfView.Get(), cache.quarterRtv.Get(),
                       quarterW, quarterH, 0.5f / static_cast<float>(halfW),
                       0.5f / static_cast<float>(halfH)) &&
        DrawKawasePass(context, kawaseDown_.Get(), cache.quarterView.Get(),
                       cache.quarterTempRtv.Get(), quarterW, quarterH,
                       0.5f / static_cast<float>(quarterW), 0.5f / static_cast<float>(quarterH)) &&
        DrawKawasePass(context, kawaseUp_.Get(), cache.quarterTempView.Get(),
                       cache.quarterRtv.Get(), quarterW, quarterH,
                       0.5f / static_cast<float>(quarterW), 0.5f / static_cast<float>(quarterH));
    context->OMSetRenderTargets(0, nullptr, nullptr);
    if (ok) context->GenerateMips(cache.quarterView.Get());
    context->ClearState();
    return ok;
  }

  mutable std::mutex feedMutex_;
  std::unordered_map<uint64_t, std::shared_ptr<const WallpaperFeed>> feeds_;
  uint64_t feedEpoch_ = 0;

  std::unordered_map<MonitorKey, MonitorCache, MonitorKeyHash> monitors_;
  Microsoft::WRL::ComPtr<ID3D11VertexShader> vertexShader_;
  Microsoft::WRL::ComPtr<ID3D11PixelShader> kawaseDown_, kawaseUp_;
  Microsoft::WRL::ComPtr<ID3D11Buffer> kawaseConstants_;
  Microsoft::WRL::ComPtr<ID3D11SamplerState> sampler_;
  Microsoft::WRL::ComPtr<ID3D11RasterizerState> rasterizer_;
};

}  // namespace lume_glass
