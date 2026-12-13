#include "boot/video/video_queue.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <utility>

namespace dream::mem {
bool consume_vram_dirty_pages(std::uint64_t out[32]) noexcept;
}

namespace dream::boot {

std::shared_ptr<const VideoPages> VideoSnapshots::capture(dream::mem::DcMemory& memory) {
    std::uint64_t dirty[32];
    if (!dream::mem::consume_vram_dirty_pages(dirty) && pages_)
        return pages_;
    auto next = pages_ ? std::make_shared<VideoPages>(*pages_) : std::make_shared<VideoPages>();
    for (std::size_t i = 0; i < next->size(); ++i) {
        if (pages_ && !(dirty[i / 64] & (1ull << (i % 64))))
            continue;
        auto page = std::make_shared<VideoPage>();
        std::memcpy(page->data(), memory.vram() + i * kVideoPageSize, kVideoPageSize);
        (*next)[i] = std::move(page);
    }
    pages_ = std::move(next);
    return pages_;
}

bool VideoQueue::enqueue(VideoRender draw) {
    std::lock_guard lock(mutex_);
    if (closed_)
        return false;
    if (!draw.done) {
        for (auto i = jobs_.end(); i != jobs_.begin();) {
            --i;
            const auto* older = std::get_if<VideoRender>(&*i);
            if (!older || older->done)
                break;
            if (older->address == draw.address) {
                jobs_.erase(i);
                ++skipped_renders;
                break;
            }
        }
    }
    constexpr auto max_pending = kRenderTargetCount + 1;
    if (jobs_.size() >= max_pending) {
        const auto discard = std::find_if(jobs_.begin(), jobs_.end(), [](const VideoWork& job) {
            const auto* render = std::get_if<VideoRender>(&job);
            return render && !render->done;
        });
        if (discard != jobs_.end()) {
            jobs_.erase(discard);
            ++skipped_renders;
        }
    }
    jobs_.emplace_back(std::move(draw));
    ready_.notify_one();
    return true;
}

void VideoQueue::scan_out(VideoState display) {
    std::lock_guard lock(mutex_);
    if (closed_)
        return;
    // Update any pending VideoState in-place instead of erasing and re-appending it at the back:
    // under --unthrottled in heavy scenes (where render time exceeds one guest frame), moving
    // VideoState to the tail behind double-buffered VideoRender jobs perpetually starves present().
    auto existing = std::find_if(jobs_.begin(), jobs_.end(), [](const VideoWork& job) {
        return std::holds_alternative<VideoState>(job);
    });
    if (existing != jobs_.end()) {
        *existing = std::move(display);
        ++skipped_presents;
        std::array<std::uint32_t, kRenderTargetCount + 1> retained{};
        auto end = retained.begin();
        for (auto i = jobs_.end(); i != jobs_.begin();) {
            --i;
            const auto* draw = std::get_if<VideoRender>(&*i);
            if (!draw)
                continue;
            if (draw->done)
                break;
            if (std::find(retained.begin(), end, draw->address) != end) {
                i = jobs_.erase(i);
                ++skipped_renders;
            } else if (end < retained.end()) {
                *end++ = draw->address;
            }
        }
    } else {
        jobs_.emplace_back(std::move(display));
    }
    ready_.notify_one();
}

VideoQueue::TakeStatus VideoQueue::take_or_timeout(VideoWork& work, int timeout_ms) {
    std::unique_lock lock(mutex_);
    ready_.wait_for(lock, std::chrono::milliseconds(timeout_ms),
                    [&] { return closed_ || !jobs_.empty(); });
    if (!jobs_.empty()) {
        work = std::move(jobs_.front());
        jobs_.pop_front();
        return TakeStatus::Work;
    }
    return closed_ ? TakeStatus::Closed : TakeStatus::Timeout;
}

void VideoQueue::notify() {
    std::lock_guard lock(mutex_);
    ready_.notify_one();
}

bool VideoQueue::take(VideoWork& work) {
    std::unique_lock lock(mutex_);
    ready_.wait(lock, [&] { return closed_ || !jobs_.empty(); });
    if (jobs_.empty())
        return false;
    work = std::move(jobs_.front());
    jobs_.pop_front();
    return true;
}

void VideoQueue::close(bool discard) {
    std::lock_guard lock(mutex_);
    closed_ = true;
    if (discard)
        jobs_.clear();
    ready_.notify_one();
}

bool VideoQueue::slot_barrier(SlotRequest request) {
    VideoSlotJob job{request, {}};
    auto result = job.done.get_future();
    {
        std::lock_guard lock(mutex_);
        if (closed_)
            return false;
        if (request == SlotRequest::Load) {
            // Keep synchronous writes ordered. The single producer waits for each
            // writeback, so normally only droppable presents and draws remain.
            std::erase_if(jobs_, [](const VideoWork& work) {
                const auto* draw = std::get_if<VideoRender>(&work);
                return std::holds_alternative<VideoState>(work) || (draw && !draw->done);
            });
        }
        jobs_.emplace_back(std::move(job));
    }
    ready_.notify_one();
    try {
        return result.get();
    } catch (const std::future_error&) {
        // Closing the window can discard an unconsumed job, breaking its promise.
        return false;
    }
}

bool VideoQueue::reset_for_load() {
    if (!slot_barrier(SlotRequest::Load))
        return false;
    std::lock_guard lock(input_mutex_);
    input_ = input_p2_ = {};
    pressed_ = pressed_p2_ = 0;
    coin_ = coin_pressed_ = coin_p2_ = coin_p2_pressed_ = false;
    requests.fetch_and(ToggleFps);
    return true;
}

void VideoQueue::publish_input(const dream::maple::ControllerState& pad1,
                               const dream::maple::ControllerState& pad2, bool coin1, bool coin2) {
    std::lock_guard lock(input_mutex_);
    pressed_ |= static_cast<std::uint16_t>(input_.buttons & ~pad1.buttons);
    pressed_p2_ |= static_cast<std::uint16_t>(input_p2_.buttons & ~pad2.buttons);
    coin_pressed_ |= !coin_ && coin1;
    coin_p2_pressed_ |= !coin_p2_ && coin2;
    input_ = pad1;
    input_p2_ = pad2;
    coin_ = coin1;
    coin_p2_ = coin2;
}

dream::maple::ControllerState VideoQueue::read_input(dream::maple::ControllerState& pad2,
                                                     bool& coin1, bool& coin2) {
    std::lock_guard lock(input_mutex_);
    auto pad1 = input_;
    pad1.buttons &= static_cast<std::uint16_t>(~pressed_);
    pressed_ = 0;
    pad2 = input_p2_;
    pad2.buttons &= static_cast<std::uint16_t>(~pressed_p2_);
    pressed_p2_ = 0;
    coin1 = coin_ || coin_pressed_;
    coin_pressed_ = false;
    coin2 = coin_p2_ || coin_p2_pressed_;
    coin_p2_pressed_ = false;
    return pad1;
}

}  // namespace dream::boot
