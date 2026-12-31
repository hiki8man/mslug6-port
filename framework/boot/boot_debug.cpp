#include "boot/boot_debug.h"

#include <cstdlib>
#include <cstring>
#include <utility>

#include "dream/runtime/sh4/abi.h"
#include "dream/runtime/sh4/ops.h"

#include "boot/boot_cli.h"

namespace dream::boot {

BootDebug::~BootDebug() {
    if (hash_file)
        std::fclose(hash_file);
    if (log_file)
        std::fclose(log_file);
}

bool BootDebug::install(dream::System& sys, const BootOptions& opt, std::uint64_t prior_frames,
                        std::uint64_t prior_cycles, bool is_restart) {
    stop_on_unmapped = std::getenv("DREAM_STOP_ON_UNMAPPED") != nullptr;
    unmapped_reported = false;

    if (stop_on_unmapped) {
        sys.memory.on_unmapped = [this, &sys](std::uint32_t addr, unsigned size, bool write) {
            if (unmapped_reported)
                return;
            unmapped_reported = true;
            std::fprintf(stderr,
                         "unmapped %s%u of 0x%08x at frame %llu: pc 0x%08x pr 0x%08x r15 0x%08x\n",
                         write ? "write" : "read", size * 8, addr,
                         static_cast<unsigned long long>(sys.spg.frames()), sys.ctx.pc, sys.ctx.pr,
                         sys.ctx.r[15]);
            for (unsigned i = 0; i < 16; i += 4)
                std::fprintf(stderr, "  r%-2u %08x  r%-2u %08x  r%-2u %08x  r%-2u %08x\n", i,
                             sys.ctx.r[i], i + 1, sys.ctx.r[i + 1], i + 2, sys.ctx.r[i + 2], i + 3,
                             sys.ctx.r[i + 3]);
            print_guest_backtrace();
            throw StopRun{"first unmapped memory access"};
        };
    }

    if (!opt.write_hash.empty()) {
        hash_file = std::fopen(opt.write_hash.c_str(), is_restart ? "a" : "w");
        if (!hash_file) {
            std::fprintf(stderr, "cannot write %s\n", opt.write_hash.c_str());
            return false;
        }
        sys.memory.hash_writes = true;
        sys.memory.hash_mask_segment = opt.mask_segment;
        std::fprintf(hash_file, "%s",
                     is_restart ? "# board reset\n" : "# frame cycles hash writes\n");
    }

    if (!opt.write_log.empty()) {
        log_file = std::fopen(opt.write_log.c_str(), "w");
        if (!log_file) {
            std::fprintf(stderr, "cannot write %s\n", opt.write_log.c_str());
            return false;
        }
        sys.memory.hash_writes = true;
        sys.memory.hash_mask_segment = opt.mask_segment;
        sys.memory.log_from = opt.log_from;
        sys.memory.log_to = opt.log_from + (opt.log_count ? opt.log_count : 1000000ull);
        sys.memory.on_hashed_write = [this, &sys](std::uint64_t index, std::uint32_t addr,
                                                  std::uint64_t value, unsigned size) {
            std::fprintf(log_file, "%llu %08x %u %016llx pc %08x pr %08x\n",
                         static_cast<unsigned long long>(index), addr, size,
                         static_cast<unsigned long long>(value), sys.ctx.pc, sys.ctx.pr);
        };
    }

    const std::uint64_t period = sys.spg.line_cycles();
    const std::uint64_t max_frames = opt.max_frames;
    const std::uint64_t max_seconds = opt.max_seconds;
    watchdog_tick = sys.sched.add("watchdog", [this, &sys, prior_frames, prior_cycles, max_frames,
                                               max_seconds,
                                               period](std::uint64_t now, std::uint64_t) {
        if (hash_file && sys.spg.frames() != hashed_frame) {
            hashed_frame = sys.spg.frames();
            std::fprintf(hash_file, "%llu %llu %016llx %llu\n",
                         static_cast<unsigned long long>(prior_frames + hashed_frame),
                         static_cast<unsigned long long>(prior_cycles + now),
                         static_cast<unsigned long long>(sys.memory.write_hash),
                         static_cast<unsigned long long>(sys.memory.writes_hashed));
        }
        if (!unmapped_reported && sys.memory.faults().total() != 0) {
            unmapped_reported = true;
            std::fprintf(stderr,
                         "first unmapped access by frame %llu (%.3f guest s): pc 0x%08x pr 0x%08x "
                         "r15 0x%08x\n",
                         static_cast<unsigned long long>(sys.spg.frames()),
                         static_cast<double>(now) / 200e6, sys.ctx.pc, sys.ctx.pr, sys.ctx.r[15]);
            for (unsigned i = 0; i < 16; i += 4)
                std::fprintf(stderr, "  r%-2u %08x  r%-2u %08x  r%-2u %08x  r%-2u %08x\n", i,
                             sys.ctx.r[i], i + 1, sys.ctx.r[i + 1], i + 2, sys.ctx.r[i + 2], i + 3,
                             sys.ctx.r[i + 3]);
            unsigned shown = 0;
            for (const auto& r : sys.memory.faults().records()) {
                if (shown++ >= 8)
                    break;
                std::fprintf(stderr, "  %s%u 0x%08x x%llu\n", r.write ? "write" : "read", r.size,
                             r.addr, static_cast<unsigned long long>(r.count));
            }
            if (stop_on_unmapped)
                throw StopRun{"first unmapped memory access"};
        }
        if (max_frames && prior_frames + sys.spg.frames() >= max_frames)
            throw StopRun{"frame limit"};
        if (max_seconds && prior_cycles + now >= max_seconds * 200'000'000ull)
            throw StopRun{"time limit"};
        sys.sched.request(watchdog_tick, period);
    });
    sys.sched.request(watchdog_tick, period);

    if (opt.sample_every) {
        const std::uint64_t sample_every = opt.sample_every;
        sampler_tick =
            sys.sched.add("sampler", [this, &sys, sample_every](std::uint64_t now, std::uint64_t) {
                samples.push_back({now, sys.ctx.pc, sys.ctx.r[15], sys.ctx.r[10],
                                   dream::sh4::read_sr(sys.ctx), sys.ctx.pr});
                sys.sched.request(sampler_tick, sample_every);
            });
        sys.sched.request(sampler_tick, sample_every);
    }

#ifdef DREAM_DEV_INTERPRETER
    if (const char* range = std::getenv("DREAM_INTERP_RANGE")) {
        const char* colon = std::strchr(range, ':');
        if (colon)
            dream::sh4::set_interpret_range(
                static_cast<std::uint32_t>(std::strtoul(range, nullptr, 0)),
                static_cast<std::uint32_t>(std::strtoul(colon + 1, nullptr, 0)));
    }
    if (const char* list = std::getenv("DREAM_INTERP_FUNCS")) {
        std::vector<std::pair<std::uint32_t, std::uint32_t>> fns;
        for (const char* p = list; *p;) {
            char* end = nullptr;
            const unsigned long lo = std::strtoul(p, &end, 0);
            if (end == p)
                break;
            unsigned long hi = lo;
            if (*end == ':')
                hi = std::strtoul(end + 1, &end, 0);
            fns.push_back({static_cast<std::uint32_t>(lo), static_cast<std::uint32_t>(hi)});
            p = (*end == ',') ? end + 1 : end;
        }
        dream::sh4::set_interpret_functions(fns);
        std::printf("interpreting %zu named functions\n", fns.size());
    }
#endif

    if (const char* wv = std::getenv("DREAM_WATCH_WRITE")) {
        const std::uint32_t lo =
            static_cast<std::uint32_t>(std::strtoul(wv, nullptr, 0)) & 0x1FFFFFFFu;
        const char* colon = std::strchr(wv, ':');
        const std::uint32_t len =
            colon ? static_cast<std::uint32_t>(std::strtoul(colon + 1, nullptr, 0)) : 4u;
        sys.memory.watch_lo = lo;
        sys.memory.watch_hi = lo + len;
        sys.memory.disable_fast_writes();
        sys.memory.on_watch_write = [&sys](std::uint32_t a, std::uint32_t v, unsigned size) {
            std::fprintf(
                stderr,
                "watch: write%u 0x%08x = 0x%08x at pc 0x%08x pr 0x%08x r15 0x%08x frame %llu\n",
                size * 8, a, v, sys.ctx.pc, sys.ctx.pr, sys.ctx.r[15],
                static_cast<unsigned long long>(sys.spg.frames()));
        };
    }

#ifdef DREAM_DEV_INTERPRETER
    if (opt.replay_all || opt.replay_self_check || !opt.replay_only.empty()) {
        replay = std::make_unique<dream::devinterp::Replay>(sys.ctx, sys.memory);
        for (const char* p = opt.replay_only.c_str(); *p;) {
            char* end = nullptr;
            const unsigned long v = std::strtoul(p, &end, 0);
            if (end == p)
                break;
            replay->only.push_back(static_cast<std::uint32_t>(v));
            p = (*end == ',') ? end + 1 : end;
        }
        replay->interrupts = &sys.interrupts_delivered;
        replay->self_check = opt.replay_self_check;
        dream::devinterp::set_replay(replay.get());
        std::printf(
            "replay: comparing %s against %s\n",
            replay->only.empty() ? "every function" : "the named functions",
            opt.replay_self_check ? "the translated code again (self-check)" : "the interpreter");
    }
#endif

    return true;
}

void BootDebug::finish(dream::System& sys, const BootOptions& opt, std::uint64_t prior_frames,
                       std::uint64_t prior_cycles) {
#ifdef DREAM_DEV_INTERPRETER
    if (replay && dream::devinterp::replay()) {
        dream::devinterp::set_replay(nullptr);
        std::printf(
            "replay: %llu calls compared, %llu skipped (unsafe or unsupported %llu, "
            "interrupt boundaries %llu, non-local returns %llu, too long %llu), "
            "%zu disagreements\n",
            static_cast<unsigned long long>(replay->compared),
            static_cast<unsigned long long>(replay->skipped_device + replay->skipped_interrupt +
                                            replay->skipped_nonlocal + replay->skipped_too_long),
            static_cast<unsigned long long>(replay->skipped_device),
            static_cast<unsigned long long>(replay->skipped_interrupt),
            static_cast<unsigned long long>(replay->skipped_nonlocal),
            static_cast<unsigned long long>(replay->skipped_too_long),
            replay->divergences().size());
        std::printf("replay: %llu calls with non-RAM access, %llu SQ bursts compared\n",
                    static_cast<unsigned long long>(replay->bus_calls),
                    static_cast<unsigned long long>(replay->sq_bursts));
        std::printf(
            "replay: %llu calls entered in a floating-point mode the emitter did not "
            "compile for, in %zu functions\n",
            static_cast<unsigned long long>(replay->mode_mismatches),
            replay->mode_mismatch_functions.size());
        for (std::uint32_t f : replay->mode_mismatch_functions) std::printf("  fn_%08x\n", f);
        for (const auto& d : replay->divergences())
            std::printf("  fn_%08x: %s\n", d.function, d.what.c_str());
    }
#endif
    if (hash_file) {
        std::fprintf(hash_file, "%llu %llu %016llx %llu\n",
                     static_cast<unsigned long long>(prior_frames + sys.spg.frames()),
                     static_cast<unsigned long long>(prior_cycles + sys.ctx.cycles),
                     static_cast<unsigned long long>(sys.memory.write_hash),
                     static_cast<unsigned long long>(sys.memory.writes_hashed));
        std::fclose(hash_file);
        hash_file = nullptr;
        std::printf("wrote %s: %llu writes hashed\n", opt.write_hash.c_str(),
                    static_cast<unsigned long long>(sys.memory.writes_hashed));
    }
    if (opt.spin_skip)
        std::printf("RAM polling: %llu complete trips skipped\n",
                    static_cast<unsigned long long>(sys.memory.skipped_rounds));
    if (log_file) {
        std::fclose(log_file);
        log_file = nullptr;
        std::printf("wrote %s\n", opt.write_log.c_str());
    }
}

}  // namespace dream::boot
