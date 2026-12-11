#include <streams.h>
#include <ks.h>
#include <ksmedia.h>
#include <wrl/client.h>

#include "video.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <new>
#include <thread>

using Microsoft::WRL::ComPtr;
using namespace fonias;

namespace {

struct Mode { Size size; int fps; };
constexpr Mode Modes[] = {{{1280, 720}, 30}, {{1920, 1080}, 30}, {{1920, 1080}, 60},
    {{1280, 720}, 60}, {{640, 480}, 30}, {{640, 360}, 30}};
constexpr PixelFormat Formats[] = {PixelFormat::Nv12, PixelFormat::Yuy2, PixelFormat::Rgb24};
constexpr GUID Nv12 = {MAKEFOURCC('N', 'V', '1', '2'), 0, 0x0010, {0x80, 0, 0, 0xaa, 0, 0x38, 0x9b, 0x71}};
constexpr int CapabilityCount = std::size(Modes) * std::size(Formats);
constexpr REFERENCE_TIME TicksPerSecond = 10'000'000;

const GUID& Subtype(PixelFormat format) {
    if (format == PixelFormat::Nv12) return Nv12;
    if (format == PixelFormat::Yuy2) return MEDIASUBTYPE_YUY2;
    return MEDIASUBTYPE_RGB24;
}

HRESULT MediaTypeAt(int index, CMediaType& type) {
    if (index < 0) return E_INVALIDARG;
    if (index >= CapabilityCount) return VFW_S_NO_MORE_ITEMS;
    const auto [size, fps] = Modes[index % std::size(Modes)];
    const auto format = Formats[index / std::size(Modes)];
    auto* info = reinterpret_cast<VIDEOINFOHEADER*>(type.AllocFormatBuffer(sizeof(VIDEOINFOHEADER)));
    if (!info) return E_OUTOFMEMORY;
    *info = {};
    const auto bytes = ImageBytes(size, format);
    info->AvgTimePerFrame = TicksPerSecond / fps;
    info->dwBitRate = bytes * fps * 8;
    auto& bitmap = info->bmiHeader;
    bitmap.biSize = sizeof(BITMAPINFOHEADER);
    bitmap.biWidth = size.width;
    bitmap.biHeight = size.height;
    bitmap.biPlanes = 1;
    bitmap.biBitCount = format == PixelFormat::Nv12 ? 12 : (format == PixelFormat::Yuy2 ? 16 : 24);
    bitmap.biCompression = format == PixelFormat::Rgb24 ? BI_RGB : Subtype(format).Data1;
    bitmap.biSizeImage = bytes;
    type.SetType(&MEDIATYPE_Video);
    type.SetSubtype(&Subtype(format));
    type.SetFormatType(&FORMAT_VideoInfo);
    type.SetSampleSize(bytes);
    type.SetTemporalCompression(FALSE);
    return S_OK;
}

class CameraPin final : public CSourceStream, public IAMStreamConfig, public IKsPropertySet {
public:
    CameraPin(HRESULT* result, CSource* parent, Channel channel)
        : CSourceStream(L"Fonias video", result, parent, L"Capture"), reader_(channel) {}

    DECLARE_IUNKNOWN;

    STDMETHODIMP NonDelegatingQueryInterface(REFIID id, void** result) override {
        if (id == IID_IAMStreamConfig) return GetInterface(static_cast<IAMStreamConfig*>(this), result);
        if (id == IID_IKsPropertySet) return GetInterface(static_cast<IKsPropertySet*>(this), result);
        return CSourceStream::NonDelegatingQueryInterface(id, result);
    }

    HRESULT GetMediaType(int position, CMediaType* type) override {
        CAutoLock lock(m_pFilter->pStateLock());
        if (!requested_.IsValid()) return MediaTypeAt(position, *type);
        if (position < 0) return E_INVALIDARG;
        return position == 0 ? type->Set(requested_) : VFW_S_NO_MORE_ITEMS;
    }

    HRESULT CheckMediaType(const CMediaType* type) override {
        if (*type->Type() != MEDIATYPE_Video || *type->FormatType() != FORMAT_VideoInfo ||
            type->FormatLength() < sizeof(VIDEOINFOHEADER) || !type->Format()) return VFW_E_TYPE_NOT_ACCEPTED;
        const auto& info = *reinterpret_cast<const VIDEOINFOHEADER*>(type->Format());
        for (const auto format : Formats) {
            if (*type->Subtype() != Subtype(format)) continue;
            for (const auto& [size, fps] : Modes) {
                if (size.width != info.bmiHeader.biWidth || size.height != info.bmiHeader.biHeight) continue;
                const auto interval = TicksPerSecond / fps;
                const auto compression = format == PixelFormat::Rgb24 ? BI_RGB : Subtype(format).Data1;
                if (info.AvgTimePerFrame >= interval - 1 && info.AvgTimePerFrame <= interval + 1 &&
                    info.bmiHeader.biCompression == compression) return S_OK;
            }
        }
        return VFW_E_TYPE_NOT_ACCEPTED;
    }

    STDMETHODIMP SetFormat(AM_MEDIA_TYPE* type) override {
        FILTER_STATE state{};
        m_pFilter->GetState(0, &state);
        if (state != State_Stopped) return VFW_E_NOT_STOPPED;

        CMediaType proposed;
        if (type) {
            const HRESULT result = proposed.Set(*type);
            if (FAILED(result)) return result;
            if (CheckMediaType(&proposed) != S_OK) return VFW_E_INVALIDMEDIATYPE;
        } else if (IsConnected()) {
            const HRESULT result = MediaTypeAt(0, proposed);
            if (FAILED(result)) return result;
        }

        CMediaType previous;
        {
            CAutoLock lock(m_pFilter->pStateLock());
            const HRESULT result = previous.Set(requested_);
            if (FAILED(result)) return result;
            const HRESULT update = requested_.Set(proposed);
            if (FAILED(update)) return update;
            if (!IsConnected() || m_mt == proposed) return S_OK;
        }

        ComPtr<IFilterGraph2> graph;
        auto* filterGraph = m_pFilter->GetFilterGraph();
        HRESULT result = filterGraph ? filterGraph->QueryInterface(IID_PPV_ARGS(&graph)) : VFW_E_NOT_IN_GRAPH;
        if (SUCCEEDED(result)) result = graph->ReconnectEx(this, &proposed);
        if (FAILED(result)) {
            CAutoLock lock(m_pFilter->pStateLock());
            requested_.Set(previous);
        }
        return result;
    }

    STDMETHODIMP GetFormat(AM_MEDIA_TYPE** type) override {
        if (!type) return E_POINTER;
        *type = nullptr;
        CAutoLock lock(m_pFilter->pStateLock());
        CMediaType preferred;
        if (!IsConnected()) {
            const HRESULT result = GetMediaType(0, &preferred);
            if (FAILED(result)) return result;
        }
        *type = CreateMediaType(IsConnected() ? &m_mt : &preferred);
        return *type ? S_OK : E_OUTOFMEMORY;
    }

    STDMETHODIMP GetNumberOfCapabilities(int* count, int* size) override {
        if (!count || !size) return E_POINTER;
        *count = CapabilityCount;
        *size = sizeof(VIDEO_STREAM_CONFIG_CAPS);
        return S_OK;
    }

    STDMETHODIMP GetStreamCaps(int index, AM_MEDIA_TYPE** type, BYTE* caps) override {
        if (!type || !caps) return E_POINTER;
        *type = nullptr;
        CMediaType mediaType;
        const HRESULT result = MediaTypeAt(index, mediaType);
        if (result == VFW_S_NO_MORE_ITEMS) return S_FALSE;
        if (FAILED(result)) return result;
        const auto [size, fps] = Modes[index % std::size(Modes)];
        const auto* info = reinterpret_cast<const VIDEOINFOHEADER*>(mediaType.Format());
        VIDEO_STREAM_CONFIG_CAPS data{};
        data.guid = FORMAT_VideoInfo;
        data.InputSize = data.MinCroppingSize = data.MaxCroppingSize =
            data.MinOutputSize = data.MaxOutputSize = {size.width, size.height};
        data.MinFrameInterval = data.MaxFrameInterval = TicksPerSecond / fps;
        data.MinBitsPerSecond = data.MaxBitsPerSecond = info->dwBitRate;
        std::memcpy(caps, &data, sizeof(data));
        *type = CreateMediaType(&mediaType);
        return *type ? S_OK : E_OUTOFMEMORY;
    }

    STDMETHODIMP Set(REFGUID, DWORD, LPVOID, DWORD, LPVOID, DWORD) override { return E_NOTIMPL; }

    STDMETHODIMP Get(REFGUID set, DWORD id, LPVOID, DWORD, LPVOID data, DWORD size, DWORD* used) override {
        if (set != AMPROPSETID_Pin) return E_PROP_SET_UNSUPPORTED;
        if (id != AMPROPERTY_PIN_CATEGORY) return E_PROP_ID_UNSUPPORTED;
        if (used) *used = sizeof(GUID);
        if (!data) return used ? S_OK : E_POINTER;
        if (size < sizeof(GUID)) return HRESULT_FROM_WIN32(ERROR_MORE_DATA);
        std::memcpy(data, &PIN_CATEGORY_CAPTURE, sizeof(GUID));
        return S_OK;
    }

    STDMETHODIMP QuerySupported(REFGUID set, DWORD id, DWORD* support) override {
        if (set != AMPROPSETID_Pin) return E_PROP_SET_UNSUPPORTED;
        if (id != AMPROPERTY_PIN_CATEGORY) return E_PROP_ID_UNSUPPORTED;
        if (support) *support = KSPROPERTY_SUPPORT_GET;
        return S_OK;
    }

private:
    HRESULT DecideBufferSize(IMemAllocator* allocator, ALLOCATOR_PROPERTIES* requested) override {
        const auto& info = *reinterpret_cast<const VIDEOINFOHEADER*>(m_mt.Format());
        size_ = {info.bmiHeader.biWidth, info.bmiHeader.biHeight};
        interval_ = info.AvgTimePerFrame;
        format_ = PixelFormat::Nv12;
        if (*m_mt.Subtype() == MEDIASUBTYPE_YUY2) format_ = PixelFormat::Yuy2;
        if (*m_mt.Subtype() == MEDIASUBTYPE_RGB24) format_ = PixelFormat::Rgb24;
        bytes_ = ImageBytes(size_, format_);
        requested->cBuffers = std::max(requested->cBuffers, 2L);
        requested->cbBuffer = std::max(requested->cbBuffer, static_cast<LONG>(bytes_));
        requested->cbAlign = std::max(requested->cbAlign, 1L);
        ALLOCATOR_PROPERTIES actual{};
        const HRESULT result = allocator->SetProperties(requested, &actual);
        if (FAILED(result)) return result;
        return actual.cbBuffer >= bytes_ ? S_OK : E_FAIL;
    }

    HRESULT OnThreadCreate() override {
        nextTime_ = 0;
        nextDelivery_ = Clock::now();
        return S_OK;
    }

    HRESULT OnThreadDestroy() override {
        reader_.Close();
        return S_OK;
    }

    HRESULT FillBuffer(IMediaSample* sample) override {
        using TickDuration = std::chrono::duration<REFERENCE_TIME, std::ratio<1, TicksPerSecond>>;
        const TickDuration interval(interval_);
        const auto now = Clock::now();
        const bool late = now > nextDelivery_ + interval;
        if (late) {
            nextTime_ += std::chrono::duration_cast<TickDuration>(now - nextDelivery_).count();
            nextDelivery_ = now;
        }
        std::this_thread::sleep_until(nextDelivery_);
        nextDelivery_ += interval;

        BYTE* destination{};
        const HRESULT result = sample->GetPointer(&destination);
        if (FAILED(result)) return result;
        if (sample->GetSize() < bytes_) return E_FAIL;

        try {
            if (!reader_.Read(frame_)) frame_ = {};
            if (format_ == PixelFormat::Nv12) {
                ScaleNv12(frame_, size_, destination);
            } else {
                nv12_.resize(ImageBytes(size_, PixelFormat::Nv12));
                ScaleNv12(frame_, size_, nv12_.data());
                ConvertNv12(nv12_.data(), size_, format_, destination);
            }
        } catch (const std::bad_alloc&) {
            return E_OUTOFMEMORY;
        }

        REFERENCE_TIME start = nextTime_;
        nextTime_ += interval_;
        sample->SetTime(&start, &nextTime_);
        sample->SetSyncPoint(TRUE);
        sample->SetDiscontinuity(start == 0 || late);
        return sample->SetActualDataLength(bytes_);
    }

    using Clock = std::chrono::steady_clock;
    VideoReader reader_;
    Frame frame_;
    CMediaType requested_;
    std::vector<BYTE> nv12_;
    Size size_{};
    PixelFormat format_{};
    int bytes_{};
    REFERENCE_TIME interval_{};
    REFERENCE_TIME nextTime_{};
    Clock::time_point nextDelivery_{};
};

class CameraFilter final : public CSource, public IAMFilterMiscFlags {
public:
    CameraFilter(IUnknown* outer, HRESULT* result, Channel channel, const GUID& id)
        : CSource(L"Fonias virtual camera", outer, id, result) {
        if (!new (std::nothrow) CameraPin(result, this, channel)) *result = E_OUTOFMEMORY;
    }

    DECLARE_IUNKNOWN;

    STDMETHODIMP NonDelegatingQueryInterface(REFIID id, void** result) override {
        if (id == IID_IAMFilterMiscFlags) return GetInterface(static_cast<IAMFilterMiscFlags*>(this), result);
        return CSource::NonDelegatingQueryInterface(id, result);
    }

    STDMETHODIMP_(ULONG) GetMiscFlags() override { return AM_FILTER_MISC_FLAGS_IS_SOURCE; }
};

CUnknown* WINAPI CreateCamera(IUnknown* outer, HRESULT* result) {
    return new (std::nothrow) CameraFilter(outer, result, Channel::Camera, CameraId);
}

CUnknown* WINAPI CreateSecondPc(IUnknown* outer, HRESULT* result) {
    return new (std::nothrow) CameraFilter(outer, result, Channel::SecondPc, SecondPcId);
}

HRESULT UpdateCategory(bool add) {
    ComPtr<IFilterMapper2> mapper;
    const HRESULT initialized = CoCreateInstance(CLSID_FilterMapper2, nullptr, CLSCTX_INPROC_SERVER,
        IID_PPV_ARGS(&mapper));
    if (FAILED(initialized)) return initialized;

    const REGPINTYPES types[] = {{&MEDIATYPE_Video, &Nv12}, {&MEDIATYPE_Video, &MEDIASUBTYPE_YUY2},
        {&MEDIATYPE_Video, &MEDIASUBTYPE_RGB24}};
    const REGFILTERPINS2 pin{REG_PINFLAG_B_OUTPUT, 1, static_cast<UINT>(std::size(types)), types,
        0, nullptr, &PIN_CATEGORY_CAPTURE};
    REGFILTER2 filter{};
    filter.dwVersion = 2;
    filter.dwMerit = MERIT_DO_NOT_USE;
    filter.cPins2 = 1;
    filter.rgPins2 = &pin;

    HRESULT result = S_OK;
    for (const auto id : {&CameraId, &SecondPcId}) {
        const auto name = id == &CameraId ? CameraName : SecondPcName;
        HRESULT entry = add ? mapper->RegisterFilter(*id, name, nullptr, &CLSID_VideoInputDeviceCategory, nullptr, &filter)
            : mapper->UnregisterFilter(&CLSID_VideoInputDeviceCategory, nullptr, *id);
        if (!add && entry == HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND)) entry = S_OK;
        if (FAILED(entry) && SUCCEEDED(result)) result = entry;
    }
    return result;
}

} // namespace

CFactoryTemplate g_Templates[] = {
    {CameraName, &CameraId, CreateCamera, nullptr, nullptr},
    {SecondPcName, &SecondPcId, CreateSecondPc, nullptr, nullptr},
};
int g_cTemplates = static_cast<int>(std::size(g_Templates));

extern "C" BOOL WINAPI _DllEntryPoint(HINSTANCE instance, ULONG reason, LPVOID reserved);

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved) {
    return _DllEntryPoint(instance, reason, reserved);
}

STDAPI DllRegisterServer() {
    const HRESULT initialized = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (FAILED(initialized) && initialized != RPC_E_CHANGED_MODE) return initialized;
    HRESULT result = AMovieDllRegisterServer2(TRUE);
    if (SUCCEEDED(result)) result = UpdateCategory(true);
    if (FAILED(result)) {
        UpdateCategory(false);
        AMovieDllRegisterServer2(FALSE);
    }
    if (SUCCEEDED(initialized)) CoUninitialize();
    return result;
}

STDAPI DllUnregisterServer() {
    const HRESULT initialized = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (FAILED(initialized) && initialized != RPC_E_CHANGED_MODE) return initialized;
    const HRESULT category = UpdateCategory(false);
    const HRESULT classes = AMovieDllRegisterServer2(FALSE);
    if (SUCCEEDED(initialized)) CoUninitialize();
    return FAILED(category) ? category : classes;
}
