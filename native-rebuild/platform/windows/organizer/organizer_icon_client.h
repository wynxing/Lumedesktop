#pragma once
#include "platform/windows/widget_ui/widget_canvas.h"
#include <atomic>
#include <memory>
#include <string>

namespace lume::platform::windows {
// Launches the target off the UI thread. At most four opens stay in flight;
// another call returns false and does not create a thread.
bool OpenOrganizerTarget(const std::wstring&);

// One reusable worker extracts icons with a timeout and keeps a small LRU.
// Stop() joins that worker if it exits within 100 ms. A Shell/WIC stall does
// not start a second worker. The executable argument is ignored.
// ActiveHosts() is always 0.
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
    // Threads this extractor has created. A stuck Read does not increase it.
    unsigned WorkerThreadsStarted()const;
    static unsigned ActiveHosts();
    static unsigned PendingCleanup();
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Test seam. Production leaves this null. The extract worker calls it before
// Shell/WIC work so a test can simulate a stuck extension.
void SetOrganizerIconExtractDelayForTest(void (*delay)());
}
