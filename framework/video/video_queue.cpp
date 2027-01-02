#include "video/video_queue.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <stdexcept>
#include <unordered_map>
#include <utility>

#include "dream/runtime/pvr/core.h"
#include "dream/runtime/system.h"

#ifdef DREAM_NINJA_LIVE
#include "video/ninja_live.h"
#endif

namespace dream::boot {

namespace {
// Fixed-width fields only. In particular, do not serialize the host's bool or
// enum layout, nor the write-only framebuffer fields.
struct FrameHeader {
    std::uint32_t tag, flags, frame_lo, frame_hi;
    std::uint32_t width, height, address, modulus, format, concat;
};
static_assert(sizeof(FrameHeader) == 40);
constexpr std::uint32_t kFrameTag = 0x31444956;  // VID1
constexpr std::uint32_t kValid = 1, kOffscreen = 2, kEnabled = 4, kBlanked = 8;

bool valid_frame(const FrameHeader& h, std::size_t pixel_bytes) {
    // The PVR decodes up to 1024x1024. Offscreen targets can be as
    // large as 4x the native 640x480. Bound both axes before multiplying.
    if (h.tag != kFrameTag || (h.flags & ~(kValid | kOffscreen | kEnabled | kBlanked)) ||
        !h.width || !h.height || h.width > 2560 || h.height > 1920 || h.address > 0xffffff ||
        h.modulus > 2044 || h.format > 3 || h.concat > 7)
        return false;
    const bool visible = (h.flags & kValid) && !(h.flags & kBlanked);
    if (!visible)
        return !(h.flags & kOffscreen) && !pixel_bytes;
    return (h.flags & kEnabled) && pixel_bytes == h.width * h.height * sizeof(std::uint32_t);
}

// Retain the actual guest pages in VideoSnapshots::pages_. Only this draw sees
// the preserved bytes. The next scan-out or RTT must see the new contents.
void overlay_textures(VideoState& state, pvr::Core::TextureRanges ranges) {
    std::shared_ptr<VideoPages> pages;
    std::array<std::shared_ptr<VideoChunk>, kVideoChunkCount> chunks{};
    std::unordered_map<std::size_t, std::shared_ptr<VideoPage>> touched;
    for (const auto& range : ranges) {
        std::size_t offset = range.offset;
        auto bytes = range.bytes;
        if (bytes.empty())
            continue;
        if (range.palette) {
            if (offset < 0x1000 || offset >= sizeof(state.regs) ||
                bytes.size() > sizeof(state.regs) - offset)
                throw std::out_of_range("invalid palette handoff");
            std::memcpy(reinterpret_cast<std::uint8_t*>(state.regs.data()) + offset, bytes.data(),
                        bytes.size());
            continue;
        }
        constexpr auto size = kVideoPageCount * kVideoPageSize;
        if (offset >= size || bytes.size() > size - offset)
            throw std::out_of_range("invalid VRAM handoff");
        if (!pages)
            pages = std::make_shared<VideoPages>(*state.pages);
        while (!bytes.empty()) {
            const auto index = offset / kVideoPageSize;
            auto& page = touched[index];
            if (!page) {
                const auto c = index / kVideoPagesPerChunk;
                if (!chunks[c]) {
                    chunks[c] = std::make_shared<VideoChunk>(*pages->chunks[c]);
                    pages->chunks[c] = chunks[c];
                }
                page = std::make_shared<VideoPage>(*(*state.pages)[index]);
                (*chunks[c])[index % kVideoPagesPerChunk] = page;
            }
            const auto within = offset % kVideoPageSize;
            const auto n = std::min(bytes.size(), kVideoPageSize - within);
            std::memcpy(page->data() + within, bytes.data(), n);
            bytes = bytes.subspan(n);
            offset += n;
        }
    }
    if (pages)
        state.pages = std::move(pages);
}
}  // namespace

SlotData SlotFrame::encode(std::span<const std::uint32_t> pixels) const {
    const auto flags = (valid ? kValid : 0u) | (offscreen ? kOffscreen : 0u) |
                       (shown.enabled ? kEnabled : 0u) | (shown.blanked ? kBlanked : 0u);
    const FrameHeader header{kFrameTag,
                             flags,
                             static_cast<std::uint32_t>(frame),
                             static_cast<std::uint32_t>(frame >> 32),
                             shown.width,
                             shown.height,
                             shown.address,
                             shown.modulus,
                             static_cast<std::uint32_t>(shown.format),
                             shown.concat};
    if (!valid_frame(header, pixels.size_bytes()))
        return {};
    auto data = std::make_shared<SlotBytes>(sizeof header + pixels.size_bytes());
    std::memcpy(data->data(), &header, sizeof header);
    if (!pixels.empty())
        std::memcpy(data->data() + sizeof header, pixels.data(), pixels.size_bytes());
    return data;
}

bool SlotFrame::decode(const SlotBytes& data, std::vector<std::uint32_t>* pixels) {
    FrameHeader header;
    if (data.size() < sizeof header)
        return false;
    std::memcpy(&header, data.data(), sizeof header);
    const auto bytes = data.size() - sizeof header;
    if (!valid_frame(header, bytes))
        return false;
    if (pixels) {
        pixels->resize(bytes / sizeof(std::uint32_t));
        if (bytes)
            std::memcpy(pixels->data(), data.data() + sizeof header, bytes);
    }
    frame = (std::uint64_t{header.frame_hi} << 32) | header.frame_lo;
    valid = (header.flags & kValid) != 0;
    offscreen = (header.flags & kOffscreen) != 0;
    shown = {};
    shown.width = header.width;
    shown.height = header.height;
    shown.address = header.address;
    shown.modulus = header.modulus;
    shown.format = static_cast<render::FramebufferFormat>(header.format);
    shown.concat = header.concat;
    shown.enabled = (header.flags & kEnabled) != 0;
    shown.blanked = (header.flags & kBlanked) != 0;
    return true;
}

std::shared_ptr<const VideoPages> VideoSnapshots::capture(dream::mem::DcMemory& memory) {
    const auto dirty = memory.take_vram_pages();
    if (pages_ && dirty.none())
        return pages_;
    auto next = pages_ ? std::make_shared<VideoPages>(*pages_) : std::make_shared<VideoPages>();
    for (std::size_t c = 0; c < kVideoChunkCount; ++c) {
        const std::size_t base = c * kVideoPagesPerChunk;
        bool chunk_dirty = !pages_;
        if (!chunk_dirty) {
            for (std::size_t j = 0; j < kVideoPagesPerChunk; ++j) {
                if (dirty[base + j]) {
                    chunk_dirty = true;
                    break;
                }
            }
        }
        if (!chunk_dirty)
            continue;
        auto chunk = pages_ ? std::make_shared<VideoChunk>(*pages_->chunks[c])
                            : std::make_shared<VideoChunk>();
        for (std::size_t j = 0; j < kVideoPagesPerChunk; ++j) {
            if (pages_ && !dirty[base + j])
                continue;
            auto page = std::make_shared<VideoPage>();
            std::memcpy(page->data(), memory.vram() + (base + j) * kVideoPageSize, kVideoPageSize);
            (*chunk)[j] = std::move(page);
        }
        next->chunks[c] = std::move(chunk);
    }
    pages_ = std::move(next);
    return pages_;
}

VideoState VideoSnapshots::state(System& sys, const std::uint32_t* regs) {
    VideoState result;
    std::copy_n(regs, result.regs.size(), result.regs.begin());
    result.pages = capture(sys.memory);
    result.frame = sys.spg.frames();
    result.guest_cycles = sys.ctx.cycles;
    return result;
}

VideoRender VideoSnapshots::draw(System& sys, const std::uint32_t* regs,
                                 std::span<const std::uint32_t> stream, const Patches& patches,
                                 std::vector<std::uint32_t> recycled) {
    VideoRender job;
    job.state = state(sys, regs);
    job.stream = std::move(recycled);
#ifdef DREAM_NINJA_LIVE
    job.ninja = NinjaCapture::take(stream);
    if (auto* host = pvr::HostDraw::current())
        job.restored_strips = host->expanded_strips();
    if (job.ninja && !job.ninja->host.empty()) {
        job.ninja->copy_stream(stream, job.stream, compact_native);
    } else
#endif
        job.stream.assign(stream.begin(), stream.end());
    const auto target = job.state.regs[pvr::Core::kFbWSof1 / 4];
    job.address = target & 0x00FFFFFFu;
    if (!(target & 0x01000000u)) {
        if (const auto ranges = pvr::Core::screen_textures(regs); !ranges.empty())
            overlay_textures(job.state, ranges);
        job.background_patches = patches.capture_render_background(sys);
    }
    return job;
}

void VideoQueue::recycle_locked(std::vector<std::uint32_t>&& stream) {
    constexpr std::size_t kMaxPooledStreams = 6;
    if (stream.capacity() == 0 || stream_pool_.size() >= kMaxPooledStreams)
        return;
    stream.clear();
    stream_pool_.push_back(std::move(stream));
}

std::vector<std::uint32_t> VideoQueue::acquire_stream() {
    std::lock_guard lock(mutex_);
    if (stream_pool_.empty())
        return {};
    auto stream = std::move(stream_pool_.back());
    stream_pool_.pop_back();
    return stream;
}

void VideoQueue::recycle_stream(std::vector<std::uint32_t>&& stream) {
    if (stream.capacity() == 0)
        return;
    std::lock_guard lock(mutex_);
    recycle_locked(std::move(stream));
}

bool VideoQueue::enqueue(VideoRender draw, DrawPolicy policy) {
    std::lock_guard lock(mutex_);
    if (closed_)
        return false;
    if (!draw.done) {
        // Immediate draws supersede a queued repeat of the previous picture.
        // Offline scan-outs stay ordered with their individual render targets.
        if (policy == DrawPolicy::Latest && !jobs_.empty() &&
            std::holds_alternative<VideoState>(jobs_.back())) {
            jobs_.pop_back();
            ++skipped_presents;
        }
        for (auto i = jobs_.end(); i != jobs_.begin();) {
            --i;
            auto* older = std::get_if<VideoRender>(&*i);
            if (!older || older->done)
                break;
            if (policy == DrawPolicy::Latest || older->address == draw.address) {
                recycle_locked(std::move(older->stream));
                i = jobs_.erase(i);
                ++skipped_renders;
                if (policy == DrawPolicy::PerTarget)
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
            recycle_locked(std::move(std::get<VideoRender>(*discard).stream));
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
            auto* draw = std::get_if<VideoRender>(&*i);
            if (!draw)
                continue;
            if (draw->done)
                break;
            if (std::find(retained.begin(), end, draw->address) != end) {
                recycle_locked(std::move(draw->stream));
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
    // On winpthreads even a zero-duration timed wait can sleep for a timer tick.
    // The window thread polls this queue between SDL event pumps.
    if (timeout_ms > 0) {
        ready_.wait_for(lock, std::chrono::milliseconds(timeout_ms),
                        [&] { return closed_ || !jobs_.empty(); });
    }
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
    {
        std::lock_guard lock(mutex_);
        closed_ = true;
        if (discard)
            jobs_.clear();
    }
    ready_.notify_one();
}

std::future<SlotData> VideoQueue::queue_slot(SlotRequest request, SlotData image) {
    VideoSlotJob job{request, std::move(image), {}};
    auto result = job.done.get_future();
    {
        std::lock_guard lock(mutex_);
        if (closed_)
            return {};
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
    return result;
}

bool VideoQueue::reset_for_load(SlotData image) {
    if (!image || !SlotFrame{}.decode(*image))
        return false;
    auto result = queue_slot(SlotRequest::Load, std::move(image));
    try {
        if (!result.valid() || !result.get())
            return false;
    } catch (const std::future_error&) {
        // Closing the window can discard an unconsumed job, breaking its promise.
        return false;
    }
    clear_input();
    requests.fetch_and(ToggleFps);
    return true;
}

void VideoQueue::clear_input() {
    publish_input({}, {}, false, false);
}

void VideoQueue::publish_input(const dream::maple::ControllerState& pad1,
                               const dream::maple::ControllerState& pad2, bool coin1, bool coin2) {
    std::lock_guard lock(input_mutex_);
    input_ = pad1;
    input_p2_ = pad2;
    coin_ = coin1;
    coin_p2_ = coin2;
}

dream::maple::ControllerState VideoQueue::read_input(dream::maple::ControllerState& pad2,
                                                     bool& coin1, bool& coin2) const {
    std::lock_guard lock(input_mutex_);
    pad2 = input_p2_;
    coin1 = coin_;
    coin2 = coin_p2_;
    return input_;
}
void VideoQueue::read_coins(bool& coin1, bool& coin2) const {
    std::lock_guard lock(input_mutex_);
    coin1 = coin_;
    coin2 = coin_p2_;
}

}  // namespace dream::boot
