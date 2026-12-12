#include "preview_frames.h"

#include <algorithm>
#include <atomic>
#include <thread>

using namespace fonias;

int main() {
    PreviewFrames frames;
    if (frames.Take()) return 1;
    auto publish = [&](BYTE value, Size size) {
        auto& frame = frames.Begin(size);
        std::fill(frame.pixels.begin(), frame.pixels.end(), value);
        frames.Publish();
    };

    // A paused renderer can keep reading its frame while the producer changes resolutions.
    publish(1, {640, 360});
    const auto* held = frames.Take();
    for (BYTE i = 2; i <= 10; ++i) publish(i, {1920, 1080});
    if (!held || held->size != Size{640, 360} || held->pixels.back() != 1) return 2;
    const auto* newest = frames.Take();
    if (!newest || newest->size != Size{1920, 1080} || newest->pixels.front() != 10 || frames.Take()) return 3;

    std::atomic<bool> done{};
    std::jthread producer([&] {
        for (int i = 0; i < 5000; ++i) publish(static_cast<BYTE>(i), i % 2 ? Size{320, 180} : Size{160, 90});
        publish(42, {1280, 720});
        done = true;
    });
    bool finalSeen = false;
    for (;;) {
        const bool finished = done.load();
        const auto* frame = frames.Take();
        if (!frame) {
            if (finished) break;
            std::this_thread::yield();
            continue;
        }
        const BYTE value = frame->pixels.front();
        std::this_thread::yield();
        if (frame->pixels.size() != ImageBytes(frame->size, PixelFormat::Nv12) ||
            !std::ranges::all_of(frame->pixels, [=](BYTE pixel) { return pixel == value; })) return 4;
        finalSeen = frame->size == Size{1280, 720} && value == 42;
    }
    return finalSeen ? 0 : 5;
}
