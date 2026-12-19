#include <array>

#include "boot/discovery.h"
#include "doctest.h"

using dream::boot::discovery_entry;

TEST_CASE("discovery emits seeds in the game's link segment") {
    constexpr std::uint32_t base = 0x8C010000u;
    constexpr std::size_t size = 0x300000u;
    const std::array known{0xAC11FA04u};
    for (auto target : {0x8C1207C4u, 0x0C1207C4u, 0xAC1207C4u})
        CHECK(discovery_entry(target, base, size, known).value_or(0) == 0x8C1207C4u);
    CHECK(discovery_entry(0x8C1207C4u, 0x0C010000u, size, {}).value_or(0) == 0x0C1207C4u);
    CHECK_FALSE(discovery_entry(0x8C11FA04u, base, size, known));
    CHECK_FALSE(discovery_entry(0x801207C4u, base, size, known));
    CHECK_FALSE(discovery_entry(base - 2, base, size, known));
    CHECK_FALSE(discovery_entry(base + size, base, size, known));
    CHECK_FALSE(discovery_entry(base + 1, base, size, known));
}
