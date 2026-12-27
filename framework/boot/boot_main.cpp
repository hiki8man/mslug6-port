// One boot, followed by a fresh boot on guest reset or a renderer change.
// Exit codes: 0 for a requested stop, 1 for a runtime fault, 2 for a setup error.
#include <cstdio>
#include <exception>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <utility>

#include "dream/log.h"
#include "dream/runtime/sh4/abi.h"

#include "boot/boot.h"
#include "boot/boot_cli.h"
#include "boot/boot_debug.h"
#include "boot/boot_diagnostics.h"
#include "boot/boot_machine.h"
#include "boot/boot_profile.h"
#include "boot/execution_log.h"
#include "boot/guest_run.h"
#include "boot/miss_log.h"
#include "boot/video/render_sequence.h"
#ifdef DREAM_DEV_INTERPRETER
#include "boot/discovery_log.h"
#endif
#ifdef DREAM_RUNTIME_INTERPRETER
#include "boot/fallback_report.h"
#endif
#include "boot/session.h"
#ifdef DREAM_WITH_RENDERER
#include "boot/window_run.h"
#endif

namespace {
using dream::boot::BootSession;

int run_board(int argc, char** argv, const dream::boot::GameProfile& game, BootSession& session) {
    using namespace dream::boot;
    namespace host = dream::host;

    BootOptions opt;
    switch (parse_boot_args(argc, argv, opt)) {
        case ParseResult::Ok:
            break;
        case ParseResult::ExitOk:
            return 0;
        case ParseResult::Error:
            return 2;
    }

#ifdef DREAM_WITH_RENDERER
    // A developer build can be launched directly from build*/game as well as
    // from the checkout. A portable copy still uses the cartridge prompt.
    if (argc == 1 && session.open_lobby) {
        const auto source = host::development_profile(
            host::launcher ? host::launcher->root
                           : std::filesystem::absolute(argv[0]).parent_path());
        if (!source.empty()) {
            opt.config = source.string();
            opt.window_mode = true;
        }
    }
#endif
    BootProfile profile;
    switch (load_boot_profile(argv[0], game, opt, profile)) {
        case ParseResult::Ok:
            break;
        case ParseResult::ExitOk:
            return 0;
        case ParseResult::Error:
            return 2;
    }
    const auto& cfg = profile.config;
    std::string err;
    Patches patches(game.patches, game.texture_transform_filter);
    const PatchOptions patch_options{cfg.id, cfg.atomiswave.has_value(), opt.accurate_load,
                                     opt.window_mode && !opt.writeback};
    if (!patches.configure(profile.settings_path, profile.profile_dir, patch_options, err)) {
        DREAM_LOG_ERROR(Game, "Patch configuration failed");
        std::fprintf(stderr, "%s\n", err.c_str());
        return 2;
    }
    if (game.set_native)
        game.set_native(!opt.no_native);

    DREAM_LOG_INFO(Game, "Boot window=%d native=%d accurate_load=%d", opt.window_mode,
                   !opt.no_native, opt.accurate_load);
    BootMachine machine;
    if (!machine.init(opt, profile, patches, game, session.atomiswave, session.rtc_seconds,
                      session.prior_frames)) {
        DREAM_LOG_ERROR(AW, "Board initialization failed");
        return 2;
    }

    install_capture_tags(machine, game, opt);
    ExecutionLog execution;
    if (!execution.attach(machine, profile, opt, session.prior_frames, session.prior_cycles,
                          session.rtc_seconds.has_value())) {
        std::fprintf(stderr, "cannot open frame trace or coverage output\n");
        return 2;
    }
    SequenceCapture sequence;
    sequence.attach(machine.sys, machine.pvr, opt.capture_sequence, opt.sequence_frame,
                    session.prior_frames);
#ifdef DREAM_WITH_RENDERER
    std::unique_ptr<WindowRun> window;
    if (opt.window_mode) {
        window = std::make_unique<WindowRun>(session, machine, patches, game, opt, &sequence);
        if (!window->open(profile))
            return 2;
    }
#endif

    BootDebug debug;
    if (!debug.install(machine.sys, opt, session.prior_frames, session.prior_cycles,
                       session.rtc_seconds.has_value()))
        return 2;

#ifdef DREAM_DEV_INTERPRETER
    DiscoveryLog discovery;
    if (opt.window_mode || !opt.suggest_config.empty() || !opt.coverage.empty()) {
        std::optional<std::filesystem::path> location;
        if (!opt.window_mode && !opt.coverage.empty())
            location = std::filesystem::path(opt.coverage).parent_path();
        discovery.attach(machine.sys, game, profile, machine.bytes.size(), session.prior_frames,
                         location);
    }
#endif
#ifdef DREAM_RUNTIME_INTERPRETER
    FallbackReport fallback;
    fallback.attach(machine.sys, profile, machine.bytes);
#endif
    TranslationMissLog misses(machine.sys, profile, machine.bytes);
#ifndef DREAM_RUNTIME_INTERPRETER
    if (!dream::sh4::find_function(cfg.entry, &machine.sys.memory)) {
        // The preflight check exits before the normal guest dispatch hook.
        machine.sys.on_translation_miss(cfg.entry, 0, false);
        DREAM_LOG_ERROR(CPU, "No translated entry at 0x%08x", cfg.entry);
        std::fprintf(stderr, "no translated function at entry 0x%08x\n", cfg.entry);
        return 2;
    }
#endif
    GuestRun guest;
#ifdef DREAM_WITH_RENDERER
    if (window)
        window->run(guest, cfg.entry);
    else
#endif
        guest.execute(machine, opt, cfg.entry);
    patches.on_run_stopped(machine.sys);

#ifdef DREAM_WITH_RENDERER
    if (window)
        window->report_timing();
#endif
    debug.finish(machine.sys, opt, session.prior_frames, session.prior_cycles);
    machine.finish_io(opt);
#ifdef DREAM_WITH_RENDERER
    if (window)
        window->close();
#endif

    write_end_of_run_outputs(argv[0], opt, cfg, machine.sys, machine.bios, machine.pvr, guest.stop,
                             guest.elapsed(), machine.bytes, machine.ipbin, machine.maple,
                             machine.pad_ptr, machine.card_ptr, machine.aica, machine.g2,
                             machine.sysblock, machine.dmac, machine.scif, machine.arm_pcs,
                             machine.pcm, debug.samples);

    if (session.atomiswave)
        session.atomiswave->report();
    int rc = guest.rc;
    if (!sequence.finish(guest.soft_reset))
        rc = 1;
    if (!execution.finish()) {
        std::fprintf(stderr, "failed to write frame trace or coverage output\n");
        rc = 1;
    }
    if (opt.stop_on_ta && !machine.reached_ta && rc == 0)
        rc = 1;
    if (guest.soft_reset && rc == 0) {
        DREAM_LOG_INFO(AW, "Restart requested after %llu VBlanks",
                       static_cast<unsigned long long>(machine.sys.spg.frames()));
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
#ifdef DREAM_WITH_RENDERER
    return run_game(argc, argv, game, game.open_lobby);
}

int dream::boot::run_game(int argc, char** argv, const GameProfile& game, OpenLobby lobby) {
#endif
    log::Session logging;
    BootSession session;
#ifdef DREAM_WITH_RENDERER
    session.open_lobby = std::move(lobby);
#endif
    for (;;) {
        session.restart = false;
        const int rc = run_board(argc, argv, game, session);
        if (rc)
            DREAM_LOG_ERROR(Core, "Boot stopped code=%d", rc);
        if (!session.restart || rc != 0)
            return rc;
#ifdef DREAM_WITH_RENDERER
        if (session.start_match) {
            auto play = std::exchange(session.start_match, {});
            // The board destructor saves personal NVRAM. The room always uses
            // a fresh, non-persistent board and has no access to offline slots.
            session.leave_offline();
            if (game.enable_sprite_tags)
                game.enable_sprite_tags(false);
            try {
                if (!play(session.window, argv[0], game))
                    return 0;
            } catch (const std::exception& e) {
                DREAM_LOG_ERROR(Netplay, "P2P session failed, returning to offline mode");
                std::fprintf(stderr, "P2P: %s\n", e.what());
                render::Window::show_error("P2P", e.what());
            }
        }
#endif
    }
}
