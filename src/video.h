#pragma once

#include <windows.h>
#include <cstdint>
#include <string>
#include <vector>

namespace fonias {

using Channel = unsigned;
inline constexpr unsigned DefaultCameraCount = 2;
inline constexpr unsigned MaxCameraCount = 16;
inline constexpr wchar_t AppMutex[] = L"Local\\FoniasCaptureUtility.Controller.v1";
inline constexpr wchar_t FilterDll[] = L"FoniasVirtualCamera.dll";
inline constexpr int MaxDimension = 8192;
inline constexpr int MaxPixels = 8192 * 4320;

enum class PixelFormat { Nv12, Yuy2, Rgb24 };
struct Size {
    int width;
    int height;
    bool operator==(const Size&) const = default;
};
struct Frame {
    Size size{};
    std::vector<BYTE> pixels;
};

bool ValidSize(Size size);
int ImageBytes(Size size, PixelFormat format);
void ScaleNv12(const Frame& frame, Size size, BYTE* output);
void ConvertNv12(const BYTE* input, Size size, PixelFormat format, BYTE* output);
void MakePreview(const Frame& frame, Size size, std::vector<DWORD>& pixels);

struct SharedVideo;

class OutputRoute {
public:
    explicit OutputRoute(Channel channel);
    ~OutputRoute();
    OutputRoute(const OutputRoute&) = delete;
    OutputRoute& operator=(const OutputRoute&) = delete;
    HRESULT Status() const { return status_; }
    void SetSource(uint64_t source);

private:
    HANDLE mapping_{};
    uint64_t* route_{};
    HRESULT status_{};
};

class VideoWriter {
public:
    explicit VideoWriter(uint64_t source);
    ~VideoWriter();
    VideoWriter(const VideoWriter&) = delete;
    VideoWriter& operator=(const VideoWriter&) = delete;
    HRESULT Status() const { return status_; }
    HRESULT Write(const Frame& frame);
    void Clear();

private:
    HANDLE mapping_{};
    SharedVideo* video_{};
    size_t committed_[3]{};
    HRESULT status_{};
};

class VideoReader {
public:
    explicit VideoReader(Channel channel) : channel_(channel) {}
    ~VideoReader();
    VideoReader(const VideoReader&) = delete;
    VideoReader& operator=(const VideoReader&) = delete;
    bool Read(Frame& frame);
    void Close();

private:
    void CloseSource();
    Channel channel_;
    HANDLE routeMapping_{};
    const uint64_t* route_{};
    uint64_t source_{};
    HANDLE mapping_{};
    const SharedVideo* video_{};
};

}
