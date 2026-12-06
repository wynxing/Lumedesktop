#pragma once

#include "core/music/music_host_protocol.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>

namespace lume::music {

struct MusicHostClientOptions {
    // Callers may still name a helper. In-process playback ignores the path.
    std::wstring executable;
    // Retained for callers. Send does not block on these. Cancellation is
    // checked before Handle and again before the event handler, so a cancelled
    // call does not run later work or deliver that event.
    std::uint32_t timeoutMs = 1000;
    std::uint32_t loadTimeoutMs = 10000;
};

class MusicHostClient {
public:
    using EventHandler = std::function<void(std::string)>;

    explicit MusicHostClient(MusicHostClientOptions options);
    ~MusicHostClient();

    bool Start(EventHandler handler);
    bool Send(std::string frame);
    // Called on the owning worker; cancellation must be thread-safe and nonthrowing.
    bool Send(std::string frame, const std::function<bool()>& cancelled);
    void Stop();
    bool Running() const noexcept;

private:
    struct Engine;

    MusicHostClientOptions options_;
    EventHandler handler_;
    std::unique_ptr<Engine> engine_;
    mutable std::mutex mutex_;
    bool running_ = false;
};

}  // namespace lume::music
