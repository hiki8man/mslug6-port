#pragma once

#include "native/timing.h"

namespace dream {
class Memory;
}

namespace dream::native::ninja {

// The adapter supplies guest addresses after verifying the literal pool.
// The context table uses 48-byte records. Initialization touches 11 words only.
bool set_current_context(sh4::Ctx& c, Memory& m, const timing::Path& path, std::uint32_t table,
                         std::uint32_t current) noexcept;
bool init_context(sh4::Ctx& c, Memory& m, const timing::Path& path) noexcept;

enum class ContextField : std::uint32_t {
    TextureFilter = 0xffff9fffu,
    TextureClamp = 0xfffe7fffu,
    Fog = 0xff3fffffu,
};

// Bind only the TSP read/modify/write leaf, not the start of a blending helper.
bool set_context_field(sh4::Ctx& c, Memory& m, const timing::Path& path, std::uint32_t current,
                       ContextField field) noexcept;

}  // namespace dream::native::ninja
