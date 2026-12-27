#include "netplay/machine.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <exception>
#include <stdexcept>
#include <string_view>
#include <utility>

#include "dream/runtime/fenv.h"
#include "dream/runtime/sh4/dispatch_slice.h"

#include "boot/boot.h"
#include "boot/boot_debug.h"
#include "boot/boot_machine.h"
#ifdef DREAM_RUNTIME_INTERPRETER
#include "boot/fallback_report.h"
#endif
#include "boot/guest_run.h"
#include "boot/memory_slot.h"
#include "boot/miss_log.h"
#include "netplay/session_profile.h"
#include <windows.h>
#if defined(_M_IX86) && !defined(AW_AOT_DISPATCH_SLICE)
#include <immintrin.h>
#endif

namespace dream::netplay {
namespace {
#ifndef AW_AOT_DISPATCH_SLICE
#ifdef _M_IX86
// XP does not support FIBER_FLAG_FLOAT_SWITCH. Each fiber keeps its own
// x87 and SSE context on its stack, including the SH-4 rounding mode.
constexpr DWORD fiber_flags = 0;
__declspec(noinline) void switch_fiber(void* target) {
    alignas(16) unsigned char state[512];
    _fxsave(state);
    SwitchToFiber(target);
    _fxrstor(state);
}
#else
constexpr DWORD fiber_flags = FIBER_FLAG_FLOAT_SWITCH;
void switch_fiber(void* target) {
    SwitchToFiber(target);
}
#endif
#endif
}  // namespace

SessionProfile::SessionProfile(const char* executable, const boot::GameProfile& g,
                               const std::string& config, Adapter adapter)
    : game(g), patches(g.patches, g.texture_transform_filter), crop_enabled(adapter.crop_enabled) {
    boot::BootOptions options;
    options.config = config;
    const auto result = boot::load_boot_profile(executable, game, options, profile);
    if (result == boot::ParseResult::ExitOk) {
        cancelled = true;
        return;
    }
    if (result != boot::ParseResult::Ok)
        throw std::runtime_error("could not load game profile");
    verify_session_data(game, profile.config, adapter.compatibility, adapter.enabled_patches,
                        profile.cartridge.get());
    // The window may read local controls and presentation preferences. The
    // simulated board never inherits personal NVRAM or local patch options.
    profile.config.atomiswave->flash_path.reset();
    // The LAN allowlist is independent of offline defaults, including new patches.
    PatchSettings settings;
    const auto enabled = adapter.enabled_patches;
    for (const auto& entry : patches.menu_entries()) {
        if (entry.option.kind == MenuOption::Kind::Bool)
            settings[entry.key] = entry.page != PatchPage::Cheats &&
                                  std::ranges::find(enabled, entry.key) != enabled.end();
        else
            settings[entry.key] = std::int64_t{0};
    }
    std::string error;
    if (!patches.configure(settings, {game.id, true, false, false}, error))
        throw std::runtime_error(error);
}

struct Machine::Impl {
    const boot::GameProfile& game;
    const boot::BootProfile& profile;
    boot::Patches& patches;
    std::unique_ptr<aw::Machine> board;
    boot::BootMachine machine;
#ifdef DREAM_RUNTIME_INTERPRETER
    boot::FallbackReport fallback;
#endif
    std::optional<boot::TranslationMissLog> misses;
    boot::GuestRun guest;
    boot::BootOptions options;
    decltype(machine.replayed) input_log;
#ifdef AW_AOT_DISPATCH_SLICE
    // GCC i686 tracks exception frames per thread. Returning through the
    // dispatcher avoids sharing that chain between two Windows fiber stacks.
    sh4::DispatchSlice slice;
    std::uint32_t* resume_pc = &slice.pc;
#else
    void* host = nullptr;
    void* fiber = nullptr;
    std::uint32_t* resume_pc = nullptr;
    bool stopping = false, finished = false;
#endif
    std::uint32_t entry = 0;
    unsigned first = 0;
    std::size_t boot_count = 0;
    std::uint64_t latched = 0;
    std::array<std::uint64_t, 2> reads_at_latch{};
    Inputs input{};
    Output output;
    AudioSources sources{};
    Adapter adapter;
    OutputSink* sink = nullptr;
    std::function<void()> boot_poll;
    std::chrono::steady_clock::time_point next_poll{};
    std::exception_ptr boot_error;

    explicit Impl(SessionProfile& session)
        : game(session.game), profile(session.profile), patches(session.patches) {}
    ~Impl() {
#ifdef AW_AOT_DISPATCH_SLICE
        if (slice.ready)
            patches.on_run_stopped(machine.sys);
    }
#else
        if (fiber) {
            if (!finished) {
                stopping = true;
                switch_fiber(fiber);
            }
            DeleteFiber(fiber);
            patches.on_run_stopped(machine.sys);
        }
        if (host)
            ConvertFiberToThread();
    }

    static void CALLBACK execute(void* ptr) {
        auto& self = *static_cast<Impl*>(ptr);
        self.guest.execute(self.machine, self.options, self.entry);
        self.finished = true;
        switch_fiber(self.host);
    }
#endif
    void resume(std::uint64_t expected) {
#ifdef AW_AOT_DISPATCH_SLICE
        struct ResetFP {
            fenv::Mode mode = fenv::current();
            ~ResetFP() { fenv::apply(mode); }
        } reset;
        auto& sys = machine.sys;
        fenv::apply(fenv::from_fpscr(sys.ctx.fpscr));
        sh4::run_slice(sys.ctx, sys.memory, entry, slice);
        if (!slice.paused)
            throw std::runtime_error("guest returned before VBlank");
#else
        if (!fiber || finished)
            throw std::logic_error("guest is not active");
        switch_fiber(fiber);
        if (finished)
            throw std::runtime_error(guest.stop);
#endif
        if (boot_error)
            std::rethrow_exception(boot_error);
        if (latched != expected) {
            std::fprintf(stderr, "expected VBlank %llu, latched %llu\n", expected, latched);
            throw std::runtime_error("missed VBlank");
        }
    }

    void pump_boot() noexcept {
        try {
            if (sink)
                sink->pump();
            if (boot_poll) {
                const auto now = std::chrono::steady_clock::now();
                if (now >= next_poll) {
                    next_poll = now + std::chrono::milliseconds(50);
                    boot_poll();
                }
            }
        } catch (...) {
            // Return to the host at the next safe dispatch. Throwing through
            // GuestRun on a fiber would report a departure as a CPU fault.
            boot_error = std::current_exception();
        }
    }

    void bind() {
        auto& m = machine;
        m.sys.spg.on_vblank_out = [this, &m] {
            const auto vf = m.sys.spg.frames();
            if (m.sys.vblank_pending())
                throw std::runtime_error("no safe dispatch between VBlanks");
            patches.on_guest_vblank(m.sys);
            if (vf < first) {
                pump_boot();
                while (m.replay_next < input_log.size() && input_log[m.replay_next].first <= vf)
                    m.pad_ptr->state = input_log[m.replay_next++].second;
            } else {
                m.pad_ptr->state.buttons = static_cast<std::uint16_t>(~input[0]);
                m.pad_b_ptr->state.buttons = static_cast<std::uint16_t>(~input[1]);
                // Sample before Maple's VBlank DMA can consume either new latch.
                reads_at_latch = {m.pad_ptr->condition_reads, m.pad_b_ptr->condition_reads};
            }
            m.finish_input_frame(vf, board.get(), (input[0] & coin) != 0, (input[1] & coin) != 0);
            m.maple.vblank();
            // Snapshot dynamic banks at the guest boundary. Neither peer's
            // local output preferences enter AICA, its DSP or the PCM hash.
            if (game.audio_sources)
                sources = game.audio_sources(m.sys.memory);
            // SPG increments its frame counter on scanline zero. The safe
            // dispatch may be later. Keep the number seen by the input latch.
            latched = vf;
            if (sink && vf >= first)
                sink->vblank(vf, m.sys.ctx.cycles);
            if (vf >= first - 1 || boot_error)
                m.sys.request_vblank_dispatch();
        };
        // Capture only at the outer dispatcher, after the VBlank callbacks
        // have unwound. Never serialize a host stack or a fiber address.
#ifdef AW_AOT_DISPATCH_SLICE
        slice.ready = [this] { return machine.sys.take_vblank_dispatch(); };
#else
        guest.on_dispatch = [this](std::uint32_t& pc) {
            if (!machine.sys.take_vblank_dispatch())
                return;
            resume_pc = &pc;
            switch_fiber(host);
            // A restore ran on the host stack while this fiber was suspended.
            // Its saved FP mode may still belong to the discarded future.
            fenv::apply(fenv::from_fpscr(machine.sys.ctx.fpscr));
            if (stopping)
                throw boot::StopRun{"rollback session finished"};
        };
#endif
        m.pvr.on_render = [this, original = std::move(m.pvr.on_render)](const auto& words) {
            if (original)
                original(words);
            if (sink && latched >= first - 1)
                sink->draw(words, machine.pvr.reg_block(), machine.sys);
            ++output.draws;
            for (const auto word : words) output.ta = (output.ta ^ word) * 1099511628211ull;
        };
        m.aica.on_sample = [this](std::int16_t l, std::int16_t r) {
            const auto bits = std::uint16_t(l) | (std::uint32_t(std::uint16_t(r)) << 16);
            output.pcm = (output.pcm ^ bits) * 1099511628211ull;
            if (sink && latched >= first - 1)
                sink->sample();
            ++output.samples;
        };
    }
};

Machine::Machine(SessionProfile& session) : impl_(std::make_unique<Impl>(session)) {}
Machine::~Machine() = default;
System& Machine::system() {
    return impl_->machine.sys;
}

std::span<const Machine::BootInput> Machine::boot_inputs() const {
    auto log = std::span<const BootInput>(impl_->input_log);
    return log.first(std::min(log.size(), std::max(impl_->boot_count, impl_->machine.replay_next)));
}

void Machine::start(const Boot& args, std::span<const BootInput> prefix,
                    std::function<void()> poll) {
    auto& p = *impl_;
    if (!args.first || !p.profile.config.atomiswave || p.profile.config.atomiswave->flash_path ||
        p.first)
        throw std::invalid_argument("invalid boot");
    p.first = args.first;
    p.adapter = args.adapter;
    p.sink = args.sink;
    p.options.config = args.config;
    p.options.rtc_seed = args.rtc;
    p.options.replay_input = args.replay;
    const auto& cfg = p.profile.config;
    if (p.game.set_native)
        p.game.set_native(true);
    if (!p.machine.init(p.options, p.profile, p.patches, p.game, p.board, std::nullopt, 0))
        throw std::runtime_error("board initialization failed");
#ifdef DREAM_RUNTIME_INTERPRETER
    p.fallback.attach(p.machine.sys, p.profile, p.machine.bytes, true);
#endif
    p.misses.emplace(p.machine.sys, p.profile, p.machine.bytes);
    const auto* skip = std::getenv("DREAM_SPIN_SKIP");
    p.machine.sys.memory.spin_skip = skip ? std::string_view(skip) != "0" : p.options.spin_skip;
    if (p.adapter.set_rules)
        p.adapter.set_rules(args.rules);
    p.input_log = std::move(p.machine.replayed);
    if (!prefix.empty())
        p.input_log.assign(prefix.begin(), prefix.end());
    p.entry = cfg.entry;
    p.bind();
#ifndef AW_AOT_DISPATCH_SLICE
#ifdef _M_IX86
    p.host = ConvertThreadToFiber(nullptr);
#else
    p.host = ConvertThreadToFiberEx(nullptr, fiber_flags);
#endif
    if (!p.host)
        throw std::runtime_error("cannot convert guest thread to fiber");
    p.fiber = CreateFiberEx(65536, 16u << 20, fiber_flags, Impl::execute, &p);
    if (!p.fiber)
        throw std::runtime_error("cannot create guest fiber");
#endif
    p.boot_poll = std::move(poll);
    p.resume(args.first - 1);
    p.boot_poll = {};
    p.boot_count = p.machine.replay_next;
    p.machine.replay_next = 0;
    if (p.adapter.take_load)
        p.adapter.take_load();
    if (p.sink)
        p.sink->attach(p.machine.aica);
    // Match audio is rendered independently on Playback's own Mixer from confirmed writes and
    // wave pages; skip mixing and DSP on the simulation thread for forward, rollback replay and
    // run-ahead previews alike (headless and windowed stay identical).
    p.machine.aica.mixer.set_skip_output(true);
}

Inputs Machine::recorded(unsigned vf) const {
    const auto& inputs = impl_->input_log;
    const auto it = std::upper_bound(inputs.begin(), inputs.end(), vf,
                                     [](auto frame, const auto& rec) { return frame < rec.first; });
    if (it == inputs.begin())
        return {};
    return {0xffffu ^ std::prev(it)->second.buttons, 0};
}

bool Machine::has_recording() const {
    return !impl_->input_log.empty();
}
OutputSink* Machine::sink() const {
    return impl_->sink;
}
Output Machine::advance(int frame, Inputs keys, bool preview) {
    // The receiving side never reinterprets the sender's directions.
    constexpr auto lr = maple::kLeft | maple::kRight;
    constexpr auto ud = maple::kUp | maple::kDown;
    for (const auto key : keys)
        if ((key & lr) == lr || (key & ud) == ud)
            throw std::invalid_argument("unresolved opposite directions in input stream");
    impl_->input = keys;
    impl_->output = {};
    if (impl_->sink)
        impl_->sink->begin(frame, preview, keys);
    impl_->resume(impl_->first + static_cast<std::uint64_t>(frame));
    if (impl_->adapter.take_load)
        impl_->output.load = impl_->adapter.take_load();
    if (impl_->sink)
        impl_->sink->end(impl_->sources);
    return impl_->output;
}
std::uint64_t Machine::state_hash() {
    const auto image = capture(Checkpoint::Scope::Full);
    std::uint64_t value = 14695981039346656037ull;
    for (auto b : *image) value = (value ^ b) * 1099511628211ull;
    return value;
}

Checkpoint::Image Machine::capture(Checkpoint::Scope scope, StepInfo* step) {
    auto& p = *impl_;
    if (!Memory::is_fast_ram(*p.resume_pc) || (*p.resume_pc & 1))
        throw std::runtime_error("invalid guest resume PC at VBlank " + std::to_string(p.latched));
    boot::MemorySlot slot(p.machine, *p.board, p.patches, p.game, *p.resume_pc, {}, scope,
                          boot::MemorySlot::Layout::Netplay);
    if (step) {
        *step = {p.input, p.output, {}, slot.button_offsets()};
        if (!p.sink || p.sink->can_reuse(p.output)) {
            step->unread = {p.reads_at_latch[0] == p.machine.pad_ptr->condition_reads,
                            p.reads_at_latch[1] == p.machine.pad_b_ptr->condition_reads};
        }
    }
    return slot.image();
}
void Machine::restore(Checkpoint::Image devices, Checkpoint::Scope scope) {
    auto& p = *impl_;
    boot::MemorySlot(p.machine, *p.board, p.patches, p.game, *p.resume_pc, std::move(devices),
                     scope, boot::MemorySlot::Layout::Netplay)
        .restore(*p.resume_pc);
}

void Machine::restore_reused(int frame, Inputs keys, const ReusedStep& step) {
    restore(step.devices);
    auto& p = *impl_;
    p.latched = p.first + static_cast<std::uint64_t>(frame);
    p.input = keys;
    p.output = step.output;
    if (p.sink)
        p.sink->reused(frame);
}

}  // namespace dream::netplay
