#pragma once
#include <windows.h>
#include <functional>
#include <memory>
#include <string>
#include "core/widget/widget_preferences.h"

namespace lume::platform::windows {
struct NotesPageOptions {
    std::string noteId;
    widget::Preferences preferences;
    bool edit = false;
    std::function<void(UINT)> menu;
    std::function<void(widget::Preferences)> boundsChanged;
};
// Standalone native Direct2D/DirectComposition notes window and compact desktop
// sticky note. Pumps on the shell UI thread with no external browser process.
class NotesPageWindow final {
  public:
    using MessageHandler = std::function<void(const std::wstring &)>;
    NotesPageWindow();
    ~NotesPageWindow();
    NotesPageWindow(const NotesPageWindow &) = delete;
    NotesPageWindow &operator=(const NotesPageWindow &) = delete;
    // Creates the window, or restores and focuses an open one.
    bool Open(HINSTANCE, MessageHandler, std::function<void()> closed, const std::wstring &profile = {}, NotesPageOptions options = {});
    void Configure(const widget::Preferences &);
    widget::Preferences Bounds() const;
    // Asks the window to finish saving, then closes. Save failure keeps it open.
    void RequestClose();
    void CancelClose();
    // Immediate close without waiting for a save round-trip (application exit).
    void Close();
    void Post(const std::wstring &json);
    bool IsOpen() const;
    HWND Handle() const;

  private:
    struct State;
    std::shared_ptr<State> state_;
};
} // namespace lume::platform::windows
