#include <cstdio>
#include <cstdlib>
#include <future>
#include <stdexcept>
#include <utility>

#include "dream/log.h"

#include "boot/boot.h"
#include "boot/boot_cli.h"
#include "boot/boot_debug.h"
#include "boot/session.h"
#include "boot/window_run.h"
#include "machine/machine.h"
#include "video/render_sequence.h"

namespace dream::boot {

void WindowRun::update_audio_levels() {
    const auto levels = live->imgui.audio_levels();
    const auto sources =
        game.audio_sources ? game.audio_sources(machine.sys.memory) : AudioSources{};
    machine.aica.mixer.set_output_levels(levels, sources);
}

// Both callbacks run on the guest thread. Chain the machine's existing input,
// diagnostics and patch hooks, and restore them when the window stops.
void WindowRun::attach() {
    update_audio_levels();
    previous_render = std::move(machine.pvr.on_render);
    previous_vblank = std::move(machine.sys.spg.on_vblank_out);
    previous_maple_read = std::move(machine.maple.before_condition_read);
    attached = true;
    machine.pvr.on_render = [this](const auto& stream) { render_stream(stream); };
    machine.sys.spg.on_vblank_out = [this] { vblank(); };
    machine.maple.before_condition_read = [this] {
        if (previous_maple_read)
            previous_maple_read();
        sample_input();
    };
}

void WindowRun::detach() {
    if (!attached)
        return;
#ifdef DREAM_WITH_AUDIO
    if (audio_monitor)
        machine.sink.monitor_underflow(false);
#endif
    machine.pvr.on_render = std::move(previous_render);
    machine.sys.spg.on_vblank_out = std::move(previous_vblank);
    machine.maple.before_condition_read = std::move(previous_maple_read);
    attached = false;
}

void WindowRun::render_stream(const std::vector<std::uint32_t>& stream) {
#ifdef DREAM_NINJA_LIVE
    if (auto* host = pvr::HostDraw::current()) {
        if ((machine.pvr.reg(0x060) & 0x01000000u) || live->need_tag_stream.load() ||
            previous_render)
            host->require_words();
    }
#endif
    if (previous_render)
        previous_render(stream);
    if (window_state.close_requested.load())
        throw StopRun{"the window was closed"};
    if (std::getenv("DREAM_TA_SIZE_TRACE"))
        std::fprintf(stderr, "render f=%llu words=%zu\n",
                     (unsigned long long)machine.sys.spg.frames(), stream.size());
    DREAM_LOG_TRACE(Video, "Draw frame=%llu words=%zu",
                    static_cast<unsigned long long>(machine.sys.spg.frames()), stream.size());
    const bool to_texture = (machine.pvr.reg(0x060) & 0x01000000u) != 0;
    auto job = snapshots.draw(machine.sys, machine.pvr.reg_block(), stream, patches,
                              video.acquire_stream());
    if (!to_texture && !opt.writeback && live->sprite_layout)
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
            if (to_texture && sequence)
                sequence->after_writeback(machine.sys.memory.vram());
        } catch (const std::future_error&) {
            if (window_state.close_requested.load())
                throw StopRun{"the window was closed"};
            throw;
        }
    }
    if (!to_texture)
        patches.on_display_render(machine.sys.spg.frames());
}

SlotNotice WindowRun::save_slot(unsigned number, std::uint32_t next_pc) {
    if (!session.atomiswave)
        return SlotNotice::Failed;
    auto readback = video.begin_save_frame();
    if (!readback.valid())
        return SlotNotice::Failed;
    auto candidate =
        std::make_unique<MemorySlot>(machine, *session.atomiswave, patches, game, next_pc);
    auto frame = readback.get();
    if (!frame)
        return SlotNotice::Failed;
    // Publish the pair only after both captures succeed. A discarded readback
    // or a failed machine snapshot must leave the previous preview intact.
    slot = std::move(candidate);
    slot_frame = std::move(frame);
    cached_slot = number;
    // The worker never touches the emulated machine, render targets or restore actions.
    return store->save(number, {slot->image(), slot_frame}) ? SlotNotice::Saving
                                                            : SlotNotice::DiskFailed;
}

SlotNotice WindowRun::load_slot(unsigned number, std::uint32_t& next_pc) {
    if (!session.atomiswave)
        return SlotNotice::Failed;
    std::unique_ptr<MemorySlot> candidate;
    SlotImage image;
    // Only reuse the guest restore actions and their cached frame as a pair.
    if (!slot || cached_slot != number) {
        const auto result = store->load(number, image);
        if (result == SlotResult::Empty)
            return SlotNotice::Empty;
        if (result == SlotResult::Incompatible)
            return SlotNotice::Incompatible;
        if (result == SlotResult::UnsupportedFormat)
            return SlotNotice::UnsupportedFormat;
        if (result == SlotResult::Corrupt)
            return SlotNotice::Corrupt;
        if (result != SlotResult::Saved)
            return SlotNotice::Failed;
        try {
            candidate = std::make_unique<MemorySlot>(machine, *session.atomiswave, patches, game,
                                                     next_pc, image.machine);
        } catch (const MemorySlot::InvalidResume& e) {
            DREAM_LOG_WARN(State, "Cannot resume slot %u at 0x%08x", number, e.pc);
            return SlotNotice::InvalidResume;
        } catch (const Checkpoint::Incompatible&) {
            return SlotNotice::InvalidLayout;
        }
        if (!SlotFrame{}.decode(*image.video))
            return SlotNotice::InvalidPreview;
    }
    // No live state is replaced until both the machine and frame have been checked.
    if (!video.reset_for_load(candidate ? image.video : slot_frame))
        return SlotNotice::Failed;
    if (candidate) {
        slot = std::move(candidate);
        slot_frame = image.video;
    }
    cached_slot = number;
#ifdef DREAM_WITH_AUDIO
    machine.sink.discard_for_load();
#endif
    slot->restore(next_pc);
    finish_recording("slot load");
    machine.restore_input_frame(session.prior_frames);
    update_audio_levels();
    snapshots = {};
    // Preserve the exact decoded image, including the original AICA layout.
    if (image.needs_upgrade() && !store->upgrade(number, std::move(image)))
        return SlotNotice::UpgradeFailed;
    return SlotNotice::Loaded;
}

// The VBlank event is disarmed while its callback runs. Wait until the host
// stack has unwound and the guest dispatcher owns the continuation, including
// when saving or loading from pause. Only the guest thread touches the slot.
void WindowRun::service_slot(std::uint32_t& next_pc) {
    // A save posted after pacing waits for the next scan-out's budget.
    // Pause and load must still work without another VBlank.
    if (!opt.unthrottled && !save_deadline && !window_state.paused.load() &&
        video.pending_slot() == SlotRequest::Save)
        return;
    const auto deadline = std::exchange(save_deadline, std::nullopt);
    // A live save consumes the normal pacing budget. Let queued audio play
    // through capture. Only a load or an actual pause suspends the timeline.
    std::optional<HostClock::time_point> pause_start;
    const auto begin_pause = [&] {
        if (pause_start)
            return;
        pause_start = HostClock::now();
#ifdef DREAM_WITH_AUDIO
        machine.sink.set_paused(true);
#endif
    };
    bool restored = false;
    for (;;) {
        if (window_state.close_requested.load())
            throw StopRun{"the window was closed"};
        const auto [request, number] = video.take_slot_request();
        if (request == SlotRequest::Load || window_state.paused.load())
            begin_pause();
        if (request != SlotRequest::None) {
            try {
                const auto notice = request == SlotRequest::Save ? save_slot(number, next_pc)
                                                                 : load_slot(number, next_pc);
                restored |= notice == SlotNotice::Loaded || notice == SlotNotice::UpgradeFailed;
                video.slot_notice(notice, number);
            } catch (const std::exception& e) {
                std::fprintf(stderr, "state: %s\n", e.what());
                video.slot_notice(SlotNotice::Failed, number);
            }
        }
        if (!window_state.paused.load())
            break;
        // The player may have paused while the renderer was saving the frame.
        begin_pause();
        window_state.guest_paused = true;
        while (window_state.paused.load() && !window_state.close_requested.load() &&
               !video.slot_requested())
            render::sleep_precise_ns(2'000'000);
        window_state.guest_paused = false;
    }
    if (!pause_start) {
        if (deadline)
            pace_until(*deadline);
        return;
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
        paused_for += HostClock::now() - *pause_start;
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
        window_state.guest_paused = true;
        while (window_state.paused.load() && !window_state.close_requested.load())
            dream::render::sleep_precise_ns(5'000'000);
        window_state.guest_paused = false;
#ifdef DREAM_WITH_AUDIO
        machine.sink.set_paused(false);
#endif
        paused_for += std::chrono::steady_clock::now() - p0;
        if (window_state.close_requested.load())
            throw StopRun{"the window was closed"};
    }
    // Normally pace before triggering Maple DMA. A pending live save borrows
    // this wait at the first safe dispatch after scan-out.
    video.scan_out(snapshots.state(machine.sys, machine.pvr.reg_block()));
    pace();
    if (window_state.close_requested.load())
        throw StopRun{"the window was closed"};
    if (previous_vblank)
        previous_vblank();
    bool coin1 = false, coin2 = false;
    if (opt.replay_input.empty())
        video.read_coins(coin1, coin2);
    machine.finish_input_frame(machine.tape->frame, session.atomiswave.get(), coin1, coin2);
    machine.maple.vblank();
    patches.on_window_vblank(machine.sys, &machine.aica);
    update_audio_levels();
    patches.sync_live_values(machine.sys, [&](std::string_view key, int value) {
        live->imgui.sync_patch_value(key, value);
    });
    if (arcade)
        live->imgui.sync_arcade_settings(arcade->update(machine.sys));
    if (live->stress.point != VideoStress::Point::None)
        measure_vblank(machine.sys.spg.frames());
#ifdef DREAM_WITH_AUDIO
    // Start only after priming. Stress runs own their measurement interval.
    else if (machine.sink.is_open() && !opt.unthrottled && machine.sys.spg.frames() % 60 == 0 &&
             log::enabled(log::Module::Audio, log::Level::Warn)) {
        auto& sink = machine.sink;
        if (!audio_monitor && sink.pushed >= 2048) {
            sink.monitor_underflow(true);
            audio_monitor = true;
        }
        const auto count = sink.underflow_requests();
        if (count != last_underflows || sink.dropped != last_dropped) {
            DREAM_LOG_WARN(Audio, "Offline underflows=%llu dropped=%llu frame=%llu",
                           static_cast<unsigned long long>(count - last_underflows),
                           static_cast<unsigned long long>(sink.dropped - last_dropped),
                           static_cast<unsigned long long>(machine.sys.spg.frames()));
            last_underflows = count;
            last_dropped = sink.dropped;
        }
    }
#endif
}

void WindowRun::sample_input() {
    if (window_state.close_requested.load() || !opt.replay_input.empty() || machine.tape->scripted)
        return;
    dream::maple::ControllerState input2{};
    bool unused1 = false, unused2 = false;
    auto input1 = video.read_input(input2, unused1, unused2);
    machine.socd_p1.clean(input1);
    machine.socd_p2.clean(input2);
    machine.pad_ptr->state = input1;
    machine.pad_b_ptr->state = input2;
    if (machine.tape->output)
        machine.record_input(true);
}

void WindowRun::pace() {
    if (opt.unthrottled)
        return;
    live->stress.stall(VideoStress::Point::Logic, machine.sys.spg.frames());
    const auto guest =
        std::chrono::duration<double>(static_cast<double>(machine.sys.ctx.cycles) / 200e6);
    const auto target = window_state.pacing_start + paused_for +
                        std::chrono::duration_cast<std::chrono::steady_clock::duration>(guest);
    if (!save_deadline && !machine.sys.interpret_all && !window_state.paused.load() &&
        video.pending_slot() == SlotRequest::Save) {
        save_deadline = target;
        return;
    }
    pace_until(target);
}

void WindowRun::pace_until(HostClock::time_point target) {
    const auto now = std::chrono::steady_clock::now();
    if (target > now && target - now < std::chrono::seconds(1)) {
        const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(target - now).count();
        if (ns > 0)
            dream::render::sleep_precise_ns(static_cast<std::uint64_t>(ns));
    } else if (now > target + std::chrono::milliseconds(50)) {
        paused_for += (now - target);
    }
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
