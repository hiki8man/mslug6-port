#pragma once

#include "native/ninja/draw.h"

namespace dream::native::ninja {

// The screen block holds four scale/offset floats, the two depth limits at
// +0x30 and a guest pointer to the projection buffer at +0x70. The last
// two fields name the continuation marker literal and final JSR site.
struct ProjectedBindings {
    DrawBindings draw;
    std::uint32_t screen, markers, final_call;
};

// Whole fp0 entry only. Fall back before any guest writes if the call needs
// clipping, has a nonstandard mapping or could cross an event deadline.
bool draw_3d(sh4::Ctx& c, Memory& m, const timing::Path& path, const DrawCalls& calls,
             const timing::Path& projection, ProjectedBindings bindings, Strip format,
             Fallback* reason = nullptr) noexcept;

// For an observation-only adapter call trace_3d_entry instead of draw_3d.
// On the translated path call trace_3d_result when the projection returns,
// before the first test of R0. The native path supplies the same records.
void trace_3d_entry(const sh4::Ctx& c, Memory& m, ProjectedBindings bindings) noexcept;
void trace_3d_result(const sh4::Ctx& c, Memory& m, ProjectedBindings bindings,
                     Strip format) noexcept;

}  // namespace dream::native::ninja
