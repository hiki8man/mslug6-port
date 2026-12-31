#include <cstdint>
#include <cstring>

#include "dream/runtime/mem/dc_memory.h"

#include "doctest.h"
#include "native/sdk.h"
#include "native/texture_state.h"

namespace {

using dream::mem::DcMemory;
using dream::native::ninja::Fallback;
using dream::native::ninja::set_texture_num;

constexpr dream::native::timing::Path kCosts{24};
using dream::sh4::Ctx;
namespace sdk = dream::native::sdk;

constexpr std::uint32_t kRoot = 0x8c001000u;
constexpr std::uint32_t kContext = 0x0c0020f4u;
constexpr std::uint32_t kList = 0xac003000u;
constexpr std::uint32_t kTable = 0x8d004000u;
constexpr std::uint32_t kTexture = 0x8c005000u;
constexpr std::uint32_t kEntry = kTable + 2 * 12 + 8;

Ctx prepare(DcMemory& m) {
    Ctx c{};
    for (unsigned i = 0; i < 16; ++i) c.r[i] = 1000 + i;
    c.r[4] = 2;
    c.t = 1;
    c.pc = 0x1010;
    c.pr = 0x2000;
    c.cycles = 100;
    c.next_event = 125;
    m.write32(kRoot, kContext);
    m.write32(kContext + 8, 0xabcd12ffu);
    m.write32(kContext + 12, 0x76543210u);
    m.write32(kContext + 40, kList);
    m.write32(kList, kTable);
    m.write32(kEntry, kTexture);
    m.write32(kTexture, 0xaaaa0015u);
    m.write32(kTexture + 4, 0x12345678u);
    return c;
}

TEST_CASE("Ninja texture selection updates both context words and the full leaf ABI") {
    DcMemory m;
    auto c = prepare(m);
    auto expected = c;
    expected.r[0] = 1;
    expected.r[1] = expected.r[2] = kContext;
    expected.r[3] = 0xffffffc0u;
    expected.r[4] = 0x12345678u;
    expected.r[5] = kTexture;
    expected.r[6] = kRoot;
    expected.t = 0;
    expected.cycles = 124;
    auto reason = Fallback::Source;
    REQUIRE(set_texture_num(c, m, kRoot, kCosts, &reason));
    CHECK(reason == Fallback::None);
    CHECK(std::memcmp(&c, &expected, sizeof(c)) == 0);
    CHECK(m.read32(kContext + 8) == 0xabcd12d5u);
    CHECK(m.read32(kContext + 12) == 0x12345678u);
    CHECK(m.read32(kContext + 40) == kList);
    CHECK(m.read32(kEntry) == kTexture);
    CHECK(m.faults().total() == 0);
}

TEST_CASE("Ninja texture selection observes an aliased descriptor after the first write") {
    DcMemory m;
    auto c = prepare(m);
    m.write32(kEntry, 0x81000000u + kContext + 4);
    m.write32(kContext + 4, 0x12345601u);
    REQUIRE(set_texture_num(c, m, kRoot, kCosts));
    CHECK(c.r[4] == 0xabcd12c1u);
    CHECK(m.read32(kContext + 12) == 0xabcd12c1u);
}

TEST_CASE("Ninja texture selection rejects unstable pointers and short budgets before writing") {
    DcMemory m;
    const auto c = prepare(m);
    const auto reject = [&](Ctx input, std::uint32_t root, Fallback why) {
        const auto before = input;
        const auto mode = m.read32(kContext + 8);
        auto reason = Fallback::None;
        CHECK_FALSE(set_texture_num(input, m, root, kCosts, &reason));
        CHECK(reason == why);
        CHECK(std::memcmp(&input, &before, sizeof(input)) == 0);
        CHECK(m.read32(kContext + 8) == mode);
        CHECK(m.read32(kContext + 12) == 0x76543210u);
    };
    sdk::set_enabled(sdk::Module::Ninja, false);
    reject(c, kRoot, Fallback::Disabled);
    sdk::set_enabled(sdk::Module::Ninja, true);
    m.journaling = true;
    reject(c, kRoot, Fallback::Tracing);
    m.journaling = false;
    m.hash_writes = true;
    reject(c, kRoot, Fallback::Tracing);
    m.hash_writes = false;
    CHECK(m.journal.empty());
    CHECK(m.writes_hashed == 0);
    auto bad = c;
    for (unsigned delta : {0u, 1u, 23u, 24u}) {
        bad.next_event = c.cycles + delta;
        reject(bad, kRoot, Fallback::Budget);
    }
    bad = c;
    bad.r[4] = 0xffffffffu;
    reject(bad, kRoot, Fallback::Arguments);
    reject(c, 0x005f8000u, Fallback::Source);
    reject(c, kRoot + 2, Fallback::Source);
    for (auto address : {kRoot, kContext + 40, kList, kEntry}) {
        const auto original = m.read32(address);
        m.write32(address, 0xe0000000u);
        reject(c, kRoot, address == kRoot ? Fallback::Destination : Fallback::Source);
        m.write32(address, original);
    }
    m.write32(kList, 0x8cfffff0u);
    reject(c, kRoot, Fallback::Source);
    m.write32(kList, kTable);
    m.write32(kContext + 8, kContext);
    reject(c, 0x81000000u + kContext + 8, Fallback::Destination);
    CHECK(m.faults().total() == 0);
}

}  // namespace
