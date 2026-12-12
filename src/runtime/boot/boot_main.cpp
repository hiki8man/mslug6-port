// Launcher orchestrating CLI parsing, portable ROM setup, hardware assembly, windowed
// presentation/input, debug hooks, and soft-reset lifecycle for recompiled titles.
//
// Exit code 0 when the run reached the requested stop, 1 on a fault, 2 on a setup error.
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <future>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "dream/runtime/i18n.h"
#include "dream/runtime/sh4/abi.h"
#include "dream/translator/config/game_config.h"

#include "runtime/boot/boot.h"
#include "runtime/boot/boot_cli.h"
#include "runtime/boot/boot_debug.h"
#include "runtime/boot/boot_diagnostics.h"
#include "runtime/boot/boot_machine.h"
#include "runtime/boot/boot_video.h"
#include "runtime/boot/boot_window.h"
#include "runtime/boot/patches/patches.h"

#ifdef DREAM_WITH_RENDERER
#include <SDL3/SDL_messagebox.h>
#endif

#ifdef DREAM_DEV_INTERPRETER
#include "dream/runtime/devinterp/interpreter.h"
#endif
namespace {

struct BootSession {
    std::unique_ptr<dream::aw::Machine> atomiswave;
    std::optional<std::uint32_t> rtc_seconds;
    std::uint64_t prior_frames = 0;
    std::uint64_t prior_cycles = 0;
    bool restart = false;
#ifdef DREAM_WITH_RENDERER
    dream::render::vk::Window window;
    std::optional<bool> show_fps;
    std::optional<dream::render::Backend> renderer_override;
    bool renderer_options_loaded = false;
    unsigned screenshots = 0;
    unsigned captures = 0;
#endif
};

int run_board(int argc, char** argv, const dream::boot::GameProfile& game, BootSession& session) {
    using namespace dream::boot;

    BootOptions opt;
    switch (parse_boot_args(argc, argv, opt)) {
        case ParseResult::Ok:
            break;
        case ParseResult::ExitOk:
            return 0;
        case ParseResult::Error:
            return 2;
    }

    dream::translator::GameConfig cfg;
    std::string err;
    const bool portable = opt.config.empty();
    if (portable) {
        if (!game.prepare_rom) {
            std::fprintf(stderr, "--config is required\n");
            return 2;
        }
#ifdef DREAM_WITH_RENDERER
        opt.window_mode = true;
#endif
        if (!game.prepare_rom(argv[0], cfg, opt.config))
            return 0;
    }
#ifndef DREAM_WITH_RENDERER
    if (opt.window_mode) {
        std::fprintf(stderr,
                     "this build has no renderer: configure with -DDREAM_RENDERER=ON and make sure "
                     "Vulkan, SDL3 and glslc are found\n");
        return 2;
    }
#endif
    if (!portable && !dream::translator::load_game_config(opt.config, cfg, err)) {
        std::fprintf(stderr, "%s\n", err.c_str());
        return 2;
    }

    const bool profile_matches = cfg.id == game.id;
    if (cfg.atomiswave && (!profile_matches || game.cart.empty())) {
        std::fprintf(stderr, "atomiswave: no cartridge layout for %s\n", cfg.id.c_str());
        return 2;
    }
    Patches patches(profile_matches && cfg.atomiswave ? game.patches
                                                      : std::span<const PatchFactory>{});
    const PatchOptions patch_options{cfg.id, cfg.atomiswave.has_value(), opt.accurate_load,
                                     opt.window_mode && !opt.writeback};
    if (!patches.configure(opt.config, patch_options, err)) {
        std::fprintf(stderr, "%s\n", err.c_str());
        return 2;
    }
    if (game.set_native)
        game.set_native(!opt.no_native);

    BootMachine machine;
    if (!machine.init(opt, cfg, patches, game.cart, session.atomiswave, session.rtc_seconds,
                      session.prior_frames))
        return 2;

    // Keep the optional host annotations alongside a selected TA capture for renderer diagnostics.
    if (profile_matches && game.capture_sprite_tags && game.enable_sprite_tags &&
        !opt.dump_ta.empty() && opt.dump_ta_at_frame && std::getenv("DREAM_DUMP_SPRITE_TAGS")) {
        game.enable_sprite_tags(true);
        auto dump = std::move(machine.pvr.on_render);
        machine.pvr.on_render = [&, dump = std::move(dump),
                                 captured = false](const auto& stream) mutable {
            if (dump)
                dump(stream);
            if (captured || machine.sys.spg.frames() < opt.dump_ta_at_frame)
                return;
            captured = true;
            const auto tags = game.capture_sprite_tags(stream);
            const auto path = opt.dump_ta + ".sprites";
            if (auto* file = std::fopen(path.c_str(), "wb")) {
                if (!tags.empty())
                    std::fwrite(tags.data(), sizeof(std::uint32_t), tags.size(), file);
                std::fclose(file);
            }
        };
    }

    std::unique_ptr<ArcadeSettings> arcade;
    if (opt.window_mode && profile_matches && session.atomiswave && game.arcade_settings) {
        arcade = game.arcade_settings();
        arcade->on_machine_ready(*session.atomiswave);
    }

#ifdef DREAM_WITH_RENDERER
    std::unique_ptr<Live> live;
    VideoQueue video;
    VideoSnapshots snapshots;
    WindowRunState window_state;
    bool restart_renderer = false;
    std::function<void(std::uint64_t)> measure_vblank;

    using HostClock = std::chrono::steady_clock;
    HostClock::time_point first_measured{}, last_measured{};
    std::uint64_t first_cycles = 0, last_cycles = 0;
    std::vector<double> logic_intervals;

    auto snapshot = [&] {
        VideoState state;
        std::copy_n(machine.pvr.reg_block(), state.regs.size(), state.regs.begin());
        state.pages = snapshots.capture(machine.sys.memory);
        state.frame = machine.sys.spg.frames();
        return state;
    };

    if (opt.window_mode) {
        dream::i18n::global().load_directory(std::filesystem::path(opt.config).parent_path() /
                                             "locales");
        using dream::render::Backend;
        if (!session.renderer_options_loaded) {
            session.renderer_override = opt.renderer_override;
            session.renderer_options_loaded = true;
        }
        const auto settings_path = std::filesystem::path(opt.config).parent_path() / "config.toml";
        const auto make_live = [&] {
            live = std::make_unique<Live>(session.window);
            live->imgui.set_game_menu(game.title, patches.menu_entries());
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
        const auto first = session.window.sdl_window() ? session.window.backend() : preferred;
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
            failures +=
                std::string(dream::render::backend_name(backend)) + ": " + live->error + "\n";
            live.reset();
            session.window.destroy();
        }
        if (!live) {
            std::fprintf(stderr, "window: no available renderer\n");
            // Windowed builds have no console. Keep bounded diagnostic runs unattended.
            if (!opt.max_frames && !opt.max_seconds && !opt.stop_on_ta)
                SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "No available renderer",
                                         failures.c_str(), nullptr);
            return 2;
        }
        machine.sysblock.on_texture_dma = [] {
            if (std::getenv("DREAM_TEX_DMA_TRACE"))
                std::fprintf(stderr, "tex-dma: dirty\n");
        };
        live->enable_sprite_tags = profile_matches ? game.enable_sprite_tags : nullptr;
        live->imgui.set_sprite_filters_available(live->enable_sprite_tags != nullptr);
        live->set_crop_448p(live->imgui.crop_448p());
        live->set_video_filter(live->imgui.video_filter());
        if (session.rtc_seconds) {
            VideoState blank{};
            blank.regs[0x0E8 / 4] = 8;
            live->present(blank, 0, 0);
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

        if (live->stress.point != VideoStress::Point::None) {
            measure_vblank = [&](std::uint64_t frame) {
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
            };
        }

        auto previous_render = std::move(machine.pvr.on_render);
        machine.pvr.on_render = [&, previous_render](const std::vector<std::uint32_t>& stream) {
            if (previous_render)
                previous_render(stream);
            if (window_state.close_requested.load())
                throw StopRun{"the window was closed"};
            if (std::getenv("DREAM_TA_SIZE_TRACE"))
                std::fprintf(stderr, "render f=%llu words=%zu\n",
                             (unsigned long long)machine.sys.spg.frames(), stream.size());
            const bool to_texture = (machine.pvr.reg(0x060) & 0x01000000u) != 0;
            VideoRender job{snapshot(), stream, machine.pvr.reg(0x060) & 0x00FFFFFFu, nullptr, {},
                            {},         {}};
            if (!to_texture)
                job.background_patches = patches.capture_render_background(machine.sys);
            if (!to_texture && !opt.writeback && profile_matches && game.capture_sprite_tags)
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
        };

        auto paused_for = std::chrono::steady_clock::duration::zero();
        auto previous_vblank = std::move(machine.sys.spg.on_vblank_out);
        machine.sys.spg.on_vblank_out = [&, previous_vblank, paused_for]() mutable {
            if (window_state.close_requested.load())
                throw StopRun{"the window was closed"};
            if (window_state.paused.load()) {
                const auto p0 = std::chrono::steady_clock::now();
#ifdef DREAM_WITH_AUDIO
                machine.sink.set_paused(true);
#endif
                while (window_state.paused.load() && !window_state.close_requested.load())
                    dream::render::vk::sleep_precise_ns(5'000'000);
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
            if (opt.unthrottled)
                return;
            live->stress.stall(VideoStress::Point::Logic, machine.sys.spg.frames());
            const auto guest =
                std::chrono::duration<double>(static_cast<double>(machine.sys.ctx.cycles) / 200e6);
            const auto target =
                window_state.pacing_start + paused_for +
                std::chrono::duration_cast<std::chrono::steady_clock::duration>(guest);
            const auto now = std::chrono::steady_clock::now();
            if (target > now && target - now < std::chrono::seconds(1)) {
                const auto ns =
                    std::chrono::duration_cast<std::chrono::nanoseconds>(target - now).count();
                if (ns > 0)
                    dream::render::vk::sleep_precise_ns(static_cast<std::uint64_t>(ns));
            } else if (now > target + std::chrono::milliseconds(50)) {
                paused_for += (now - target);
            }
            if (measure_vblank)
                measure_vblank(machine.sys.spg.frames());
        };
    }
#endif

    BootDebug debug;
    if (!debug.install(machine.sys, opt, session.prior_frames, session.prior_cycles,
                       session.rtc_seconds.has_value()))
        return 2;

    if (!dream::sh4::find_function(cfg.entry)) {
        std::fprintf(stderr, "no translated function at entry 0x%08x\n", cfg.entry);
        return 2;
    }

    const char* stop = "returned from the entry function";
    bool soft_reset = false;
    int rc = 0;
    const auto t0 = std::chrono::steady_clock::now();
    auto guest_stop = t0;

    auto run_guest = [&] {
        try {
#ifdef DREAM_DEV_INTERPRETER
            if (opt.interpret_all) {
                dream::devinterp::Options iopt;
                iopt.call_translated = false;
                iopt.native_lo = dream::hle::Bios::kHookSystem;
                iopt.native_hi = dream::hle::Bios::kHookGd2 + 2;
                machine.sys.interpret_all = true;
                machine.sys.ctx.pc = cfg.entry;
                for (;;) {
                    try {
                        dream::devinterp::run(machine.sys.ctx, machine.sys.memory, 0, iopt,
                                              nullptr);
                        break;
                    } catch (const dream::sh4::NonLocalReturn& n) {
                        if (n.pc == 0)
                            break;
                        machine.sys.ctx.pc = n.pc;
                    }
                }
            } else
#endif
            {
                dream::sh4::run_guest(machine.sys.ctx, machine.sys.memory, cfg.entry);
            }
        } catch (const SoftReset&) {
            soft_reset = true;
            stop = "Atomiswave system reset";
        } catch (const StopRun& s) {
            stop = s.why;
        } catch (const std::exception& e) {
            stop = "fault";
            std::fprintf(stderr, "fault: %s (hooks at fault: %p, system: %p)\n", e.what(),
                         static_cast<void*>(dream::sh4::hooks()), static_cast<void*>(&machine.sys));
            rc = 1;
        } catch (...) {
            stop = "unexpected guest exception";
            rc = 1;
        }
        guest_stop = std::chrono::steady_clock::now();
    };

#ifdef DREAM_WITH_RENDERER
    if (live) {
        const auto result = run_window(*live, video, patches, arcade.get(), window_state, [&] {
            run_guest();
            return soft_reset;
        });
        if (result == WindowExit::Restart || result == WindowExit::RestartRenderer) {
            soft_reset = true;
            restart_renderer = result == WindowExit::RestartRenderer;
            stop = restart_renderer ? "renderer switch" : "menu restart";
        } else if (soft_reset && result == WindowExit::Closed) {
            soft_reset = false;
            stop = "the window was closed";
        } else if (result == WindowExit::Failed) {
            stop = "window/render thread fault";
            rc = 1;
        }
    } else
#endif
        run_guest();

    if (arcade)
        arcade->update(machine.sys, true);
    patches.on_run_stopped(machine.sys);
    const double host_s = std::chrono::duration<double>(guest_stop - t0).count();

#ifdef DREAM_WITH_RENDERER
    if (live) {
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
#endif

    debug.finish(machine.sys, opt, session.prior_frames, session.prior_cycles);
    machine.finish_io(opt);

#ifdef DREAM_WITH_RENDERER
    if (live) {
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
#endif

    write_end_of_run_outputs(
        argv[0], opt, cfg, machine.sys, machine.bios, machine.pvr, stop, host_s, machine.bytes,
        machine.ipbin, machine.maple, machine.pad_ptr, machine.card_ptr, machine.aica, machine.g2,
        machine.sysblock, machine.dmac, machine.scif, machine.arm_pcs, machine.pcm, debug.samples);

    if (session.atomiswave)
        session.atomiswave->report();
    if (opt.stop_on_ta && !machine.reached_ta && rc == 0)
        rc = 1;
    if (soft_reset && rc == 0) {
        session.rtc_seconds = machine.aica_rtc->seconds();
        session.prior_frames += machine.sys.spg.frames();
        session.prior_cycles += machine.sys.ctx.cycles;
        session.restart = true;
        std::printf("atomiswave: SB_SFRES reboot at frame %llu\n",
                    static_cast<unsigned long long>(session.prior_frames));
    }
    return rc;
}

}  // namespace

int dream::boot::run_game(int argc, char** argv, const GameProfile& game) {
    BootSession session;
    for (;;) {
        session.restart = false;
        const int rc = run_board(argc, argv, game, session);
        if (!session.restart || rc != 0)
            return rc;
    }
}
