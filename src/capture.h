#pragma once

#include "video.h"

#include <atomic>
#include <string>
#include <thread>

namespace fonias {

struct Device {
    std::wstring name;
    std::wstring id;
};

HRESULT EnumerateDevices(std::vector<Device>& devices);

enum class CaptureState { Idle, Opening, Live, Waiting, Stopping };

struct CaptureStatus {
    CaptureState state;
    HRESULT error;
    Size size;
    unsigned fps;
};

class Capture {
public:
    explicit Capture(Channel channel);
    ~Capture();
    Capture(const Capture&) = delete;
    Capture& operator=(const Capture&) = delete;

    HRESULT Start(const std::wstring& id);
    void Stop();
    bool Active() const;
    CaptureStatus Status() const;

private:
    void Run(std::wstring id);
    HRESULT CaptureDevice(const std::wstring& id, VideoWriter& writer);

    Channel channel_;
    HANDLE stop_{};
    std::thread worker_;
    std::atomic<CaptureState> state_{CaptureState::Idle};
    std::atomic<HRESULT> error_{S_OK};
    std::atomic<int> width_{}, height_{};
    std::atomic<unsigned> fps_{};
    std::atomic<bool> stopPending_{};
};

}
