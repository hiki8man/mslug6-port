#include <algorithm>
#include <memory>
#include <stdexcept>

#include "dream/runtime/mem/dc_memory.h"

#include "doctest.h"
#include "netplay/driver.h"
#include "netplay/input.h"

namespace dream::netplay {
namespace {
Checkpoint::Image stamp(unsigned char value) {
    return std::make_shared<Checkpoint::Buffer>(32769, value);
}

TEST_CASE("each live seat cleans once, retries and recordings preserve the resolved buttons") {
    LocalInput p1, p2;
    constexpr unsigned left = maple::kLeft, right = maple::kRight;
    CHECK(p1.sample(0, false, [=] { return left; }) == left);
    CHECK(p2.sample(0, false, [=] { return right; }) == right);
    int reads = 0;
    auto both = [&] {
        ++reads;
        return left | right | coin;
    };
    CHECK(p1.sample(1, false, both) == (coin | right));
    CHECK(p1.sample(1, false, both) == (coin | right));
    CHECK(reads == 1);
    CHECK(p1.sample(2, false, both) == (coin | right));
    CHECK(p2.sample(1, false, both) == (coin | left));
    CHECK(p1.sample(3, false, [=] { return left; }) == left);
    CHECK(p2.sample(2, true, [=] { return right; }) == right);
    CHECK(p2.sample(3, false, both) == (coin | left));
    CHECK_THROWS_AS(p1.sample(1, false, both), std::logic_error);
}

TEST_CASE("first write only, RAM aliases, both VRAM views and sound RAM") {
    mem::DcMemory m;
    History h(m);
    const auto initial = h.reset(-1, stamp(0));
    h.begin();
    m.write64(0x8c0000fc, UINT64_MAX);
    m.write32(0xac0000fc, 0x12345678);
    m.write16(0x0c000100, 0x5555);
    m.write8(0x00800101, 42);
    m.write32(0xa4000100, 0x55);
    m.write32(0xa5000014, 0x66);
    m.set_qacr(0, 4);
    m.write32(0xe0000000, 0x77);
    m.sq_flush(0xe0000200);
    h.commit(stamp(1));
    CHECK(m.read32(0xa4000200) == 0x77);
    CHECK(m.read8(0x00800101) == 42);
    CHECK(*h.rewind(initial) == *stamp(0));
    CHECK(m.read64(0x8c0000fc) == 0);
    CHECK(m.read32(0xa4000100) == 0);
    CHECK(m.read32(0xa4000200) == 0);
    CHECK(m.read32(0xa5000014) == 0);
    CHECK(m.read8(0x00800101) == 0);
}

TEST_CASE("VRAM reference reads end-of-step RAM before undo, mismatches fall back to bytes") {
    mem::DcMemory m;
    History h(m, [](unsigned) { return Upload{512, 128}; });
    h.reset(-1, stamp(0));
    m.set_qacr(0, 4);
    h.begin();
    m.write32(0xe0000000, 0xcafe);
    m.sq_flush(0xe0000000);
    m.write32(0xa4000040, 0xfeed);
    const auto target = h.commit(stamp(1));
    h.begin();
    m.write32(0xa4000000, 7);
    m.write32(0xa4000040, 8);
    m.write32(0x8c000200, 0xcafe);
    m.write32(0x8c000240, 0xbad);
    h.commit(stamp(2));
    REQUIRE(h.references() == 1);
    h.begin();
    m.write32(0x8c000200, 9);
    h.commit(stamp(3));
    CHECK(*h.rewind(target) == *stamp(1));
    CHECK(m.read32(0x8c000200) == 0);
    CHECK(m.read32(0xa4000000) == 0xcafe);
    CHECK(m.read32(0xa4000040) == 0xfeed);
}

TEST_CASE("six-step history, previews, branch replacement and confirmed floor") {
    mem::DcMemory m;
    History h(m);
    const auto expired = h.reset(-1, stamp(9));
    Ticket ids[7]{};
    for (unsigned char i = 0; i < 7; ++i) {
        h.begin();
        m.write8(0x8c000000, i);
        ids[i] = h.commit(stamp(i));
    }
    h.begin();
    for (unsigned char i = 7; i < 10; ++i) m.write8(0x8c000000, i);
    CHECK(*h.discard() == *stamp(6));
    CHECK(h.current() == ids[6]);
    CHECK_THROWS_AS(h.rewind(expired), std::logic_error);
    CHECK(m.read8(0x8c000000) == 6);
    CHECK(*h.rewind(ids[0]) == *stamp(0));
    CHECK(m.read8(0x8c000000) == 0);
    h.begin();
    auto new_id = h.commit(stamp(10));
    CHECK_THROWS_AS(h.rewind(ids[1]), std::logic_error);
    h.trim();
    CHECK_THROWS_AS(h.rewind(ids[0]), std::logic_error);
    CHECK(*h.rewind(new_id) == *stamp(10));
}

TEST_CASE("runahead cannot exceed either player's input delay") {
    Parameters p{{4, 2}, 3};
    CHECK(p.effective_ra() == 2);
    p.delay[0] = 0;
    CHECK(p.effective_ra() == 0);
    p.delay[1] = 9;
    CHECK_THROWS_AS(p.effective_ra(), std::invalid_argument);
}
}  // namespace
}  // namespace dream::netplay
