#include "boot/window_run.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <string_view>
#include <utility>

#include "dream/log.h"
#include "dream/runtime/i18n.h"

#include "boot/boot.h"
#include "boot/boot_cli.h"
#include "boot/boot_debug.h"
#include "boot/session.h"
#include "boot/window_renderer.h"
#include "machine/guest_run.h"
#include "machine/machine.h"
#include "session/boot_profile.h"
#include "video/ninja_live.h"

namespace dream::boot {

WindowRun::~WindowRun() {
    detach();
}

bool WindowRun::open(const BootProfile& profile) {
    const auto& cfg = profile.config;
    const auto legacy =
        profile.cartridge ? profile.profile_dir / "states" : std::filesystem::path{};
    store = std::make_unique<SlotStore>(profile.states_dir(), MemorySlot::identity(game), legacy,
                                        game.accept_legacy_slot);
    if (session.atomiswave && game.arcade_settings) {
        arcade = game.arcade_settings();
        arcade->on_machine_ready(*session.atomiswave);
    }
    dream::i18n::global().load_directory(profile.profile_dir / "locales");
    if (!session.renderer_options_loaded) {
        session.renderer_override = opt.renderer_override;
        session.renderer_options_loaded = true;
    }
    const auto make_live = [&] {
        auto candidate = std::make_unique<Live>(session.window, game.render);
        candidate->imgui.set_lobby_available(static_cast<bool>(session.open_lobby));
        candidate->imgui.set_game_menu(game.title, patches.menu_entries());
        candidate->imgui.set_crop(game.crop);
        candidate->imgui.set_audio_menu(game.audio_menu());
        if (game.enable_sprite_tags && game.capture_sprite_tags && game.sprite_layout &&
            game.sprite_layout->valid()) {
            candidate->sprite_layout = game.sprite_layout;
            candidate->enable_sprite_tags = game.enable_sprite_tags;
        }
        candidate->imgui.set_video_filters(game.video_filters, candidate->sprite_layout != nullptr);
        if (arcade)
            candidate->imgui.set_arcade_settings(arcade->entries());
        candidate->imgui.set_config_path(profile.settings_path.string());
        candidate->show_fps = session.show_fps.value_or(opt.start_with_fps);
        candidate->shot_presented = opt.shot_presented;
        candidate->window.set_present_mode(opt.present_mode);
        return candidate;
    };
    const auto& title = cfg.title.empty() ? game.title : cfg.title;
    std::string failures;
    live = open_renderer(make_live, title, patches,
                         {session.renderer_override, opt.scale_steps, opt.validation}, failures);
    if (!live) {
        DREAM_LOG_ERROR(Video, "No usable renderer");
        std::fprintf(stderr, "window: no available renderer\n");
        // Windowed builds have no console. Keep bounded diagnostic runs unattended.
        if (!opt.max_frames && !opt.max_seconds && !opt.stop_on_ta)
            render::Window::show_error("No available renderer", failures.c_str());
        return false;
    }
#if defined(DREAM_NINJA_LIVE) && defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
    // This is the offline window. A lobby or match sharing the same SDL
    // window must retain its own submission policy, even after a reset.
    if (const char* setting = std::getenv("AW_U4")) {
        const std::string_view mode(setting);
        const auto backend = live->window.backend();
        const auto* host = std::getenv("AW_NINJA_HLE");
        if ((mode == "1" || mode == "queue" || mode == "direct") &&
            (backend == render::Backend::Direct3D11 || backend == render::Backend::Vulkan) &&
            (!host || std::string_view(host) == "1") &&
            ninja_mode(render::Submission::Ninja) == NinjaMode::Ninja) {
            live->ninja.mode = NinjaMode::Ninja;
            live->host_draw = true;
            live->ninja.direct = mode != "queue";
            live->compact_native = mode != "direct";
        }
    }
#endif
    machine.sysblock.on_texture_dma = [] {
        if (std::getenv("DREAM_TEX_DMA_TRACE"))
            std::fprintf(stderr, "tex-dma: dirty\n");
    };
    live->update_presentation();
    live->set_video_filter(live->imgui.video_filter());
    if (session.rtc_seconds) {
        VideoState blank{};
        blank.regs[0x0E8 / 4] = 8;
        live->present(blank, 0);
        live->presented = 0;
        live->fps_mark = {};
    }
    live->screenshot_at = opt.screenshot_at;
    live->capture_at = opt.capture_at;
    live->screenshot_every = opt.screenshot_every;
    live->screenshots = session.screenshots;
    live->captures = session.captures;
    if (opt.bindings_file_set) {
        live->bindings_path = opt.bindings_file;
        live->load_arcade_input();
    } else {
        live->bindings_path.clear();
        live->window.set_arcade_input(live->imgui.take_arcade_input());
    }

    store->prefetch_current();
    attach();
    return true;
}

void WindowRun::run(GuestRun& guest, std::uint32_t entry) {
    guest.on_dispatch = [this](std::uint32_t& next_pc) {
        if (window_state.paused.load(std::memory_order_relaxed) || video.slot_requested())
            service_slot(next_pc);
    };
    const auto result = run_window(
        *live, video, *store, patches, arcade.get(), window_state,
        [&] {
#ifdef DREAM_NINJA_LIVE
            pvr::HostDraw host(machine.sys.memory, live->host_draw && !opt.writeback &&
                                                       !previous_render && !opt.stop_on_ta);
            snapshots.compact_native = live->compact_native;
            NinjaCapture capture(opt.writeback || pvr::HostDraw::current() ? NinjaMode::Off
                                                                           : live->ninja.mode);
#endif
            guest.execute(machine, opt, entry);
            return guest.soft_reset;
        },
        [&] { return session.visit(*live, opt.config); });
    guest.on_dispatch = {};
    store->finish();
    for (;;) {
        const auto completed = store->poll();
        if (completed.result == SlotResult::None)
            break;
        if (completed.result == SlotResult::Failed ||
            completed.result == SlotResult::UpgradeFailed) {
            DREAM_LOG_WARN(State, "Pending write failed slot=%u", completed.number);
            std::fprintf(stderr, "state: write failed for %s %u\n",
                         completed.number ? "slot" : "selection", completed.number);
        }
    }
    if (result == WindowExit::Lobby) {
        finish_recording("P2P match");
        DREAM_LOG_INFO(Core, "Switching to P2P");
        guest.soft_reset = true;
        guest.stop = "starting P2P match";
    } else if (result == WindowExit::Restart || result == WindowExit::RestartRenderer) {
        finish_recording("host restart");
        guest.soft_reset = true;
        restart_renderer = result == WindowExit::RestartRenderer;
        DREAM_LOG_INFO(Core, "Restart reason=%s", restart_renderer ? "renderer" : "menu");
        guest.stop = restart_renderer ? "renderer switch" : "menu restart";
    } else if (guest.soft_reset && result == WindowExit::Closed) {
        guest.soft_reset = false;
        guest.stop = "the window was closed";
    } else if (result == WindowExit::Failed) {
        guest.stop = "window/render thread fault";
        guest.rc = 1;
    }

    detach();
    if (arcade)
        arcade->update(machine.sys, true);
}

void WindowRun::finish_recording(const char* reason) {
    if (!machine.tape->output)
        return;
    machine.tape->close();
    session.recording_finished = true;
    DREAM_LOG_INFO(Core, "Input recording stopped at %s", reason);
    std::fprintf(stderr, "input: recording stopped at %s, kept %s\n", reason,
                 opt.record_input.c_str());
}

void WindowRun::report_timing() {
    std::printf("video queues: %llu draws superseded, %llu presentations superseded\n",
                static_cast<unsigned long long>(video.skipped_renders),
                static_cast<unsigned long long>(video.skipped_presents));
    if (!logic_intervals.empty()) {
        std::sort(logic_intervals.begin(), logic_intervals.end());
        const auto wall = std::chrono::duration<double>(last_measured - first_measured).count();
        const double guest = static_cast<double>(last_cycles - first_cycles) / 200e6;
        std::printf(
            "video stress: %llu delays of %lld ms, %zu VBlanks, guest %.4fx, "
            "frame interval p99 %.2f ms, max %.2f ms\n",
            static_cast<unsigned long long>(live->stress.stalls),
            static_cast<long long>(live->stress.delay.count()), logic_intervals.size(),
            guest / wall, logic_intervals[(logic_intervals.size() - 1) * 99 / 100],
            logic_intervals.back());
#ifdef DREAM_WITH_AUDIO
        machine.sink.monitor_underflow(false);
        if (machine.sink.is_open())
            std::printf("video stress audio: %llu SDL requests short of samples\n",
                        static_cast<unsigned long long>(machine.sink.underflow_requests()));
#endif
    }
}

void WindowRun::close() {
    const auto counts = live->texture_counts();
    DREAM_LOG_INFO(Video,
                   "Offline draws=%llu presented=%llu skipped_draws=%llu skipped_presents=%llu "
                   "textures=%u failed=%u",
                   static_cast<unsigned long long>(live->rendered),
                   static_cast<unsigned long long>(live->presented),
                   static_cast<unsigned long long>(video.skipped_renders),
                   static_cast<unsigned long long>(video.skipped_presents), counts.decoded,
                   counts.failed);
    std::printf(
        "window: %llu frames drawn (%llu with a background plane), %llu presented (%llu "
        "decoded from video memory), %llu written back, %llu rendered to texture; textures %u "
        "decoded, %u failed, %u overwritten by a render, %llu palette changes\n",
        static_cast<unsigned long long>(live->rendered),
        static_cast<unsigned long long>(live->backgrounds),
        static_cast<unsigned long long>(live->presented),
        static_cast<unsigned long long>(live->decoded_frames),
        static_cast<unsigned long long>(live->written_back),
        static_cast<unsigned long long>(live->texture_renders), counts.decoded, counts.failed,
        counts.overwritten, static_cast<unsigned long long>(live->palette_changes));
    if (live->have_frame)
        std::printf("window: last shown %s\n", live->shown.describe().c_str());
    session.show_fps = live->show_fps;
    session.screenshots = live->screenshots;
    session.captures = live->captures;
    live.reset();
    if (restart_renderer) {
        session.window.destroy();
        session.renderer_override.reset();
    }
}
}  // namespace dream::boot
