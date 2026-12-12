#pragma once

#include "cameras.h"
#include "preview_frames.h"

#include <atomic>
#include <memory>
#include <string>
#include <thread>

namespace fonias {

struct Device {
    std::wstring name;
    std::wstring id;
};

HRESULT EnumerateDevices(std::vector<Device>& devices);
HRESULT EnumerateCaptureModes(const std::wstring& id, std::vector<VideoMode>& modes);

enum class CaptureState { Idle, Opening, Live, Waiting, Stopping };

struct CaptureStatus {
    CaptureState state;
    HRESULT error;
    Size size;
    double fps;
    bool operator==(const CaptureStatus&) const = default;
};

class Capture {
public:
    Capture();
    ~Capture();
    Capture(const Capture&) = delete;
    Capture& operator=(const Capture&) = delete;

    HRESULT Start(const std::wstring& id, Profile profile);
    uint64_t SourceKey() const { return source_; }
    HANDLE FrameReady() const { return frameReady_; }
    void SetPreview(std::shared_ptr<PreviewFrames> frames) { preview_.store(std::move(frames)); }
    void Stop();
    bool Active() const;
    CaptureStatus Status() const;

private:
    void Run(std::wstring id, Profile profile);
    HRESULT CaptureDevice(const std::wstring& id, Profile profile, VideoWriter& writer);

    uint64_t source_{};
    HANDLE stop_{};
    HANDLE frameReady_{};
    std::atomic<std::shared_ptr<PreviewFrames>> preview_;
    std::thread worker_;
    std::atomic<CaptureState> state_{CaptureState::Idle};
    std::atomic<HRESULT> error_{S_OK};
    std::atomic<int> width_{}, height_{};
    std::atomic<double> fps_{};
    std::atomic<bool> stopPending_{};
};

}
