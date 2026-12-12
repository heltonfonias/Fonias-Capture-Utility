#pragma once

#include "video.h"

#include <mutex>

namespace fonias {

// One capture worker and one UI thread. Only the latest unread frame is kept.
// No lock is held during capture, virtual-camera publication or rendering.
class PreviewFrames {
public:
    // Producer only. The previous write (including any use by VideoWriter) is finished.
    Frame& Begin(Size size) {
        {
            std::lock_guard lock(mutex_);
            for (auto& frame : frames_) {
                if (&frame != reading_ && &frame != pending_) {
                    writing_ = &frame;
                    break;
                }
            }
        }
        writing_->size = size;
        writing_->pixels.resize(ImageBytes(size, PixelFormat::Nv12));
        return *writing_;
    }

    void Publish() {
        std::lock_guard lock(mutex_);
        pending_ = writing_;
    }

    // Consumer only. The returned frame stays immutable until the next Take().
    const Frame* Take() {
        std::lock_guard lock(mutex_);
        reading_ = pending_;
        pending_ = nullptr;
        return reading_;
    }

private:
    std::mutex mutex_;
    Frame frames_[3];
    Frame* writing_{};
    const Frame* reading_{};
    const Frame* pending_{};
};

}
