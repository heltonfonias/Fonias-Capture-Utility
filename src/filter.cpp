#include <streams.h>
#include <ks.h>
#include <ksmedia.h>
#include <wrl/client.h>

#include "cameras.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <new>
#include <thread>

using Microsoft::WRL::ComPtr;
using namespace fonias;

namespace {

constexpr GUID Nv12 = {MAKEFOURCC('N', 'V', '1', '2'), 0, 0x0010, {0x80, 0, 0, 0xaa, 0, 0x38, 0x9b, 0x71}};
constexpr REFERENCE_TIME TicksPerSecond = 10'000'000;
HINSTANCE moduleInstance{};

const GUID& Subtype(PixelFormat format) {
    if (format == PixelFormat::Nv12) return Nv12;
    if (format == PixelFormat::Yuy2) return MEDIASUBTYPE_YUY2;
    return MEDIASUBTYPE_RGB24;
}

std::vector<Profile> CameraProfiles(Channel channel, Profile preferred) {
    std::vector<VideoMode> timings{ModeOf(preferred)};
    const auto add = [&](VideoMode mode) {
        if (std::ranges::find(timings, mode) == timings.end()) timings.push_back(mode);
    };
    for (const auto mode : ReadModes(channel)) add(mode);
    // Clients can still request smaller standard webcam modes for conferencing.
    for (const auto size : Resolutions) {
        for (const int fps : FrameRates) add({size, fps, 1});
    }
    std::vector<Profile> profiles;
    for (unsigned i = 0; i < std::size(Formats); ++i) {
        const auto format = Formats[(static_cast<unsigned>(preferred.format) + i) % std::size(Formats)];
        for (const auto mode : timings) profiles.push_back({mode.size, mode.numerator, format, mode.denominator});
    }
    return profiles;
}

HRESULT CreateType(Profile profile, CMediaType& type) {
    const auto [size, fps, format, denominator] = profile;
    auto* info = reinterpret_cast<VIDEOINFOHEADER*>(type.AllocFormatBuffer(sizeof(VIDEOINFOHEADER)));
    if (!info) return E_OUTOFMEMORY;
    *info = {};
    const auto bytes = ImageBytes(size, format);
    info->AvgTimePerFrame = TicksPerSecond * denominator / fps;
    info->dwBitRate = static_cast<DWORD>(std::min<uint64_t>(uint64_t(bytes) * fps * 8 / denominator, MAXDWORD));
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
        : CSourceStream(L"Fonias video", result, parent, L"Capture"), reader_(channel), preferred_(ReadProfile(channel)),
          profiles_(CameraProfiles(channel, preferred_)) {}

    DECLARE_IUNKNOWN;

    STDMETHODIMP NonDelegatingQueryInterface(REFIID id, void** result) override {
        if (id == IID_IAMStreamConfig) return GetInterface(static_cast<IAMStreamConfig*>(this), result);
        if (id == IID_IKsPropertySet) return GetInterface(static_cast<IKsPropertySet*>(this), result);
        return CSourceStream::NonDelegatingQueryInterface(id, result);
    }

    HRESULT GetMediaType(int position, CMediaType* type) override {
        CAutoLock lock(m_pFilter->pStateLock());
        if (position < 0) return E_INVALIDARG;
        if (requested_.IsValid()) return position == 0 ? type->Set(requested_) : VFW_S_NO_MORE_ITEMS;
        if (static_cast<size_t>(position) >= profiles_.size()) return VFW_S_NO_MORE_ITEMS;
        return CreateType(profiles_[position], *type);
    }

    HRESULT CheckMediaType(const CMediaType* type) override {
        if (*type->Type() != MEDIATYPE_Video || *type->FormatType() != FORMAT_VideoInfo ||
            type->FormatLength() < sizeof(VIDEOINFOHEADER) || !type->Format()) return VFW_E_TYPE_NOT_ACCEPTED;
        const auto& info = *reinterpret_cast<const VIDEOINFOHEADER*>(type->Format());
        const Size size{info.bmiHeader.biWidth, info.bmiHeader.biHeight};
        if (!ValidSize(size)) return VFW_E_TYPE_NOT_ACCEPTED;
        for (const auto& [supported, fps, format, denominator] : profiles_) {
            if (supported != size) continue;
            if (*type->Subtype() != Subtype(format)) continue;
            const auto interval = TicksPerSecond * denominator / fps;
            const auto compression = format == PixelFormat::Rgb24 ? BI_RGB : Subtype(format).Data1;
            if (info.AvgTimePerFrame >= interval - 1 && info.AvgTimePerFrame <= interval + 1 &&
                info.bmiHeader.biCompression == compression) return S_OK;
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
            const HRESULT result = CreateType(preferred_, proposed);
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
        *count = static_cast<int>(profiles_.size());
        *size = sizeof(VIDEO_STREAM_CONFIG_CAPS);
        return S_OK;
    }

    STDMETHODIMP GetStreamCaps(int index, AM_MEDIA_TYPE** type, BYTE* caps) override {
        if (!type || !caps) return E_POINTER;
        *type = nullptr;
        if (index < 0) return E_INVALIDARG;
        if (static_cast<size_t>(index) >= profiles_.size()) return S_FALSE;
        CMediaType mediaType;
        const auto profile = profiles_[index];
        const HRESULT result = CreateType(profile, mediaType);
        if (FAILED(result)) return result;
        const auto size = profile.size;
        const auto* info = reinterpret_cast<const VIDEOINFOHEADER*>(mediaType.Format());
        VIDEO_STREAM_CONFIG_CAPS data{};
        data.guid = FORMAT_VideoInfo;
        data.InputSize = data.MinCroppingSize = data.MaxCroppingSize =
            data.MinOutputSize = data.MaxOutputSize = {size.width, size.height};
        data.MinFrameInterval = data.MaxFrameInterval = FrameInterval(ModeOf(profile));
        data.MinBitsPerSecond = data.MaxBitsPerSecond = static_cast<LONG>(std::min(info->dwBitRate, DWORD(LONG_MAX)));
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
    const Profile preferred_;
    const std::vector<Profile> profiles_;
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
        : CSource(CameraNames[channel], outer, id, result) {
        try {
            if (!new (std::nothrow) CameraPin(result, this, channel)) *result = E_OUTOFMEMORY;
        } catch (const std::bad_alloc&) {
            *result = E_OUTOFMEMORY;
        }
    }

    DECLARE_IUNKNOWN;

    STDMETHODIMP NonDelegatingQueryInterface(REFIID id, void** result) override {
        if (id == IID_IAMFilterMiscFlags) return GetInterface(static_cast<IAMFilterMiscFlags*>(this), result);
        return CSource::NonDelegatingQueryInterface(id, result);
    }

    STDMETHODIMP_(ULONG) GetMiscFlags() override { return AM_FILTER_MISC_FLAGS_IS_SOURCE; }
};

template<Channel channel>
CUnknown* WINAPI CreateCamera(IUnknown* outer, HRESULT* result) {
    return new (std::nothrow) CameraFilter(outer, result, channel, CameraIds[channel]);
}

HRESULT RegisterCategory(IFilterMapper2* mapper, Channel channel, const wchar_t* name) {
    const REGPINTYPES types[] = {{&MEDIATYPE_Video, &Nv12}, {&MEDIATYPE_Video, &MEDIASUBTYPE_YUY2},
        {&MEDIATYPE_Video, &MEDIASUBTYPE_RGB24}};
    const REGFILTERPINS2 pin{REG_PINFLAG_B_OUTPUT, 1, static_cast<UINT>(std::size(types)), types,
        0, nullptr, &PIN_CATEGORY_CAPTURE};
    REGFILTER2 filter{};
    filter.dwVersion = 2;
    filter.dwMerit = MERIT_DO_NOT_USE;
    filter.cPins2 = 1;
    filter.rgPins2 = &pin;

    return mapper->RegisterFilter(CameraIds[channel], name, nullptr, &VideoInputCategory, nullptr, &filter);
}

HRESULT RegisterClass(Channel channel, const wchar_t* module, const wchar_t* name) {
    const auto path = CameraClassPath(channel);
    const auto inproc = path + L"\\InprocServer32";
    const auto set = [](const std::wstring& key, const wchar_t* name, const wchar_t* value) {
        return RegSetKeyValueW(HKEY_LOCAL_MACHINE, key.c_str(), name, REG_SZ, value,
            static_cast<DWORD>((wcslen(value) + 1) * sizeof(wchar_t)));
    };
    LONG result = set(path, nullptr, name);
    if (result == ERROR_SUCCESS) result = set(inproc, nullptr, module);
    if (result == ERROR_SUCCESS) result = set(inproc, L"ThreadingModel", L"Both");
    return HRESULT_FROM_WIN32(result);
}

HRESULT UnregisterCamera(IFilterMapper2* mapper, Channel channel) {
    const auto category = mapper->UnregisterFilter(&VideoInputCategory, nullptr, CameraIds[channel]);
    if (FAILED(category) && category != HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND) &&
        category != HRESULT_FROM_WIN32(ERROR_PATH_NOT_FOUND)) return category;
    const auto removed = RegDeleteTreeW(HKEY_LOCAL_MACHINE, CameraClassPath(channel).c_str());
    return removed == ERROR_FILE_NOT_FOUND || removed == ERROR_PATH_NOT_FOUND ? S_OK : HRESULT_FROM_WIN32(removed);
}

HRESULT OpenMapper(ComPtr<IFilterMapper2>& mapper) {
    return CoCreateInstance(CLSID_FilterMapper2, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&mapper));
}

} // namespace

CFactoryTemplate g_Templates[] = {
#define FONIAS_CAMERA(i) {CameraNames[i], &CameraIds[i], CreateCamera<i>, nullptr, nullptr}
    FONIAS_CAMERA(0), FONIAS_CAMERA(1), FONIAS_CAMERA(2), FONIAS_CAMERA(3),
    FONIAS_CAMERA(4), FONIAS_CAMERA(5), FONIAS_CAMERA(6), FONIAS_CAMERA(7),
    FONIAS_CAMERA(8), FONIAS_CAMERA(9), FONIAS_CAMERA(10), FONIAS_CAMERA(11),
    FONIAS_CAMERA(12), FONIAS_CAMERA(13), FONIAS_CAMERA(14), FONIAS_CAMERA(15),
#undef FONIAS_CAMERA
};
static_assert(std::size(g_Templates) == MaxCameraCount);
int g_cTemplates = static_cast<int>(std::size(g_Templates));

extern "C" BOOL WINAPI _DllEntryPoint(HINSTANCE instance, ULONG reason, LPVOID reserved);

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved) {
    if (reason == DLL_PROCESS_ATTACH) moduleInstance = instance;
    return _DllEntryPoint(instance, reason, reserved);
}

STDAPI FoniasRegisterCameras(DWORD count) {
    if (count < DefaultCameraCount || count > MaxCameraCount) return E_INVALIDARG;
    const HRESULT initialized = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (FAILED(initialized) && initialized != RPC_E_CHANGED_MODE) return initialized;
    HRESULT result = S_OK;
    try {
        ComPtr<IFilterMapper2> mapper;
        result = OpenMapper(mapper);
        wchar_t module[MAX_PATH];
        const auto length = GetModuleFileNameW(moduleInstance, module, ARRAYSIZE(module));
        if (!length || length == ARRAYSIZE(module)) result = HRESULT_FROM_WIN32(GetLastError());
        const auto installed = RegisteredCameraSlots();
        auto requested = installed;
        if (InstalledProtocol() < CameraProtocol) {
            for (Channel channel = 0; channel < count; ++channel) requested.set(channel);
        }
        for (Channel channel = 0; SUCCEEDED(result) && channel < MaxCameraCount; ++channel) {
            if (!requested[channel]) continue;
            const auto name = ReadCameraName(channel);
            result = RegisterClass(channel, module, name.c_str());
            if (SUCCEEDED(result)) result = RegisterCategory(mapper.Get(), channel, name.c_str());
            if (FAILED(result)) {
                for (Channel added = 0; added <= channel; ++added) {
                    if (requested[added] && !installed[added]) UnregisterCamera(mapper.Get(), added);
                }
            }
        }
        if (SUCCEEDED(result)) {
            result = HRESULT_FROM_WIN32(RegSetKeyValueW(HKEY_LOCAL_MACHINE, SettingsKey, L"CameraProtocol", REG_DWORD,
                &CameraProtocol, sizeof(CameraProtocol)));
        }
    } catch (const std::bad_alloc&) {
        result = E_OUTOFMEMORY;
    }
    if (SUCCEEDED(initialized)) CoUninitialize();
    return result;
}

STDAPI DllRegisterServer() {
    return FoniasRegisterCameras(DefaultCameraCount);
}

STDAPI FoniasRenameCamera(DWORD channel, const wchar_t* text) {
    const auto installed = RegisteredCameraSlots();
    if (!text || channel >= MaxCameraCount || !installed[channel] || !ValidCameraName(text)) return E_INVALIDARG;
    const HRESULT initialized = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (FAILED(initialized) && initialized != RPC_E_CHANGED_MODE) return initialized;
    HRESULT result = S_OK;
    try {
        for (Channel i = 0; i < MaxCameraCount; ++i) {
            if (installed[i] && i != channel &&
                CompareStringOrdinal(ReadCameraName(i).c_str(), -1, text, -1, TRUE) == CSTR_EQUAL) {
                result = HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS);
                break;
            }
        }
        if (SUCCEEDED(result)) {
            ComPtr<IFilterMapper2> mapper;
            result = OpenMapper(mapper);
            wchar_t module[MAX_PATH];
            const auto length = GetModuleFileNameW(moduleInstance, module, ARRAYSIZE(module));
            if (!length || length == ARRAYSIZE(module)) result = HRESULT_FROM_WIN32(GetLastError());
            if (SUCCEEDED(result)) {
                const auto previous = ReadCameraName(channel);
                result = RegisterClass(channel, module, text);
                if (SUCCEEDED(result)) {
                    result = RegisterCategory(mapper.Get(), channel, text);
                    if (FAILED(result)) RegisterClass(channel, module, previous.c_str());
                }
                if (SUCCEEDED(result)) {
                    HKEY key{};
                    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, CameraCategoryPath(channel).c_str(), 0, KEY_QUERY_VALUE, &key) == ERROR_SUCCESS) {
                        result = HRESULT_FROM_WIN32(RegFlushKey(key));
                        RegCloseKey(key);
                    }
                }
            }
        }
    } catch (const std::bad_alloc&) {
        result = E_OUTOFMEMORY;
    }
    if (SUCCEEDED(initialized)) CoUninitialize();
    return result;
}

STDAPI FoniasChangeCamera(DWORD channel, BOOL add) {
    if (channel >= MaxCameraCount || InstalledProtocol() != CameraProtocol) return E_INVALIDARG;
    const auto installed = RegisteredCameraSlots();
    if (installed[channel] == (add != FALSE)) return HRESULT_FROM_WIN32(add ? ERROR_ALREADY_EXISTS : ERROR_NOT_FOUND);
    if (!add && installed.count() <= 1) return HRESULT_FROM_WIN32(ERROR_INVALID_STATE);
    const HRESULT initialized = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (FAILED(initialized) && initialized != RPC_E_CHANGED_MODE) return initialized;
    HRESULT result = S_OK;
    try {
        ComPtr<IFilterMapper2> mapper;
        result = OpenMapper(mapper);
        if (SUCCEEDED(result) && add) {
            wchar_t module[MAX_PATH];
            const auto length = GetModuleFileNameW(moduleInstance, module, ARRAYSIZE(module));
            if (!length || length == ARRAYSIZE(module)) result = HRESULT_FROM_WIN32(GetLastError());
            std::vector<std::wstring> names;
            for (Channel i = 0; i < MaxCameraCount; ++i) {
                if (installed[i]) names.push_back(ReadCameraName(i));
            }
            std::wstring name = CameraNames[channel];
            for (unsigned suffix = 2; std::ranges::any_of(names, [&](const auto& used) {
                return CompareStringOrdinal(used.c_str(), -1, name.c_str(), -1, TRUE) == CSTR_EQUAL;
            }); ++suffix) {
                name = std::wstring(CameraNames[channel]) + L" (" + std::to_wstring(suffix) + L")";
            }
            if (SUCCEEDED(result)) result = RenewCameraSettings(channel);
            if (SUCCEEDED(result)) result = RegisterClass(channel, module, name.c_str());
            if (SUCCEEDED(result)) result = RegisterCategory(mapper.Get(), channel, name.c_str());
            if (FAILED(result)) UnregisterCamera(mapper.Get(), channel);
        } else if (SUCCEEDED(result)) {
            const auto previous = ReadCameraName(channel);
            result = UnregisterCamera(mapper.Get(), channel);
            if (FAILED(result)) RegisterCategory(mapper.Get(), channel, previous.c_str());
        }
        if (SUCCEEDED(result)) RegFlushKey(HKEY_LOCAL_MACHINE);
    } catch (const std::bad_alloc&) {
        result = E_OUTOFMEMORY;
    }
    if (SUCCEEDED(initialized)) CoUninitialize();
    return result;
}

STDAPI DllUnregisterServer() {
    const HRESULT initialized = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (FAILED(initialized) && initialized != RPC_E_CHANGED_MODE) return initialized;
    HRESULT result = S_OK;
    try {
        ComPtr<IFilterMapper2> mapper;
        result = OpenMapper(mapper);
        if (SUCCEEDED(result)) {
            for (Channel channel = 0; channel < MaxCameraCount; ++channel) {
                const HRESULT removed = UnregisterCamera(mapper.Get(), channel);
                if (FAILED(removed) && SUCCEEDED(result)) result = removed;
            }
            if (SUCCEEDED(result)) RegDeleteKeyValueW(HKEY_LOCAL_MACHINE, SettingsKey, L"CameraProtocol");
        }
    } catch (const std::bad_alloc&) {
        result = E_OUTOFMEMORY;
    }
    if (SUCCEEDED(initialized)) CoUninitialize();
    return result;
}
