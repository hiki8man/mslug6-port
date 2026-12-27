#include "boot/boot_cli.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <string_view>

namespace dream::boot {

void print_usage(const char* argv0, std::FILE* out) {
    std::string drivers;
#ifdef DREAM_WITH_RENDERER
    for (const auto backend : render::kBackends) {
        const auto flag = std::string("--") + render::backend_key(backend);
        char line[128];
        std::snprintf(line, sizeof line, "  %-22s start with %s\n", flag.c_str(),
                      render::backend_name(backend));
        drivers += line;
    }
#endif
    std::fprintf(
        out,
        "usage: %s [--config GAME.toml] [options]\n"
        "\n"
        "The default is the built-in game profile with portable data next to the executable.\n"
        "With --config, runs headless unless a window or a renderer is requested.\n"
        "\n"
        "  --config FILE          local TOML for the linked game\n"
        "\n"
        "Playing:\n"
        "  --window               open a window and play; implies sound\n"
        "%s"
        "  --scale N              fix internal rendering at N times 640x480 (1 to 4, steps of "
        "0.5)\n"
        "                         Defaults to following the window. xBRZ allows half steps.\n"
        "  --fps                  start with the on-screen frame-rate counter showing\n"
        "  --present-mode M       vsync (default), mailbox or immediate for the window.\n"
        "                         Guest clock pacing is controlled separately by --unthrottled.\n"
        "  --bindings FILE        controller bindings file path.\n"
        "  --bios FILE            a 2 MB boot ROM image. Titles draw system text with its font;\n"
        "                         without it that text is blank. The BIOS calls stay native\n"
        "  --vmu FILE             a 128 KB memory-card image; writes are saved back to it.\n"
        "  --flash FILE           a 128 KB console flash image; without it one is synthesised\n"
        "                         Created, blank and formatted, if the path does not exist. A "
        "file\n"
        "                         that is not a card is refused, never overwritten.\n"
        "  --no-create-vmu        fail instead of creating a missing card\n"
        "  --unthrottled          run as fast as the host can rather than at the guest's clock\n"
        "  --accurate-load        use hardware-rate cart DMA and disable load-timing shortcuts\n"
        "  --no-audio / --audio   force sound off, or on for a headless run\n"
        "\n"
        "In the window: WASD moves P1, arrows move P2, J/K/L/U/I/O are arcade Buttons 1-6,\n"
        "Tab opens the menu, ~ pauses, 1 starts P1, 5 inserts a coin, F2 is Service and F3 is\n"
        "Test. F11 or Alt+Enter toggles fullscreen. Ctrl+F11 captures a frame.\n"
        "F10 toggles the frame-rate counter, F12 saves a screenshot, and Escape quits.\n"
        "Runtime patch options use local/config.toml (portable: data/config.toml) or the "
        "profile directory's patches.toml.\n"
        "\n"
        "How long to run:\n"
        "  --max-frames N         stop after N guest frames. Without it, and without\n"
        "                         --max-seconds or --stop-on-ta, the run continues until you quit\n"
        "                         or it faults.\n"
        "  --max-seconds S        stop after S seconds of guest time\n"
        "  --stop-on-ta           stop at the first display-list write\n"
        "\n"
        "Reproducing a run:\n"
        "  --rtc-seed N           seed the console clock with Unix seconds and run it on guest "
        "time\n"
        "  --press B@F[,B@F...]   hold a button for 8 frames from frame F (a b c x y z start\n"
        "                         up down left right), to get past screens that wait for input\n"
        "  --record-input FILE    write the controller state of every frame where it changes\n"
        "  --replay-input FILE    play a recording back instead of reading the controls. With the\n"
        "                         same --rtc-seed, boot ROM and memory-card image the run repeats\n"
        "\n"
        "Reporting what happened:\n"
        "  --report FILE          write the end-of-run report to a file as well as stdout\n"
        "  --suggest-config FILE  write the TOML this run earned: the call targets discovery\n"
        "                         never reached, and the regions the program copied and ran\n"
        "                         elsewhere. Paste into the game's config and rebuild.\n"
        "  --dump-ta FILE         capture a render's display list; without --dump-ta-frame or\n"
        "                         --dump-ta-at-frame it writes the first 64 as FILE.000, .001, "
        "...\n"
        "  --dump-ta-frame N      capture the Nth render only\n"
        "  --dump-ta-at-frame N   capture the first render at or after guest frame N\n"
        "  --dump-vram FILE       video memory and the PVR registers from the same instant\n"
        "  --dump-aram FILE       the 2 MB of sound RAM at the stop\n"
        "  --dump FILE            a memory range at the stop\n"
        "  --screenshot-at N      write a screenshot at the Nth presented frame (F12 by hand)\n"
        "  --screenshot-every N   write a screenshot every N presented frames\n"
        "  --capture-at N         write a full frame capture at the Nth (Ctrl+F11 by hand)\n"
        "  --wav FILE             record the audio as 16-bit stereo 44.1 kHz\n"
        "  --sample N             sample the CPU every N cycles (--sample-file FILE)\n"
        "\n"
        "Finding where two runs diverged:\n"
        "  --frame-trace FILE     compare CPU, memory, graphics and sound per VBlank\n"
        "  --trace-from N         first VBlank recorded by --frame-trace\n"
        "  --capture-sequence FILE --sequence-frame N  save ordered renders after VBlank N\n"
        "  --spin-skip            skip verified main RAM polling loops (default)\n"
        "  --no-spin-skip         execute every iteration for comparison\n"
        "  --write-hash FILE      a rolling hash of every guest write, one line per frame\n"
        "  --write-log FILE       every store in a window of the write sequence, with call sites\n"
        "  --write-log-range F:N  which window: N stores from the Fth\n"
        "  --mask-segment         ignore pointer segment bits when hashing and logging\n"
        "\n"
#ifdef DREAM_DEV_INTERPRETER
        "Development build only:\n"
        "  --coverage FILE        record SH-4 block and transfer coverage\n"
        "  --interpret            run everything through the interpreter\n"
        "  --replay               check each translated call against the interpreter\n"
        "  --replay-self-check    check the replay harness against itself\n"
        "  --replay-only ADDR     restrict the replay check to one function\n"
#endif
        "  --validation           enable graphics API validation\n"
        "  --framebuffer-writeback  write rendered frames back into video memory\n",
        argv0, drivers.c_str());
}

#ifdef DREAM_WITH_RENDERER
static render::Backend backend_flag(std::string_view arg) {
    return arg.starts_with("--") ? render::parse_backend(arg.substr(2))
                                 : render::Backend::Automatic;
}
#endif

ParseResult parse_boot_args(int argc, char** argv, BootOptions& opt) {
    for (int i = 1; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--config") && i + 1 < argc)
            opt.config = argv[++i];
        else if (!std::strcmp(argv[i], "--report") && i + 1 < argc)
            opt.report = argv[++i];
        else if (!std::strcmp(argv[i], "--stop-on-ta"))
            opt.stop_on_ta = true;
        else if (!std::strcmp(argv[i], "--max-frames") && i + 1 < argc)
            opt.max_frames = std::strtoull(argv[++i], nullptr, 0);
        else if (!std::strcmp(argv[i], "--dump") && i + 1 < argc)
            opt.dump = argv[++i];
        else if (!std::strcmp(argv[i], "--sample-file") && i + 1 < argc)
            opt.sample_file = argv[++i];
        else if (!std::strcmp(argv[i], "--sample") && i + 1 < argc)
            opt.sample_every = std::strtoull(argv[++i], nullptr, 0);
#ifdef DREAM_DEV_INTERPRETER
        else if (!std::strcmp(argv[i], "--interpret"))
            opt.interpret_all = true;
#endif
        else if (!std::strcmp(argv[i], "--wav") && i + 1 < argc)
            opt.wav = argv[++i];
        else if (!std::strcmp(argv[i], "--dump-aram") && i + 1 < argc)
            opt.dump_aram = argv[++i];
        else if (!std::strcmp(argv[i], "--dump-ta") && i + 1 < argc)
            opt.dump_ta = argv[++i];
        else if (!std::strcmp(argv[i], "--dump-vram") && i + 1 < argc)
            opt.dump_vram = argv[++i];
        else if (!std::strcmp(argv[i], "--no-create-vmu"))
            opt.no_create_vmu = true;
        else if (!std::strcmp(argv[i], "--screenshot-presented"))
            opt.shot_presented = true;
        else if (!std::strcmp(argv[i], "--present-mode") && i + 1 < argc) {
#ifdef DREAM_WITH_RENDERER
            const char* m = argv[++i];
            using PM = dream::render::Window::PresentMode;
            if (!std::strcmp(m, "mailbox"))
                opt.present_mode = PM::Mailbox;
            else if (!std::strcmp(m, "immediate"))
                opt.present_mode = PM::Immediate;
            else if (!std::strcmp(m, "vsync") || !std::strcmp(m, "fifo"))
                opt.present_mode = PM::Fifo;
            else {
                std::fprintf(stderr, "unknown present mode %s: vsync, mailbox or immediate\n", m);
                return ParseResult::Error;
            }
#else
            std::fprintf(stderr, "--present-mode needs a build with the renderer\n");
            return ParseResult::Error;
#endif
        } else if (!std::strcmp(argv[i], "--bindings") && i + 1 < argc) {
            opt.bindings_file = argv[++i];
            opt.bindings_file_set = true;
        } else if (!std::strcmp(argv[i], "--bios") && i + 1 < argc) {
            opt.bios_image = argv[++i];
        } else if (!std::strcmp(argv[i], "--flash") && i + 1 < argc) {
            opt.flash_image = argv[++i];
        } else if (!std::strcmp(argv[i], "--dump-flash") && i + 1 < argc) {
            opt.flash_dump = argv[++i];
        } else if (!std::strcmp(argv[i], "--vmu") && i + 1 < argc)
            opt.vmu = argv[++i];
        else if (!std::strcmp(argv[i], "--dump-ta-frame") && i + 1 < argc)
            opt.dump_ta_frame = std::strtoull(argv[++i], nullptr, 0);
        else if (!std::strcmp(argv[i], "--dump-ta-at-frame") && i + 1 < argc)
            opt.dump_ta_at_frame = std::strtoull(argv[++i], nullptr, 0);
        else if (!std::strcmp(argv[i], "--record-input") && i + 1 < argc)
            opt.record_input = argv[++i];
        else if (!std::strcmp(argv[i], "--replay-input") && i + 1 < argc)
            opt.replay_input = argv[++i];
        else if (!std::strcmp(argv[i], "--press") && i + 1 < argc)
            opt.presses = argv[++i];
        else if (!std::strcmp(argv[i], "--max-seconds") && i + 1 < argc)
            opt.max_seconds = std::strtoull(argv[++i], nullptr, 0);
        else if (!std::strcmp(argv[i], "--window"))
            opt.window_mode = true;
#ifdef DREAM_WITH_RENDERER
        else if (const auto backend = backend_flag(argv[i]);
                 backend != render::Backend::Automatic) {
            if (std::find(render::kBackends.begin(), render::kBackends.end(), backend) ==
                render::kBackends.end()) {
                std::fprintf(stderr, "This build does not include %s\n",
                             render::backend_name(backend));
                return ParseResult::Error;
            }
            opt.window_mode = true;
            opt.renderer_override = backend;
        }
#endif
        else if (!std::strcmp(argv[i], "--validation"))
            opt.validation = true;
        else if (!std::strcmp(argv[i], "--unthrottled"))
            opt.unthrottled = true;
        else if (!std::strcmp(argv[i], "--accurate-load"))
            opt.accurate_load = true;
        else if (!std::strcmp(argv[i], "--no-native"))
            opt.no_native = true;
        else if (!std::strcmp(argv[i], "--framebuffer-writeback"))
            opt.writeback = true;
        else if (!std::strcmp(argv[i], "--fps"))
            opt.start_with_fps = true;
        else if (!std::strcmp(argv[i], "--suggest-config") && i + 1 < argc)
            opt.suggest_config = argv[++i];
        else if (!std::strcmp(argv[i], "--screenshot-at") && i + 1 < argc)
            opt.screenshot_at = std::strtoull(argv[++i], nullptr, 0);
        else if (!std::strcmp(argv[i], "--screenshot-every") && i + 1 < argc)
            opt.screenshot_every = std::strtoull(argv[++i], nullptr, 0);
        else if (!std::strcmp(argv[i], "--capture-at") && i + 1 < argc)
            opt.capture_at = std::strtoull(argv[++i], nullptr, 0);
        else if (!std::strcmp(argv[i], "--rtc-seed") && i + 1 < argc)
            opt.rtc_seed = std::strtoull(argv[++i], nullptr, 0);
        else if (!std::strcmp(argv[i], "--frame-trace") && i + 1 < argc)
            opt.frame_trace = argv[++i];
        else if (!std::strcmp(argv[i], "--trace-from") && i + 1 < argc)
            opt.trace_from = std::strtoull(argv[++i], nullptr, 0);
        else if (!std::strcmp(argv[i], "--capture-sequence") && i + 1 < argc)
            opt.capture_sequence = argv[++i];
        else if (!std::strcmp(argv[i], "--sequence-frame") && i + 1 < argc)
            opt.sequence_frame = std::strtoull(argv[++i], nullptr, 0);
        else if (!std::strcmp(argv[i], "--spin-skip"))
            opt.spin_skip = true;
        else if (!std::strcmp(argv[i], "--no-spin-skip"))
            opt.spin_skip = false;
#ifdef DREAM_DEV_INTERPRETER
        else if (!std::strcmp(argv[i], "--coverage") && i + 1 < argc)
            opt.coverage = argv[++i];
#endif
        else if (!std::strcmp(argv[i], "--write-hash") && i + 1 < argc)
            opt.write_hash = argv[++i];
        else if (!std::strcmp(argv[i], "--write-log") && i + 1 < argc)
            opt.write_log = argv[++i];
        else if (!std::strcmp(argv[i], "--mask-segment"))
            opt.mask_segment = true;
        else if (!std::strcmp(argv[i], "--audio"))
            opt.audio = true;
        else if (!std::strcmp(argv[i], "--no-audio"))
            opt.no_audio = true;
#ifdef DREAM_DEV_INTERPRETER
        else if (!std::strcmp(argv[i], "--replay"))
            opt.replay_all = true;
        else if (!std::strcmp(argv[i], "--replay-self-check"))
            opt.replay_self_check = true;
        else if (!std::strcmp(argv[i], "--replay-only") && i + 1 < argc)
            opt.replay_only = argv[++i];
#endif
        else if (!std::strcmp(argv[i], "--write-log-range") && i + 1 < argc) {
            const char* spec = argv[++i];
            opt.log_from = std::strtoull(spec, nullptr, 0);
            if (const char* colon = std::strchr(spec, ':'))
                opt.log_count = std::strtoull(colon + 1, nullptr, 0);
        } else if (!std::strcmp(argv[i], "--scale") && i + 1 < argc) {
            char* end = nullptr;
            const double scale = std::strtod(argv[++i], &end);
            if (*end || !(scale >= 1 && scale <= 4) ||
                scale * 2 != static_cast<unsigned>(scale * 2)) {
                std::fprintf(stderr, "--scale must be 1 to 4 in steps of 0.5\n");
                return ParseResult::Error;
            }
            opt.scale_steps = static_cast<unsigned>(scale * 2);
        } else if (!std::strcmp(argv[i], "--help") || !std::strcmp(argv[i], "-h")) {
            print_usage(argv[0], stdout);
            return ParseResult::ExitOk;
        } else {
            std::fprintf(stderr, "unknown option: %s\n\n", argv[i]);
            print_usage(argv[0], stderr);
            return ParseResult::Error;
        }
    }
    return ParseResult::Ok;
}

}  // namespace dream::boot
