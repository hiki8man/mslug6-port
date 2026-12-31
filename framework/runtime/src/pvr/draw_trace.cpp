#include "dream/runtime/pvr/draw_trace.h"

#include <algorithm>
#include <bit>
#include <cstring>
#include <utility>

namespace dream::pvr {

thread_local DrawTrace* DrawTrace::active_ = nullptr;
thread_local bool DrawTrace::paused_ = false;
std::atomic<unsigned> DrawTrace::observing_{0};

void DrawTrace::set_active(DrawTrace* trace) noexcept {
    // Count threads, not scopes. The counter publishes no observer data.
    if (trace && !active_)
        observing_.fetch_add(1, std::memory_order_relaxed);
    else if (!trace && active_)
        observing_.fetch_sub(1, std::memory_order_relaxed);
    active_ = trace;
}

// Only nonempty, in-bounds ranges reach these helpers. Using an inclusive
// last bit avoids shifting by 32 for a range ending at a word boundary.
template <bool Mark>
void DrawTrace::Owners::change(unsigned first, unsigned count) noexcept {
    const auto last = first + count - 1;
    const auto begin = first / 32, end = last / 32;
    const auto low = ~0u << (first % 32), high = ~0u >> (31 - last % 32);
    const auto update = [&](unsigned i, unsigned mask) {
        if constexpr (Mark)
            words[i] |= mask;
        else
            words[i] &= ~mask;
    };
    if (begin == end)
        return update(begin, low & high);
    update(begin, low);
    std::fill(words.begin() + begin + 1, words.begin() + end, Mark ? ~0u : 0u);
    update(end, high);
}

bool DrawTrace::Owners::all(unsigned first, unsigned count) const noexcept {
    const auto last = first + count - 1;
    const auto begin = first / 32, end = last / 32;
    const auto low = ~0u << (first % 32), high = ~0u >> (31 - last % 32);
    if (begin == end)
        return (words[begin] & (low & high)) == (low & high);
    if ((words[begin] & low) != low || (words[end] & high) != high)
        return false;
    for (auto i = begin + 1; i < end; ++i)
        if (words[i] != ~0u)
            return false;
    return true;
}

DrawTrace::ReplayScope::ReplayScope(bool correcting) noexcept {
    auto* t = current();
    if (!correcting || !t || t->policy_ == Policy::Observe || t->strip_ || paused_)
        return;
    if (!t->skipped_) {
        t->event(Replay);
        t->skipped_ = true;
    }
    saved_ = t;
    paused_ = true;
    set_active(nullptr);
}

DrawTrace::ReplayScope::~ReplayScope() {
    if (saved_) {
        set_active(saved_);
        paused_ = false;
    }
}

DrawTrace::DrawTrace(std::FILE* file) noexcept
    : previous_(active_), file_(file), good_(file && std::endian::native == std::endian::little) {
#ifdef DREAM_NO_DRAW_TRACE
    good_ = false;
#endif
    write("AW3B0001", 8);
    set_active(good_ ? this : nullptr);
}

DrawTrace::DrawTrace(Listener listener, void* context, bool native_strips) noexcept
    : previous_(active_),
      file_(nullptr),
      good_(listener && std::endian::native == std::endian::little),
      native_strips_(native_strips && good_),
      listener_(listener),
      context_(context) {
#if defined(DREAM_NO_DRAW_TRACE) && !defined(DREAM_NINJA_LIVE)
    good_ = false;
#endif
    set_active(good_ ? this : nullptr);
}

DrawTrace::~DrawTrace() {
    event(Finish);
    set_active(previous_);
}

void DrawTrace::write(const void* data, std::size_t bytes) noexcept {
    if (good_ && bytes && std::fwrite(data, 1, bytes, file_) != bytes)
        good_ = false;
}

void DrawTrace::Strip::publish(bool complete) noexcept {
    auto& t = *trace_;
    t.strip_ = nullptr;
    trace_ = nullptr;
    if (!prepared_.empty()) {
        if (complete && count_ == 1 + prepared_.size() / 32) {
            // Only the material comes from the flushed RAM. The independent
            // vertex packet snapshot is still checked against the final FIFO.
            std::uint32_t fields[6] = {offset_, queue_};
            std::memcpy(fields + 2, ram_ + offset_, 16);
            t.listener_(t.context_, PackedStrip, {fields, 6}, prepared_);
            return;
        }
        // A physical discontinuity, nested transfer or early exit must
        // restore the ordinary inputs before draining any completed stores.
        const std::uint32_t fields[] = {queue_, 32, 1};
        t.listener_(t.context_, Inputs, {fields, 3}, prepared_);
    }
    if (!count_)
        return;
    // sq_flush reports the actual physical address *before* storing. By
    // this point the whole run (or the prefix before a break) has landed.
    const auto bytes = std::as_bytes(std::span{ram_ + offset_, count_ * 32u});
    if (complete) {
        const std::uint32_t fields[] = {offset_, queue_};
        t.listener_(t.context_, NativeStrip, {fields, 2}, bytes);
    } else {
        for (std::uint32_t i = 0; i < bytes.size(); i += 32) {
            const std::uint32_t fields[] = {offset_ + i, queue_ + i};
            t.listener_(t.context_, Store, {fields, 2}, bytes.subspan(i, 32));
        }
    }
}

void DrawTrace::store(std::uint32_t offset, std::uint32_t queue,
                      const std::uint32_t* words) noexcept {
    // A PREF is also used to clear RAM or copy unrelated data. Only retain
    // bursts at a reviewed SDK cursor. Other writes invalidate past owners.
    const auto slot = offset >> 5;
    if (slot >= Owners::slots || (offset & 31u)) {
        event(Gap, {Store});
        return;
    }
    if (transferring_) {
        event(Gap, {Store});
        return;
    }
    const bool owned = remaining_ && queue == next_;
    if (kamui() && !ninja()) {
        // The command source is the final Kamui RAM list, not a second
        // snapshot of each request. An unrelated PREF revokes the mark.
        tracked_.set(slot, owned);
        if (owned) {
            next_ += 32;
            --remaining_;
        }
        return;
    }
    // Drain before a remap, wrap or unrelated write can replace an earlier
    // burst. The rest of this draw then follows the normal Store path.
    if (strip_ && (!owned || (strip_->count_ && offset != strip_->offset_ + strip_->count_ * 32))) {
        strip_->publish(false);
        // The listener clears the cursor on allocation failure.
        if (!remaining_)
            return;
    }
    if (owned) {
        if (strip_) {
            if (!strip_->count_)
                strip_->offset_ = offset;
            ++strip_->count_;
        } else {
            event(Store, {offset, queue}, {words, 8});
            if (!remaining_)
                return;
        }
        tracked_.set(slot, true);
        next_ += 32;
        --remaining_;
    } else if (tracked_.test(slot)) {
        event(Invalidate, {offset});
        tracked_.set(slot, false);
    }
}

bool DrawTrace::reserve_run(std::uint32_t offset, std::uint32_t queue, unsigned count) noexcept {
    // The preflighted output has no callbacks or device writes. Publication
    // remains deferred to Strip::finish(), after the last RAM write.
    if (!ninja() || !strip_ || transferring_ || !count || next_ != queue || remaining_ != count ||
        offset % 32 || offset >= 0x1000000u || count > (0x1000000u - offset) / 32 ||
        (strip_->count_ && offset != strip_->offset_ + strip_->count_ * 32))
        return false;
    if (!strip_->count_)
        strip_->offset_ = offset;
    strip_->count_ += count;
    tracked_.change<true>(offset / 32, count);
    next_ += count * 32;
    remaining_ = 0;
    ++bulk.sq_runs;
    bulk.sq_packets += count;
    return true;
}

void DrawTrace::begin_transfer() noexcept {
    if (transferring_)
        event(Gap, {Dma});
    transferring_ = true;
}

void DrawTrace::transfer(std::uint32_t first, std::uint32_t src, std::uint32_t packets,
                         std::span<const std::uint32_t> stream) noexcept {
    if (!std::exchange(transferring_, false) || (src & 31u) || src >> 26 != 3 ||
        packets > (0x10000000u - src) / 32 || packets > 131072 || first > stream.size() ||
        stream.size() - first != packets * 8u) {
        event(Gap, {Dma});
        return;
    }
    while (packets) {
        const auto offset = src & 0xffffffu;
        const auto count = std::min(packets, (0x1000000u - offset) / 32u);
        event(KamuiList, {first, offset / 32}, stream.subspan(first, count * 8));
        tracked_.change<false>(offset / 32, count);
        packets -= count;
        src += count * 32;
        first += count * 8;
    }
}

void DrawTrace::direct(std::uint32_t first, std::uint32_t queue,
                       std::span<const std::uint32_t> stream) noexcept {
    if (!std::exchange(transferring_, false) || first > stream.size() ||
        stream.size() - first != 8) {
        event(Gap, {Direct});
        return;
    }
    event(Direct, {first, queue}, stream.last(8));
}

void DrawTrace::bytes(Event tag, std::initializer_list<std::uint32_t> metadata,
                      std::span<const std::byte> payload) noexcept {
    if (!good_)
        return;
    if (transferring_) {
        transferring_ = false;
        if (tag != Gap)
            event(Gap, {Dma});
    }
    if (strip_)
        strip_->publish(false);
    skipped_ = false;
    if (tag == Reset || tag == Restore || tag == Gap || tag == Replay) {
        clear_cursor();
    } else if (tag == Request) {
        remaining_ = 0;
    }
    if (tag == Destination && metadata.size() == 2) {
        next_ = metadata.begin()[0];
        remaining_ = metadata.begin()[1];
        if ((next_ & 0xfc00001fu) != 0xe0000000u || remaining_ > (0xe4000000u - next_) / 32)
            remaining_ = 0;
    }
    if (tag == Direct && metadata.size() == 2 && remaining_ && metadata.begin()[1] == next_) {
        next_ += 32;
        --remaining_;
        if (kamui())
            tag = KamuiDirect;
    }
    if (tag == Clipped) {
        // Destination counted the source vertices. A clip can remove all of
        // them, add intersections, or split the strip. Keep the same cursor.
        if (metadata.size() != 2 || !remaining_ || metadata.begin()[0] != next_ - 32 ||
            metadata.begin()[1] > (0xe4000000u - next_) / 32 ||
            payload.size() != metadata.begin()[1] * 32u) {
            event(Gap, {Clipped});
            return;
        }
        remaining_ = metadata.begin()[1];
    }
    if (payload.size() % 4 || metadata.size() > 0xffffffu ||
        payload.size() / 4 > 0xffffffu - metadata.size()) {
        event(Gap, {tag});
        return;
    }
    if (listener_) {
        listener_(context_, tag, {metadata.begin(), metadata.size()}, payload);
        return;
    }
    const auto size = static_cast<std::uint32_t>(metadata.size() + payload.size() / 4);
    const std::uint32_t header = tag | (size << 8);
    write(&header, sizeof header);
    write(metadata.begin(), metadata.size() * sizeof(std::uint32_t));
    write(payload.data(), payload.size_bytes());
}

}  // namespace dream::pvr
