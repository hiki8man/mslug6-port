#pragma once

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <future>
#include <memory>
#include <mutex>
#include <variant>
#include <vector>

#include "dream/runtime/maple/maple.h"
#include "dream/runtime/mem/dc_memory.h"

#include "patches/patches.h"

namespace dream::boot {

constexpr unsigned kVideoPageSize = 4096;
constexpr std::size_t kRenderTargetCount = 8;
using VideoPage = std::array<std::uint8_t, kVideoPageSize>;
using VideoPages =
    std::array<std::shared_ptr<const VideoPage>, dream::mem::DcMemory::kVramSize / kVideoPageSize>;

// Published frames own their view of VRAM. Clean pages can be shared even when the consumer
// skips a frame. The dirty bitmap and live VRAM belong to the emulation thread.
class VideoSnapshots {
public:
    std::shared_ptr<const VideoPages> capture(dream::mem::DcMemory& memory);

private:
    std::shared_ptr<const VideoPages> pages_;
};

struct VideoState {
    std::array<std::uint32_t, 0x2000 / sizeof(std::uint32_t)> regs{};
    std::shared_ptr<const VideoPages> pages;
    std::uint64_t frame = 0;
};

struct VideoRender {
    VideoState state;
    std::vector<std::uint32_t> stream;
    std::uint32_t address = 0;
    dream::mem::DcMemory* writeback = nullptr;  // borrowed while the producer waits
    std::shared_ptr<std::promise<bool>> done;
    std::vector<RenderBackgroundPatch> background_patches;
    std::vector<std::uint32_t> sprite_groups;
};

enum class SlotRequest { None, Save, Load };
enum class SlotNotice { None, Saved, Loaded, Empty, Failed };

// The renderer owns the displayed pixels. Serialize checkpoint work with its other
// jobs so neither a pending draw nor an old scan-out can leak across a restore.
struct VideoSlotJob {
    SlotRequest request;
    std::promise<bool> done;
};
using VideoWork = std::variant<VideoRender, VideoState, VideoSlotJob>;

// The guest submits draws and scan-outs. The consumer can drop stale work, but
// synchronous draws are barriers because the guest waits for their writeback.
class VideoQueue {
public:
    enum Request : unsigned { ToggleFps = 1, Screenshot = 2, Capture = 4 };
    enum class TakeStatus { Work, Timeout, Closed };

    bool enqueue(VideoRender draw);
    void scan_out(VideoState display);
    TakeStatus take_or_timeout(VideoWork& work, int timeout_ms);
    void notify();
    bool take(VideoWork& work);
    void close(bool discard = false);

    // Called by the emulation thread at a resumable guest boundary.
    bool save_frame() { return slot_barrier(SlotRequest::Save); }
    bool reset_for_load();
    void slot_notice(SlotNotice notice) { notice_.store(notice); }
    SlotNotice take_slot_notice() { return notice_.exchange(SlotNotice::None); }
    std::atomic<SlotRequest> slot_request{SlotRequest::None};

    void publish_input(const dream::maple::ControllerState& pad1,
                       const dream::maple::ControllerState& pad2, bool coin1, bool coin2);
    dream::maple::ControllerState read_input(dream::maple::ControllerState& pad2, bool& coin1,
                                             bool& coin2);

    std::uint64_t skipped_renders = 0;
    std::uint64_t skipped_presents = 0;
    std::atomic<std::uint64_t> guest_cycles{0};
    std::atomic<unsigned> requests{0};

private:
    bool slot_barrier(SlotRequest request);
    std::atomic<SlotNotice> notice_{SlotNotice::None};
    std::mutex mutex_;
    std::mutex input_mutex_;
    std::condition_variable ready_;
    std::deque<VideoWork> jobs_;
    bool closed_ = false;
    dream::maple::ControllerState input_{};
    dream::maple::ControllerState input_p2_{};
    std::uint16_t pressed_ = 0;
    std::uint16_t pressed_p2_ = 0;
    bool coin_ = false;
    bool coin_pressed_ = false;
    bool coin_p2_ = false;
    bool coin_p2_pressed_ = false;
};

}  // namespace dream::boot
