#pragma once
#include "platform/windows/widget_ui/LumeWidgetColorPicker.h"
#include <objidl.h>
#include <gdiplus.h>

namespace lume::shell {
// The native colour and position pickers draw with GDI+. A command from the
// settings page has no right-click menu around it that already started it.
class PickerGraphics final {
public:
    PickerGraphics() { Gdiplus::GdiplusStartupInput input; ready_ = Gdiplus::GdiplusStartup(&token_, &input, nullptr) == Gdiplus::Ok; }
    ~PickerGraphics() { if (ready_) Gdiplus::GdiplusShutdown(token_); }
    PickerGraphics(const PickerGraphics&) = delete;
    PickerGraphics& operator=(const PickerGraphics&) = delete;
    bool Ready() const { return ready_; }
private:
    ULONG_PTR token_ = 0;
    bool ready_ = false;
};

inline bool PickWidgetColor(HWND owner, int& rgb, int& alpha, COLORREF fallback, bool updateAlpha = true) {
    LumeWidgetColor color{static_cast<BYTE>((rgb >> 16) & 255),
                          static_cast<BYTE>((rgb >> 8) & 255),
                          static_cast<BYTE>(rgb & 255),
                          static_cast<BYTE>(alpha)};
    PickerGraphics graphics;
    if (!graphics.Ready() || !LumeWidgetColorPicker::Show(owner, color, fallback)) return false;
    rgb = (color.red << 16) | (color.green << 8) | color.blue;
    if (updateAlpha) alpha = color.alpha;
    return true;
}
}  // namespace lume::shell
