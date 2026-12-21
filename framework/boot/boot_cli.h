#pragma once

#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>

#ifdef DREAM_WITH_RENDERER
#include "dream/render/window.h"
#endif

namespace dream::boot {

struct BootOptions {
    std::string config;
    std::string report;
    std::string sample_file;
    std::string dump;
    std::string wav;
    std::string dump_aram;
    std::string dump_ta;
    std::string dump_vram;
    std::string bindings_file;
    std::string flash_dump;
    std::string bios_image;
    std::string flash_image;
    std::string vmu;
    std::string presses;
    std::string record_input;
    std::string replay_input;
    std::string suggest_config;
    std::string write_hash;
    std::string frame_trace;
    std::string coverage;
    std::string capture_sequence;
    std::uint64_t trace_from = 0;
    std::uint64_t sequence_frame = 0;
    bool spin_skip = true;
    std::string write_log;
    std::string replay_only;

    std::uint64_t max_frames = 0;
    std::uint64_t max_seconds = 0;
    std::uint64_t sample_every = 0;
    std::uint64_t dump_ta_frame = 0;
    std::uint64_t dump_ta_at_frame = 0;
    std::uint64_t screenshot_at = 0;
    std::uint64_t capture_at = 0;
    std::uint64_t screenshot_every = 0;
    std::optional<std::uint64_t> rtc_seed;
    std::uint64_t log_from = 0;
    std::uint64_t log_count = 0;

    unsigned scale_steps = 0;  // Half steps. Zero follows the window.

    bool stop_on_ta = false;
    bool interpret_all = false;
    bool no_create_vmu = false;
    bool shot_presented = false;
    bool bindings_file_set = false;
    bool window_mode = false;
    bool validation = false;
    bool unthrottled = false;
    bool writeback = false;
    bool accurate_load = false;
    bool no_native = false;
    bool start_with_fps = false;
    bool mask_segment = false;
    bool audio = false;
    bool no_audio = false;
    bool replay_all = false;
    bool replay_self_check = false;

#ifdef DREAM_WITH_RENDERER
    std::optional<dream::render::Backend> renderer_override;
    dream::render::Window::PresentMode present_mode = dream::render::Window::PresentMode::Fifo;
#endif
};

enum class ParseResult { Ok, ExitOk, Error };

void print_usage(const char* argv0, std::FILE* out);
ParseResult parse_boot_args(int argc, char** argv, BootOptions& opt);

}  // namespace dream::boot
