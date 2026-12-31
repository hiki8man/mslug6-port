#pragma once

#include <cstddef>
#include <cstdint>

namespace dream::mem {

enum class Bank : unsigned { Ram, Vram, Aram };

#if defined(AW_AOT_CLIENT) && defined(DREAM_NETPLAY)
struct WriteWatch;
extern "C" __declspec(dllimport) WriteWatch* aw_active_write_watch() noexcept;
#endif

// The SH-4 and ARM7 execute on one emulation thread. The owner installs this
// hook only while advancing a speculative or recoverable step.
struct WriteWatch {
#ifdef DREAM_NETPLAY
    static constexpr unsigned block = 256;
    struct Range {
        const std::uint8_t* base;
        std::size_t size;
        std::uint64_t* seen;
    };
    Range ranges[3]{};
#ifdef AW_AOT_CLIENT
    // The host owns the active rollback step. A second DLL-local TLS slot would
    // silently lose the first writes performed by translated SH-4 code.
    static WriteWatch* current() noexcept { return aw_active_write_watch(); }
#else
    inline static thread_local WriteWatch* active = nullptr;
    static WriteWatch* current() noexcept { return active; }
#endif
    bool audio_sampled = false;
    virtual void capture(Bank bank, unsigned index) = 0;
    virtual void upload(unsigned) {}

    static __forceinline void before(Bank bank, const std::uint8_t* base, std::size_t off,
                                     std::size_t len) {
        before(current(), bank, base, off, len);
    }

private:
    static __forceinline void before(WriteWatch* log, Bank bank, const std::uint8_t* base,
                                     std::size_t off, std::size_t len) {
        if (!log || !len)
            return;
        const auto& range = log->ranges[static_cast<unsigned>(bank)];
        if (base != range.base || off >= range.size)
            return;
        const auto index = static_cast<unsigned>(off / block);
        if (len <= block - off % block &&
            (range.seen[index / 64] & (std::uint64_t{1} << (index % 64))))
            return;
        log->remember(bank, range, off, len);
    }

    __declspec(noinline) void remember(Bank bank, const Range& range, std::size_t off,
                                       std::size_t len) {
        const auto end = off + (len > range.size - off ? range.size - off : len);
        for (auto i = static_cast<unsigned>(off / block); i <= (end - 1) / block; ++i) {
            auto& word = range.seen[i / 64];
            const auto bit = std::uint64_t{1} << (i % 64);
            if (!(word & bit)) {
                capture(bank, i);
                word |= bit;
            }
        }
    }
#else
    static void before(Bank, const std::uint8_t*, std::size_t, std::size_t) {}
#endif

public:
    // Stack-local to a single DSP pass or SQ burst. Cache the thread's slot, not
    // its value: a capture callback may change the watch before the next write.
    struct Batch {
#if defined(DREAM_NETPLAY) && !defined(AW_AOT_CLIENT)
        __forceinline void before(Bank bank, const std::uint8_t* base, std::size_t off,
                                  std::size_t len) {
            if (!slot_)
                slot_ = &active;
            WriteWatch::before(*slot_, bank, base, off, len);
        }

    private:
        WriteWatch* const* slot_ = nullptr;
#else
        void before(Bank bank, const std::uint8_t* base, std::size_t off, std::size_t len) {
            WriteWatch::before(bank, base, off, len);
        }
#endif
    };
};

}  // namespace dream::mem
