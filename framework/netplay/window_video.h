#pragma once

#include <array>
#include <utility>

#include "boot/video/video_queue.h"
#include "netplay/history.h"

namespace dream::netplay {

// The simulation may correct old frames, then produce several speculative
// draws, before choosing one image to publish. Keep those branches separate.
class WindowVideo {
public:
    void begin(int n, bool preview, Inputs keys = {}) {
        // Runahead is outside Gekko's rollback history. A later real or
        // speculative step can replace the inputs without a LOAD event.
        auto& previous = predictions_[static_cast<unsigned>(n) % predictions_.size()];
        if (previous.frame == n && previous.keys != keys && n <= last_published_)
            corrected_ = true;
        previous = {preview ? n : -1, keys};
        if (!preview) {
            if (n <= last_real_) {
                corrected_ = true;
                if (staged_[0].frame >= n)
                    staged_[0].frame = -1;
            }
            last_real_ = n;
            staged_[1].frame = -1;
        }
        frame_ = n;
        preview_ = preview;
    }

    void stage(boot::VideoRender job) {
        auto& slot = staged_[preview_];
        slot.frame = frame_;
        slot.draw = std::move(job);
    }

    void publish(bool preview, boot::VideoQueue& queue) {
        const bool use = preview && staged_[1].frame >= 0;
        auto& next = staged_[use];
        if (next.frame >= 0 && (corrected_ || next.frame != last_published_) &&
            queue.enqueue(std::move(next.draw), boot::VideoQueue::DrawPolicy::Latest)) {
            last_published_ = next.frame;
            if (use)
                ++previews;
            ++published;
        }
        for (auto& slot : staged_) {
            slot.frame = -1;
            slot.draw.state.pages.reset();
        }
        corrected_ = false;
    }

    unsigned published = 0, previews = 0;

private:
    struct Prediction {
        int frame = -1;
        Inputs keys{};
    };
    std::array<Prediction, 4> predictions_{};  // Current step and up to three RA steps.
    struct Picture {
        boot::VideoRender draw;
        int frame = -1;
    };
    std::array<Picture, 2> staged_;
    bool preview_ = false, corrected_ = false;
    int frame_ = -1, last_real_ = -1, last_published_ = -1;
};

}  // namespace dream::netplay
