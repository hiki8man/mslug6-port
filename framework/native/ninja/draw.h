#pragma once

#include <cstdint>

#include "native/ninja.h"
#include "native/timing.h"

namespace dream::native::ninja {

// All addresses are supplied by the adapter for one reviewed SDK revision.
// context and lists name pointer cells. active is the slot in which StartVertex
// publishes the address of the cursor that EndVertex will update.
struct VertexBindings {
    std::uint32_t context;
    std::uint32_t lists;
    std::uint32_t active;
};

enum class Header { Solid, Texture, SolidTranslucent, TextureTranslucent };

// These are whole leaves. The caller supplies a verified path generated for
// the specific function. Resume entries must continue through the translator.
bool start_vertex(sh4::Ctx& c, Memory& m, const timing::Path& path, VertexBindings bindings,
                  Header format, Fallback* reason = nullptr) noexcept;
bool end_vertex(sh4::Ctx& c, Memory& m, const timing::Path& path, std::uint32_t active,
                Fallback* reason = nullptr) noexcept;

// The control word controls colour clamp. The input mode is in r4.
bool set_color_mode(sh4::Ctx& c, Memory& m, const timing::Path& path, std::uint32_t context,
                    std::uint32_t control, Fallback* reason = nullptr) noexcept;

// SetData emits exactly one strip. The three words at parameters hold the two
// control words and the guest address of a cursor slot, in that order.
enum class Strip { Polygon, TextureEx, TextureHEx };
bool set_data_2d(sh4::Ctx& c, Memory& m, const timing::Path& path, std::uint32_t parameters,
                 Strip format, Fallback* reason = nullptr) noexcept;

// Whole-draw adapters must also validate the four header routines, colour
// selection and cursor finalizer before binding a caller. All costs come from
// their verified translations. entry is the caller's guest address.
struct DrawCalls {
    timing::Path color;
    std::uint32_t solid, solid_alpha, texture, texture_alpha, end;
};

struct DrawBindings {
    VertexBindings vertex;
    std::uint32_t control;
    std::uint32_t cursor;  // shared only by the segmented Start / SetData / End variants
};

bool start_2d(sh4::Ctx& c, Memory& m, const timing::Path& path, const DrawCalls& calls,
              DrawBindings bindings, std::uint32_t entry, Strip format,
              Fallback* reason = nullptr) noexcept;
bool end_2d(sh4::Ctx& c, Memory& m, const timing::Path& path, const DrawCalls& calls,
            DrawBindings bindings, std::uint32_t entry, Fallback* reason = nullptr) noexcept;

// One Polygon, Ex or HEx strip of at least three vertices. No graphics
// callbacks may be required inside the substituted function or its callees.
bool draw_strip(sh4::Ctx& c, Memory& m, const timing::Path& path, const DrawCalls& calls,
                DrawBindings bindings, std::uint32_t entry, Strip format,
                Fallback* reason = nullptr) noexcept;

}  // namespace dream::native::ninja
