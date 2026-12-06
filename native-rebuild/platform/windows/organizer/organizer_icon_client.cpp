#include "platform/windows/organizer/organizer_icon_client.h"
#include "platform/windows/organizer/organizer_icon_protocol.h"
#include "platform/windows/organizer/shell_open.h"
#include "platform/windows/shell_location.h"
#include "platform/windows/windows_settings.h"

#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <objbase.h>
#include <wincodec.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cwchar>
#include <list>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace lume::platform::windows {
namespace {
using organizer_icon_ipc::MaxPath;
using organizer_icon_ipc::MaxSide;
using organizer_icon_ipc::Message;

template<class T> struct Com {
    T* value = nullptr;
    ~Com() { if (value) value->Release(); }
    T** Put() { return &value; }
    T* operator->() const { return value; }
};
struct Icon { HICON value = nullptr; ~Icon() { if (value) DestroyIcon(value); } };
struct Bitmap { HBITMAP value = nullptr; ~Bitmap() { if (value) DeleteObject(value); } };

bool LocalPath(const std::wstring& path) {
    return path.size() >= 3 && path.size() < MaxPath &&
        ((path[0] >= L'A' && path[0] <= L'Z') || (path[0] >= L'a' && path[0] <= L'z')) &&
        path[1] == L':' && (path[2] == L'\\' || path[2] == L'/') && path.find(L'\0') == std::wstring::npos;
}

bool CopyPixels(IWICImagingFactory* factory, IWICBitmapSource* source, Message& message) {
    Com<IWICFormatConverter> converted;
    UINT width = 0, height = 0;
    if (FAILED(source->GetSize(&width, &height)) || !width || !height || width > MaxSide || height > MaxSide ||
        FAILED(factory->CreateFormatConverter(converted.Put())) ||
        FAILED(converted->Initialize(source, GUID_WICPixelFormat32bppPBGRA,
            WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)) ||
        FAILED(converted->CopyPixels(nullptr, width * 4, width * height * 4,
            reinterpret_cast<BYTE*>(message.pixels)))) return false;
    bool visible = false;
    for (std::size_t i = 0; i < static_cast<std::size_t>(width) * height; ++i) {
        const auto color = message.pixels[i], alpha = color >> 24;
        if (((color >> 16) & 255) > alpha || ((color >> 8) & 255) > alpha || (color & 255) > alpha) return false;
        visible = visible || alpha != 0;
    }
    if (!visible) return false;
    message.width = width;
    message.height = height;
    return true;
}

bool ShellImage(IWICImagingFactory* factory, const wchar_t* path, Message& message) {
    Com<IShellItemImageFactory> image;
    Com<IWICBitmap> source;
    Bitmap bitmap;
    const auto attributes = GetFileAttributesW(path);
    const bool folder = attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY);
    const auto flags = folder ? SIIGBF_RESIZETOFIT : SIIGBF_ICONONLY;
    if (FAILED(SHCreateItemFromParsingName(path, nullptr, IID_PPV_ARGS(image.Put()))) ||
        FAILED(image->GetImage({static_cast<LONG>(message.requestedSide),
            static_cast<LONG>(message.requestedSide)}, flags, &bitmap.value)) || !bitmap.value) return false;
    if (SUCCEEDED(factory->CreateBitmapFromHBITMAP(bitmap.value, nullptr,
        WICBitmapUsePremultipliedAlpha, source.Put())) && CopyPixels(factory, source.value, message)) return true;
    Com<IWICBitmap> straightAlpha;
    return SUCCEEDED(factory->CreateBitmapFromHBITMAP(bitmap.value, nullptr,
        WICBitmapUseAlpha, straightAlpha.Put())) && CopyPixels(factory, straightAlpha.value, message);
}

bool ResourceIcon(IWICImagingFactory* factory, const wchar_t* path, int index, Message& message) {
    wchar_t expanded[MaxPath]{};
    const auto length = ExpandEnvironmentStringsW(path, expanded, static_cast<DWORD>(MaxPath));
    if (!length || length > MaxPath) return false;
    Icon icon;
    Com<IWICBitmap> source;
    return SUCCEEDED(SHDefExtractIconW(expanded, index, 0, &icon.value, nullptr, message.requestedSide)) && icon.value &&
        SUCCEEDED(factory->CreateBitmapFromHICON(icon.value, source.Put())) &&
        CopyPixels(factory, source.value, message);
}

bool HasExtension(const wchar_t* path, const wchar_t* extension) {
    const auto* dot = wcsrchr(path, L'.');
    return dot && _wcsicmp(dot, extension) == 0;
}

bool NativeAppIcon(const wchar_t* path) {
    return HasExtension(path, L".exe") || HasExtension(path, L".ico");
}

bool ExtractImage(IWICImagingFactory* factory, Message& message) {
    if (_wcsicmp(message.path, WindowsSettingsImage().c_str()) == 0) {
        const auto app = std::wstring(L"shell:AppsFolder\\") + WindowsSettingsAppId;
        if (ShellImage(factory, app.c_str(), message)) return true;
    }
    if (HasExtension(message.path, L".lnk")) {
        Com<IShellLinkW> shortcut;
        Com<IPersistFile> file;
        if (SUCCEEDED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(shortcut.Put()))) &&
            SUCCEEDED(shortcut->QueryInterface(IID_PPV_ARGS(file.Put()))) &&
            SUCCEEDED(file->Load(message.path, STGM_READ))) {
            wchar_t target[MaxPath]{};
            int index = 0;
            const bool hasTarget = SUCCEEDED(shortcut->GetPath(target, static_cast<int>(MaxPath), nullptr, SLGP_RAWPATH)) && *target;
            wchar_t icon[MaxPath]{};
            const bool hasCustom = SUCCEEDED(shortcut->GetIconLocation(icon, static_cast<int>(MaxPath), &index)) && *icon;
            if (hasCustom && ResourceIcon(factory, icon, index, message)) return true;
            if (!hasCustom && hasTarget && NativeAppIcon(target) && ResourceIcon(factory, target, 0, message)) return true;
            if (ShellImage(factory, message.path, message)) return true;
            return hasTarget && (ShellImage(factory, target, message) || ResourceIcon(factory, target, 0, message));
        }
    }
    if (NativeAppIcon(message.path) && ResourceIcon(factory, message.path, 0, message)) return true;
    return ShellImage(factory, message.path, message) || ResourceIcon(factory, message.path, 0, message);
}

void NormalizeArtwork(IWICImagingFactory* factory, Message& message) {
    const unsigned width = message.width, height = message.height, side = message.requestedSide;
    unsigned left = width, top = height, right = 0, bottom = 0;
    for (unsigned y = 0; y < height; ++y) for (unsigned x = 0; x < width; ++x) {
        if ((message.pixels[y * width + x] >> 24) < 48) continue;
        left = std::min(left, x);
        top = std::min(top, y);
        right = std::max(right, x + 1);
        bottom = std::max(bottom, y + 1);
    }
    if (right <= left || bottom <= top) return;
    const auto artwork = std::max(right - left, bottom - top);
    const auto canvas = std::max(width, height);
    if (artwork * 100 >= canvas * 86) return;
    const unsigned pad = std::max(1u, artwork / 32);
    left = left > pad ? left - pad : 0;
    top = top > pad ? top - pad : 0;
    right = std::min(width, right + pad);
    bottom = std::min(height, bottom + pad);
    const unsigned cropWidth = right - left, cropHeight = bottom - top;
    const unsigned longest = std::max(cropWidth, cropHeight);
    const unsigned outWidth = std::max(1u, (cropWidth * side + longest / 2) / longest);
    const unsigned outHeight = std::max(1u, (cropHeight * side + longest / 2) / longest);
    Com<IWICBitmap> bitmap;
    Com<IWICBitmapClipper> clip;
    Com<IWICBitmapScaler> scaler;
    WICRect crop{static_cast<INT>(left), static_cast<INT>(top), static_cast<INT>(cropWidth), static_cast<INT>(cropHeight)};
    if (FAILED(factory->CreateBitmapFromMemory(width, height, GUID_WICPixelFormat32bppPBGRA, width * 4, width * height * 4,
            reinterpret_cast<BYTE*>(message.pixels), bitmap.Put())) ||
        FAILED(factory->CreateBitmapClipper(clip.Put())) || FAILED(clip->Initialize(bitmap.value, &crop)) ||
        FAILED(factory->CreateBitmapScaler(scaler.Put())) ||
        FAILED(scaler->Initialize(clip.value, outWidth, outHeight, WICBitmapInterpolationModeFant))) return;
    std::vector<std::uint32_t> pixels(static_cast<std::size_t>(outWidth) * outHeight);
    if (FAILED(scaler->CopyPixels(nullptr, outWidth * 4, outWidth * outHeight * 4, reinterpret_cast<BYTE*>(pixels.data())))) return;
    std::copy(pixels.begin(), pixels.end(), message.pixels);
    message.width = outWidth;
    message.height = outHeight;
}

bool Extract(Message& message) {
    Com<IWICImagingFactory> factory;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(factory.Put()))) ||
        !ExtractImage(factory.value, message)) return false;
    NormalizeArtwork(factory.value, message);
    return true;
}

class IconCache {
public:
    std::shared_ptr<const WidgetBitmap> Find(const std::wstring& path, unsigned side) {
        std::lock_guard<std::mutex> lock(mutex_);
        for (auto it = items_.begin(); it != items_.end(); ++it) {
            if (it->side == side && it->path == path) {
                items_.splice(items_.begin(), items_, it);
                return it->bitmap;
            }
        }
        return {};
    }
    void Put(const std::wstring& path, unsigned side, std::shared_ptr<const WidgetBitmap> bitmap) {
        std::lock_guard<std::mutex> lock(mutex_);
        items_.remove_if([&](const Item& item) { return item.side == side && item.path == path; });
        items_.push_front(Item{path, side, std::move(bitmap)});
        while (items_.size() > 32) items_.pop_back();
    }
    void Clear() {
        std::lock_guard<std::mutex> lock(mutex_);
        items_.clear();
    }
private:
    struct Item {
        std::wstring path;
        unsigned side = 0;
        std::shared_ptr<const WidgetBitmap> bitmap;
    };
    std::mutex mutex_;
    std::list<Item> items_;
};

IconCache cache;

std::shared_ptr<const WidgetBitmap> BitmapFrom(const Message& message) {
    if (!message.width || !message.height || message.width > MaxSide || message.height > MaxSide) return {};
    auto bitmap = std::make_shared<WidgetBitmap>();
    bitmap->width = message.width;
    bitmap->height = message.height;
    bitmap->pixels.assign(message.pixels, message.pixels + static_cast<std::size_t>(message.width) * message.height);
    for (const auto color : bitmap->pixels) {
        const auto alpha = color >> 24;
        if (((color >> 16) & 255) > alpha || ((color >> 8) & 255) > alpha || (color & 255) > alpha) return {};
    }
    return bitmap;
}
using ExtractDelayFn = void (*)();
std::atomic<ExtractDelayFn> extractDelay{nullptr};
std::atomic<int> openInFlight{0};
constexpr int kMaxOpenInFlight = 4;

struct ExtractTask {
    std::mutex mutex;
    std::atomic_bool abandon{false};
    bool done = false;
    std::unique_ptr<Message> message;
    std::shared_ptr<const WidgetBitmap> bitmap;
};

void FinishTask(const std::shared_ptr<ExtractTask>& task, std::shared_ptr<const WidgetBitmap> bitmap) {
    std::lock_guard<std::mutex> lock(task->mutex);
    if (bitmap && !task->abandon.load(std::memory_order_relaxed)) task->bitmap = std::move(bitmap);
    task->done = true;
}

struct WorkerLifetime {
    std::mutex mutex;
    std::condition_variable cv;
    bool stopped = false;
    bool inFlight = false;
    bool exited = false;
    bool started = false;
    bool handedOff = false;
    bool comOk = false;
    unsigned threadsStarted = 0;
    std::thread thread;
    std::shared_ptr<ExtractTask> job;

    ~WorkerLifetime() {
        if (!thread.joinable()) return;
        if (thread.get_id() == std::this_thread::get_id()) thread.detach();
        else thread.join();
    }

    void ThreadMain() {
        bool owned = false;
        try {
            const HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
            owned = SUCCEEDED(hr);
            comOk = owned;
            for (;;) {
                std::shared_ptr<ExtractTask> task;
                {
                    std::unique_lock<std::mutex> lock(mutex);
                    cv.wait(lock, [&] { return stopped || static_cast<bool>(job); });
                    if (stopped) {
                        if (job) {
                            job->abandon.store(true, std::memory_order_release);
                            FinishTask(job, {});
                            job.reset();
                        }
                        break;
                    }
                    task = std::move(job);
                    inFlight = true;
                }
                std::shared_ptr<const WidgetBitmap> bitmap;
                try {
                    if (const auto delay = extractDelay.load(std::memory_order_acquire)) delay();
                    if (task && !task->abandon.load(std::memory_order_acquire) && task->message &&
                        comOk && Extract(*task->message)) {
                        bitmap = BitmapFrom(*task->message);
                    }
                } catch (...) {
                    bitmap.reset();
                }
                if (task) FinishTask(task, std::move(bitmap));
                {
                    std::lock_guard<std::mutex> lock(mutex);
                    inFlight = false;
                    cv.notify_all();
                    if (stopped) break;
                }
            }
        } catch (...) {}
        if (owned) CoUninitialize();
        {
            std::lock_guard<std::mutex> lock(mutex);
            inFlight = false;
            exited = true;
            cv.notify_all();
        }
    }
};

}  // namespace

void SetOrganizerIconExtractDelayForTest(void (*delay)()) {
    extractDelay.store(delay, std::memory_order_release);
}

bool OpenOrganizerTarget(const std::wstring& target) {
    if (target.empty() || target.size() >= MaxPath) return false;
    // ShellExecuteEx returns before a usable process id exists, so the
    // foreground grant stays process-wide. Launches themselves are capped.
    const int previous = openInFlight.fetch_add(1, std::memory_order_acq_rel);
    if (previous >= kMaxOpenInFlight) {
        openInFlight.fetch_sub(1, std::memory_order_acq_rel);
        return false;
    }
    AllowSetForegroundWindow(ASFW_ANY);
    try {
        std::thread([copy = target] {
            struct Release {
                ~Release() { openInFlight.fetch_sub(1, std::memory_order_acq_rel); }
            } release;
            try { OpenShellTarget(copy.c_str()); }
            catch (...) {}
        }).detach();
    } catch (...) {
        openInFlight.fetch_sub(1, std::memory_order_acq_rel);
        return false;
    }
    return true;
}

struct OrganizerIconExtractor::Impl {
    explicit Impl(std::wstring, unsigned timeoutMs)
        : timeoutMs_(timeoutMs), life_(std::make_shared<WorkerLifetime>()) {}
    std::shared_ptr<WorkerLifetime> Life() const {
        std::lock_guard<std::mutex> lock(gate_);
        return life_;
    }
    unsigned timeoutMs_;
    mutable std::mutex gate_;
    std::shared_ptr<WorkerLifetime> life_;
};

OrganizerIconExtractor::OrganizerIconExtractor(std::wstring executable, unsigned timeoutMs)
    : impl_(std::make_unique<Impl>(std::move(executable), timeoutMs)) {}

OrganizerIconExtractor::~OrganizerIconExtractor() {
    try { Stop(); } catch (...) {}
}

std::shared_ptr<const WidgetBitmap> OrganizerIconExtractor::Read(
    const std::wstring& path, const std::atomic_bool& cancelled, unsigned pixelSize) {
    if (cancelled.load() || (!LocalPath(path) && !IsDockShellTarget(path))) return {};
    if (!pixelSize || pixelSize > MaxSide || path.size() >= MaxPath) return {};
    const unsigned timeoutMs = impl_->timeoutMs_;
    auto life = impl_->Life();
    if (!life) return {};
    {
        std::lock_guard<std::mutex> lock(life->mutex);
        if (life->stopped) return {};
    }
    if (auto cached = cache.Find(path, pixelSize)) return cached;
    auto task = std::make_shared<ExtractTask>();
    task->message = std::make_unique<Message>();
    task->message->requestedSide = pixelSize;
    task->message->pathLength = static_cast<std::uint32_t>(path.size());
    std::copy(path.begin(), path.end(), task->message->path);
    task->message->path[path.size()] = L'\0';
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    std::shared_ptr<const WidgetBitmap> bitmap;
    try {
        std::unique_lock<std::mutex> lock(life->mutex);
        if (life->stopped || life->exited) return {};
        if (!life->started) {
            life->thread = std::thread([life] { life->ThreadMain(); });
            life->started = true;
            life->threadsStarted = 1;
        }
        while ((life->inFlight || life->job) && !life->stopped && !life->exited) {
            if (cancelled.load() || std::chrono::steady_clock::now() >= deadline) return {};
            life->cv.wait_until(lock, deadline);
        }
        if (life->stopped || life->exited || cancelled.load() ||
            std::chrono::steady_clock::now() >= deadline) return {};
        life->job = task;
        life->cv.notify_all();
        while (true) {
            {
                std::lock_guard<std::mutex> taskLock(task->mutex);
                if (task->done) {
                    bitmap = task->bitmap;
                    break;
                }
            }
            if (life->stopped || cancelled.load() || std::chrono::steady_clock::now() >= deadline) {
                task->abandon.store(true, std::memory_order_release);
                return {};
            }
            life->cv.wait_until(lock, deadline);
        }
        if (life->stopped || cancelled.load() || !bitmap) {
            task->abandon.store(true, std::memory_order_release);
            return {};
        }
    } catch (...) {
        task->abandon.store(true, std::memory_order_release);
        return {};
    }
    cache.Put(path, pixelSize, bitmap);
    bool discard = false;
    {
        std::lock_guard<std::mutex> lock(life->mutex);
        discard = life->stopped || cancelled.load();
    }
    if (discard) {
        task->abandon.store(true, std::memory_order_release);
        cache.Clear();
        return {};
    }
    return bitmap;
}

bool OrganizerIconExtractor::Stop() {
    auto life = impl_->Life();
    if (!life) return true;
    {
        std::lock_guard<std::mutex> lock(life->mutex);
        life->stopped = true;
        life->cv.notify_all();
    }
    cache.Clear();
    std::thread toJoin;
    {
        std::unique_lock<std::mutex> lock(life->mutex);
        if (!life->handedOff) {
            life->cv.wait_for(lock, std::chrono::milliseconds(100), [&] { return life->exited; });
            life->handedOff = true;
            if (life->thread.joinable()) {
                if (life->exited) toJoin = std::move(life->thread);
                else life->thread.detach();
            }
        }
    }
    try {
        if (toJoin.joinable()) toJoin.join();
    } catch (...) {
        if (toJoin.joinable()) toJoin.detach();
    }
    return true;
}

unsigned OrganizerIconExtractor::ProcessId() const { return 0; }
unsigned OrganizerIconExtractor::WorkerThreadsStarted() const {
    auto life = impl_->Life();
    if (!life) return 0;
    std::lock_guard<std::mutex> lock(life->mutex);
    return life->threadsStarted;
}
unsigned OrganizerIconExtractor::ActiveHosts() { return 0; }
unsigned OrganizerIconExtractor::PendingCleanup() { return 0; }

std::shared_ptr<const WidgetBitmap> ReadOrganizerIcon(
    const std::wstring& path, const std::atomic_bool& cancelled, unsigned pixelSize) {
    OrganizerIconExtractor extractor;
    return extractor.Read(path, cancelled, pixelSize);
}
}  // namespace lume::platform::windows
