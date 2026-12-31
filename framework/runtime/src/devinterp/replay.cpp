// See replay.h.
#include "dream/runtime/devinterp/replay.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "dream/runtime/devinterp/interpreter.h"
#include "dream/runtime/fenv.h"
#include "dream/runtime/sh4/abi.h"
#include "dream/runtime/sh4/ops.h"

namespace dream::devinterp {

namespace {
Replay* g_replay = nullptr;

// Formats a disagreement so the line says which value came from which engine, in that order.
std::string differs(const std::string& name, std::uint64_t translated, std::uint64_t interpreted) {
    char buf[160];
    std::snprintf(buf, sizeof buf, "%s: translated %016llx, interpreted %016llx", name.c_str(),
                  static_cast<unsigned long long>(translated),
                  static_cast<unsigned long long>(interpreted));
    return buf;
}
}  // namespace

Replay* replay() noexcept {
    return g_replay;
}
void set_replay(Replay* r) noexcept {
    if (g_replay && g_replay != r) {
        g_replay->detach();
        g_replay->depth_ = 0;
    }
    g_replay = r;
}

bool Replay::wanted(std::uint32_t function) const {
    if (only.empty())
        return true;
    return std::find(only.begin(), only.end(), function) != only.end();
}

void Replay::enter(std::uint32_t function, std::uint32_t assumed_mode) {
    // Checked on every call, whether or not this function is being compared: it costs two tests and
    // it answers the question the comparison only hints at.
    if (!replaying_ && assumed_mode != 0) {
        const bool pr_known = (assumed_mode & 1u) != 0, sz_known = (assumed_mode & 4u) != 0;
        const unsigned pr = (assumed_mode >> 1) & 1u, sz = (assumed_mode >> 3) & 1u;
        const unsigned real_pr = (ctx_.fpscr >> 19) & 1u, real_sz = (ctx_.fpscr >> 20) & 1u;
        if ((pr_known && pr != real_pr) || (sz_known && sz != real_sz)) {
            ++mode_mismatches;
            if (std::find(mode_mismatch_functions.begin(), mode_mismatch_functions.end(),
                          function) == mode_mismatch_functions.end()) {
                mode_mismatch_functions.push_back(function);
                std::fprintf(stderr,
                             "replay: fn_%08x compiled for pr=%u sz=%u, entered with pr=%u sz=%u\n",
                             function, pr, sz, real_pr, real_sz);
            }
        }
    }
    return enter_impl(function);
}

Replay::~Replay() {
    detach();
    if (g_replay == this)
        g_replay = nullptr;
}

void Replay::detach() noexcept {
    if (!active_)
        return;
    memory_.recording_ = nullptr;
    memory_.fast_ram_read_ = fast_read_;
    memory_.fast_ram_write_ = fast_write_;
    active_ = 0;
}

void Replay::interrupt(const sh4::Ctx& ctx) {
    // Even a masked poll can run DMA or change the next deadline. Do not
    // capture that work as though it were guest load/store instructions.
    if (&ctx == &ctx_ && active_) {
        ++skipped_interrupt;
        detach();
    }
}

void Replay::enter_impl(std::uint32_t function) {
    if (replaying_)
        return;
    ++depth_;
    if (active_ || !function || !wanted(function) || too_long_.count(function))
        return;
    active_ = function;
    active_depth_ = depth_;
    entry_ = ctx_;
    entry_interrupts_ = interrupts ? *interrupts : 0;
    events_.clear();
    packets_.clear();
    bus_call_ = false;
    std::memcpy(entry_sq_, memory_.sq_, sizeof entry_sq_);
    // Make all data accesses observable. In particular, DMA launched by a
    // register write can change a later RAM read without an SH-4 store.
    fast_read_ = memory_.fast_ram_read_;
    fast_write_ = memory_.fast_ram_write_;
    memory_.fast_ram_read_ = memory_.fast_ram_write_ = nullptr;
    memory_.recording_ = this;
}

std::uint64_t Replay::capture(std::uint32_t a, unsigned size, bool write, std::uint64_t v) {
    // A single logical transaction may perform nested memory accesses inside
    // a device. Only the outer operation belongs to the guest instruction.
    memory_.recording_ = nullptr;
    const auto owner = active_;
    if (events_.size() >= kJournalLimit) {
        ++skipped_too_long;
        too_long_.insert(active_);
        detach();
    }
    bus_call_ |= !Memory::is_fast_ram(a);
    if (size == 32) {
        v = packets_.size();
        auto& packet = packets_.emplace_back();
        std::memcpy(packet.data(), memory_.sq_[(a >> 5) & 1], sizeof packet);
        memory_.sq_flush(a);
    } else if (write) {
        switch (size) {
            case 1:
                memory_.write8(a, static_cast<std::uint8_t>(v));
                break;
            case 2:
                memory_.write16(a, static_cast<std::uint16_t>(v));
                break;
            case 4:
                memory_.write32(a, static_cast<std::uint32_t>(v));
                break;
            case 8:
                memory_.write64(a, v);
                break;
        }
    } else {
        switch (size) {
            case 1:
                v = memory_.read8(a);
                break;
            case 2:
                v = memory_.read16(a);
                break;
            case 4:
                v = memory_.read32(a);
                break;
            case 8:
                v = memory_.read64(a);
                break;
        }
    }
    if (active_ == owner) {
        events_.push_back({a, size, write, v});
        memory_.recording_ = this;
    }
    return v;
}

// Replay writes never reach DcMemory. The two queues retain untouched lanes
// across PREF. The memory bus supplies the values actually returned by the
// live pass, including status reads with destructive semantics.
class Replay::Bus final : public Memory, public sh4::Hooks {
public:
    explicit Bus(Replay& log) : log_(log), saved_(sh4::hooks()), host_(fenv::current()) {
        std::memcpy(sq_, log.entry_sq_, sizeof sq_);
        // Code is fetched from the post-call RAM image. Do not certify a
        // call that overwrote its own instructions (including RAM aliases).
        for (const auto& e : log.events_)
            if (e.write && is_fast_ram(e.address))
                for (unsigned i = 0; i < e.size; ++i) modified_.insert((e.address + i) & 0xfffffeu);
        sh4::set_hooks(this);
        fenv::apply(fenv::from_fpscr(log.entry_.fpscr));
        log.replaying_ = true;
    }
    ~Bus() override {
        log_.replaying_ = false;
        sh4::set_hooks(saved_);
        fenv::apply(host_);
    }

    struct Boundary {};
    struct Unsupported {};
    struct Mismatch {
        std::string what;
    };
    void on_poll(sh4::Ctx&, Memory&) override { throw Boundary{}; }
    void on_trapa(sh4::Ctx&, Memory&, std::uint32_t) override { throw Boundary{}; }
    void on_rte(sh4::Ctx&, Memory&) override { throw Boundary{}; }
    void on_untranslated(sh4::Ctx&, Memory&, std::uint32_t) override { throw Unsupported{}; }

    bool unsafe() const noexcept { return unsafe_; }
    std::size_t bursts() const noexcept { return bursts_; }

    std::string result() const {
        if (pos_ != log_.events_.size())
            return differs("bus transaction count", log_.events_.size(), pos_);
        if (std::memcmp(sq_, log_.memory_.sq_, sizeof sq_) != 0)
            return "store queues differ on return";
        return {};
    }

private:
    Replay& log_;
    sh4::Hooks* saved_;
    fenv::Mode host_;
    std::size_t pos_ = 0;
    std::size_t bursts_ = 0;
    std::unordered_set<std::uint32_t> modified_;
    bool unsafe_ = false;

    // Signature lookups can call code16 from noexcept functions.
    std::uint16_t code16(std::uint32_t a) override {
        if (!is_fast_ram(a) || (a & 1u) || modified_.count(a & 0xfffffeu)) {
            unsafe_ = true;
            return 0;
        }
        std::uint16_t op;
        std::memcpy(&op, log_.memory_.ram() + (a & 0xffffffu), sizeof op);
        return op;
    }
    template <typename T>
    T literal(std::uint32_t a) {
        if (pos_ < log_.events_.size()) {
            const auto& e = log_.events_[pos_];
            if (e.address == a && !e.write && e.size == sizeof(T))
                return load<T>(a);
        }
        // Only literal-pool loads can be folded by the emitter. An
        // ordinary RAM read is required to match a recorded transaction.
        if (!is_fast_ram(a) || (a & (sizeof(T) - 1)) || modified_.count(a & 0xfffffeu) ||
            (sizeof(T) == 4 && modified_.count((a + 2) & 0xfffffeu)))
            throw Unsupported{};
        T v;
        std::memcpy(&v, log_.memory_.ram() + (a & 0xffffffu), sizeof v);
        return v;
    }
    std::uint16_t literal16(std::uint32_t a) override { return literal<std::uint16_t>(a); }
    std::uint32_t literal32(std::uint32_t a) override { return literal<std::uint32_t>(a); }

    const Access& take(std::uint32_t a, unsigned size, bool write) {
        if (pos_ < log_.events_.size()) {
            const auto& e = log_.events_[pos_];
            if (e.address == a && e.size == size && e.write == write) {
                ++pos_;
                return e;
            }
        }
        char what[180];
        const Access* e = pos_ < log_.events_.size() ? &log_.events_[pos_] : nullptr;
        std::snprintf(what, sizeof what,
                      "bus transaction %zu: translated %s%u at %08x, replay %s%u at %08x", pos_,
                      e ? (e->write ? "write" : "read") : "end ", e ? e->size : 0,
                      e ? e->address : 0, write ? "write" : "read", size, a);
        throw Mismatch{what};
    }

    template <typename T>
    T load(std::uint32_t a) {
        return static_cast<T>(take(a, sizeof(T), false).value);
    }

    template <typename T>
    void store(std::uint32_t a, T v) {
        if (const auto& e = take(a, sizeof(T), true); e.value != v)
            throw Mismatch{differs("store at transaction " + std::to_string(pos_ - 1), e.value, v)};
        if ((a & 0xfc000000u) == 0xe0000000u) {
            const auto off = a & 0x3cu;
            if (off + sizeof(T) > sizeof sq_)
                throw Unsupported{};
            std::memcpy(reinterpret_cast<std::uint8_t*>(sq_) + off, &v, sizeof v);
        }
    }

    std::uint8_t read8_slow(std::uint32_t a) override { return load<std::uint8_t>(a); }
    std::uint16_t read16_slow(std::uint32_t a) override { return load<std::uint16_t>(a); }
    std::uint32_t read32_slow(std::uint32_t a) override { return load<std::uint32_t>(a); }
    std::uint64_t read64_slow(std::uint32_t a) override { return load<std::uint64_t>(a); }
    void write8_slow(std::uint32_t a, std::uint8_t v) override { store(a, v); }
    void write16_slow(std::uint32_t a, std::uint16_t v) override { store(a, v); }
    void write32_slow(std::uint32_t a, std::uint32_t v) override { store(a, v); }
    void write64_slow(std::uint32_t a, std::uint64_t v) override { store(a, v); }
    void sq_flush(std::uint32_t a) override {
        const auto& e = take(a, 32, true);
        ++bursts_;
        const auto& expected = log_.packets_[static_cast<std::size_t>(e.value)];
        const auto* actual = sq_[(a >> 5) & 1];
        for (unsigned i = 0; i < expected.size(); ++i)
            if (actual[i] != expected[i])
                throw Mismatch{differs("SQ word " + std::to_string(i), expected[i], actual[i])};
    }
};

void Replay::exit(std::uint32_t function, bool unwinding) {
    if (replaying_ || !depth_)
        return;
    if (depth_-- != active_depth_ || !active_)
        return;
    detach();
    if (unwinding || ctx_.pr != entry_.pr) {
        ++skipped_nonlocal;
        return;
    }
    if ((interrupts && *interrupts != entry_interrupts_) || ctx_.next_event != entry_.next_event) {
        ++skipped_interrupt;
        return;
    }
    if (!Memory::is_fast_ram(function)) {
        ++skipped_device;
        return;
    }

    auto shadow = entry_;
    shadow.pc = function;
    Bus bus(*this);
    std::string mismatch;
    try {
        if (self_check) {
            auto* fn = sh4::find_function(function, &bus);
            if (!fn)
                throw Bus::Unsupported{};
            fn(shadow, bus);
        } else {
            Options opt;
            // A native callee could reach a real device through a global
            // handle. Stay in the interpreter for the isolated comparison.
            opt.call_translated = false;
            opt.max_instructions = 2'000'000;
            opt.main_ram_only = true;
            const auto stop = run(shadow, bus, entry_.pr, opt, nullptr);
            if (stop != Stop::Returned) {
                if (stop == Stop::StepLimit)
                    ++skipped_too_long;
                else
                    ++skipped_nonlocal;
                return;
            }
        }
    } catch (const Bus::Mismatch& e) {
        // No fabricated response after a wrong read. It might cause an
        // endless loop or an indirect branch and mask the actual mismatch.
        mismatch = e.what;
    } catch (const Bus::Boundary&) {
        ++skipped_interrupt;
        return;
    } catch (const Bus::Unsupported&) {
        ++skipped_device;
        return;
    } catch (const sh4::NonLocalReturn&) {
        ++skipped_nonlocal;
        return;
    } catch (const std::runtime_error&) {
        // E.g. an unsupported opcode or a branch into a BIOS stub. The
        // live translated call already completed and must keep its result.
        ++skipped_device;
        return;
    }

    if (bus.unsafe()) {
        ++skipped_device;
        return;
    }
    if (mismatch.empty())
        compare(function, shadow, bus.result());
    else
        compare(function, ctx_, mismatch);  // replay did not reach a valid exit
    ++compared;
    bus_calls += bus_call_;
    sq_bursts += bus.bursts();
}

void Replay::compare(std::uint32_t function, const sh4::Ctx& interpreted,
                     const std::string& bus_error) {
    const sh4::Ctx& translated = ctx_;
    auto note = [&](std::string what) { divergences_.push_back({function, std::move(what)}); };
    const std::size_t before = divergences_.size();

    for (unsigned i = 0; i < 16; ++i)
        if (translated.r[i] != interpreted.r[i]) {
            char name[8];
            std::snprintf(name, sizeof name, "r%u", i);
            note(differs(name, translated.r[i], interpreted.r[i]));
        }
    for (unsigned i = 0; i < 16; ++i) {
        std::uint32_t a, b;
        std::memcpy(&a, &translated.fr[i], 4);
        std::memcpy(&b, &interpreted.fr[i], 4);
        if (a != b) {
            char name[8];
            std::snprintf(name, sizeof name, "fr%u", i);
            note(differs(name, a, b));
        }
    }
    if (translated.t != interpreted.t)
        note(differs("t", translated.t, interpreted.t));
    if (translated.macl != interpreted.macl)
        note(differs("macl", translated.macl, interpreted.macl));
    if (translated.mach != interpreted.mach)
        note(differs("mach", translated.mach, interpreted.mach));
    if (translated.fpul != interpreted.fpul)
        note(differs("fpul", translated.fpul, interpreted.fpul));
    if (translated.fpscr != interpreted.fpscr)
        note(differs("fpscr", translated.fpscr, interpreted.fpscr));
    if (translated.gbr != interpreted.gbr)
        note(differs("gbr", translated.gbr, interpreted.gbr));

    auto check = [&](const std::string& name, std::uint64_t a, std::uint64_t b) {
        if (a != b)
            note(differs(name, a, b));
    };
    check("sr", sh4::read_sr(translated), sh4::read_sr(interpreted));
    check("pr", translated.pr, interpreted.pr);
    check("vbr", translated.vbr, interpreted.vbr);
    check("ssr", translated.ssr, interpreted.ssr);
    check("spc", translated.spc, interpreted.spc);
    check("sgr", translated.sgr, interpreted.sgr);
    check("dbr", translated.dbr, interpreted.dbr);
    for (unsigned i = 0; i < 8; ++i)
        check("r_bank" + std::to_string(i), translated.r_bank[i], interpreted.r_bank[i]);
    for (unsigned i = 0; i < 16; ++i) {
        std::uint32_t a, b;
        std::memcpy(&a, &translated.xf[i], 4);
        std::memcpy(&b, &interpreted.xf[i], 4);
        check("xf" + std::to_string(i), a, b);
    }
    check("cycles", translated.cycles, interpreted.cycles);
    check("next_event", translated.next_event, interpreted.next_event);
    if (!bus_error.empty())
        note(bus_error);

    if (divergences_.size() != before && stop_on_divergence) {
        // The entry floating-point mode is printed with every disagreement, because the emitter
        // decides the size of an `fmov` from a static guess at it: a function entered in a mode
        // other than the one assumed moves the wrong number of bytes and walks its pointer at the
        // wrong rate (ADR 6).
        std::fprintf(stderr,
                     "replay: fn_%08x disagrees with the interpreter (entry fpscr %08x, pr=%u "
                     "sz=%u)\n",
                     function, entry_.fpscr, (entry_.fpscr >> 19) & 1u, (entry_.fpscr >> 20) & 1u);
        for (std::size_t i = before; i < divergences_.size(); ++i)
            std::fprintf(stderr, "  %s\n", divergences_[i].what.c_str());
    }
}

}  // namespace dream::devinterp
