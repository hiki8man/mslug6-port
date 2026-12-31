#include <array>

#include "doctest.h"
#include "session/discovery.h"

using dream::boot::discovery_entry;

TEST_CASE("discovery emits seeds in the game's link segment") {
    constexpr std::uint32_t base = 0x8C020000u;
    constexpr std::size_t size = 0x400u;
    const std::array known{0xAC020080u};
    for (auto target : {0x8C020120u, 0x0C020120u, 0xAC020120u})
        CHECK(discovery_entry(target, base, size, known).value_or(0) == 0x8C020120u);
    CHECK(discovery_entry(0x8C020120u, 0x0C020000u, size, {}).value_or(0) == 0x0C020120u);
    CHECK_FALSE(discovery_entry(0x8C020080u, base, size, known));
    CHECK_FALSE(discovery_entry(0x80020120u, base, size, known));
    CHECK_FALSE(discovery_entry(base - 2, base, size, known));
    CHECK_FALSE(discovery_entry(base + size, base, size, known));
    CHECK_FALSE(discovery_entry(base + 1, base, size, known));
}
