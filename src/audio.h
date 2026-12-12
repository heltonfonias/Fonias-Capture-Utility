#pragma once

#include "capture.h"

namespace fonias {

std::vector<Device> AudioInputs();
std::wstring MatchedAudioInput(const std::vector<Device>& inputs, const std::wstring& videoName);

// Only the selected output is monitored. The virtual camera stream stays video-only.
class AudioMonitor {
public:
    AudioMonitor();
    ~AudioMonitor();
    void Listen(const std::wstring& endpoint, int volume);
    HRESULT Status() const { return status_.load(); }

private:
    void Stop();
    void Run(std::wstring endpoint);
    HRESULT Play(const std::wstring& endpoint);

    std::thread worker_;
    HANDLE stop_{};
    std::wstring endpoint_;
    std::atomic<int> volume_{};
    std::atomic<HRESULT> status_{S_FALSE};
};

}
