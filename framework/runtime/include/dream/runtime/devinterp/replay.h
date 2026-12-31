// Comparing one guest function against the interpreter (WP1.5, WP3.2).
//
// The differential harness compares a hand-written program against the oracle with chosen inputs.
// Bring-up needs the same question asked of a real run: which of the thousands of functions a title
// executes does the emitter get wrong? Two earlier attempts answer something else.
//
//   * Comparing whole runs breaks down once interrupts start, because the two engines deliver them
//     at different instructions by design (docs/differential-harness.md).
//   * Hiding a function so the interpreter runs it instead cannot redirect a call the emitter
//     resolved statically, which is most of them (docs/runtime-devinterp.md).
//
// Only the translated call owns the machine. Record its guest bus transactions, then give
// the interpreter a private CPU and a data bus that consumes that record. No second MMIO
// access, FIFO submission, scheduler invocation, RAM store or write-watch notification.
// Calls that cross a scheduler poll, trap or non-local return are excluded explicitly.
#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <unordered_set>
#include <vector>

#include "dream/runtime/mem/dc_memory.h"
#include "dream/runtime/sh4/ctx.h"

namespace dream::devinterp {

struct Divergence {
    std::uint32_t function = 0;
    std::string what;  // which register or store differed, and both values
};

class Replay {
public:
    Replay(sh4::Ctx& ctx, mem::DcMemory& memory) : ctx_(ctx), memory_(memory) {}
    ~Replay();
    Replay(const Replay&) = delete;
    Replay& operator=(const Replay&) = delete;

    // Called at the entry and the exit of a guest function by hooks the emitter plants under
    // --replay-hooks. Nested calls are ignored: only the outermost function under comparison is
    // replayed, because replaying it replays everything it called.
    void enter(std::uint32_t function, std::uint32_t assumed_mode = 0);
    void exit(std::uint32_t function, bool unwinding = false);
    void interrupt(const sh4::Ctx& ctx);

    // Points at the run's delivered-interrupt count. A call that took an interrupt while it ran
    // cannot be compared: the handler's work is in the translated run's stores and the replay does
    // not deliver one, so the two would differ for a reason that is not a bug.
    const std::uint64_t* interrupts = nullptr;

    // Compare only these functions; empty means every function. Keeps the cost bearable on a run
    // that executes millions of calls.
    std::vector<std::uint32_t> only;
    // Self-check: replay the function through the *translated* code again instead of the
    // interpreter. Everything else is identical, so a disagreement in this mode is a bug in the
    // harness and not in the emitter, and any finding it reports is worth nothing until this
    // reports nothing.
    bool self_check = false;
    // Stop the run at the first disagreement rather than counting them.
    bool stop_on_divergence = true;

    std::uint64_t compared = 0, skipped_device = 0, skipped_interrupt = 0, skipped_nonlocal = 0,
                  skipped_too_long = 0;
    std::uint64_t bus_calls = 0, sq_bursts = 0;
    // Calls that arrived in a floating-point mode other than the one the function was compiled for.
    // This needs no replay at all: the emitter's assumption travels with the hook and is checked
    // against FPSCR on the way in, so one run names every function the inference got wrong.
    std::uint64_t mode_mismatches = 0;
    std::vector<std::uint32_t> mode_mismatch_functions;
    // A comparison that has journalled more than this is abandoned: it is almost certainly a
    // function that does not return for a long time, and holding memory hostage for it would stop
    // anything else being compared.
    static constexpr std::size_t kJournalLimit = 20000;
    const std::vector<Divergence>& divergences() const noexcept { return divergences_; }

private:
    friend class mem::DcMemory;
    friend void set_replay(Replay* r) noexcept;
    class Bus;
    struct Access {
        std::uint32_t address;
        unsigned size;  // 32 denotes PREF and value indexes packets_
        bool write;
        std::uint64_t value;
    };
    using Packet = std::array<std::uint32_t, 8>;
    std::uint64_t capture(std::uint32_t a, unsigned size, bool write, std::uint64_t v = 0);
    void detach() noexcept;
    void enter_impl(std::uint32_t function);
    bool wanted(std::uint32_t function) const;
    // Compares the interpreted exit against the translated one, appending to divergences_.
    void compare(std::uint32_t function, const sh4::Ctx& interpreted, const std::string& bus_error);

    sh4::Ctx& ctx_;
    mem::DcMemory& memory_;
    unsigned depth_ = 0;
    unsigned active_depth_ = 0;
    bool replaying_ = false;
    std::uint8_t* fast_read_ = nullptr;
    std::uint8_t* fast_write_ = nullptr;
    std::uint32_t entry_sq_[2][8]{};
    std::vector<Access> events_;
    std::vector<Packet> packets_;
    bool bus_call_ = false;
    std::unordered_set<std::uint32_t> too_long_;
    std::uint32_t active_ = 0;
    sh4::Ctx entry_{};
    std::uint64_t entry_interrupts_ = 0;
    std::vector<Divergence> divergences_;
};

// The run's replay harness, when one is installed. Null in a release build and whenever the
// launcher was not asked for it.
Replay* replay() noexcept;
void set_replay(Replay* r) noexcept;

}  // namespace dream::devinterp
