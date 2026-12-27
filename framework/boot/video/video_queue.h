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
#include <span>
#include <variant>
#include <vector>

#include "dream/render/framebuffer.h"
#include "dream/runtime/maple/maple.h"
#include "dream/runtime/mem/dc_memory.h"

#include "boot/slot_store.h"
#include "patches/patches.h"

namespace dream::boot {

constexpr unsigned kVideoPageSize = dream::mem::DcMemory::kVramPage;
constexpr std::size_t kVideoPageCount = dream::mem::DcMemory::kVramSize / kVideoPageSize;
constexpr std::size_t kVideoPagesPerChunk = 64;
constexpr std::size_t kVideoChunkCount = kVideoPageCount / kVideoPagesPerChunk;
static_assert(kVideoPageCount % kVideoPagesPerChunk == 0);
constexpr std::size_t kRenderTargetCount = 8;
using VideoPage = std::array<std::uint8_t, kVideoPageSize>;
using VideoChunk = std::array<std::shared_ptr<const VideoPage>, kVideoPagesPerChunk>;
// Two-level page table so a dirty snapshot copies 32 chunk pointers plus only
// the touched 64-page chunks instead of 2048 individual shared_ptr refcounts.
struct VideoPages {
    std::array<std::shared_ptr<const VideoChunk>, kVideoChunkCount> chunks;
    const std::shared_ptr<const VideoPage>& operator[](std::size_t i) const noexcept {
        return (*chunks[i / kVideoPagesPerChunk])[i % kVideoPagesPerChunk];
    }
    static constexpr std::size_t size() noexcept { return kVideoPageCount; }
};

struct VideoState {
    std::array<std::uint32_t, 0x2000 / sizeof(std::uint32_t)> regs{};
    std::shared_ptr<const VideoPages> pages;
    std::uint64_t frame = 0;
    std::uint64_t guest_cycles = 0;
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

// Published frames own their view of VRAM. Clean pages can be shared even when the consumer
// skips a frame. The dirty bitmap and live VRAM belong to the emulation thread.
class VideoSnapshots {
public:
    std::shared_ptr<const VideoPages> capture(dream::mem::DcMemory& memory);
    VideoState state(System& sys, const std::uint32_t* regs);
    VideoRender draw(System& sys, const std::uint32_t* regs, std::span<const std::uint32_t> stream,
                     const Patches& patches, std::vector<std::uint32_t> recycled = {});

private:
    std::shared_ptr<const VideoPages> pages_;
};

enum class SlotRequest : std::uint8_t { None, Save, Load };
enum class SlotNotice : std::uint8_t {
    None,
    Selected,
    SelectionFailed,
    Saving,
    Saved,
    Loaded,
    Empty,
    Failed,
    DiskFailed,
    Incompatible,
    UnsupportedFormat,
    Corrupt,
    InvalidLayout,
    InvalidResume,
    InvalidPreview,
    Upgraded,
    UpgradeFailed
};

// Publish the operation and its slot as one unit across the event, guest and render threads.
template <class Kind>
struct SlotMessage {
    Kind kind{};
    std::uint8_t number = 0;
};

// The CPU-visible scanout can lag behind the most recent GPU draw. Keep its
// actual dimensions and pixels so that restoring while paused is lossless.
struct SlotFrame {
    render::FramebufferInfo shown;
    std::uint64_t frame = 0;
    bool valid = false;
    bool offscreen = false;

    SlotData encode(std::span<const std::uint32_t> pixels) const;
    // Omit pixels to validate a disk image before touching the live queue.
    bool decode(const SlotBytes& data, std::vector<std::uint32_t>* pixels = nullptr);
};

// The renderer owns the displayed pixels. Serialize checkpoint work with its other
// jobs so neither a pending draw nor an old scan-out can leak across a restore.
struct VideoSlotJob {
    SlotRequest request;
    SlotData from_disk;
    std::promise<SlotData> done;  // Null on failure, otherwise the active immutable image.
};
using VideoWork = std::variant<VideoRender, VideoState, VideoSlotJob>;

// The guest submits draws and scan-outs. The consumer can drop stale work, but
// synchronous draws are barriers because the guest waits for their writeback.
class VideoQueue {
public:
    enum Request : unsigned { ToggleFps = 1, Screenshot = 2, Capture = 4 };
    enum class TakeStatus { Work, Timeout, Closed };

    // Reuse TA command stream buffers between guest producer and render consumer.
    std::vector<std::uint32_t> acquire_stream();
    void recycle_stream(std::vector<std::uint32_t>&& stream);
    // Latest is for a draw that will be presented immediately, with no separate scan-out.
    enum class DrawPolicy { PerTarget, Latest };
    bool enqueue(VideoRender draw, DrawPolicy policy = DrawPolicy::PerTarget);
    void scan_out(VideoState display);
    TakeStatus take_or_timeout(VideoWork& work, int timeout_ms);
    void notify();
    bool take(VideoWork& work);
    void close(bool discard = false);

    // Called by the emulation thread at a resumable guest boundary.
    bool save_frame(SlotData& out);
    bool save_frame() { return slot_barrier(SlotRequest::Save, {}) != nullptr; }
    bool reset_for_load(SlotData from_disk = {});
    bool request_slot(SlotRequest kind, unsigned number) {
        SlotMessage<SlotRequest> idle{};
        return valid_slot(number) && kind != SlotRequest::None &&
               slot_request_.compare_exchange_strong(idle,
                                                     {kind, static_cast<std::uint8_t>(number)});
    }
    bool slot_requested() const {
        return slot_request_.load(std::memory_order_relaxed).kind != SlotRequest::None;
    }
    SlotMessage<SlotRequest> take_slot_request() { return slot_request_.exchange({}); }
    void slot_notice(SlotNotice kind, unsigned number) {
        notice_.store({kind, static_cast<std::uint8_t>(number)});
    }
    SlotMessage<SlotNotice> take_slot_notice() { return notice_.exchange({}); }

    void clear_input();
    std::uint64_t input_request_seq() const;
    // Wakes the window thread to run a fresh poll before VBlank reads input.
    void request_input_poll(int timeout_ms = 1);
    void wait_for_input_poll(int timeout_ms);
    void ack_input_poll(std::uint64_t seq);
    // Each poll replaces both panels. A stalled guest samples only the latest
    // switch positions, even if many polls ran between two VBlanks.
    void publish_input(const dream::maple::ControllerState& pad1,
                       const dream::maple::ControllerState& pad2, bool coin1, bool coin2);
    dream::maple::ControllerState read_input(dream::maple::ControllerState& pad2, bool& coin1,
                                             bool& coin2) const;

    std::uint64_t skipped_renders = 0;
    std::uint64_t skipped_presents = 0;
    std::atomic<unsigned> requests{0};

private:
    void recycle_locked(std::vector<std::uint32_t>&& stream);
    SlotData slot_barrier(SlotRequest request, SlotData from_disk);
    std::atomic<SlotMessage<SlotRequest>> slot_request_{};
    std::atomic<SlotMessage<SlotNotice>> notice_{};
    std::mutex mutex_;
    mutable std::mutex input_mutex_;
    std::condition_variable ready_;
    std::condition_variable input_request_cv_;
    std::condition_variable input_ready_cv_;
    std::deque<VideoWork> jobs_;
    std::vector<std::vector<std::uint32_t>> stream_pool_;
    bool closed_ = false;
    bool input_poll_closed_ = false;
    std::uint64_t input_request_seq_ = 0;
    std::uint64_t input_publish_seq_ = 0;
    dream::maple::ControllerState input_{};
    dream::maple::ControllerState input_p2_{};
    bool coin_ = false;
    bool coin_p2_ = false;
};

}  // namespace dream::boot
