#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <future>
#include <stdexcept>
#include <utility>

#include "boot/boot.h"
#include "boot/boot_cli.h"
#include "boot/boot_debug.h"
#include "boot/boot_machine.h"
#include "boot/session.h"
#include "boot/window_run.h"

namespace dream::boot {

// Both callbacks run on the guest thread. Chain the machine's existing input,
// diagnostics and patch hooks, and restore them when the window stops.
void WindowRun::attach() {
    previous_render = std::move(machine.pvr.on_render);
    previous_vblank = std::move(machine.sys.spg.on_vblank_out);
    attached = true;
    machine.pvr.on_render = [this](const auto& stream) { render_stream(stream); };
    machine.sys.spg.on_vblank_out = [this] { vblank(); };
}

void WindowRun::detach() {
    if (!attached)
        return;
    machine.pvr.on_render = std::move(previous_render);
    machine.sys.spg.on_vblank_out = std::move(previous_vblank);
    attached = false;
}

VideoState WindowRun::snapshot() {
    VideoState state;
    std::copy_n(machine.pvr.reg_block(), state.regs.size(), state.regs.begin());
    state.pages = snapshots.capture(machine.sys.memory);
    state.frame = machine.sys.spg.frames();
    return state;
}

void WindowRun::render_stream(const std::vector<std::uint32_t>& stream) {
    if (previous_render)
        previous_render(stream);
    if (window_state.close_requested.load())
        throw StopRun{"the window was closed"};
    if (std::getenv("DREAM_TA_SIZE_TRACE"))
        std::fprintf(stderr, "render f=%llu words=%zu\n",
                     (unsigned long long)machine.sys.spg.frames(), stream.size());
    const bool to_texture = (machine.pvr.reg(0x060) & 0x01000000u) != 0;
    VideoRender job{snapshot(), stream, machine.pvr.reg(0x060) & 0x00FFFFFFu, nullptr, {}, {}, {}};
    if (!to_texture)
        job.background_patches = patches.capture_render_background(machine.sys);
    if (!to_texture && !opt.writeback && game.capture_sprite_tags)
        job.sprite_groups = game.capture_sprite_tags(stream);
    std::future<bool> completed;
    if (to_texture || opt.writeback) {
        job.writeback = &machine.sys.memory;
        job.done = std::make_shared<std::promise<bool>>();
        completed = job.done->get_future();
    }
    if (!video.enqueue(std::move(job)))
        throw StopRun{"the window was closed"};
    if (completed.valid()) {
        try {
            if (!completed.get())
                throw std::runtime_error("framebuffer writeback render failed");
        } catch (const std::future_error&) {
            if (window_state.close_requested.load())
                throw StopRun{"the window was closed"};
            throw;
        }
    }
    if (!to_texture)
        patches.on_display_render(machine.sys.spg.frames());
}

// The VBlank event is disarmed while its callback runs. Wait until the host
// stack has unwound and the guest dispatcher owns the continuation, including
// when saving or loading from pause. Only the guest thread touches the slot.
void WindowRun::service_slot(std::uint32_t& next_pc) {
    const auto start = HostClock::now();
    bool restored = false;
#ifdef DREAM_WITH_AUDIO
    machine.sink.set_paused(true);
#endif
    for (;;) {
        if (window_state.close_requested.load())
            throw StopRun{"the window was closed"};
        const auto request = video.slot_request.exchange(SlotRequest::None);
        if (request == SlotRequest::Save) {
            bool saved = false;
            try {
                if (session.atomiswave) {
                    auto candidate = std::make_unique<MemorySlot>(machine, *session.atomiswave,
                                                                  patches, game, next_pc);
                    if (video.save_frame()) {
                        slot = std::move(candidate);
                        saved = true;
                    }
                }
            } catch (const std::bad_alloc&) {
                // The previous checkpoint and its frame remain usable.
            }
            video.slot_notice(saved ? SlotNotice::Saved : SlotNotice::Failed);
        } else if (request == SlotRequest::Load) {
            if (!slot) {
                video.slot_notice(SlotNotice::Empty);
            } else if (!video.reset_for_load()) {
                video.slot_notice(SlotNotice::Failed);
            } else {
#ifdef DREAM_WITH_AUDIO
                machine.sink.discard();
#endif
                slot->restore(next_pc);
                snapshots = {};
                video.guest_cycles.store(machine.sys.ctx.cycles);
                restored = true;
                video.slot_notice(SlotNotice::Loaded);
            }
        }
        if (!window_state.paused.load())
            break;
        render::sleep_precise_ns(2'000'000);
    }
#ifdef DREAM_WITH_AUDIO
    machine.sink.set_paused(false);
#endif
    if (restored) {
        const auto elapsed =
            std::chrono::duration<double>(static_cast<double>(machine.sys.ctx.cycles) / 200e6);
        window_state.pacing_start =
            HostClock::now() - std::chrono::duration_cast<HostClock::duration>(elapsed);
        paused_for = {};
    } else {
        paused_for += HostClock::now() - start;
    }
}

void WindowRun::vblank() {
    if (window_state.close_requested.load())
        throw StopRun{"the window was closed"};
    // Interpreter-only debug runs have no translated dispatcher.
    if (machine.sys.interpret_all && window_state.paused.load()) {
        const auto p0 = std::chrono::steady_clock::now();
#ifdef DREAM_WITH_AUDIO
        machine.sink.set_paused(true);
#endif
        while (window_state.paused.load() && !window_state.close_requested.load())
            dream::render::sleep_precise_ns(5'000'000);
#ifdef DREAM_WITH_AUDIO
        machine.sink.set_paused(false);
#endif
        paused_for += std::chrono::steady_clock::now() - p0;
        if (window_state.close_requested.load())
            throw StopRun{"the window was closed"};
    }
    if (previous_vblank)
        previous_vblank();
    patches.on_window_vblank(machine.sys, &machine.aica);
    patches.sync_live_values(machine.sys, [&](std::string_view key, bool enabled) {
        live->imgui.sync_patch_value(key, enabled);
    });
    if (arcade)
        live->imgui.sync_arcade_settings(arcade->update(machine.sys));
    video.guest_cycles.store(machine.sys.ctx.cycles);
    video.scan_out(snapshot());

    sample_input();
    pace();
}

void WindowRun::sample_input() {
    bool coin1 = false, coin2 = false;
    dream::maple::ControllerState input2{};
    auto input1 = video.read_input(input2, coin1, coin2);
    if (machine.replayed.empty() &&
        (machine.scripted.empty() || machine.pad_ptr->state.buttons == 0xFFFFu)) {
        machine.socd_p1.clean(input1);
        machine.socd_p2.clean(input2);
        machine.pad_ptr->state = input1;
        machine.pad_b_ptr->state = input2;
    }
    if (session.atomiswave) {
        session.atomiswave->set_coin(
            0, coin1 || (machine.pad_ptr->state.buttons & dream::maple::kD) == 0);
        session.atomiswave->set_coin(1, coin2);
    }
}

void WindowRun::pace() {
    if (opt.unthrottled)
        return;
    live->stress.stall(VideoStress::Point::Logic, machine.sys.spg.frames());
    const auto guest =
        std::chrono::duration<double>(static_cast<double>(machine.sys.ctx.cycles) / 200e6);
    const auto target = window_state.pacing_start + paused_for +
                        std::chrono::duration_cast<std::chrono::steady_clock::duration>(guest);
    const auto now = std::chrono::steady_clock::now();
    if (target > now && target - now < std::chrono::seconds(1)) {
        const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(target - now).count();
        if (ns > 0)
            dream::render::sleep_precise_ns(static_cast<std::uint64_t>(ns));
    } else if (now > target + std::chrono::milliseconds(50)) {
        paused_for += (now - target);
    }
    if (live->stress.point != VideoStress::Point::None)
        measure_vblank(machine.sys.spg.frames());
}

void WindowRun::measure_vblank(std::uint64_t frame) {
    if (frame < live->stress.first || frame > live->stress.last)
        return;
    const auto now = HostClock::now();
    if (first_measured == HostClock::time_point{}) {
        first_measured = now;
        first_cycles = machine.sys.ctx.cycles;
#ifdef DREAM_WITH_AUDIO
        machine.sink.monitor_underflow(true);
#endif
    } else {
        logic_intervals.push_back(
            std::chrono::duration<double, std::milli>(now - last_measured).count());
    }
    last_measured = now;
    last_cycles = machine.sys.ctx.cycles;
#ifdef DREAM_WITH_AUDIO
    if (frame == live->stress.last)
        machine.sink.monitor_underflow(false);
#endif
}
}  // namespace dream::boot
