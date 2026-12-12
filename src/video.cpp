#include "video.h"

#include <algorithm>
#include <atomic>
#include <cstring>

namespace fonias {
namespace {

constexpr unsigned Slots = 3;
constexpr size_t MaxImageBytes = size_t(MaxPixels) * 3 / 2;
void RouteName(wchar_t (&name)[72], Channel channel) {
    swprintf_s(name, L"Local\\FoniasCaptureUtility.Output.v3.%u", channel);
}

void SourceName(wchar_t (&name)[72], uint64_t id) {
    swprintf_s(name, L"Local\\FoniasCaptureUtility.Source.v3.%016llx", static_cast<unsigned long long>(id));
}

struct Slot {
    uint32_t sequence;
    Size size;
    ULONGLONG publishedAt;
};

uint32_t Load(const uint32_t& value) {
    return std::atomic_ref(value).load(std::memory_order_acquire);
}

void Store(uint32_t& field, uint32_t value) {
    std::atomic_ref(field).store(value, std::memory_order_release);
}

BYTE ClampColor(int value) {
    return static_cast<BYTE>(std::clamp(value, 0, 255));
}

DWORD Rgb(const BYTE luminance, const BYTE* chroma, bool hd) {
    const int y = 298 * (luminance - 16) + 128;
    const int u = chroma[0] - 128;
    const int v = chroma[1] - 128;
    const BYTE r = ClampColor((y + (hd ? 459 : 409) * v) >> 8);
    const BYTE g = ClampColor((y - (hd ? 55 : 100) * u - (hd ? 136 : 208) * v) >> 8);
    const BYTE b = ClampColor((y + (hd ? 541 : 516) * u) >> 8);
    return (r << 16) | (g << 8) | b;
}

} // namespace

struct SharedVideo {
    uint32_t latest; // 0 means there is no live frame, otherwise this is a one-based slot index.
    Slot slots[Slots];
};

namespace {

constexpr size_t MappingBytes = sizeof(SharedVideo) + Slots * MaxImageBytes;

const BYTE* SlotPixels(const SharedVideo* video, unsigned index) {
    return reinterpret_cast<const BYTE*>(video + 1) + size_t(index) * MaxImageBytes;
}

}

bool ValidSize(Size size) {
    return size.width > 0 && size.height > 0 && size.width <= MaxDimension &&
        size.height <= MaxDimension && size.width * size.height <= MaxPixels &&
        size.width % 2 == 0 && size.height % 2 == 0;
}

int ImageBytes(Size size, PixelFormat format) {
    if (format == PixelFormat::Nv12) return size.width * size.height * 3 / 2;
    if (format == PixelFormat::Yuy2) return size.width * size.height * 2;
    const int stride = (size.width * 3 + 3) & ~3;
    return stride * size.height;
}

OutputRoute::OutputRoute(Channel channel) {
    wchar_t name[72];
    RouteName(name, channel);
    mapping_ = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(uint64_t), name);
    if (mapping_) route_ = static_cast<uint64_t*>(MapViewOfFile(mapping_, FILE_MAP_WRITE, 0, 0, sizeof(uint64_t)));
    status_ = route_ ? S_OK : HRESULT_FROM_WIN32(GetLastError());
    SetSource(0);
}

OutputRoute::~OutputRoute() {
    SetSource(0);
    if (route_) UnmapViewOfFile(route_);
    if (mapping_) CloseHandle(mapping_);
}

void OutputRoute::SetSource(uint64_t source) {
    if (route_) std::atomic_ref(*route_).store(source, std::memory_order_release);
}

VideoWriter::VideoWriter(uint64_t source) {
    wchar_t name[72];
    SourceName(name, source);
    mapping_ = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE | SEC_RESERVE, 0,
        static_cast<DWORD>(MappingBytes), name);
    if (mapping_) {
        auto* view = static_cast<SharedVideo*>(MapViewOfFile(mapping_, FILE_MAP_WRITE, 0, 0, MappingBytes));
        if (view && VirtualAlloc(view, sizeof(SharedVideo), MEM_COMMIT, PAGE_READWRITE)) {
            video_ = view;
        } else if (view) {
            status_ = HRESULT_FROM_WIN32(GetLastError());
            UnmapViewOfFile(view);
        }
    }
    if (!video_ && SUCCEEDED(status_)) status_ = HRESULT_FROM_WIN32(GetLastError());
    Clear();
}

VideoWriter::~VideoWriter() {
    Clear();
    if (video_) UnmapViewOfFile(video_);
    if (mapping_) CloseHandle(mapping_);
}

HRESULT VideoWriter::Write(const Frame& frame) {
    if (!video_) return status_;
    if (!ValidSize(frame.size) || frame.pixels.size() != ImageBytes(frame.size, PixelFormat::Nv12)) return E_INVALIDARG;
    const unsigned next = Load(video_->latest) % Slots;
    auto& slot = video_->slots[next];
    auto* pixels = const_cast<BYTE*>(SlotPixels(video_, next));
    if (frame.pixels.size() > committed_[next]) {
        if (!VirtualAlloc(pixels, frame.pixels.size(), MEM_COMMIT, PAGE_READWRITE)) return HRESULT_FROM_WIN32(GetLastError());
        committed_[next] = frame.pixels.size();
    }

    // Readers can use read-only views and never block the producer. An odd sequence marks an in-progress copy.
    auto sequence = std::atomic_ref(slot.sequence);
    const uint32_t prior = sequence.load(std::memory_order_relaxed) & ~1u;
    sequence.exchange(prior + 1, std::memory_order_acq_rel);
    slot.size = frame.size;
    slot.publishedAt = GetTickCount64();
    std::memcpy(pixels, frame.pixels.data(), frame.pixels.size());
    sequence.store(prior + 2, std::memory_order_release);
    Store(video_->latest, next + 1);
    return S_OK;
}

void VideoWriter::Clear() {
    if (video_) Store(video_->latest, 0);
}

VideoReader::~VideoReader() { Close(); }

void VideoReader::Close() {
    CloseSource();
    if (route_) UnmapViewOfFile(route_);
    if (routeMapping_) CloseHandle(routeMapping_);
    route_ = nullptr;
    routeMapping_ = nullptr;
}

void VideoReader::CloseSource() {
    if (video_) UnmapViewOfFile(video_);
    if (mapping_) CloseHandle(mapping_);
    video_ = nullptr;
    mapping_ = nullptr;
    source_ = 0;
}

bool VideoReader::Read(Frame& frame) {
    if (!route_) {
        wchar_t name[72];
        RouteName(name, channel_);
        routeMapping_ = OpenFileMappingW(FILE_MAP_READ, FALSE, name);
        if (!routeMapping_) return false;
        route_ = static_cast<const uint64_t*>(MapViewOfFile(routeMapping_, FILE_MAP_READ, 0, 0, sizeof(uint64_t)));
        if (!route_) {
            Close();
            return false;
        }
    }

    const uint64_t source = std::atomic_ref(*route_).load(std::memory_order_acquire);
    if (source != source_) CloseSource();
    if (!source) return false;
    if (!video_) {
        wchar_t name[72];
        SourceName(name, source);
        mapping_ = OpenFileMappingW(FILE_MAP_READ, FALSE, name);
        if (!mapping_) return false;
        video_ = static_cast<const SharedVideo*>(MapViewOfFile(mapping_, FILE_MAP_READ, 0, 0, MappingBytes));
        MEMORY_BASIC_INFORMATION header{};
        if (!video_ || !VirtualQuery(video_, &header, sizeof(header)) || header.State != MEM_COMMIT) {
            CloseSource();
            return false;
        }
        source_ = source;
    }

    for (int attempt = 0; attempt < 3; ++attempt) {
        const unsigned index = Load(video_->latest);
        if (!index || index > Slots) return false;
        const auto& slot = video_->slots[index - 1];
        const uint32_t sequence = Load(slot.sequence);
        if (sequence & 1) continue;
        const Size size = slot.size;
        if (!ValidSize(size) || GetTickCount64() - slot.publishedAt > 2000) {
            if (Load(slot.sequence) != sequence) continue;
            return false;
        }
        frame.pixels.resize(ImageBytes(size, PixelFormat::Nv12));
        std::memcpy(frame.pixels.data(), SlotPixels(video_, index - 1), frame.pixels.size());
        std::atomic_thread_fence(std::memory_order_acq_rel);
        if (Load(slot.sequence) == sequence && Load(video_->latest) != 0 &&
            std::atomic_ref(*route_).load(std::memory_order_acquire) == source) {
            frame.size = size;
            return true;
        }
    }
    return false;
}

void ScaleNv12(const Frame& frame, Size size, BYTE* output) {
    const int area = size.width * size.height;
    if (frame.size.width == size.width && frame.size.height == size.height) {
        std::memcpy(output, frame.pixels.data(), ImageBytes(size, PixelFormat::Nv12));
        return;
    }
    std::memset(output, 16, area);
    std::memset(output + area, 128, area / 2);
    if (frame.pixels.empty()) return;

    const auto [sourceWidth, sourceHeight] = frame.size;
    const int width = std::max(2, std::min(size.width, size.height * sourceWidth / sourceHeight) & ~1);
    const int height = std::max(2, std::min(size.height, size.width * sourceHeight / sourceWidth) & ~1);
    const int left = ((size.width - width) / 2) & ~1;
    const int top = ((size.height - height) / 2) & ~1;
    const BYTE* input = frame.pixels.data();

    for (int row = 0; row < height; ++row) {
        const BYTE* source = input + (row * sourceHeight / height) * sourceWidth;
        BYTE* destination = output + (top + row) * size.width + left;
        for (int x = 0; x < width; ++x) destination[x] = source[x * sourceWidth / width];
    }
    input += sourceWidth * sourceHeight;
    output += area;
    for (int row = 0; row < height / 2; ++row) {
        const BYTE* source = input + (row * sourceHeight / height) * sourceWidth;
        BYTE* destination = output + (top / 2 + row) * size.width + left;
        for (int x = 0; x < width; x += 2) {
            const int index = (x * sourceWidth / width) & ~1;
            destination[x] = source[index];
            destination[x + 1] = source[index + 1];
        }
    }
}

void ConvertNv12(const BYTE* input, Size size, PixelFormat format, BYTE* output) {
    const BYTE* chroma = input + size.width * size.height;
    if (format == PixelFormat::Yuy2) {
        for (int y = 0; y < size.height; ++y) {
            const BYTE* uv = chroma + y / 2 * size.width;
            for (int x = 0; x < size.width; x += 2) {
                *output++ = *input++;
                *output++ = uv[x];
                *output++ = *input++;
                *output++ = uv[x + 1];
            }
        }
        return;
    }

    const int stride = (size.width * 3 + 3) & ~3;
    for (int y = 0; y < size.height; ++y) {
        BYTE* row = output + (size.height - 1 - y) * stride;
        const BYTE* uv = chroma + y / 2 * size.width;
        for (int x = 0; x < size.width; ++x) {
            const DWORD color = Rgb(*input++, uv + (x & ~1), size.height >= 720);
            *row++ = static_cast<BYTE>(color);
            *row++ = static_cast<BYTE>(color >> 8);
            *row++ = static_cast<BYTE>(color >> 16);
        }
        std::memset(row, 0, stride - size.width * 3);
    }
}

namespace {

struct Blend {
    int first, second, weight;
};

Blend SampleAt(int index, int output, int input) {
    const int position = std::clamp(static_cast<int>((int64_t(2 * index + 1) * input * 128 / output) - 128),
        0, (input - 1) * 256);
    const int first = position / 256;
    return {first, std::min(first + 1, input - 1), position % 256};
}

BYTE BlendValue(const BYTE* first, const BYTE* second, Blend x, int weight, int step) {
    const int a = first[x.first * step] * (256 - x.weight) + first[x.second * step] * x.weight;
    const int b = second[x.first * step] * (256 - x.weight) + second[x.second * step] * x.weight;
    return static_cast<BYTE>((a * (256 - weight) + b * weight + 32768) >> 16);
}

}

void MakePreview(const Frame& frame, Size size, std::vector<DWORD>& pixels) {
    const auto [width, height] = frame.size;
    pixels.resize(size.width * size.height);
    const BYTE* input = frame.pixels.data();
    const BYTE* chroma = input + width * height;
    if (size == frame.size) {
        // At native resolution each NV12 chroma pair covers a 2 by 2 pixel block.
        for (int y = 0; y < height; ++y) {
            const auto uv = chroma + (y / 2) * width;
            auto row = pixels.data() + y * width;
            for (int x = 0; x < width; x += 2) {
                row[x] = Rgb(*input++, uv + x, height >= 720);
                row[x + 1] = Rgb(*input++, uv + x, height >= 720);
            }
        }
        return;
    }
    std::vector<Blend> horizontal(size.width), chromaHorizontal(size.width);
    for (int x = 0; x < size.width; ++x) {
        horizontal[x] = SampleAt(x, size.width, width);
        chromaHorizontal[x] = SampleAt(x, size.width, width / 2);
    }
    DWORD* output = pixels.data();
    for (int y = 0; y < size.height; ++y) {
        const auto rows = SampleAt(y, size.height, height);
        const auto uvRows = SampleAt(y, size.height, height / 2);
        const BYTE* first = input + rows.first * width;
        const BYTE* second = input + rows.second * width;
        const BYTE* uvFirst = chroma + uvRows.first * width;
        const BYTE* uvSecond = chroma + uvRows.second * width;
        for (int x = 0; x < size.width; ++x) {
            const BYTE yValue = BlendValue(first, second, horizontal[x], rows.weight, 1);
            const BYTE uv[] = {BlendValue(uvFirst, uvSecond, chromaHorizontal[x], uvRows.weight, 2),
                BlendValue(uvFirst + 1, uvSecond + 1, chromaHorizontal[x], uvRows.weight, 2)};
            *output++ = Rgb(yValue, uv, height >= 720);
        }
    }
}

} // namespace fonias
