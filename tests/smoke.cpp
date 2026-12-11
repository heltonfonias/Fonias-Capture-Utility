#include "capture.h"

#include <dshow.h>
#include <ks.h>
#include <ksmedia.h>
#include <mfapi.h>
#include <wrl/client.h>

#include <algorithm>
#include <chrono>
#include <iostream>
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
    Client(HMODULE module, const GUID& id, BYTE expected, Size size, PixelFormat format, int capability)
        : frames(expected, size, format) {
        using GetFactory = HRESULT (STDAPICALLTYPE*)(REFCLSID, REFIID, void**);
        const auto factoryFunction = reinterpret_cast<GetFactory>(GetProcAddress(module, "DllGetClassObject"));
        if (!factoryFunction) Check(E_FAIL, "Load COM factory");
        ComPtr<IClassFactory> factory;
        Check(factoryFunction(id, IID_PPV_ARGS(&factory)), "Get COM factory");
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
        VIDEO_STREAM_CONFIG_CAPS caps{};
        AM_MEDIA_TYPE* type{};
        const HRESULT capabilityResult = stream->GetStreamCaps(capability, &type, reinterpret_cast<BYTE*>(&caps));
        Check(capabilityResult == S_OK && type ? S_OK : E_FAIL, "Get camera capability");
        const HRESULT setFormat = stream->SetFormat(type);
        CoTaskMemFree(type->pbFormat);
        if (type->pUnk) type->pUnk->Release();
        CoTaskMemFree(type);
        Check(setFormat, "Set requested format");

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

int Publish() {
    VideoWriter camera(Channel::Camera), secondPc(Channel::SecondPc);
    if (FAILED(camera.Status()) || FAILED(secondPc.Status())) return 1;
    Frame cameraFrame{{1280, 720}, std::vector<BYTE>(ImageBytes({1280, 720}, PixelFormat::Nv12), 128)};
    Frame pcFrame = cameraFrame;
    std::fill_n(cameraFrame.pixels.begin(), 1280 * 720, 64);
    std::fill_n(pcFrame.pixels.begin(), 1280 * 720, 180);
    const auto deadline = std::chrono::steady_clock::now() + 2s;
    while (std::chrono::steady_clock::now() < deadline) {
        camera.Write(cameraFrame);
        secondPc.Write(pcFrame);
        std::this_thread::sleep_for(16ms);
    }
    return 0;
}

bool TestFanOut(const wchar_t* dll) {
    const HMODULE module = LoadLibraryW(dll);
    if (!module) Check(HRESULT_FROM_WIN32(GetLastError()), "Load camera DLL");
    bool passed = false;
    {
        Client camera1(module, CameraId, 64, {1280, 720}, PixelFormat::Nv12, 0);
        Client camera2(module, CameraId, 64, {640, 480}, PixelFormat::Rgb24, 16);
        Client secondPc1(module, SecondPcId, 180, {1920, 1080}, PixelFormat::Nv12, 2);
        Client secondPc2(module, SecondPcId, 180, {1280, 720}, PixelFormat::Yuy2, 6);
        const Counter* counters[] = {&camera1.frames, &camera2.frames, &secondPc1.frames, &secondPc2.frames};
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
        unsigned priorBlank[4]{};
        for (unsigned i = 0; i < 4; ++i) priorBlank[i] = counters[i]->blank;
        std::this_thread::sleep_for(250ms);
        passed = signaled == WAIT_OBJECT_0 && exitCode == 0;
        for (unsigned i = 0; i < 4; ++i) {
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
            Capture input(Channel::SecondPc);
            VideoReader reader(Channel::SecondPc);
            Check(input.Start(devices.front().id), "Start hardware capture");
            Frame frame;
            const auto deadline = std::chrono::steady_clock::now() + 8s;
            while (std::chrono::steady_clock::now() < deadline && input.Active()) {
                std::this_thread::sleep_for(100ms);
                if (!reader.Read(frame)) continue;
                const auto status = input.Status();
                std::wcout << L"Received hardware frame " << frame.size.width << L'x' << frame.size.height
                    << L" @ " << status.fps << L" fps, " << frame.pixels.size() << L" bytes.\n";
                success = true;
                break;
            }
            if (!success) {
                std::wcerr << L"Hardware capture status 0x" << std::hex << static_cast<unsigned long>(input.Status().error) << L'\n';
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
    if (argument == L"--publish") return Publish();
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
