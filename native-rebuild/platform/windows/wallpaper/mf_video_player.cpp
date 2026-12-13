#include "platform/windows/wallpaper/mf_video_player.h"

#include <d3d11.h>
#include <d3d11_4.h>
#include <dcomp.h>
#include <dxgi1_2.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfmediaengine.h>
#include <oleauto.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <new>
#include <optional>
#include <thread>
#include <vector>

namespace lume::platform::windows::wallpaper {
namespace {

using Microsoft::WRL::ComPtr;

constexpr DWORD kOpenTimeoutMs = 6000;
constexpr DWORD kSaveFrameTimeoutMs = 2500;
constexpr std::uint64_t kMaxChunkBytes = 1u << 20;

template <class T>
T LoadProc(HMODULE module, const char* name) noexcept {
    T fn = nullptr;
    const FARPROC proc = module ? GetProcAddress(module, name) : nullptr;
    static_assert(sizeof(fn) == sizeof(proc));
    std::memcpy(&fn, &proc, sizeof(fn));
    return fn;
}

struct MediaFoundationApi {
    HMODULE mfplat = LoadLibraryExW(L"mfplat.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    decltype(&MFStartup) startup = LoadProc<decltype(&MFStartup)>(mfplat, "MFStartup");
    decltype(&MFShutdown) shutdown = LoadProc<decltype(&MFShutdown)>(mfplat, "MFShutdown");
    decltype(&MFCreateAttributes) createAttributes = LoadProc<decltype(&MFCreateAttributes)>(mfplat, "MFCreateAttributes");
    decltype(&MFCreateDXGIDeviceManager) createDxgiManager = LoadProc<decltype(&MFCreateDXGIDeviceManager)>(mfplat, "MFCreateDXGIDeviceManager");
    decltype(&MFCreateAsyncResult) createAsyncResult = LoadProc<decltype(&MFCreateAsyncResult)>(mfplat, "MFCreateAsyncResult");
    decltype(&MFInvokeCallback) invokeCallback = LoadProc<decltype(&MFInvokeCallback)>(mfplat, "MFInvokeCallback");
    decltype(&MFPutWorkItem) putWorkItem = LoadProc<decltype(&MFPutWorkItem)>(mfplat, "MFPutWorkItem");
    bool started = false;

    ~MediaFoundationApi() {
        if (started && shutdown) shutdown();
        if (mfplat) FreeLibrary(mfplat);
    }

    bool Start() noexcept {
        if (started) return true;
        if (!mfplat || !startup || !shutdown || !createAttributes || !createDxgiManager ||
            !createAsyncResult || !invokeCallback || !putWorkItem) {
            return false;
        }
        started = SUCCEEDED(startup(MF_VERSION, MFSTARTUP_LITE));
        return started;
    }
};

std::wstring ToWideUtf8(const std::string& value) {
    if (value.empty()) return {};
    const int needed = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(),
                                           static_cast<int>(value.size()), nullptr, 0);
    if (needed <= 0) return {};
    std::wstring result(static_cast<std::size_t>(needed), L'\0');
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(),
                             static_cast<int>(value.size()), result.data(), needed)) {
        return {};
    }
    return result;
}

bool Cancelled(const std::atomic<bool>* cancellation) noexcept {
    return cancellation && cancellation->load(std::memory_order_relaxed);
}

class AsyncReadOp final : public IUnknown {
public:
    AsyncReadOp(BYTE* dst, ULONG count) : buffer(dst), requested(count) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (riid != IID_IUnknown) return E_NOINTERFACE;
        *ppv = static_cast<IUnknown*>(this);
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG next = --refs_;
        if (next == 0) delete this;
        return next;
    }

    BYTE* buffer = nullptr;
    ULONG requested = 0;
    ULONG bytesRead = 0;
    HRESULT hr = S_OK;

private:
    ~AsyncReadOp() = default;
    std::atomic<ULONG> refs_{1};
};

class CallbackByteStream final : public IMFByteStream {
public:
    CallbackByteStream(const MediaFoundationApi& api, StaticImageSource source)
        : api_(api), source_(std::move(source)) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (riid != IID_IUnknown && riid != IID_IMFByteStream) return E_NOINTERFACE;
        *ppv = static_cast<IMFByteStream*>(this);
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG next = --refs_;
        if (next == 0) delete this;
        return next;
    }

    HRESULT STDMETHODCALLTYPE GetCapabilities(DWORD* pdwCapabilities) override {
        if (!pdwCapabilities) return E_POINTER;
        *pdwCapabilities = MFBYTESTREAM_IS_READABLE | MFBYTESTREAM_IS_SEEKABLE;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetLength(QWORD* pqwLength) override {
        if (!pqwLength) return E_POINTER;
        *pqwLength = source_.bytes;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetLength(QWORD) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetCurrentPosition(QWORD* pqwPosition) override {
        if (!pqwPosition) return E_POINTER;
        std::lock_guard<std::mutex> lock(mutex_);
        *pqwPosition = position_;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetCurrentPosition(QWORD qwPosition) override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (closed_.load(std::memory_order_acquire)) return MF_E_SHUTDOWN;
        if (qwPosition > source_.bytes) return E_INVALIDARG;
        position_ = qwPosition;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE IsEndOfStream(BOOL* pfEndOfStream) override {
        if (!pfEndOfStream) return E_POINTER;
        std::lock_guard<std::mutex> lock(mutex_);
        *pfEndOfStream = (position_ >= source_.bytes) ? TRUE : FALSE;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Read(BYTE* pb, ULONG cb, ULONG* pcbRead) override {
        if (pcbRead) *pcbRead = 0;
        if (!pb && cb > 0) return E_POINTER;
        std::lock_guard<std::mutex> lock(mutex_);
        if (closed_.load(std::memory_order_acquire)) return MF_E_SHUTDOWN;
        ULONG done = 0;
        while (done < cb && position_ < source_.bytes) {
            const std::uint64_t remaining = source_.bytes - position_;
            const std::size_t chunk = static_cast<std::size_t>(
                (std::min)({static_cast<std::uint64_t>(cb - done), remaining, kMaxChunkBytes}));
            std::size_t got = 0;
            bool ok = false;
            try {
                ok = source_.read && source_.read(
                    position_, reinterpret_cast<char*>(pb + done), chunk, got);
            } catch (...) {
                ok = false;
            }
            if (!ok || got == 0 || got > chunk) return E_FAIL;
            position_ += got;
            done += static_cast<ULONG>(got);
        }
        if (pcbRead) *pcbRead = done;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE BeginRead(BYTE* pb, ULONG cb, IMFAsyncCallback* pCallback,
                                        IUnknown* punkState) override {
        if (!pb && cb > 0) return E_POINTER;
        if (!pCallback) return E_INVALIDARG;
        if (closed_.load(std::memory_order_acquire)) return MF_E_SHUTDOWN;
        ComPtr<AsyncReadOp> op;
        op.Attach(new (std::nothrow) AsyncReadOp(pb, cb));
        if (!op) return E_OUTOFMEMORY;
        ComPtr<IMFAsyncResult> callerResult;
        HRESULT hr = api_.createAsyncResult(op.Get(), pCallback, punkState, &callerResult);
        if (FAILED(hr)) return hr;
        ComPtr<WorkItem> work;
        work.Attach(new (std::nothrow) WorkItem(this));
        if (!work) return E_OUTOFMEMORY;
        hr = api_.putWorkItem(MFASYNC_CALLBACK_QUEUE_IO, work.Get(), callerResult.Get());
        return hr;
    }
    HRESULT STDMETHODCALLTYPE EndRead(IMFAsyncResult* pResult, ULONG* pcbRead) override {
        if (!pResult) return E_POINTER;
        if (pcbRead) *pcbRead = 0;
        ComPtr<IUnknown> unk;
        HRESULT hr = pResult->GetObject(&unk);
        if (FAILED(hr) || !unk) return FAILED(hr) ? hr : E_UNEXPECTED;
        auto* op = static_cast<AsyncReadOp*>(unk.Get());
        if (pcbRead) *pcbRead = op->bytesRead;
        return op->hr;
    }
    HRESULT STDMETHODCALLTYPE Write(const BYTE*, ULONG, ULONG* pcbWritten) override {
        if (pcbWritten) *pcbWritten = 0;
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE BeginWrite(const BYTE*, ULONG, IMFAsyncCallback*, IUnknown*) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE EndWrite(IMFAsyncResult*, ULONG* pcbWritten) override {
        if (pcbWritten) *pcbWritten = 0;
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE Seek(MFBYTESTREAM_SEEK_ORIGIN SeekOrigin, LONGLONG llSeekOffset,
                                   DWORD, QWORD* pqwCurrentPosition) override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (closed_.load(std::memory_order_acquire)) return MF_E_SHUTDOWN;
        std::uint64_t base = 0;
        if (SeekOrigin == msoCurrent) base = position_;
        else if (SeekOrigin != msoBegin) return E_INVALIDARG;
        std::uint64_t target = 0;
        if (llSeekOffset >= 0) {
            const auto delta = static_cast<std::uint64_t>(llSeekOffset);
            if (delta > source_.bytes - base) return E_INVALIDARG;
            target = base + delta;
        } else {
            const auto delta = static_cast<std::uint64_t>(-(llSeekOffset + 1)) + 1;
            if (delta > base) return E_INVALIDARG;
            target = base - delta;
        }
        position_ = target;
        if (pqwCurrentPosition) *pqwCurrentPosition = target;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Flush() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE Close() override {
        closed_.store(true, std::memory_order_release);
        std::lock_guard<std::mutex> lock(mutex_);
        source_.read = nullptr;
        return S_OK;
    }

private:
    class WorkItem final : public IMFAsyncCallback {
    public:
        explicit WorkItem(CallbackByteStream* owner) : stream_(owner) {}
        HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
            if (!ppv) return E_POINTER;
            *ppv = nullptr;
            if (riid != IID_IUnknown && riid != IID_IMFAsyncCallback) return E_NOINTERFACE;
            *ppv = static_cast<IMFAsyncCallback*>(this);
            AddRef();
            return S_OK;
        }
        ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
        ULONG STDMETHODCALLTYPE Release() override {
            const ULONG next = --refs_;
            if (next == 0) delete this;
            return next;
        }
        HRESULT STDMETHODCALLTYPE GetParameters(DWORD*, DWORD*) override { return E_NOTIMPL; }
        HRESULT STDMETHODCALLTYPE Invoke(IMFAsyncResult* pAsyncResult) override {
            if (!pAsyncResult) return E_POINTER;
            ComPtr<IUnknown> state;
            if (FAILED(pAsyncResult->GetState(&state)) || !state) return E_UNEXPECTED;
            auto* callerResult = static_cast<IMFAsyncResult*>(state.Get());
            ComPtr<IUnknown> unk;
            if (SUCCEEDED(callerResult->GetObject(&unk)) && unk) {
                auto* op = static_cast<AsyncReadOp*>(unk.Get());
                op->hr = stream_->Read(op->buffer, op->requested, &op->bytesRead);
                callerResult->SetStatus(op->hr);
            } else {
                callerResult->SetStatus(E_UNEXPECTED);
            }
            stream_->api_.invokeCallback(callerResult);
            return S_OK;
        }

    private:
        ~WorkItem() = default;
        std::atomic<ULONG> refs_{1};
        ComPtr<CallbackByteStream> stream_;
    };

    ~CallbackByteStream() = default;
    std::atomic<ULONG> refs_{1};
    const MediaFoundationApi& api_;
    StaticImageSource source_;
    std::mutex mutex_;
    std::uint64_t position_ = 0;
    std::atomic<bool> closed_{false};
};

class EngineNotify final : public IMFMediaEngineNotify {
public:
    struct State {
        std::mutex mutex;
        std::condition_variable cv;
        bool canPlay = false;
        bool errored = false;
        bool ended = false;
        HRESULT errorHr = S_OK;
        HANDLE wakeEvent = nullptr;
    };

    explicit EngineNotify(std::shared_ptr<State> state) : state_(std::move(state)) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (riid != IID_IUnknown && riid != IID_IMFMediaEngineNotify) return E_NOINTERFACE;
        *ppv = static_cast<IMFMediaEngineNotify*>(this);
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG next = --refs_;
        if (next == 0) delete this;
        return next;
    }

    HRESULT STDMETHODCALLTYPE EventNotify(DWORD event, DWORD_PTR, DWORD param2) override {
        if (!state_) return S_OK;
        bool notifyReady = false;
        {
            std::lock_guard<std::mutex> lock(state_->mutex);
            if (event == MF_MEDIA_ENGINE_EVENT_CANPLAY ||
                event == MF_MEDIA_ENGINE_EVENT_LOADEDDATA ||
                event == MF_MEDIA_ENGINE_EVENT_FIRSTFRAMEREADY) {
                state_->canPlay = true;
                notifyReady = true;
            } else if (event == MF_MEDIA_ENGINE_EVENT_ERROR) {
                state_->errored = true;
                state_->errorHr = static_cast<HRESULT>(param2);
                notifyReady = true;
            } else if (event == MF_MEDIA_ENGINE_EVENT_ENDED) {
                state_->ended = true;
            }
        }
        if (notifyReady) state_->cv.notify_all();
        if (state_->wakeEvent) SetEvent(state_->wakeEvent);
        return S_OK;
    }

private:
    ~EngineNotify() = default;
    std::atomic<ULONG> refs_{1};
    std::shared_ptr<State> state_;
};

void ComputeViewport(unsigned videoW, unsigned videoH, int targetW, int targetH, bool cover,
                     MFVideoNormalizedRect& srcNorm, RECT& dstRect) noexcept {
    srcNorm = {0.0f, 0.0f, 1.0f, 1.0f};
    dstRect = {0, 0, targetW, targetH};
    if (videoW == 0 || videoH == 0 || targetW <= 0 || targetH <= 0) return;

    const double vAspect = static_cast<double>(videoW) / static_cast<double>(videoH);
    const double tAspect = static_cast<double>(targetW) / static_cast<double>(targetH);
    if (std::abs(vAspect - tAspect) < 1e-4) return;

    if (cover) {
        if (vAspect > tAspect) {
            const float keepW = static_cast<float>(tAspect / vAspect);
            const float margin = (1.0f - keepW) * 0.5f;
            srcNorm.left = margin;
            srcNorm.right = 1.0f - margin;
        } else {
            const float keepH = static_cast<float>(vAspect / tAspect);
            const float margin = (1.0f - keepH) * 0.5f;
            srcNorm.top = margin;
            srcNorm.bottom = 1.0f - margin;
        }
    } else {
        if (vAspect > tAspect) {
            const int drawH = (std::max)(1, static_cast<int>(std::lround(targetW / vAspect)));
            const int top = (targetH - drawH) / 2;
            dstRect = {0, top, targetW, top + drawH};
        } else {
            const int drawW = (std::max)(1, static_cast<int>(std::lround(targetH * vAspect)));
            const int left = (targetW - drawW) / 2;
            dstRect = {left, 0, left + drawW, targetH};
        }
    }
}

bool CaptureTextureToStaticImage(ID3D11Device* device, ID3D11DeviceContext* context,
                                 ID3D11Texture2D* source, StaticImage& output) {
    if (!device || !context || !source) return false;
    D3D11_TEXTURE2D_DESC desc{};
    source->GetDesc(&desc);
    if (desc.Width == 0 || desc.Height == 0 || desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM) {
        return false;
    }
    D3D11_TEXTURE2D_DESC stagingDesc{};
    stagingDesc.Width = desc.Width;
    stagingDesc.Height = desc.Height;
    stagingDesc.MipLevels = 1;
    stagingDesc.ArraySize = 1;
    stagingDesc.Format = desc.Format;
    stagingDesc.SampleDesc.Count = 1;
    stagingDesc.Usage = D3D11_USAGE_STAGING;
    stagingDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> staging;
    if (FAILED(device->CreateTexture2D(&stagingDesc, nullptr, &staging))) return false;
    context->CopyResource(staging.Get(), source);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped))) return false;

    output.width = desc.Width;
    output.height = desc.Height;
    output.canvasWidth = static_cast<int>(desc.Width);
    output.canvasHeight = static_cast<int>(desc.Height);
    output.pixels.resize(static_cast<std::size_t>(desc.Width) * desc.Height);
    const auto* rows = static_cast<const std::uint8_t*>(mapped.pData);
    for (UINT y = 0; y < desc.Height; ++y) {
        const auto* srcRow = reinterpret_cast<const std::uint32_t*>(
            rows + static_cast<std::size_t>(y) * mapped.RowPitch);
        auto* dstRow = output.pixels.data() + static_cast<std::size_t>(y) * desc.Width;
        for (UINT x = 0; x < desc.Width; ++x) {
            dstRow[x] = srcRow[x] | 0xff000000u;
        }
    }
    context->Unmap(staging.Get(), 0);
    return true;
}

}  // namespace

struct MfVideoPlayer::Impl {
    std::mutex stateMutex;
    std::condition_variable controlCv;

    HWND host = nullptr;
    int targetWidth = 1;
    int targetHeight = 1;
    bool cover = true;
    int volume = 0;
    bool paused = false;
    bool balancedMode = false;
    bool frameDirty = false;
    bool resizeDirty = false;
    std::atomic<bool> stopping{false};

    std::atomic<bool> running{false};
    std::atomic<bool> ready{false};
    std::atomic<bool> healthy{false};
    std::atomic<bool> exited{false};
    std::atomic<bool> hardwareDecode{false};
    std::atomic<bool> dcompVisual{false};
    std::atomic<unsigned> videoWidth{0};
    std::atomic<unsigned> videoHeight{0};
    std::atomic<std::uint64_t> framesPresented{0};
    std::atomic<HRESULT> lastError{S_OK};
    double positionSeconds = 0.0;

    HANDLE wakeEvent = nullptr;
    HANDLE timerHandle = nullptr;
    std::thread worker;

    // Startup handoff.
    std::mutex initMutex;
    std::condition_variable initCv;
    bool initFinished = false;
    bool initOk = false;
    std::string initError;

    // One-shot frame capture for SaveFrame.
    std::mutex saveMutex;
    std::condition_variable saveCv;
    bool saveRequested = false;
    bool saveDone = false;
    bool saveOk = false;
    StaticImage saveResult;

    ~Impl() {
        Stop();
    }

    void Wake() noexcept {
        if (wakeEvent) SetEvent(wakeEvent);
    }

    void Stop() {
        {
            std::lock_guard<std::mutex> lock(stateMutex);
            stopping.store(true, std::memory_order_release);
        }
        Wake();
        if (worker.joinable()) worker.join();
        if (timerHandle) {
            CloseHandle(timerHandle);
            timerHandle = nullptr;
        }
        if (wakeEvent) {
            CloseHandle(wakeEvent);
            wakeEvent = nullptr;
        }
        running.store(false, std::memory_order_relaxed);
        healthy.store(false, std::memory_order_relaxed);
    }
};

bool MfVideoPlayer::IsSupported() noexcept {
    static const bool supported = [] {
        bool ok = false;
        try {
            std::thread probe([&ok] {
                const HRESULT co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
                MediaFoundationApi api;
                if (api.Start()) {
                    ComPtr<IMFMediaEngineClassFactory> factory;
                    ok = SUCCEEDED(CoCreateInstance(CLSID_MFMediaEngineClassFactory, nullptr,
                                                    CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)));
                }
                if (SUCCEEDED(co)) CoUninitialize();
            });
            probe.join();
        } catch (...) {
            ok = false;
        }
        return ok;
    }();
    return supported;
}

MfVideoPlayer::MfVideoPlayer() : impl_(std::make_unique<Impl>()) {}

MfVideoPlayer::~MfVideoPlayer() = default;

bool MfVideoPlayer::Start(HWND host, const std::string& mediaPathOrUrl,
                          const StaticImageSource* source, bool cover, int volume,
                          bool paused, bool balancedMode,
                          const std::atomic<bool>* cancellation, std::string& error) {
    Stop();
    if (!host || !IsWindow(host)) {
        error = "MPV_HOST_WINDOW_LOST";
        return false;
    }
    RECT client{};
    if (!GetClientRect(host, &client)) {
        error = "MPV_HOST_BOUNDS_FAILED";
        return false;
    }
    impl_->host = host;
    impl_->targetWidth = (std::max)(1L, client.right - client.left);
    impl_->targetHeight = (std::max)(1L, client.bottom - client.top);
    impl_->cover = cover;
    impl_->volume = std::clamp(volume, 0, 100);
    impl_->paused = paused;
    impl_->balancedMode = balancedMode;
    impl_->stopping.store(false, std::memory_order_release);
    impl_->ready.store(false, std::memory_order_relaxed);
    impl_->healthy.store(false, std::memory_order_relaxed);
    impl_->exited.store(false, std::memory_order_relaxed);
    impl_->framesPresented.store(0, std::memory_order_relaxed);
    impl_->lastError.store(S_OK, std::memory_order_relaxed);
    impl_->initFinished = false;
    impl_->initOk = false;
    impl_->initError.clear();

    impl_->wakeEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!impl_->wakeEvent) {
        error = "MF_WAKE_EVENT_FAILED";
        return false;
    }
    impl_->timerHandle = CreateWaitableTimerExW(
        nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    if (!impl_->timerHandle) {
        impl_->timerHandle = CreateWaitableTimerW(nullptr, FALSE, nullptr);
    }

    const std::optional<StaticImageSource> ownedSource =
        source ? std::optional<StaticImageSource>(*source) : std::nullopt;
    const std::wstring wideTarget = ToWideUtf8(mediaPathOrUrl);
    if (wideTarget.empty()) {
        Stop();
        error = "MF_MEDIA_PATH_INVALID";
        return false;
    }

    try {
        impl_->worker = std::thread([self = impl_.get(), wideTarget, ownedSource, cancellation] {
            const auto finishInit = [self](bool ok, const char* code, HRESULT hr) {
                self->lastError.store(hr, std::memory_order_relaxed);
                {
                    std::lock_guard<std::mutex> lock(self->initMutex);
                    self->initOk = ok;
                    self->initError = code ? code : "";
                    self->initFinished = true;
                }
                self->initCv.notify_all();
            };

            const HRESULT co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            struct CoGuard {
                bool active;
                ~CoGuard() { if (active) CoUninitialize(); }
            } coGuard{SUCCEEDED(co)};

            MediaFoundationApi api;
            if (!api.Start()) {
                finishInit(false, "MF_PLATFORM_UNAVAILABLE", E_FAIL);
                return;
            }

            ComPtr<ID3D11Device> device;
            ComPtr<ID3D11DeviceContext> context;
            static constexpr D3D_FEATURE_LEVEL kLevels[] = {
                D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0,
                D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0};
            D3D_FEATURE_LEVEL level{};
            HRESULT hr = D3D11CreateDevice(
                nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
                D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT,
                kLevels, ARRAYSIZE(kLevels), D3D11_SDK_VERSION, &device, &level, &context);
            bool hwVideo = SUCCEEDED(hr);
            if (FAILED(hr)) {
                hr = D3D11CreateDevice(
                    nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                    kLevels, ARRAYSIZE(kLevels), D3D11_SDK_VERSION, &device, &level, &context);
            }
            if (FAILED(hr)) {
                hr = D3D11CreateDevice(
                    nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                    kLevels, ARRAYSIZE(kLevels), D3D11_SDK_VERSION, &device, &level, &context);
            }
            if (FAILED(hr) || !device || !context) {
                finishInit(false, "MF_D3D11_CREATE_FAILED", hr);
                return;
            }
            ComPtr<ID3D11VideoDevice> videoDevice;
            ComPtr<ID3D11VideoContext> videoContext;
            hwVideo = hwVideo && SUCCEEDED(device.As(&videoDevice)) && SUCCEEDED(context.As(&videoContext));
            self->hardwareDecode.store(hwVideo, std::memory_order_relaxed);

            ComPtr<ID3D11Multithread> multithread;
            if (SUCCEEDED(device.As(&multithread))) multithread->SetMultithreadProtected(TRUE);

            UINT resetToken = 0;
            ComPtr<IMFDXGIDeviceManager> dxgiManager;
            hr = api.createDxgiManager(&resetToken, &dxgiManager);
            if (SUCCEEDED(hr)) hr = dxgiManager->ResetDevice(device.Get(), resetToken);
            if (FAILED(hr)) {
                finishInit(false, "MF_DXGI_MANAGER_FAILED", hr);
                return;
            }

            // Try DirectComposition swap-chain attached to host HWND; in headless
            // Session 0 fallback cleanly to an offscreen render-target texture.
            ComPtr<IDXGIDevice> dxgiDevice;
            ComPtr<IDXGIAdapter> adapter;
            ComPtr<IDXGIFactory2> factory2;
            ComPtr<IDCompositionDevice> dcomp;
            ComPtr<IDCompositionTarget> dcompTarget;
            ComPtr<IDCompositionVisual> dcompVisual;
            ComPtr<IDXGISwapChain1> swapChain;
            ComPtr<ID3D11Texture2D> offscreenTex;
            int surfaceW = self->targetWidth;
            int surfaceH = self->targetHeight;

            const auto initComposition = [&](int w, int h) -> bool {
                if (FAILED(device.As(&dxgiDevice)) ||
                    FAILED(dxgiDevice->GetAdapter(&adapter)) ||
                    FAILED(adapter->GetParent(IID_PPV_ARGS(&factory2))) ||
                    FAILED(DCompositionCreateDevice(dxgiDevice.Get(), IID_PPV_ARGS(&dcomp))) ||
                    FAILED(dcomp->CreateTargetForHwnd(self->host, TRUE, &dcompTarget)) ||
                    FAILED(dcomp->CreateVisual(&dcompVisual))) {
                    return false;
                }
                DXGI_SWAP_CHAIN_DESC1 scDesc{};
                scDesc.Width = static_cast<UINT>(w);
                scDesc.Height = static_cast<UINT>(h);
                scDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
                scDesc.SampleDesc.Count = 1;
                scDesc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
                scDesc.BufferCount = 2;
                scDesc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
                scDesc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
                scDesc.Scaling = DXGI_SCALING_STRETCH;
                if (FAILED(factory2->CreateSwapChainForComposition(device.Get(), &scDesc, nullptr, &swapChain)) ||
                    FAILED(dcompVisual->SetContent(swapChain.Get())) ||
                    FAILED(dcompTarget->SetRoot(dcompVisual.Get())) ||
                    FAILED(dcomp->Commit())) {
                    return false;
                }
                return true;
            };

            const auto createOffscreen = [&](int w, int h) -> bool {
                D3D11_TEXTURE2D_DESC td{};
                td.Width = static_cast<UINT>(w);
                td.Height = static_cast<UINT>(h);
                td.MipLevels = 1;
                td.ArraySize = 1;
                td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
                td.SampleDesc.Count = 1;
                td.Usage = D3D11_USAGE_DEFAULT;
                td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
                return SUCCEEDED(device->CreateTexture2D(&td, nullptr, &offscreenTex));
            };

            if (initComposition(surfaceW, surfaceH)) {
                self->dcompVisual.store(true, std::memory_order_relaxed);
            } else {
                swapChain.Reset();
                dcompVisual.Reset();
                dcompTarget.Reset();
                dcomp.Reset();
                self->dcompVisual.store(false, std::memory_order_relaxed);
                if (!createOffscreen(surfaceW, surfaceH)) {
                    finishInit(false, "MF_SURFACE_CREATE_FAILED", E_FAIL);
                    return;
                }
            }

            auto notifyState = std::make_shared<EngineNotify::State>();
            notifyState->wakeEvent = self->wakeEvent;
            ComPtr<EngineNotify> notify;
            notify.Attach(new (std::nothrow) EngineNotify(notifyState));
            ComPtr<IMFAttributes> attrs;
            hr = api.createAttributes(&attrs, 4);
            if (SUCCEEDED(hr)) hr = attrs->SetUnknown(MF_MEDIA_ENGINE_CALLBACK, notify.Get());
            if (SUCCEEDED(hr)) hr = attrs->SetUnknown(MF_MEDIA_ENGINE_DXGI_MANAGER, dxgiManager.Get());
            if (SUCCEEDED(hr)) hr = attrs->SetUINT32(MF_MEDIA_ENGINE_VIDEO_OUTPUT_FORMAT, DXGI_FORMAT_B8G8R8A8_UNORM);
            ComPtr<IMFMediaEngineClassFactory> factory;
            if (SUCCEEDED(hr)) {
                hr = CoCreateInstance(CLSID_MFMediaEngineClassFactory, nullptr,
                                      CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory));
            }
            ComPtr<IMFMediaEngine> engine;
            if (SUCCEEDED(hr)) {
                hr = factory->CreateInstance(0, attrs.Get(), &engine);
            }
            ComPtr<IMFMediaEngineEx> engineEx;
            if (SUCCEEDED(hr)) hr = engine.As(&engineEx);
            if (FAILED(hr) || !engine) {
                finishInit(false, "MF_ENGINE_CREATE_FAILED", hr);
                return;
            }

            engine->SetLoop(TRUE);
            engine->SetAutoPlay(FALSE);
            const double initialVol = static_cast<double>(self->volume) / 100.0;
            engine->SetVolume(initialVol);
            engine->SetMuted(self->volume <= 0 ? TRUE : FALSE);

            ComPtr<CallbackByteStream> byteStream;
            struct BstrHolder {
                BSTR value = nullptr;
                ~BstrHolder() { if (value) SysFreeString(value); }
            } sourceBstr{SysAllocString(wideTarget.c_str())};
            if (!sourceBstr.value) {
                engine->Shutdown();
                finishInit(false, "MF_OUT_OF_MEMORY", E_OUTOFMEMORY);
                return;
            }

            if (ownedSource) {
                byteStream.Attach(new (std::nothrow) CallbackByteStream(api, *ownedSource));
                if (!byteStream || !engineEx) {
                    engine->Shutdown();
                    finishInit(false, "MF_BYTESTREAM_FAILED", E_FAIL);
                    return;
                }
                hr = engineEx->SetSourceFromByteStream(byteStream.Get(), sourceBstr.value);
            } else {
                hr = engine->SetSource(sourceBstr.value);
            }
            if (FAILED(hr)) {
                if (byteStream) byteStream->Close();
                engine->Shutdown();
                finishInit(false, "MF_SET_SOURCE_FAILED", hr);
                return;
            }

            const auto waitUntil = std::chrono::steady_clock::now() + std::chrono::milliseconds(kOpenTimeoutMs);
            bool canPlay = false;
            bool errored = false;
            HRESULT errorHr = S_OK;
            for (;;) {
                if (self->stopping.load(std::memory_order_acquire) || Cancelled(cancellation)) break;
                {
                    std::unique_lock<std::mutex> lock(notifyState->mutex);
                    canPlay = notifyState->canPlay;
                    errored = notifyState->errored;
                    errorHr = notifyState->errorHr;
                    if (canPlay || errored) break;
                    notifyState->cv.wait_for(lock, std::chrono::milliseconds(20));
                }
                if (std::chrono::steady_clock::now() >= waitUntil) break;
            }

            if (self->stopping.load(std::memory_order_acquire) || Cancelled(cancellation) || errored || !canPlay) {
                if (byteStream) byteStream->Close();
                engine->Shutdown();
                finishInit(false,
                    Cancelled(cancellation) ? "MPV_CANCELLED" : "MF_SOURCE_UNSUPPORTED",
                    errored ? errorHr : MF_E_UNSUPPORTED_BYTESTREAM_TYPE);
                return;
            }

            DWORD vw = 0, vh = 0;
            if (!engine->HasVideo() || FAILED(engine->GetNativeVideoSize(&vw, &vh)) || vw == 0 || vh == 0) {
                if (byteStream) byteStream->Close();
                engine->Shutdown();
                finishInit(false, "MF_NO_VIDEO_STREAM", MF_E_INVALIDMEDIATYPE);
                return;
            }
            self->videoWidth.store(vw, std::memory_order_relaxed);
            self->videoHeight.store(vh, std::memory_order_relaxed);

            const auto renderCurrentFrame = [&](bool allowFirstTickWait) -> bool {
                ComPtr<ID3D11Texture2D> targetTex;
                if (swapChain) {
                    if (FAILED(swapChain->GetBuffer(0, IID_PPV_ARGS(&targetTex)))) return false;
                } else {
                    targetTex = offscreenTex;
                }
                if (!targetTex) return false;

                LONGLONG pts = 0;
                HRESULT tick = engine->OnVideoStreamTick(&pts);
                if (tick != S_OK && allowFirstTickWait) {
                    const ULONGLONG frameWaitEnd = GetTickCount64() + 1000;
                    while (tick != S_OK && GetTickCount64() < frameWaitEnd &&
                           !self->stopping.load(std::memory_order_acquire) && !Cancelled(cancellation)) {
                        Sleep(5);
                        tick = engine->OnVideoStreamTick(&pts);
                    }
                }
                if (tick != S_OK && !allowFirstTickWait) return false;

                MFVideoNormalizedRect srcNorm{};
                RECT dstRect{};
                bool curCover = true;
                {
                    std::lock_guard<std::mutex> lock(self->stateMutex);
                    curCover = self->cover;
                }
                ComputeViewport(vw, vh, surfaceW, surfaceH, curCover, srcNorm, dstRect);
                const MFARGB black{0, 0, 0, 255};
                const HRESULT tr = engine->TransferVideoFrame(targetTex.Get(), &srcNorm, &dstRect, &black);
                if (FAILED(tr)) return false;

                if (swapChain) {
                    if (FAILED(swapChain->Present(0, 0))) return false;
                }
                self->framesPresented.fetch_add(1, std::memory_order_relaxed);
                return true;
            };

            // Start playback briefly so Frame 0 enters the pipeline before revealing the host.
            engine->Play();
            const bool frame0Ok = renderCurrentFrame(true);
            bool initialPaused = false;
            {
                std::lock_guard<std::mutex> lock(self->stateMutex);
                initialPaused = self->paused;
                self->positionSeconds = engine->GetCurrentTime();
            }
            if (initialPaused) engine->Pause();

            if (!frame0Ok) {
                if (byteStream) byteStream->Close();
                engine->Shutdown();
                finishInit(false, "MF_FIRST_FRAME_FAILED", E_FAIL);
                return;
            }

            self->ready.store(true, std::memory_order_relaxed);
            self->running.store(true, std::memory_order_relaxed);
            self->healthy.store(true, std::memory_order_relaxed);
            finishInit(true, nullptr, S_OK);

            // Pacing loop.
            for (;;) {
                bool wantStop = false;
                bool wantPaused = false;
                bool wantCover = true;
                int wantVol = 0;
                bool wantBalanced = false;
                bool wantResize = false;
                bool wantRedraw = false;
                int newW = surfaceW;
                int newH = surfaceH;

                {
                    std::lock_guard<std::mutex> lock(self->stateMutex);
                    wantStop = self->stopping.load(std::memory_order_acquire);
                    wantPaused = self->paused;
                    wantCover = self->cover;
                    wantVol = self->volume;
                    wantBalanced = self->balancedMode;
                    wantResize = self->resizeDirty;
                    wantRedraw = self->frameDirty;
                    newW = self->targetWidth;
                    newH = self->targetHeight;
                    self->resizeDirty = false;
                    self->frameDirty = false;
                }
                if (wantStop) break;

                if (wantResize && (newW != surfaceW || newH != surfaceH)) {
                    surfaceW = newW;
                    surfaceH = newH;
                    if (swapChain) {
                        if (FAILED(swapChain->ResizeBuffers(2, static_cast<UINT>(surfaceW),
                                                            static_cast<UINT>(surfaceH),
                                                            DXGI_FORMAT_UNKNOWN, 0))) {
                            self->exited.store(true, std::memory_order_relaxed);
                            self->healthy.store(false, std::memory_order_relaxed);
                            break;
                        }
                    } else if (!createOffscreen(surfaceW, surfaceH)) {
                        self->exited.store(true, std::memory_order_relaxed);
                        self->healthy.store(false, std::memory_order_relaxed);
                        break;
                    }
                    wantRedraw = true;
                }

                // Reconcile control state.
                if (engine->GetVolume() != static_cast<double>(wantVol) / 100.0) {
                    engine->SetVolume(static_cast<double>(wantVol) / 100.0);
                }
                const BOOL shouldMute = wantVol <= 0 ? TRUE : FALSE;
                if (engine->GetMuted() != shouldMute) engine->SetMuted(shouldMute);
                const BOOL currentlyPaused = engine->IsPaused();
                if (wantPaused && !currentlyPaused) engine->Pause();
                else if (!wantPaused && currentlyPaused) engine->Play();

                {
                    std::lock_guard<std::mutex> nlock(notifyState->mutex);
                    if (notifyState->errored) {
                        self->lastError.store(notifyState->errorHr, std::memory_order_relaxed);
                        self->exited.store(true, std::memory_order_relaxed);
                        self->healthy.store(false, std::memory_order_relaxed);
                        break;
                    }
                    if (notifyState->ended) {
                        notifyState->ended = false;
                        if (!wantPaused) {
                            engine->SetCurrentTime(0.0);
                            engine->Play();
                        }
                    }
                }

                ComPtr<ID3D11Texture2D> targetTex;
                if (swapChain) {
                    swapChain->GetBuffer(0, IID_PPV_ARGS(&targetTex));
                } else {
                    targetTex = offscreenTex;
                }

                bool presented = false;
                if (targetTex) {
                    LONGLONG pts = 0;
                    const HRESULT tick = engine->OnVideoStreamTick(&pts);
                    if (tick == S_OK || wantRedraw) {
                        MFVideoNormalizedRect srcNorm{};
                        RECT dstRect{};
                        ComputeViewport(vw, vh, surfaceW, surfaceH, wantCover, srcNorm, dstRect);
                        const MFARGB black{0, 0, 0, 255};
                        if (SUCCEEDED(engine->TransferVideoFrame(targetTex.Get(), &srcNorm, &dstRect, &black))) {
                            if (swapChain) {
                                if (SUCCEEDED(swapChain->Present(0, 0))) presented = true;
                            } else {
                                presented = true;
                            }
                        }
                    }
                }
                if (presented) {
                    self->framesPresented.fetch_add(1, std::memory_order_relaxed);
                }
                {
                    std::lock_guard<std::mutex> lock(self->stateMutex);
                    self->positionSeconds = engine->GetCurrentTime();
                }

                // Service SaveFrame if requested.
                bool doSave = false;
                {
                    std::lock_guard<std::mutex> slock(self->saveMutex);
                    doSave = self->saveRequested;
                }
                if (doSave) {
                    StaticImage captured;
                    const bool ok = targetTex &&
                        CaptureTextureToStaticImage(device.Get(), context.Get(), targetTex.Get(), captured);
                    {
                        std::lock_guard<std::mutex> slock(self->saveMutex);
                        self->saveRequested = false;
                        self->saveOk = ok;
                        self->saveResult = ok ? std::move(captured) : StaticImage{};
                        self->saveDone = true;
                    }
                    self->saveCv.notify_all();
                }

                // Wait cleanly: infinite when paused, paced timer (~30/60 Hz) when playing.
                bool pauseNow = false;
                bool pendingChanges = false;
                {
                    std::lock_guard<std::mutex> lock(self->stateMutex);
                    pauseNow = self->paused;
                    pendingChanges = self->stopping.load(std::memory_order_acquire) || self->resizeDirty || self->frameDirty;
                }
                {
                    std::lock_guard<std::mutex> slock(self->saveMutex);
                    pendingChanges = pendingChanges || self->saveRequested;
                }
                if (pendingChanges) continue;

                if (pauseNow) {
                    if (self->timerHandle) CancelWaitableTimer(self->timerHandle);
                    WaitForSingleObject(self->wakeEvent, INFINITE);
                } else if (self->timerHandle) {
                    LARGE_INTEGER due{};
                    due.QuadPart = -static_cast<LONGLONG>(wantBalanced ? 33 : 16) * 10000LL;
                    SetWaitableTimer(self->timerHandle, &due, 0, nullptr, nullptr, FALSE);
                    HANDLE waits[2] = {self->wakeEvent, self->timerHandle};
                    WaitForMultipleObjects(2, waits, FALSE, wantBalanced ? 40u : 20u);
                } else {
                    WaitForSingleObject(self->wakeEvent, wantBalanced ? 33u : 16u);
                }
            }

            {
                std::lock_guard<std::mutex> slock(self->saveMutex);
                if (self->saveRequested) {
                    self->saveRequested = false;
                    self->saveOk = false;
                    self->saveDone = true;
                }
            }
            self->saveCv.notify_all();

            if (byteStream) byteStream->Close();
            engine->Shutdown();
            swapChain.Reset();
            dcompVisual.Reset();
            dcompTarget.Reset();
            dcomp.Reset();
            offscreenTex.Reset();
            dxgiManager.Reset();
            videoContext.Reset();
            videoDevice.Reset();
            context.Reset();
            device.Reset();
            self->running.store(false, std::memory_order_relaxed);
        });
    } catch (...) {
        Stop();
        error = "MF_THREAD_START_FAILED";
        return false;
    }

    {
        std::unique_lock<std::mutex> lock(impl_->initMutex);
        while (!impl_->initFinished) {
            impl_->initCv.wait_for(lock, std::chrono::milliseconds(5));
            lock.unlock();
            MSG msg{};
            while (PeekMessageW(&msg, host, 0, 0, PM_REMOVE)) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
            lock.lock();
        }
        if (!impl_->initOk) {
            error = impl_->initError;
            lock.unlock();
            Stop();
            return false;
        }
    }
    return true;
}

bool MfVideoPlayer::SetPaused(bool paused) {
    if (!impl_->running.load(std::memory_order_relaxed)) return false;
    {
        std::lock_guard<std::mutex> lock(impl_->stateMutex);
        if (impl_->paused != paused) {
            impl_->paused = paused;
            impl_->frameDirty = true;
        }
    }
    impl_->Wake();
    return true;
}

bool MfVideoPlayer::SetVolume(int volume) {
    if (volume < 0 || volume > 100) return false;
    if (!impl_->running.load(std::memory_order_relaxed)) return false;
    {
        std::lock_guard<std::mutex> lock(impl_->stateMutex);
        impl_->volume = volume;
    }
    impl_->Wake();
    return true;
}

bool MfVideoPlayer::SetCover(bool cover) {
    if (!impl_->running.load(std::memory_order_relaxed)) return false;
    {
        std::lock_guard<std::mutex> lock(impl_->stateMutex);
        if (impl_->cover != cover) {
            impl_->cover = cover;
            impl_->frameDirty = true;
        }
    }
    impl_->Wake();
    return true;
}

void MfVideoPlayer::SetBalancedMode(bool enabled) {
    {
        std::lock_guard<std::mutex> lock(impl_->stateMutex);
        impl_->balancedMode = enabled;
    }
    impl_->Wake();
}

bool MfVideoPlayer::ResizeToHost() {
    if (!impl_->host || !IsWindow(impl_->host)) return false;
    RECT client{};
    if (!GetClientRect(impl_->host, &client)) return false;
    const int w = (std::max)(1L, client.right - client.left);
    const int h = (std::max)(1L, client.bottom - client.top);
    bool changed = false;
    {
        std::lock_guard<std::mutex> lock(impl_->stateMutex);
        if (w != impl_->targetWidth || h != impl_->targetHeight) {
            impl_->targetWidth = w;
            impl_->targetHeight = h;
            impl_->resizeDirty = true;
            changed = true;
        }
    }
    if (changed) impl_->Wake();
    return true;
}

bool MfVideoPlayer::SaveFrame(const std::wstring& jpegPath) {
    if (!impl_->running.load(std::memory_order_relaxed)) return false;
    StaticImage captured;
    {
        std::unique_lock<std::mutex> slock(impl_->saveMutex);
        impl_->saveDone = false;
        impl_->saveOk = false;
        impl_->saveRequested = true;
        impl_->Wake();
        if (!impl_->saveCv.wait_for(slock, std::chrono::milliseconds(kSaveFrameTimeoutMs),
                                    [this] { return impl_->saveDone; }) || !impl_->saveOk) {
            impl_->saveRequested = false;
            return false;
        }
        captured = std::move(impl_->saveResult);
    }
    return SaveStaticImageJpeg(captured, jpegPath);
}

MfVideoStatus MfVideoPlayer::Status() const {
    MfVideoStatus s{};
    s.running = impl_->running.load(std::memory_order_relaxed);
    s.ready = impl_->ready.load(std::memory_order_relaxed);
    s.hardwareDecode = impl_->hardwareDecode.load(std::memory_order_relaxed);
    s.dcompVisual = impl_->dcompVisual.load(std::memory_order_relaxed);
    s.healthy = impl_->healthy.load(std::memory_order_relaxed);
    s.exited = impl_->exited.load(std::memory_order_relaxed);
    s.videoWidth = impl_->videoWidth.load(std::memory_order_relaxed);
    s.videoHeight = impl_->videoHeight.load(std::memory_order_relaxed);
    s.framesPresented = impl_->framesPresented.load(std::memory_order_relaxed);
    s.lastError = impl_->lastError.load(std::memory_order_relaxed);
    {
        std::lock_guard<std::mutex> lock(impl_->stateMutex);
        s.paused = impl_->paused;
        s.positionSeconds = impl_->positionSeconds;
    }
    return s;
}

void MfVideoPlayer::Stop() {
    impl_->Stop();
}

}  // namespace lume::platform::windows::wallpaper