#include "audio.h"

#include <audioclient.h>
#include <mmdeviceapi.h>
#include <functiondiscoverykeys_devpkey.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstring>
#include <memory>
#include <system_error>

using Microsoft::WRL::ComPtr;

namespace fonias {
namespace {

HRESULT OpenEnumerator(IMMDeviceEnumerator** devices) {
    return CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(devices));
}

std::wstring EndpointId(IMMDevice* device) {
    LPWSTR id{};
    if (FAILED(device->GetId(&id))) return {};
    std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> memory(id, CoTaskMemFree);
    return id;
}

struct Event {
    HANDLE handle = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    ~Event() { if (handle) CloseHandle(handle); }
};

HRESULT CopyPacket(IAudioRenderClient* render, const BYTE* data, UINT32 frames, WORD frameBytes, DWORD flags) {
    BYTE* destination{};
    const HRESULT result = render->GetBuffer(frames, &destination);
    if (FAILED(result)) return result;
    const DWORD silent = flags & AUDCLNT_BUFFERFLAGS_SILENT;
    if (!silent) std::memcpy(destination, data, size_t(frames) * frameBytes);
    return render->ReleaseBuffer(frames, silent);
}

}

std::vector<Device> AudioInputs() {
    ComPtr<IMMDeviceEnumerator> devices;
    ComPtr<IMMDeviceCollection> collection;
    UINT count{};
    if (FAILED(OpenEnumerator(&devices)) ||
        FAILED(devices->EnumAudioEndpoints(eCapture, DEVICE_STATE_ACTIVE, &collection)) ||
        FAILED(collection->GetCount(&count))) return {};
    std::vector<Device> result;
    for (UINT i = 0; i < count; ++i) {
        ComPtr<IMMDevice> device;
        ComPtr<IPropertyStore> properties;
        if (FAILED(collection->Item(i, &device)) || FAILED(device->OpenPropertyStore(STGM_READ, &properties))) continue;
        const auto id = EndpointId(device.Get());
        if (id.empty()) continue;
        PROPVARIANT name{};
        if (SUCCEEDED(properties->GetValue(PKEY_Device_FriendlyName, &name)) && name.vt == VT_LPWSTR) {
            result.push_back({name.pwszVal, id});
        }
        PropVariantClear(&name);
    }
    return result;
}

std::wstring MatchedAudioInput(const std::vector<Device>& inputs, const std::wstring& videoName) {
    if (videoName.empty()) return {};
    const auto suffix = L"(" + videoName + L")";
    std::wstring match;
    for (const auto& device : inputs) {
        if (_wcsicmp(device.name.c_str(), videoName.c_str()) != 0 &&
            (device.name.size() < suffix.size() ||
             _wcsicmp(device.name.c_str() + device.name.size() - suffix.size(), suffix.c_str()) != 0)) continue;
        if (!match.empty()) return {};
        match = device.id;
    }
    return match;
}

AudioMonitor::AudioMonitor() : stop_(CreateEventW(nullptr, TRUE, FALSE, nullptr)) {}

AudioMonitor::~AudioMonitor() {
    Stop();
    if (stop_) CloseHandle(stop_);
}

void AudioMonitor::Stop() {
    if (worker_.joinable()) {
        SetEvent(stop_);
        worker_.join();
    }
    endpoint_.clear();
    status_ = S_FALSE;
}

void AudioMonitor::Listen(const std::wstring& endpoint, int volume) {
    volume_ = std::clamp(volume, 0, 100);
    if (endpoint_ == endpoint) return;
    Stop();
    if (endpoint.empty()) return;
    endpoint_ = endpoint;
    if (!stop_ || !ResetEvent(stop_)) {
        status_ = E_FAIL;
        return;
    }
    try {
        worker_ = std::thread(&AudioMonitor::Run, this, endpoint);
    } catch (const std::system_error&) {
        status_ = E_FAIL;
    }
}

void AudioMonitor::Run(std::wstring endpoint) {
    const HRESULT initialized = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(initialized)) {
        status_ = initialized;
        return;
    }
    do {
        try {
            status_ = Play(endpoint);
        } catch (const std::bad_alloc&) {
            status_ = E_OUTOFMEMORY;
        }
    } while (WaitForSingleObject(stop_, FAILED(status_.load()) ? 2000 : 0) == WAIT_TIMEOUT);
    CoUninitialize();
}

HRESULT AudioMonitor::Play(const std::wstring& endpoint) {
    Event available;
    if (!available.handle) return E_OUTOFMEMORY;
    ComPtr<IMMDeviceEnumerator> devices;
    ComPtr<IMMDevice> input, output;
    ComPtr<IAudioClient> source, sink;
    ComPtr<IAudioCaptureClient> capture;
    ComPtr<IAudioRenderClient> render;
    ComPtr<IAudioStreamVolume> gain;
    WAVEFORMATEX* format{};
    HRESULT hr = OpenEnumerator(&devices);
    if (FAILED(hr) || FAILED(hr = devices->GetDevice(endpoint.c_str(), &input)) ||
        FAILED(hr = devices->GetDefaultAudioEndpoint(eRender, eMultimedia, &output)) ||
        FAILED(hr = input->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &source)) ||
        FAILED(hr = output->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &sink)) ||
        FAILED(hr = source->GetMixFormat(&format))) return hr;
    std::unique_ptr<WAVEFORMATEX, decltype(&CoTaskMemFree)> mix(format, CoTaskMemFree);
    // Use the card's native mix format and let Windows handle playback rate/channel conversion.
    constexpr DWORD convert = AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
    UINT32 capacity{}, channels{};
    if (FAILED(hr = source->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
            0, 0, format, nullptr)) ||
        FAILED(hr = source->SetEventHandle(available.handle)) ||
        FAILED(hr = sink->Initialize(AUDCLNT_SHAREMODE_SHARED, convert, 600000, 0, format, nullptr)) ||
        FAILED(hr = sink->GetBufferSize(&capacity)) ||
        FAILED(hr = source->GetService(IID_PPV_ARGS(&capture))) ||
        FAILED(hr = sink->GetService(IID_PPV_ARGS(&render))) ||
        FAILED(hr = sink->GetService(IID_PPV_ARGS(&gain))) ||
        FAILED(hr = gain->GetChannelCount(&channels))) return hr;

    std::vector<float> levels(channels);
    int applied = -1;
    // Leave a small cushion for independently clocked capture and playback devices.
    const auto lead = std::min<UINT32>(capacity / 2, format->nSamplesPerSec / 50);
    if (FAILED(hr = CopyPacket(render.Get(), nullptr, lead, format->nBlockAlign, AUDCLNT_BUFFERFLAGS_SILENT)) ||
        FAILED(hr = source->Start()) || FAILED(hr = sink->Start())) return hr;
    const HANDLE events[] = {stop_, available.handle};
    const auto outputId = EndpointId(output.Get());
    auto lastOutputCheck = GetTickCount64();
    for (;;) {
        const auto signal = WaitForMultipleObjects(2, events, FALSE, 1500);
        if (signal == WAIT_OBJECT_0) return S_OK;
        if (signal != WAIT_OBJECT_0 + 1) return HRESULT_FROM_WIN32(ERROR_TIMEOUT);
        if (GetTickCount64() - lastOutputCheck >= 2000) {
            lastOutputCheck = GetTickCount64();
            ComPtr<IMMDevice> current;
            if (FAILED(hr = devices->GetDefaultAudioEndpoint(eRender, eMultimedia, &current))) return hr;
            if (EndpointId(current.Get()) != outputId) return S_FALSE;
        }
        const int volume = volume_.load();
        if (volume != applied) {
            std::ranges::fill(levels, volume / 100.0f);
            if (FAILED(hr = gain->SetAllVolumes(channels, levels.data()))) return hr;
            applied = volume;
        }
        while (WaitForSingleObject(stop_, 0) == WAIT_TIMEOUT) {
            BYTE* data{};
            UINT32 frames{}, queued{};
            DWORD flags{};
            hr = capture->GetBuffer(&data, &frames, &flags, nullptr, nullptr);
            if (hr == AUDCLNT_S_BUFFER_EMPTY) break;
            if (FAILED(hr)) return hr;
            hr = sink->GetCurrentPadding(&queued);
            if (SUCCEEDED(hr) && queued < capacity) {
                hr = CopyPacket(render.Get(), data, std::min(frames, capacity - queued), format->nBlockAlign, flags);
            }
            const auto released = capture->ReleaseBuffer(frames);
            if (FAILED(hr)) return hr;
            if (FAILED(released)) return released;
            status_ = S_OK;
        }
    }
}

}
