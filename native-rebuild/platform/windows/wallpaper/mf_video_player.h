#pragma once

#include "platform/windows/wallpaper/static_image.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>

namespace lume::platform::windows::wallpaper {

struct MfVideoStatus {
    bool running = false;
    bool ready = false;
    bool paused = false;
    bool hardwareDecode = false;
    bool dcompVisual = false;
    bool healthy = false;
    bool exited = false;
    unsigned videoWidth = 0;
    unsigned videoHeight = 0;
    std::uint64_t framesPresented = 0;
    double positionSeconds = 0.0;
    HRESULT lastError = S_OK;
};

// Hardware-accelerated in-process desktop video player built on Media Foundation
// (IMFMediaEngine + IMFDXGIDeviceManager) outputting to a DXGI flip swap-chain
// attached to a DirectComposition Visual on the wallpaper host HWND.
class MfVideoPlayer final {
public:
    static bool IsSupported() noexcept;

    MfVideoPlayer();
    ~MfVideoPlayer();
    MfVideoPlayer(const MfVideoPlayer&) = delete;
    MfVideoPlayer& operator=(const MfVideoPlayer&) = delete;

    // Opens either a local file path (`source == nullptr`) or an in-memory callback
    // stream (`source != nullptr`, `mediaPathOrUrl` supplies the extension/URL hint)
    // and presents Frame 0 before returning true.
    bool Start(HWND host, const std::string& mediaPathOrUrl,
               const StaticImageSource* source, bool cover, int volume,
               bool paused, bool balancedMode,
               const std::atomic<bool>* cancellation, std::string& error);

    bool SetPaused(bool paused);
    bool SetVolume(int volume);
    bool SetCover(bool cover);
    void SetBalancedMode(bool enabled);
    bool ResizeToHost();
    bool SaveFrame(const std::wstring& jpegPath);
    MfVideoStatus Status() const;
    void Stop();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace lume::platform::windows::wallpaper
