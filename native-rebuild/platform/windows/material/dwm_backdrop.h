#pragma once

#include "../lume_window_ids.h"
#include "../widget_ui/desktop_peek.h"

#include <windows.h>
#include <dwmapi.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace lume_glass {

// Zero-WGC native DWM Acrylic / SystemBackdrop surface for floating popups
// (such as update toasts and detached popup panels). Places a non-layered
// DWM-composited HWND directly beneath `owner` on the shared scheduler thread.
class DwmPopupSurface {
 public:
  static constexpr wchar_t kPopupClassName[] = L"LumeSharedDwmPopupV1";

  ~DwmPopupSurface() { Destroy(); }

  HWND Window() const { return window_; }

  static bool RegisterPopupClass(HMODULE module, WNDPROC proc) {
    WNDCLASSW wc{};
    wc.lpfnWndProc = proc ? proc : DefaultWindowProc;
    wc.hInstance = module;
    wc.lpszClassName = kPopupClassName;
    return RegisterClassW(&wc) != 0 || GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
  }

  bool EnsureCreated(HMODULE module, HWND owner, const RECT& bounds, bool lightForeground,
                     void* userParam, WNDPROC proc) {
    if (window_ && IsWindow(window_)) return true;
    if (!RegisterPopupClass(module, proc)) return false;
    const bool topmost = (GetWindowLongPtrW(owner, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
    window_ = CreateWindowExW(
        WS_EX_NOACTIVATE | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW | (topmost ? WS_EX_TOPMOST : 0),
        kPopupClassName,
        L"Lume Acrylic Backdrop",
        WS_POPUP,
        bounds.left,
        bounds.top,
        (std::max)(1L, bounds.right - bounds.left),
        (std::max)(1L, bounds.bottom - bounds.top),
        nullptr,
        nullptr,
        module,
        userParam);
    if (!window_) return false;
    SetPropW(window_, L"NonRudeHWND", reinterpret_cast<HANDLE>(TRUE));
    SetPropW(window_, lume::window_ids::GlassSurfaceOwnerProp, owner);
    lume::platform::windows::desktop_peek::SyncFromOwner(window_, owner);

    const MARGINS margins{-1, -1, -1, -1};
    DwmExtendFrameIntoClientArea(window_, &margins);
    const DWM_WINDOW_CORNER_PREFERENCE corner = DWMWCP_ROUND;
    hwRounded_ = SUCCEEDED(DwmSetWindowAttribute(
        window_, DWMWA_WINDOW_CORNER_PREFERENCE, &corner, sizeof(corner)));
    ApplyBackdropStyle(lightForeground);
    lastBounds_ = bounds;
    lastLight_ = lightForeground;
    return true;
  }

  void Update(HWND owner, const RECT& bounds, float cornerRadiusDip, bool lightForeground,
              bool show, HWND insertAfter) {
    if (!window_ || !IsWindow(window_)) return;
    if (lastLight_ != lightForeground) {
      ApplyBackdropStyle(lightForeground);
      lastLight_ = lightForeground;
    }
    const int width = (std::max)(1L, bounds.right - bounds.left);
    const int height = (std::max)(1L, bounds.bottom - bounds.top);
    const bool moved = !EqualRect(&bounds, &lastBounds_);
    if (moved) {
      SetWindowPos(window_, insertAfter, bounds.left, bounds.top, width, height,
                   SWP_NOACTIVATE | SWP_NOOWNERZORDER | (show ? SWP_SHOWWINDOW : SWP_HIDEWINDOW));
      lastBounds_ = bounds;
    } else if (show) {
      if (!IsWindowVisible(window_) || GetWindow(insertAfter, GW_HWNDNEXT) != window_) {
        SetWindowPos(window_, insertAfter, 0, 0, 0, 0,
                     SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW | SWP_NOOWNERZORDER);
      }
    } else if (IsWindowVisible(window_)) {
      ShowWindow(window_, SW_HIDE);
    }

    if (!hwRounded_ && (moved || std::abs(cornerRadiusDip - lastRadius_) > 0.1f)) {
      lastRadius_ = cornerRadiusDip;
      const float dpi = static_cast<float>(GetDpiForWindow(owner)) / 96.0f;
      const int diameter = cornerRadiusDip > 0.f
          ? (std::max)(2, static_cast<int>(std::lround(cornerRadiusDip * dpi * 2.0f)))
          : (std::max)(2, static_cast<int>(std::lround(16.0f * dpi)));
      HRGN rgn = CreateRoundRectRgn(0, 0, width + 1, height + 1, diameter, diameter);
      if (rgn && !SetWindowRgn(window_, rgn, TRUE)) DeleteObject(rgn);
    }
    lume::platform::windows::desktop_peek::SyncFromOwner(window_, owner);
  }

  void Hide() {
    if (window_ && IsWindow(window_) && IsWindowVisible(window_)) ShowWindow(window_, SW_HIDE);
  }

  void Destroy() {
    if (window_) {
      RemovePropW(window_, lume::window_ids::GlassSurfaceOwnerProp);
      if (IsWindow(window_)) DestroyWindow(window_);
      window_ = nullptr;
    }
    lastBounds_ = {};
  }

  static LRESULT CALLBACK DefaultWindowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == WM_ERASEBKGND) {
      HDC dc = reinterpret_cast<HDC>(wParam);
      RECT rc{};
      GetClientRect(hwnd, &rc);
      FillRect(dc, &rc, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
      return 1;
    }
    if (message == WM_PAINT) {
      PAINTSTRUCT ps{};
      HDC dc = BeginPaint(hwnd, &ps);
      FillRect(dc, &ps.rcPaint, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
      EndPaint(hwnd, &ps);
      return 0;
    }
    if (message == WM_NCHITTEST) return HTTRANSPARENT;
    if (message == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    return DefWindowProcW(hwnd, message, wParam, lParam);
  }

 private:
  void ApplyBackdropStyle(bool lightForeground) {
    const BOOL darkMode = lightForeground ? TRUE : FALSE;
    DwmSetWindowAttribute(window_, static_cast<DWMWINDOWATTRIBUTE>(20) /*DWMWA_USE_IMMERSIVE_DARK_MODE*/,
                          &darkMode, sizeof(darkMode));
    const int transientAcrylic = 3; // DWMSBT_TRANSIENTWINDOW
    const HRESULT hr = DwmSetWindowAttribute(
        window_, static_cast<DWMWINDOWATTRIBUTE>(38) /*DWMWA_SYSTEMBACKDROP_TYPE*/,
        &transientAcrylic, sizeof(transientAcrylic));
    if (FAILED(hr)) ApplyAccentFallback(lightForeground);
  }

  void ApplyAccentFallback(bool lightForeground) {
    struct AccentPolicy { int state, flags; DWORD color; int anim; };
    struct WinCompAttrData { int attr; void* data; size_t size; };
    using SetCompFn = BOOL (WINAPI*)(HWND, WinCompAttrData*);
    const HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (!user32) return;
    FARPROC proc = GetProcAddress(user32, "SetWindowCompositionAttribute");
    if (!proc) return;
    SetCompFn set = nullptr;
    std::memcpy(&set, &proc, sizeof(set));
    AccentPolicy policy{4 /*ACCENT_ENABLE_ACRYLICBLURBEHIND*/, 2,
                        lightForeground ? 0x99202228u : 0x99F4F5F8u, 0};
    WinCompAttrData data{19 /*WCA_ACCENT_POLICY*/, &policy, sizeof(policy)};
    set(window_, &data);
  }

  HWND window_ = nullptr;
  RECT lastBounds_{};
  float lastRadius_ = -1.f;
  bool lastLight_ = true;
  bool hwRounded_ = false;
};

}  // namespace lume_glass
