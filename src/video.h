#pragma once

#include <windows.h>
#include <cstdint>
#include <vector>

namespace fonias {

enum class Channel { Camera, SecondPc };
inline constexpr unsigned ChannelCount = 2;
inline constexpr wchar_t AppMutex[] = L"Local\\FoniasCaptureUtility.Controller.v1";
inline constexpr GUID CameraId = {0x546b1fd1, 0x558e, 0x4d54, {0xaf, 0xac, 0x96, 0x6c, 0x96, 0x95, 0xf5, 0x70}};
inline constexpr GUID SecondPcId = {0x943f1c06, 0x1833, 0x43a7, {0xa7, 0xe4, 0xbb, 0xa7, 0x20, 0x88, 0x0a, 0xa9}};
inline constexpr wchar_t CameraName[] = L"Fonias Camera";
inline constexpr wchar_t SecondPcName[] = L"Fonias Second PC";
inline constexpr wchar_t FilterDll[] = L"FoniasVirtualCamera.dll";
inline constexpr int MaxWidth = 1920;
inline constexpr int MaxHeight = 1080;

enum class PixelFormat { Nv12, Yuy2, Rgb24 };
struct Size { int width; int height; };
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

class VideoWriter {
public:
    explicit VideoWriter(Channel channel);
    ~VideoWriter();
    VideoWriter(const VideoWriter&) = delete;
    VideoWriter& operator=(const VideoWriter&) = delete;
    HRESULT Status() const { return status_; }
    void Write(const Frame& frame);
    void Clear();

private:
    HANDLE mapping_{};
    SharedVideo* video_{};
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
    Channel channel_;
    HANDLE mapping_{};
    const SharedVideo* video_{};
};

}
