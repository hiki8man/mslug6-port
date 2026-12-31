#pragma once

#include <array>
#include <cstdint>
#include <iosfwd>
#include <span>

#include "dream/render/display_list.h"

#include "native/sdk.h"
#include "video/ninja_batch.h"

namespace dream::boot {

struct SequenceDraw;

// One resolved triangle strip, in actual submission order. Only screen-space
// vertices are valid here (use the projection result for 3D). No guest pointers.
struct NinjaCommand {
    std::array<std::uint32_t, 4> material;  // PCW, ISP, TSP, TCW
    std::uint32_t sprite_group;
    std::span<const native::sdk::Vertex> vertices;
};

// Append to a private candidate frame. Invalid commands leave it unchanged.
// The caller must discard the whole candidate on a gap or failed append.
bool append_ninja_command(render::Frame& frame, const NinjaCommand& command);

// Render-thread state. Keep both frames private until the whole submission
// is validated. The caller applies background, filters and patches just once.
class NinjaFrames {
public:
    using Count = unsigned long long;
    NinjaMode mode = NinjaMode::Off;
    bool direct = false;
    Count matched = 0, selected = 0, fast = 0, mismatch = 0, submitted = 0;

    ~NinjaFrames();
    render::Frame& decode(render::DisplayList& decoder, std::span<const std::uint32_t> stream,
                          std::span<const std::uint32_t> groups, const NinjaBatch* batch);
    bool using_commands() const noexcept { return chosen_; }

private:
    render::Frame candidate_;
    bool chosen_ = false;
    Count certified_ = 0;
    Count jobs_ = 0, checked_ = 0, ta_ns_ = 0, commands_ns_ = 0, compare_ns_ = 0;
    Count native_jobs_ = 0, mixed_jobs_ = 0, owned_ = 0, gaps_ = 0, logical_ = 0, queued_ = 0;
};

// Offline check for one submission. Reconstruct from the command file alone,
// then compare with the independently decoded TA reference before GPU replay.
render::Frame verify_ninja_commands(std::istream& input, const SequenceDraw& draw,
                                    const render::Frame& reference);

}  // namespace dream::boot
