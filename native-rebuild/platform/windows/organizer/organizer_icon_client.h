#pragma once
#include "platform/windows/widget_ui/widget_canvas.h"
#include <atomic>
#include <memory>
#include <string>

namespace lume::platform::windows {
// Grants foreground and launches the target on a short-lived thread.
// OpenShellTarget must not run on the manager's UI thread.
bool OpenOrganizerTarget(const std::wstring&);

// Extracts icons on a worker with a timeout and keeps a small LRU of the results.
// Stop() does not join a stuck Shell extension. The executable argument is
// accepted and ignored. ActiveHosts() is always 0.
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

// Test seam. Production leaves this null. The extract worker calls it before
// Shell/WIC work so a test can simulate a stuck extension.
void SetOrganizerIconExtractDelayForTest(void (*delay)());
}
