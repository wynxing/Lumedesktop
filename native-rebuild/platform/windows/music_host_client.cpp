#include "platform/windows/music_host_client.h"

#include "apps/music-host/music_host_runtime.h"
#include "platform/windows/music_audio_engine.h"

#include <windows.h>
#include <objbase.h>

#include <optional>
#include <utility>

namespace lume::music {
namespace {

struct ComMta {
    bool owned = false;
    bool ok = false;
    ComMta() {
        const HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        if (hr == RPC_E_CHANGED_MODE) ok = true;
        else if (SUCCEEDED(hr)) {
            owned = true;
            ok = true;
        }
    }
    ~ComMta() {
        if (owned) CoUninitialize();
    }
};

bool EnsureMta() {
    thread_local ComMta com;
    return com.ok;
}

}  // namespace

struct MusicHostClient::Engine {
    WindowsAudioEngine audio;
    MusicHostRuntime runtime;
    Engine() : runtime(audio) {}
};

MusicHostClient::MusicHostClient(MusicHostClientOptions options) : options_(std::move(options)) {}

MusicHostClient::~MusicHostClient() {
    Stop();
}

bool MusicHostClient::Start(EventHandler handler) {
    if (!EnsureMta()) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    if (running_) return false;
    try {
        engine_ = std::make_unique<Engine>();
    } catch (...) {
        engine_.reset();
        return false;
    }
    handler_ = std::move(handler);
    running_ = true;
    // Timeouts stay on the options for callers. Cancellation, not a join, stops later work.
    (void)options_;
    return true;
}

bool MusicHostClient::Send(std::string frame) {
    return Send(std::move(frame), {});
}

bool MusicHostClient::Send(std::string frame, const std::function<bool()>& cancelled) {
    if (!EnsureMta()) return false;
    if (frame.empty() || frame.size() > kMaxMusicHostFrameBytes) return false;
    if (cancelled && cancelled()) return false;
    EventHandler handler;
    std::optional<std::string> response;
    bool closed = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!running_ || !engine_) return false;
        if (cancelled && cancelled()) return false;
        response = engine_->runtime.Handle(frame);
        if (!response) return false;
        closed = engine_->runtime.Closed();
        handler = handler_;
    }
    if (cancelled && cancelled()) return false;
    if (handler) handler(*response);
    if (closed) Stop();
    return true;
}

void MusicHostClient::Stop() {
    std::lock_guard<std::mutex> lock(mutex_);
    running_ = false;
    if (engine_) engine_->audio.Stop();
    engine_.reset();
    handler_ = {};
}

bool MusicHostClient::Running() const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return running_;
}

}  // namespace lume::music
