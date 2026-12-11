#include "capture.h"

#include <dshow.h>
#include <ks.h>
#include <ksmedia.h>
#include <mfapi.h>
#include <wrl/client.h>

#include <algorithm>
#include <chrono>
#include <iostream>
#include <memory>
#include <thread>

using Microsoft::WRL::ComPtr;
using namespace fonias;
using namespace std::chrono_literals;

namespace {

// The Sample Grabber is supplied by Windows, although its header left the SDK.
struct __declspec(uuid("0579154A-2B53-4994-B0D0-E773148EFF85")) ISampleGrabberCB : IUnknown {
    virtual HRESULT STDMETHODCALLTYPE SampleCB(double, IMediaSample*) = 0;
    virtual HRESULT STDMETHODCALLTYPE BufferCB(double, BYTE*, long) = 0;
};

struct __declspec(uuid("6B652FFF-11FE-4FCE-92AD-0266B5D7C78F")) ISampleGrabber : IUnknown {
    virtual HRESULT STDMETHODCALLTYPE SetOneShot(BOOL) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetMediaType(const AM_MEDIA_TYPE*) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetConnectedMediaType(AM_MEDIA_TYPE*) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetBufferSamples(BOOL) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetCurrentBuffer(long*, long*) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetCurrentSample(IMediaSample**) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetCallback(ISampleGrabberCB*, long) = 0;
};

constexpr GUID SampleGrabberId = {0xc1f400a0, 0x3f08, 0x11d3, {0x9f, 0x0b, 0x00, 0x60, 0x08, 0x03, 0x9e, 0x37}};
constexpr GUID NullRendererId = {0xc1f400a4, 0x3f08, 0x11d3, {0x9f, 0x0b, 0x00, 0x60, 0x08, 0x03, 0x9e, 0x37}};

void Check(HRESULT result, const char* action) {
    if (FAILED(result)) {
        std::cerr << action << " failed (0x" << std::hex << static_cast<unsigned long>(result) << ")\n";
        throw result;
    }
}

class Counter final : public ISampleGrabberCB {
public:
    Counter(BYTE expected, Size size, PixelFormat format) : expected_(expected), size_(size), format_(format) {}
    STDMETHODIMP QueryInterface(REFIID id, void** result) override {
        *result = nullptr;
        if (id != IID_IUnknown && id != __uuidof(ISampleGrabberCB)) return E_NOINTERFACE;
        *result = static_cast<ISampleGrabberCB*>(this);
        AddRef();
        return S_OK;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return ++references_; }
    STDMETHODIMP_(ULONG) Release() override { return --references_; }
    STDMETHODIMP SampleCB(double, IMediaSample*) override { return E_NOTIMPL; }
    STDMETHODIMP BufferCB(double timestamp, BYTE* data, long length) override {
        if (length != ImageBytes(size_, format_) || timestamp < previous_) {
            ++bad;
            return S_OK;
        }
        const int pixel = size_.width * (size_.height / 2) + size_.width / 2;
        if (format_ == PixelFormat::Rgb24) {
            const int stride = (size_.width * 3 + 3) & ~3;
            const BYTE color = data[stride * (size_.height / 2) + 3 * (size_.width / 2)];
            const int expected = (298 * (expected_ - 16) + 128) >> 8;
            if (color == expected) ++live;
            else if (color == 0) ++blank;
            else ++bad;
        } else {
            const int packing = format_ == PixelFormat::Yuy2 ? 2 : 1;
            const BYTE luma = data[pixel * packing];
            if (luma == expected_) ++live;
            else if (luma == 16) ++blank;
            else ++bad;
        }
        previous_ = timestamp;
        return S_OK;
    }

    std::atomic<unsigned> live{}, blank{}, bad{};

private:
    BYTE expected_;
    Size size_;
    PixelFormat format_;
    std::atomic<ULONG> references_{1};
    double previous_ = -1;
};

class Client {
public:
    Client(HMODULE module, Channel channel, BYTE expected, Size size, PixelFormat format, int fps, bool defaultMode = false)
        : frames(expected, size, format) {
        using GetFactory = HRESULT (STDAPICALLTYPE*)(REFCLSID, REFIID, void**);
        const auto factoryFunction = reinterpret_cast<GetFactory>(GetProcAddress(module, "DllGetClassObject"));
        if (!factoryFunction) Check(E_FAIL, "Load COM factory");
        ComPtr<IClassFactory> factory;
        Check(factoryFunction(CameraIds[channel], IID_PPV_ARGS(&factory)), "Get COM factory");
        ComPtr<IBaseFilter> source, sink, grabber;
        Check(factory->CreateInstance(nullptr, IID_PPV_ARGS(&source)), "Create camera filter");
        Check(CoCreateInstance(SampleGrabberId, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&grabber)), "Create sample grabber");
        Check(CoCreateInstance(NullRendererId, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&sink)), "Create null renderer");
        Check(CoCreateInstance(CLSID_FilterGraph, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&graph_)), "Create graph");
        Check(graph_->AddFilter(source.Get(), L"Fonias"), "Add camera filter");
        Check(graph_->AddFilter(grabber.Get(), L"Sample Grabber"), "Add sample grabber");
        Check(graph_->AddFilter(sink.Get(), L"Null Renderer"), "Add null renderer");

        ComPtr<IPin> capture, grabberIn, grabberOut, sinkIn;
        ComPtr<IEnumPins> pins;
        Check(source->EnumPins(&pins), "Enumerate camera pins");
        const HRESULT next = pins->Next(1, &capture, nullptr);
        Check(next == S_OK ? S_OK : E_FAIL, "Find capture pin");
        Check(grabber->FindPin(L"In", &grabberIn), "Find grabber input");
        Check(grabber->FindPin(L"Out", &grabberOut), "Find grabber output");
        Check(sink->FindPin(L"In", &sinkIn), "Find renderer input");
        ComPtr<IKsPropertySet> properties;
        Check(capture.As(&properties), "Find capture pin properties");
        GUID category{};
        DWORD categoryBytes{};
        Check(properties->Get(AMPROPSETID_Pin, AMPROPERTY_PIN_CATEGORY, nullptr, 0, &category, sizeof(category), &categoryBytes), "Get capture category");
        if (category != PIN_CATEGORY_CAPTURE || categoryBytes != sizeof(category)) Check(E_FAIL, "Capture pin category");

        ComPtr<IAMStreamConfig> stream;
        Check(capture.As(&stream), "Get stream configuration");
        int count{}, capBytes{};
        Check(stream->GetNumberOfCapabilities(&count, &capBytes), "Count supported camera profiles");
        bool matched = false;
        for (int i = 0; i < (defaultMode ? 1 : count); ++i) {
            VIDEO_STREAM_CONFIG_CAPS caps{};
            AM_MEDIA_TYPE* type{};
            const HRESULT result = stream->GetStreamCaps(i, &type, reinterpret_cast<BYTE*>(&caps));
            Check(result == S_OK && type ? S_OK : E_FAIL, "Get camera capability");
            const auto& info = *reinterpret_cast<const VIDEOINFOHEADER*>(type->pbFormat);
            const DWORD fourcc = format == PixelFormat::Nv12 ? MAKEFOURCC('N', 'V', '1', '2')
                : format == PixelFormat::Yuy2 ? MAKEFOURCC('Y', 'U', 'Y', '2') : BI_RGB;
            matched = info.bmiHeader.biWidth == size.width && info.bmiHeader.biHeight == size.height &&
                info.bmiHeader.biCompression == fourcc && info.AvgTimePerFrame == 10'000'000 / fps;
            const HRESULT setFormat = matched && !defaultMode ? stream->SetFormat(type) : S_OK;
            CoTaskMemFree(type->pbFormat);
            if (type->pUnk) type->pUnk->Release();
            CoTaskMemFree(type);
            Check(setFormat, "Set requested format");
            if (matched) break;
        }
        Check(matched ? S_OK : E_FAIL, "Match requested camera profile");

        Check(graph_->ConnectDirect(capture.Get(), grabberIn.Get(), nullptr), "Connect camera to grabber");
        Check(graph_->ConnectDirect(grabberOut.Get(), sinkIn.Get(), nullptr), "Connect grabber to sink");
        Check(grabber.As(&grabber_), "Get sample callback interface");
        Check(grabber_->SetCallback(&frames, 1), "Install sample callback");
        Check(graph_.As(&control_), "Get media control");
        Check(control_->Run(), "Run capture graph");
    }

    ~Client() {
        if (control_) control_->Stop();
        if (grabber_) grabber_->SetCallback(nullptr, 1);
    }

    Counter frames;

private:
    ComPtr<IGraphBuilder> graph_;
    ComPtr<ISampleGrabber> grabber_;
    ComPtr<IMediaControl> control_;
};

int Publish(unsigned seconds) {
    constexpr uint64_t sourceA = 0x12340001, sourceB = 0x12340002;
    OutputRoute cameraRoute(0), secondPcRoute(1), duplicateRoute(2);
    VideoWriter camera(sourceA), secondPc(sourceB);
    if (FAILED(camera.Status()) || FAILED(secondPc.Status()) || FAILED(cameraRoute.Status()) ||
        FAILED(secondPcRoute.Status()) || FAILED(duplicateRoute.Status())) return 1;
    cameraRoute.SetSource(sourceA);
    secondPcRoute.SetSource(sourceB);
    duplicateRoute.SetSource(sourceA);
    Frame cameraFrame{{1280, 720}, std::vector<BYTE>(ImageBytes({1280, 720}, PixelFormat::Nv12), 128)};
    Frame pcFrame = cameraFrame;
    std::fill_n(cameraFrame.pixels.begin(), 1280 * 720, 64);
    std::fill_n(pcFrame.pixels.begin(), 1280 * 720, 180);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
    while (std::chrono::steady_clock::now() < deadline) {
        camera.Write(cameraFrame);
        secondPc.Write(pcFrame);
        std::this_thread::sleep_for(16ms);
    }
    return 0;
}

class IsolatedPreferences {
public:
    IsolatedPreferences() {
        path_ = L"Software\\FoniasCaptureTest-" + std::to_wstring(GetCurrentProcessId());
        Check(HRESULT_FROM_WIN32(RegCreateKeyExW(HKEY_CURRENT_USER, path_.c_str(), 0, nullptr,
            REG_OPTION_NON_VOLATILE, KEY_ALL_ACCESS, nullptr, &key_, nullptr)), "Create isolated preferences");
        Check(HRESULT_FROM_WIN32(RegOverridePredefKey(HKEY_CURRENT_USER, key_)), "Isolate preferences");
    }

    ~IsolatedPreferences() {
        RegOverridePredefKey(HKEY_CURRENT_USER, nullptr);
        RegCloseKey(key_);
        RegDeleteTreeW(HKEY_CURRENT_USER, path_.c_str());
    }

private:
    HKEY key_{};
    std::wstring path_;
};

bool TestFanOut(const wchar_t* dll) {
    const HMODULE module = LoadLibraryW(dll);
    if (!module) Check(HRESULT_FROM_WIN32(GetLastError()), "Load camera DLL");
    bool passed = false;
    {
        IsolatedPreferences settings;
        const Profile preferred{{960, 540}, 25, PixelFormat::Yuy2};
        const CameraSettings config{preferred, L"Test capture input", true};
        Check(SaveCameraSettings(0, config), "Save camera settings");
        const auto saved = ReadCameraSettings(0);
        Check(saved.profile == preferred && saved.input == config.input && saved.enabled && ReadProfile(2) == Profile{}
            ? S_OK : E_FAIL, "Read independent camera settings");
        Check(SaveModes(2, {{{3840, 2160}, 30, 1}}), "Save advertised 4K mode");
        Client camera1(module, 0, 64, {960, 540}, PixelFormat::Yuy2, 25, true);
        Client camera2(module, 0, 64, {640, 480}, PixelFormat::Rgb24, 30);
        Client secondPc1(module, 1, 180, {1920, 1080}, PixelFormat::Nv12, 60);
        Client secondPc2(module, 1, 180, {1280, 720}, PixelFormat::Yuy2, 30);
        Client duplicate(module, 2, 64, {3840, 2160}, PixelFormat::Nv12, 30);
        const Counter* counters[] = {&camera1.frames, &camera2.frames, &secondPc1.frames, &secondPc2.frames, &duplicate.frames};
        wchar_t executable[32768];
        GetModuleFileNameW(nullptr, executable, ARRAYSIZE(executable));
        wchar_t command[] = L"FoniasSmokeTest --publish";
        STARTUPINFOW startup{sizeof(startup)};
        PROCESS_INFORMATION process{};
        if (!CreateProcessW(executable, command, nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &process)) {
            Check(HRESULT_FROM_WIN32(GetLastError()), "Start frame producer");
        }
        CloseHandle(process.hThread);
        const auto signaled = WaitForSingleObject(process.hProcess, 8000);
        DWORD exitCode{};
        GetExitCodeProcess(process.hProcess, &exitCode);
        CloseHandle(process.hProcess);
        unsigned priorBlank[std::size(counters)]{};
        for (unsigned i = 0; i < std::size(counters); ++i) priorBlank[i] = counters[i]->blank;
        std::this_thread::sleep_for(250ms);
        passed = signaled == WAIT_OBJECT_0 && exitCode == 0;
        for (unsigned i = 0; i < std::size(counters); ++i) {
            const auto& counter = *counters[i];
            std::cout << "Client " << i + 1 << " received " << counter.live << " live frames, "
                << counter.blank << " blank frames and " << counter.bad << " invalid frames.\n";
            passed &= counter.live >= (i == 2 ? 75u : 25u) && counter.blank > priorBlank[i] && counter.bad == 0;
        }
    }
    FreeLibrary(module);
    return passed;
}

bool Probe(bool capture) {
    Check(MFStartup(MF_VERSION), "Start Media Foundation");
    bool success = false;
    {
        std::vector<Device> devices;
        Check(EnumerateDevices(devices), "Enumerate capture devices");
        for (const auto& device : devices) std::wcout << L"Input: " << device.name << L'\n';
        success = !capture;
        if (capture && !devices.empty()) {
            std::vector<VideoMode> modes;
            Check(EnumerateCaptureModes(devices.front().id, modes), "Read advertised native modes");
            std::wcout << L"Driver reports " << modes.size() << L" unique modes.\n";
            const Profile profiles[] = {{{1280, 720}, 30, PixelFormat::Nv12}, {{1920, 1080}, 60, PixelFormat::Nv12},
                {{3840, 2160}, 30, PixelFormat::Nv12}};
            success = true;
            for (const auto profile : profiles) {
                if (std::ranges::find(modes, ModeOf(profile)) == modes.end()) continue;
                Capture input;
                OutputRoute route(0), duplicateRoute(2);
                VideoReader reader(0), duplicate(2);
                Check(input.Start(devices.front().id, profile), "Start hardware capture");
                route.SetSource(input.SourceKey());
                duplicateRoute.SetSource(input.SourceKey());
                Frame frame;
                Frame another;
                bool found = false;
                const auto deadline = std::chrono::steady_clock::now() + 8s;
                while (std::chrono::steady_clock::now() < deadline && input.Active()) {
                    std::this_thread::sleep_for(100ms);
                    if (!reader.Read(frame) || !duplicate.Read(another)) continue;
                    const auto status = input.Status();
                    std::wcout << L"Received hardware frame " << frame.size.width << L'x' << frame.size.height
                        << L" @ " << status.fps << L" fps on two routes.\n";
                    found = frame.size == profile.size && frame.size == another.size &&
                        std::abs(status.fps - FramesPerSecond(ModeOf(profile))) < 0.1;
                    break;
                }
                if (!found) {
                    std::wcerr << L"Hardware capture status 0x" << std::hex << static_cast<unsigned long>(input.Status().error) << L'\n';
                }
                success &= found;
            }
        }
    }
    MFShutdown();
    return success;
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc != 2) return 1;
    const std::wstring_view argument = argv[1];
    if (argument == L"--publish") return Publish(2);
    if (argument == L"--publish-browser") return Publish(22);
    const HANDLE lock = CreateMutexW(nullptr, FALSE, AppMutex);
    if (!lock || GetLastError() == ERROR_ALREADY_EXISTS) {
        std::cerr << "Close Fonias before running the smoke test.\n";
        if (lock) CloseHandle(lock);
        return 1;
    }
    const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    bool passed = false;
    if (SUCCEEDED(com)) {
        try {
            passed = argument == L"--devices" || argument == L"--hardware" ? Probe(argument == L"--hardware") : TestFanOut(argv[1]);
        } catch (HRESULT) {
        }
        CoUninitialize();
    }
    CloseHandle(lock);
    return passed ? 0 : 1;
}
