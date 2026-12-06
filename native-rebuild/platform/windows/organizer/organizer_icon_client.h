#pragma once
#include "platform/windows/widget_ui/widget_canvas.h"
#include <atomic>
#include <memory>
#include <string>

namespace lume::platform::windows {
// Opens a Shell target on the calling thread. Icon extraction no longer
// starts LumeIconHost.exe.
bool OpenOrganizerTarget(const std::wstring&);

// Extracts icons on the calling thread and keeps a small LRU of the results.
// The executable argument is accepted and ignored. ActiveHosts() is always 0.
class OrganizerIconExtractor final {
public:
    explicit OrganizerIconExtractor(std::wstring executable={},unsigned timeoutMs=2500);
    ~OrganizerIconExtractor();
    OrganizerIconExtractor(const OrganizerIconExtractor&)=delete;
    OrganizerIconExtractor& operator=(const OrganizerIconExtractor&)=delete;
    std::shared_ptr<const WidgetBitmap> Read(const std::wstring&,const std::atomic_bool&,unsigned pixelSize=64);
    // False retains observable cleanup ownership; it never means "released".
    bool Stop();
    unsigned ProcessId()const;
    static unsigned ActiveHosts();
    static unsigned PendingCleanup();
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
