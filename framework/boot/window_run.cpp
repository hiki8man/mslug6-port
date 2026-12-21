#include "boot/window_run.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <utility>

#include "dream/runtime/i18n.h"

#include "boot/boot.h"
#include "boot/boot_cli.h"
#include "boot/boot_debug.h"
#include "boot/boot_machine.h"
#include "boot/boot_profile.h"
#include "boot/guest_run.h"
#include "boot/session.h"

namespace dream::boot {

WindowRun::~WindowRun() {
    detach();
}

bool WindowRun::open(const BootProfile& profile) {
    const auto& [cfg, profile_dir, settings_path] = profile;
    store = std::make_unique<SlotStore>(settings_path.parent_path() / "states",
                                        MemorySlot::identity(game));
    if (session.atomiswave && game.arcade_settings) {
        arcade = game.arcade_settings();
        arcade->on_machine_ready(*session.atomiswave);
    }
    dream::i18n::global().load_directory(profile_dir / "locales");
    using dream::render::Backend;
    if (!session.renderer_options_loaded) {
        session.renderer_override = opt.renderer_override;
        session.renderer_options_loaded = true;
    }
    const auto make_live = [&] {
        live = std::make_unique<Live>(session.window);
        live->imgui.set_lobby_available(game.open_lobby != nullptr);
        live->imgui.set_game_menu(game.title, patches.menu_entries());
        live->imgui.set_crop(game.crop);
        live->imgui.set_audio_groups_available(game.audio_sources != nullptr);
        if (game.enable_sprite_tags && game.capture_sprite_tags && game.sprite_layout &&
            game.sprite_layout->valid()) {
            live->sprite_layout = game.sprite_layout;
            live->enable_sprite_tags = game.enable_sprite_tags;
        }
        live->imgui.set_sprite_filters_available(live->sprite_layout != nullptr);
        if (arcade)
            live->imgui.set_arcade_settings(arcade->entries());
        live->imgui.set_config_path(settings_path.string());
        live->show_fps = session.show_fps.value_or(opt.start_with_fps);
        live->shot_presented = opt.shot_presented;
        live->window.set_present_mode(opt.present_mode);
    };
    make_live();
    const auto preferred = session.renderer_override.value_or(live->imgui.preferred_backend());
    // Reuse the working driver on a guest reset. Applying a new renderer destroys the
    // window first, so it probes the newly selected driver even after a previous failure.
    const auto first = session.window.is_open() ? session.window.backend() : preferred;
    const auto& title = cfg.title.empty() ? game.title : cfg.title;
    std::string failures;
    for (const auto backend : dream::render::backend_order(first, dream::render::kBackends)) {
        if (!live)
            make_live();
        if (live->start(opt.scale_steps, opt.validation, title, patches, backend)) {
            const auto requested =
                preferred == Backend::Automatic ? dream::render::kDefaultBackend : preferred;
            live->imgui.set_active_backend(backend, backend != requested);
            std::printf("renderer: %s%s\n", dream::render::backend_name(backend),
                        backend != requested ? " (fallback)" : "");
            break;
        }
        std::fprintf(stderr, "%s unavailable: %s\n", dream::render::backend_name(backend),
                     live->error.c_str());
        failures += std::string(dream::render::backend_name(backend)) + ": " + live->error + "\n";
        live.reset();
        session.window.destroy();
    }
    if (!live) {
        std::fprintf(stderr, "window: no available renderer\n");
        // Windowed builds have no console. Keep bounded diagnostic runs unattended.
        if (!opt.max_frames && !opt.max_seconds && !opt.stop_on_ta)
            render::Window::show_error("No available renderer", failures.c_str());
        return false;
    }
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
            guest.execute(machine, opt, entry);
            return guest.soft_reset;
        },
        [&] {
            return game.open_lobby ? game.open_lobby(*live, opt.config, session.start_match)
                                   : LobbyExit::Resume;
        });
    guest.on_dispatch = {};
    store->finish();
    for (;;) {
        const auto completed = store->poll();
        if (completed.result == SlotResult::None)
            break;
        if (completed.result == SlotResult::Failed)
            std::fprintf(stderr, "state: write failed for %s %u\n",
                         completed.number ? "slot" : "selection", completed.number);
    }
    if (result == WindowExit::Lobby) {
        guest.soft_reset = true;
        guest.stop = "starting P2P match";
    } else if (result == WindowExit::Restart || result == WindowExit::RestartRenderer) {
        guest.soft_reset = true;
        restart_renderer = result == WindowExit::RestartRenderer;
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
