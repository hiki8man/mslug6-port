#pragma once

#include <array>
#include <utility>
#include <vector>

#include "netplay/history.h"
#include "video/video_queue.h"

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
                    staged_[0].discard();
            }
            last_real_ = n;
            staged_[1].discard();
        }
        frame_ = n;
        preview_ = preview;
    }

    std::vector<std::uint32_t> take_stream() noexcept {
        if (!staged_[preview_].draw.stream.empty())
            return std::exchange(staged_[preview_].draw.stream, {});
        return std::exchange(spare_stream_, {});
    }

    void stage(boot::VideoRender job) {
        auto& slot = staged_[preview_];
        slot.frame = frame_;
        slot.draw = std::move(job);
    }

    // Only the real timeline drives scan-out. A replay can replace the
    // selected image, and runahead can supply it, without advancing this clock.
    void vblank(std::uint64_t frame, std::uint64_t cycles) {
        if (!preview_ && frame > clock_frame_) {
            clock_frame_ = frame;
            clock_cycles_ = cycles;
        }
    }

    void publish(bool preview, boot::VideoQueue& queue) {
        const bool use = preview && staged_[1].frame >= 0;
        auto& next = staged_[use];
        if (next.frame >= 0 && (corrected_ || next.frame != last_published_)) {
            // Preserve the original read address for the offscreen draw.
            // Repeats share the selected image's immutable pages, never live VRAM.
            auto& state = next.draw.state;
            state.frame = clock_frame_;
            state.guest_cycles = clock_cycles_;
            scanout_ = state;
            scanout_.regs[0x050 / 4] = next.draw.address;
            if (queue.enqueue(std::move(next.draw), boot::VideoQueue::DrawPolicy::Latest)) {
                last_published_ = next.frame;
                if (use)
                    ++previews;
                ++published;
            }
        } else if (last_published_ >= 0 && clock_frame_ > scanout_.frame) {
            // The game can hold a picture across multiple VBlanks. Present it
            // at the normal cadence without resubmitting its TA or decoding VRAM.
            scanout_.frame = clock_frame_;
            scanout_.guest_cycles = clock_cycles_;
            queue.scan_out(scanout_);
            ++published;
            ++repeats;
        }
        for (auto& slot : staged_) {
            if (slot.draw.stream.capacity() > spare_stream_.capacity())
                spare_stream_ = std::move(slot.draw.stream);
            slot.draw.stream.clear();
            slot.discard();
        }
        corrected_ = false;
    }

    unsigned published = 0, previews = 0, repeats = 0;

private:
    struct Prediction {
        int frame = -1;
        Inputs keys{};
    };
    std::array<Prediction, 4> predictions_{};  // Current step and up to three RA steps.
    struct Picture {
        boot::VideoRender draw;
        int frame = -1;

        // Keep the stream allocation for reuse, but release timeline-owned
        // data as soon as this picture is no longer eligible for publication.
        void discard() {
            frame = -1;
            draw.state.pages.reset();
#ifdef DREAM_NINJA_LIVE
            draw.ninja.reset();
#endif
        }
    };
    std::array<Picture, 2> staged_;
    std::vector<std::uint32_t> spare_stream_;
    boot::VideoState scanout_;
    std::uint64_t clock_frame_ = 0, clock_cycles_ = 0;
    bool preview_ = false, corrected_ = false;
    int frame_ = -1, last_real_ = -1, last_published_ = -1;
};

}  // namespace dream::netplay
