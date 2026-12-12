#include "capture.h"

#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <wrl/client.h>

#include <algorithm>
#include <memory>
#include <new>
#include <numeric>
#include <system_error>

using Microsoft::WRL::ComPtr;

namespace fonias {
namespace {

constexpr DWORD VideoStream = static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM);
std::atomic<uint32_t> nextSource{1};

struct TaskMemDeleter {
    void operator()(void* value) const { CoTaskMemFree(value); }
};

std::wstring AttributeString(IMFAttributes* attributes, const GUID& key) {
    wchar_t* raw{};
    if (FAILED(attributes->GetAllocatedString(key, &raw, nullptr))) return {};
    std::unique_ptr<wchar_t, TaskMemDeleter> value(raw);
    return value.get();
}

class ReaderCallback final : public IMFSourceReaderCallback {
public:
    ReaderCallback() : ready(CreateEventW(nullptr, FALSE, FALSE, nullptr)) {}
    ~ReaderCallback() { if (ready) CloseHandle(ready); }

    STDMETHODIMP QueryInterface(REFIID id, void** result) override {
        if (!result) return E_POINTER;
        *result = nullptr;
        if (id != IID_IUnknown && id != __uuidof(IMFSourceReaderCallback)) return E_NOINTERFACE;
        *result = static_cast<IMFSourceReaderCallback*>(this);
        AddRef();
        return S_OK;
    }

    STDMETHODIMP_(ULONG) AddRef() override { return ++refs_; }

    STDMETHODIMP_(ULONG) Release() override {
        const auto count = --refs_;
        if (!count) delete this;
        return count;
    }

    STDMETHODIMP OnReadSample(HRESULT status, DWORD, DWORD flags, LONGLONG, IMFSample* sample) override {
        sampleResult = status;
        readerFlags = flags;
        frame = sample;
        SetEvent(ready);
        return S_OK;
    }

    STDMETHODIMP OnEvent(DWORD, IMFMediaEvent*) override { return S_OK; }
    STDMETHODIMP OnFlush(DWORD) override { return S_OK; }

    const HANDLE ready;
    HRESULT sampleResult{};
    DWORD readerFlags{};
    ComPtr<IMFSample> frame;

private:
    std::atomic<ULONG> refs_{1};
};

struct SourceSession {
    ComPtr<IMFMediaSource> source;
    ComPtr<IMFSourceReader> reader;
    ~SourceSession() {
        reader.Reset();
        if (source) source->Shutdown();
    }
};

struct CaptureMode {
    ComPtr<IMFMediaType> type;
    VideoMode mode;
    bool nativeNv12;
};

HRESULT OpenDevice(const std::wstring& id, IMFMediaSource** source) {
    ComPtr<IMFAttributes> attributes;
    HRESULT result = MFCreateAttributes(&attributes, 2);
    if (FAILED(result)) return result;
    if (FAILED(result = attributes->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE, MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID)) ||
        FAILED(result = attributes->SetString(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_SYMBOLIC_LINK, id.c_str()))) return result;
    return MFCreateDeviceSource(attributes.Get(), source);
}

VideoMode ReadMode(IMFMediaType* type, const GUID& rate, Size size) {
    UINT32 numerator{}, denominator{};
    if (FAILED(MFGetAttributeRatio(type, rate, &numerator, &denominator)) || !numerator || !denominator) return {};
    const UINT32 divisor = std::gcd(numerator, denominator);
    numerator /= divisor;
    denominator /= divisor;
    if (numerator > INT_MAX || denominator > INT_MAX) return {};
    return {size, static_cast<int>(numerator), static_cast<int>(denominator)};
}

HRESULT ReadCaptureModes(IMFSourceReader* reader, std::vector<CaptureMode>& modes) {
    for (DWORD index = 0;; ++index) {
        ComPtr<IMFMediaType> type;
        const HRESULT result = reader->GetNativeMediaType(VideoStream, index, &type);
        if (result == MF_E_NO_MORE_TYPES) return modes.empty() ? MF_E_INVALIDMEDIATYPE : S_OK;
        if (FAILED(result)) return result;

        UINT32 width{}, height{};
        if (FAILED(MFGetAttributeSize(type.Get(), MF_MT_FRAME_SIZE, &width, &height)) ||
            width > MaxDimension || height > MaxDimension) continue;
        const Size size{static_cast<int>(width), static_cast<int>(height)};
        GUID subtype{};
        type->GetGUID(MF_MT_SUBTYPE, &subtype);
        const auto nominal = ReadMode(type.Get(), MF_MT_FRAME_RATE, size);
        if (ValidMode(nominal)) modes.push_back({type, nominal, subtype == MFVideoFormat_NV12});
        VideoMode previous = nominal;
        for (const auto* attr : {&MF_MT_FRAME_RATE_RANGE_MIN, &MF_MT_FRAME_RATE_RANGE_MAX}) {
            const auto edge = ReadMode(type.Get(), *attr, size);
            if (!ValidMode(edge) || edge == nominal || edge == previous) continue;
            ComPtr<IMFMediaType> rateVariant;
            if (SUCCEEDED(MFCreateMediaType(&rateVariant)) &&
                SUCCEEDED(type->CopyAllItems(rateVariant.Get())) &&
                SUCCEEDED(MFSetAttributeRatio(rateVariant.Get(), MF_MT_FRAME_RATE, edge.numerator, edge.denominator))) {
                modes.push_back({std::move(rateVariant), edge, subtype == MFVideoFormat_NV12});
            }
            previous = edge;
        }
    }
}

HRESULT ChooseMode(IMFSourceReader* reader, Profile profile) {
    std::vector<CaptureMode> modes;
    HRESULT lastError = ReadCaptureModes(reader, modes);
    if (FAILED(lastError)) return lastError;
    const auto preferred = ModeOf(profile);
    const bool exact = std::ranges::find(modes, preferred, &CaptureMode::mode) != modes.end();
    const auto score = [&](const CaptureMode& candidate) {
        const auto mode = candidate.mode;
        return std::abs(mode.size.width - preferred.size.width) + std::abs(mode.size.height - preferred.size.height) +
            std::abs(FramesPerSecond(mode) - FramesPerSecond(preferred)) * 25 + (candidate.nativeNv12 ? 0 : 0.1);
    };
    std::stable_sort(modes.begin(), modes.end(), [&](const CaptureMode& left, const CaptureMode& right) {
        return score(left) < score(right);
    });

    ComPtr<IMFSourceReaderEx> advanced;
    reader->QueryInterface(IID_PPV_ARGS(&advanced));
    for (const auto& candidate : modes) {
        const auto mode = candidate.mode;
        if (exact && mode != preferred) continue;
        lastError = advanced ? advanced->SetNativeMediaType(VideoStream, candidate.type.Get(), nullptr) : E_NOINTERFACE;
        if (FAILED(lastError)) lastError = reader->SetCurrentMediaType(VideoStream, nullptr, candidate.type.Get());
        if (FAILED(lastError)) continue;

        // Preserve the driver's exact media type when the source already delivers progressive NV12.
        if (candidate.nativeNv12 &&
            MFGetAttributeUINT32(candidate.type.Get(), MF_MT_INTERLACE_MODE, MFVideoInterlace_Unknown) == MFVideoInterlace_Progressive &&
            SUCCEEDED(reader->SetCurrentMediaType(VideoStream, nullptr, candidate.type.Get()))) return S_OK;

        ComPtr<IMFMediaType> output;
        lastError = MFCreateMediaType(&output);
        if (FAILED(lastError)) return lastError;
        if (FAILED(lastError = output->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video)) ||
            FAILED(lastError = output->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12)) ||
            FAILED(lastError = MFSetAttributeSize(output.Get(), MF_MT_FRAME_SIZE, mode.size.width, mode.size.height)) ||
            FAILED(lastError = MFSetAttributeRatio(output.Get(), MF_MT_FRAME_RATE, mode.numerator, mode.denominator)) ||
            FAILED(lastError = output->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive))) return lastError;

        lastError = reader->SetCurrentMediaType(VideoStream, nullptr, output.Get());
        if (SUCCEEDED(lastError)) return S_OK;
    }
    return lastError;
}

HRESULT FrameShape(IMFSourceReader* reader, Size& size, double& fps) {
    ComPtr<IMFMediaType> type;
    HRESULT result = reader->GetCurrentMediaType(VideoStream, &type);
    if (FAILED(result)) return result;
    UINT32 width{}, height{}, numerator{}, denominator{};
    GUID subtype{};
    if (FAILED(result = type->GetGUID(MF_MT_SUBTYPE, &subtype)) ||
        FAILED(result = MFGetAttributeSize(type.Get(), MF_MT_FRAME_SIZE, &width, &height))) return result;
    if (subtype != MFVideoFormat_NV12 || width > MaxDimension || height > MaxDimension) return MF_E_INVALIDMEDIATYPE;

    size = {static_cast<int>(width), static_cast<int>(height)};
    if (!ValidSize(size)) return MF_E_INVALIDMEDIATYPE;
    fps = 0;
    if (SUCCEEDED(MFGetAttributeRatio(type.Get(), MF_MT_FRAME_RATE, &numerator, &denominator)) && denominator) {
        fps = double(numerator) / denominator;
    }
    return S_OK;
}

HRESULT ReadPixels(IMFSample* sample, Frame& frame) {
    ComPtr<IMFMediaBuffer> buffer;
    HRESULT result = sample->ConvertToContiguousBuffer(&buffer);
    if (FAILED(result)) return result;
    ComPtr<IMF2DBuffer> surface;
    const auto bytes = static_cast<DWORD>(frame.pixels.size());
    if (SUCCEEDED(buffer.As(&surface))) {
        return surface->ContiguousCopyTo(frame.pixels.data(), bytes);
    }

    BYTE* data{};
    DWORD length{};
    result = buffer->Lock(&data, nullptr, &length);
    if (FAILED(result)) return result;
    if (length >= bytes) std::memcpy(frame.pixels.data(), data, bytes);
    buffer->Unlock();
    return length >= bytes ? S_OK : MF_E_BUFFERTOOSMALL;
}

} // namespace

HRESULT EnumerateDevices(std::vector<Device>& devices) {
    ComPtr<IMFAttributes> attributes;
    HRESULT result = MFCreateAttributes(&attributes, 1);
    if (FAILED(result)) return result;
    result = attributes->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE, MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID);
    if (FAILED(result)) return result;
    IMFActivate** list{};
    UINT32 count{};
    result = MFEnumDeviceSources(attributes.Get(), &list, &count);
    if (FAILED(result)) return result;
    std::unique_ptr<IMFActivate*, TaskMemDeleter> memory(list);
    std::vector<ComPtr<IMFActivate>> entries(count);
    for (UINT32 i = 0; i < count; ++i) entries[i].Attach(list[i]);

    devices.clear();
    for (const auto& device : entries) {
        auto name = AttributeString(device.Get(), MF_DEVSOURCE_ATTRIBUTE_FRIENDLY_NAME);
        auto id = AttributeString(device.Get(), MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_SYMBOLIC_LINK);
        if (id.empty() || name.starts_with(L"Fonias Virtual Camera ") || name == L"Fonias Camera" || name == L"Fonias Second PC") continue;
        devices.push_back({name.empty() ? L"Capture device" : std::move(name), std::move(id)});
    }
    return S_OK;
}

HRESULT EnumerateCaptureModes(const std::wstring& id, std::vector<VideoMode>& modes) {
    modes.clear();
    SourceSession session;
    HRESULT result = OpenDevice(id, &session.source);
    if (FAILED(result)) return result;
    result = MFCreateSourceReaderFromMediaSource(session.source.Get(), nullptr, &session.reader);
    if (FAILED(result)) return result;
    std::vector<CaptureMode> native;
    result = ReadCaptureModes(session.reader.Get(), native);
    if (FAILED(result)) return result;
    for (const auto& entry : native) {
        if (std::ranges::find(modes, entry.mode) == modes.end()) modes.push_back(entry.mode);
    }
    std::ranges::sort(modes, [](VideoMode a, VideoMode b) {
        if (a.size.width != b.size.width) return a.size.width > b.size.width;
        if (a.size.height != b.size.height) return a.size.height > b.size.height;
        return FramesPerSecond(a) > FramesPerSecond(b);
    });
    return S_OK;
}

Capture::Capture() : stop_(CreateEventW(nullptr, TRUE, FALSE, nullptr)),
    frameReady_(CreateEventW(nullptr, FALSE, FALSE, nullptr)) {}

Capture::~Capture() {
    Stop();
    if (worker_.joinable()) worker_.join();
    if (stop_) CloseHandle(stop_);
    if (frameReady_) CloseHandle(frameReady_);
}

HRESULT Capture::Start(const std::wstring& id, Profile profile) {
    if (id.empty() || !ValidProfile(profile)) return E_INVALIDARG;
    if (Active()) return HRESULT_FROM_WIN32(ERROR_BUSY);
    if (!stop_ || !frameReady_) return E_OUTOFMEMORY;
    if (worker_.joinable()) worker_.join();
    if (!ResetEvent(stop_)) return HRESULT_FROM_WIN32(GetLastError());
    stopPending_ = false;
    source_ = (uint64_t(GetCurrentProcessId()) << 32) | nextSource.fetch_add(1);
    error_ = S_OK;
    state_ = CaptureState::Opening;
    try {
        worker_ = std::thread(&Capture::Run, this, id, profile);
    } catch (const std::system_error&) {
        state_ = CaptureState::Idle;
        return E_FAIL;
    } catch (const std::bad_alloc&) {
        state_ = CaptureState::Idle;
        return E_OUTOFMEMORY;
    }
    return S_OK;
}

void Capture::Stop() {
    if (!Active()) return;
    stopPending_ = true;
    SetEvent(stop_);
}

bool Capture::Active() const { return state_.load() != CaptureState::Idle; }

CaptureStatus Capture::Status() const {
    const auto state = state_.load();
    return {state != CaptureState::Idle && stopPending_ ? CaptureState::Stopping : state,
        error_, {width_, height_}, fps_};
}

void Capture::Run(std::wstring id, Profile profile) {
    const HRESULT initialized = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(initialized)) {
        error_ = initialized;
        state_ = CaptureState::Idle;
        return;
    }
    {
        VideoWriter writer(source_);
        error_ = writer.Status();
        if (SUCCEEDED(error_)) {
            try {
                while (WaitForSingleObject(stop_, 0) == WAIT_TIMEOUT) {
                    state_ = CaptureState::Opening;
                    const HRESULT result = CaptureDevice(id, profile, writer);
                    writer.Clear();
                    if (result == S_OK || stopPending_) break;
                    error_ = result;
                    state_ = CaptureState::Waiting;
                    if (WaitForSingleObject(stop_, 2500) != WAIT_TIMEOUT) break;
                }
            } catch (const std::bad_alloc&) {
                error_ = E_OUTOFMEMORY;
            }
        }
    }
    CoUninitialize();
    if (stopPending_) error_ = S_OK;
    state_ = CaptureState::Idle;
}

HRESULT Capture::CaptureDevice(const std::wstring& id, Profile profile, VideoWriter& writer) {
    SourceSession session;
    ComPtr<IMFAttributes> attributes;
    HRESULT result = OpenDevice(id, &session.source);
    if (FAILED(result)) return result;

    ComPtr<ReaderCallback> callback;
    callback.Attach(new (std::nothrow) ReaderCallback());
    if (!callback || !callback->ready) return E_OUTOFMEMORY;
    attributes.Reset();
    if (FAILED(result = MFCreateAttributes(&attributes, 4)) ||
        FAILED(result = attributes->SetUnknown(MF_SOURCE_READER_ASYNC_CALLBACK, callback.Get())) ||
        FAILED(result = attributes->SetUINT32(MF_LOW_LATENCY, TRUE)) ||
        FAILED(result = attributes->SetUINT32(MF_SOURCE_READER_ENABLE_ADVANCED_VIDEO_PROCESSING, TRUE)) ||
        FAILED(result = attributes->SetUINT32(MF_SOURCE_READER_DISCONNECT_MEDIASOURCE_ON_SHUTDOWN, TRUE)) ||
        FAILED(result = MFCreateSourceReaderFromMediaSource(session.source.Get(), attributes.Get(), &session.reader)) ||
        FAILED(result = session.reader->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_ALL_STREAMS), FALSE)) ||
        FAILED(result = session.reader->SetStreamSelection(VideoStream, TRUE)) ||
        FAILED(result = ChooseMode(session.reader.Get(), profile))) return result;

    Size size{};
    Frame unmonitored;
    double frameRate{};
    if (FAILED(result = FrameShape(session.reader.Get(), size, frameRate))) return result;
    const HANDLE events[] = {stop_, callback->ready};
    auto lastFrame = GetTickCount64();
    result = session.reader->ReadSample(VideoStream, 0, nullptr, nullptr, nullptr, nullptr);
    if (FAILED(result)) return result;
    while (WaitForSingleObject(stop_, 0) == WAIT_TIMEOUT) {
        const DWORD signaled = WaitForMultipleObjects(2, events, FALSE, 4000);
        if (signaled == WAIT_OBJECT_0) return S_OK;
        if (signaled == WAIT_TIMEOUT) return HRESULT_FROM_WIN32(ERROR_TIMEOUT);
        if (signaled != WAIT_OBJECT_0 + 1) return HRESULT_FROM_WIN32(GetLastError());
        if (FAILED(callback->sampleResult)) return callback->sampleResult;
        if (callback->readerFlags & (MF_SOURCE_READERF_ERROR | MF_SOURCE_READERF_ENDOFSTREAM)) return E_FAIL;
        if (callback->readerFlags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) {
            if (FAILED(result = FrameShape(session.reader.Get(), size, frameRate))) return result;
        }
        auto sample = std::move(callback->frame);
        // Arm just one new read after consuming all callback fields, before copying this sample.
        result = session.reader->ReadSample(VideoStream, 0, nullptr, nullptr, nullptr, nullptr);
        if (FAILED(result)) return result;
        if (!sample) {
            if (GetTickCount64() - lastFrame > 4000) return HRESULT_FROM_WIN32(ERROR_TIMEOUT);
            continue;
        }
        const auto preview = preview_.load();
        Frame& frame = preview ? preview->Begin(size) : unmonitored;
        if (!preview && frame.size != size) {
            frame.size = size;
            frame.pixels.resize(ImageBytes(size, PixelFormat::Nv12));
        }
        if (FAILED(result = ReadPixels(sample.Get(), frame))) return result;
        sample.Reset();
        lastFrame = GetTickCount64();
        width_ = frame.size.width;
        height_ = frame.size.height;
        fps_ = frameRate;
        error_ = S_OK;
        state_ = CaptureState::Live;
        // Preview and virtual-camera clients can now read this frame in parallel.
        if (preview) {
            preview->Publish();
            SetEvent(frameReady_);
        }
        if (FAILED(result = writer.Write(frame))) return result;
    }
    return S_OK;
}

} // namespace fonias
