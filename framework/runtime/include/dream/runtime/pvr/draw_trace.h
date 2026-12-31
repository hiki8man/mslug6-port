#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <span>

namespace dream::pvr {

// One scoped observer per simulation thread. File and synchronous listener
// are alternative sinks. Never keep either in a checkpoint.
class DrawTrace {
    // One bit per 32-byte burst in the 16 MiB main RAM mirror. A copy of
    // this map belongs to a preview, never to a guest checkpoint.
    struct alignas(std::size_t) Owners {
        static constexpr unsigned slots = 1u << 19;
        std::array<std::uint32_t, slots / 32> words{};

        bool test(unsigned slot) const noexcept { return (words[slot / 32] >> (slot % 32)) & 1u; }
        void set(unsigned slot, bool value) noexcept {
            auto& word = words[slot / 32];
            const auto bit = 1u << (slot % 32);
            word = value ? word | bit : word & ~bit;
        }
        template <bool Mark>
        void change(unsigned first, unsigned count) noexcept;
        bool all(unsigned first, unsigned count) const noexcept;
    };

public:
    enum Event : std::uint32_t {
        Request = 1,
        Outcome,
        Store,
        Dma,
        List,
        Render,
        Reset,
        Restore,
        VBlank,
        Destination,
        Step,
        Gap,
        Finish,
        Direct,
        Invalidate,
        Projected,
        Clipped,
        NativeStrip,  // Live listener only. Never serialized to a trace file.
        Replay,
        KamuiList,
        KamuiDirect,
        PreviewBegin,
        PreviewDiscard,
        Inputs,      // SDK source vertices. Only used by the native submission listener.
        PackedStrip  // Live only. One completed header plus independent SDK vertices.
    };
    enum Source : std::uint32_t { Active, Saved, Fallback, Legacy };
    enum Transition : std::uint32_t { Init, Clear, LegacyInit };

    explicit DrawTrace(std::FILE* file) noexcept;
    using Listener = void (*)(void*, Event, std::span<const std::uint32_t>,
                              std::span<const std::byte>) noexcept;
    DrawTrace(Listener listener, void* context, bool native_strips = false) noexcept;
    void* context(Listener fn) const noexcept { return fn == listener_ ? context_ : nullptr; }
    ~DrawTrace();
    DrawTrace(const DrawTrace&) = delete;
    DrawTrace& operator=(const DrawTrace&) = delete;

#if defined(DREAM_NO_DRAW_TRACE) && !defined(DREAM_NINJA_LIVE)
    static constexpr DrawTrace* current() noexcept { return nullptr; }
    static constexpr DrawTrace* for_burst() noexcept { return nullptr; }
#else
    static DrawTrace* current() noexcept { return active_; }
    // Avoid an emulated TLS lookup for each 32-byte SQ store when no thread
    // is observing. A nonzero count never selects another thread's listener.
    static DrawTrace* for_burst() noexcept {
        return observing_.load(std::memory_order_relaxed) ? current() : nullptr;
    }
#endif
    bool good() const noexcept { return good_; }
    // Binary traces and validation listeners must see every execution. Only
    // a live video producer may opt out of collecting corrected steps.
    enum class Policy : std::uint8_t { Observe, Live, Kamui, Ninja, NinjaPacked };
    void policy(Policy value) noexcept {
        if (listener_)
            policy_ = value;
    }
    bool packs_strips() const noexcept { return policy_ == Policy::NinjaPacked; }
    bool ninja() const noexcept { return policy_ == Policy::Ninja || packs_strips(); }
    struct Bulk {
        unsigned long long ch2_packets = 0, ch2_runs = 0, sq_packets = 0, sq_runs = 0;
    } bulk;
    bool kamui() const noexcept { return policy_ == Policy::Kamui || ninja(); }
    class ReplayScope {
    public:
        explicit ReplayScope(bool correcting) noexcept;
        ~ReplayScope();
        ReplayScope(const ReplayScope&) = delete;
        ReplayScope& operator=(const ReplayScope&) = delete;

    private:
        DrawTrace* saved_ = nullptr;
    };
    static bool paused() noexcept { return paused_ && !active_; }

    // Cancel unissued bursts without revoking earlier completed stores.
    void cancel_destination() noexcept { remaining_ = 0; }
    void clear_cursor() noexcept {
        tracked_.words.fill(0);
        next_ = remaining_ = 0;
    }

    // A speculative branch temporarily consumes the same physical SQ
    // marks as forward execution. Never put this host cursor in a save.
    class Cursor {
    public:
        void save(const DrawTrace& source) noexcept {
            tracked_ = source.tracked_;
            next_ = source.next_;
            remaining_ = source.remaining_;
        }
        void restore(DrawTrace& target) const noexcept {
            target.tracked_ = tracked_;
            target.next_ = next_;
            target.remaining_ = remaining_;
        }

    private:
        Owners tracked_;
        std::uint32_t next_ = 0, remaining_ = 0;
    };

    // Bracket a Kamui CH2 or direct SQ write. Only committed TA words may
    // describe geometry. A nested transfer, list switch or SQ store in a
    // callback invalidates the handoff, never the emulated transfer.
    void begin_transfer() noexcept;
    void transfer(std::uint32_t first, std::uint32_t src, std::uint32_t packets,
                  std::span<const std::uint32_t> stream) noexcept;
    void direct(std::uint32_t first, std::uint32_t queue,
                std::span<const std::uint32_t> stream) noexcept;
    bool owned(std::uint32_t slot) const noexcept {
        return slot < Owners::slots && tracked_.test(slot);
    }
    bool owned_run(std::uint32_t slot, std::uint32_t count) const noexcept {
        return count && slot < Owners::slots && count <= Owners::slots - slot &&
               tracked_.all(slot, count);
    }
    // For a preflighted, non-interruptible SDK emitter only. The only writes
    // to the flushed RAM area until finish() must be the observed PREFs.
    class Strip {
    public:
        // Optional packet storage belongs to the emitter and must outlive
        // this synchronous scope, including any early publication on a remap.
        Strip(const std::uint8_t* ram, std::uint32_t queue, std::uint32_t bursts,
              std::span<const std::byte> prepared = {}) noexcept;
        ~Strip() { finish(); }
        Strip(const Strip&) = delete;
        Strip& operator=(const Strip&) = delete;
        void finish() noexcept;

    private:
        friend class DrawTrace;
        void publish(bool complete) noexcept;
        DrawTrace* trace_ = nullptr;
        const std::uint8_t* ram_;
        std::span<const std::byte> prepared_;
        std::uint32_t queue_, offset_ = 0, count_ = 0;
    };
    void store(std::uint32_t offset, std::uint32_t queue, const std::uint32_t* words) noexcept;
    bool reserve_run(std::uint32_t offset, std::uint32_t queue, unsigned count) noexcept;
    // After the header PREF, before the first vertex. Each SDK output vertex
    // includes the strip marker and seven canonical words, even for polygons.
    void clipped(std::uint32_t header_queue,
                 std::span<const std::array<std::uint32_t, 8>> vertices) noexcept {
        static_assert(sizeof(std::array<std::uint32_t, 8>) == 32);
        bytes(Clipped, {header_queue, static_cast<std::uint32_t>(vertices.size())},
              std::as_bytes(vertices));
    }
    void event(Event tag, std::initializer_list<std::uint32_t> metadata = {},
               std::span<const std::uint32_t> payload = {}) noexcept {
        bytes(tag, metadata, std::as_bytes(payload));
    }
    void bytes(Event tag, std::initializer_list<std::uint32_t> metadata,
               std::span<const std::byte> payload) noexcept;

private:
    static void set_active(DrawTrace* trace) noexcept;
    static std::atomic<unsigned> observing_;
    static thread_local DrawTrace* active_;
    static thread_local bool paused_;
    DrawTrace* previous_;
    std::FILE* file_;
    bool good_;
    bool native_strips_ = false;
    Policy policy_ = Policy::Observe;
    bool skipped_ = false;
    bool transferring_ = false;
    Strip* strip_ = nullptr;
    Listener listener_ = nullptr;
    void* context_ = nullptr;
    Owners tracked_;
    std::uint32_t next_ = 0, remaining_ = 0;
    void write(const void* data, std::size_t bytes) noexcept;
};

// The no-trace build folds the whole scope away.
inline DrawTrace::Strip::Strip(const std::uint8_t* ram, std::uint32_t queue, std::uint32_t bursts,
                               std::span<const std::byte> prepared) noexcept
    : ram_(ram), queue_(queue) {
    auto* t = DrawTrace::current();
    if (t && t->native_strips_ && !t->strip_ && ram && bursts >= 3 && t->next_ == queue &&
        t->remaining_ == bursts) {
        trace_ = t;
        t->strip_ = this;
    }
    if (t && !prepared.empty()) {
        if (trace_ && t->packs_strips() && bursts >= 4 && bursts <= 256 &&
            prepared.size() == (bursts - 1) * 32u) {
            prepared_ = prepared;
        } else {
            t->bytes(Inputs, {queue, 32, 1}, prepared);
        }
    }
}

inline void DrawTrace::Strip::finish() noexcept {
    if (trace_)
        publish(trace_->remaining_ == 0);
}

}  // namespace dream::pvr
