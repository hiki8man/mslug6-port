#include "boot/boot_socd.h"
#include <doctest.h>

namespace {

using dream::boot::SocdCleaner;
using dream::boot::SocdMode;
using dream::maple::ControllerState;
using dream::maple::kA;
using dream::maple::kDown;
using dream::maple::kLeft;
using dream::maple::kRight;
using dream::maple::kUp;

ControllerState make_pad(std::uint16_t held) {
    ControllerState st{};
    st.buttons = static_cast<std::uint16_t>(0xFFFFu & ~held);
    return st;
}

std::uint16_t held_of(const ControllerState& st) {
    return static_cast<std::uint16_t>(~st.buttons);
}

}  // namespace

TEST_CASE("socd: GSC2007 Rev.4 pauses overlapping reversals for exactly one sample") {
    SocdCleaner socd(SocdMode::Gsc2007Rev4);
    constexpr auto both = kLeft | kRight;
    CHECK(socd.clean_held(kLeft) == kLeft);
    CHECK(socd.clean_held(both | kA) == kA);
    CHECK(socd.clean_held(both | kA) == (kRight | kA));
    CHECK(socd.clean_held(both) == kRight);
    CHECK(socd.clean_held(kLeft) == kLeft);
    CHECK(socd.clean_held(both) == 0);
    CHECK(socd.clean_held(kLeft) == kLeft);
}

TEST_CASE("socd: GSC2007 Rev.4 keeps the shared direction of a diagonal roll") {
    SocdCleaner socd(SocdMode::Gsc2007Rev4);
    CHECK(socd.clean_held(kLeft | kDown) == (kLeft | kDown));
    CHECK(socd.clean_held(kRight | kDown | kA) == (kDown | kA));
    CHECK(socd.clean_held(kRight | kDown) == (kRight | kDown));
    CHECK(socd.clean_held(kRight | kUp) == kRight);
    CHECK(socd.clean_held(kRight | kUp) == (kRight | kUp));
    CHECK(socd.clean_held(kLeft | kDown) == (kLeft | kDown));
    constexpr auto all = kLeft | kRight | kUp | kDown;
    CHECK(socd.clean_held(all) == 0);
    CHECK(socd.clean_held(all) == (kRight | kUp));
}

TEST_CASE("socd: GSC2007 Rev.4 allows clean turns while firing and forgets released axes") {
    SocdCleaner socd(SocdMode::Gsc2007Rev4);
    CHECK(socd.clean_held(kLeft | kA) == (kLeft | kA));
    CHECK(socd.clean_held(kRight | kA) == (kRight | kA));
    CHECK(socd.clean_held(kUp) == kUp);
    CHECK(socd.clean_held(kLeft | kRight | kDown) == kDown);
    CHECK(socd.clean_held(0) == 0);
    CHECK(socd.clean_held(kUp | kDown) == 0);
    CHECK(socd.clean_held(kUp | kDown) == 0);
    CHECK(socd.clean_held(kDown) == kDown);
}

TEST_CASE("socd: P1 and P2 instances are completely isolated") {
    SocdCleaner p1(SocdMode::Gsc2007Rev4);
    SocdCleaner p2(SocdMode::Gsc2007Rev4);

    // P1 holds Left while P2 is idle: P2 must NOT wipe P1's previous-frame state.
    auto pad1 = make_pad(kLeft);
    auto pad2 = make_pad(0);
    p1.clean(pad1);
    p2.clean(pad2);
    CHECK(held_of(pad1) == kLeft);
    CHECK(held_of(pad2) == 0);

    // P1 overlaps directions while P2 starts moving right.
    pad1 = make_pad(kLeft | kRight);
    pad2 = make_pad(kRight);
    p1.clean(pad1);
    p2.clean(pad2);
    CHECK(held_of(pad1) == 0);
    CHECK(held_of(pad2) == kRight);

    pad1 = make_pad(kLeft | kRight);
    p1.clean(pad1);
    CHECK(held_of(pad1) == kRight);
}

TEST_CASE("socd: default gives the newer direction immediate priority on each axis") {
    SocdCleaner p1, p2;
    REQUIRE(p1.mode() == SocdMode::LastInput);
    constexpr auto all = kLeft | kRight | kUp | kDown;
    auto pad = make_pad(kLeft | kUp);
    p1.clean(pad);
    CHECK(held_of(pad) == (kLeft | kUp));
    CHECK(p2.clean_held(kRight | kDown) == (kRight | kDown));
    pad = make_pad(all | kA);
    p1.clean(pad);
    CHECK(held_of(pad) == (kRight | kDown | kA));
    CHECK(p2.clean_held(all) == (kLeft | kUp));
    CHECK(p1.clean_held(all) == (kRight | kDown));
    CHECK(p1.clean_held(kLeft | kUp | kDown) == (kLeft | kDown));
    CHECK(p1.clean_held(kLeft | kUp) == (kLeft | kUp));
    CHECK(p1.clean_held(kRight | kDown) == (kRight | kDown));
}

TEST_CASE("socd: tied presses from rest stay neutral until one direction wins") {
    SocdCleaner socd;
    constexpr auto both = kLeft | kRight;
    CHECK(socd.clean_held(both | kA) == kA);
    CHECK(socd.clean_held(both) == 0);
    CHECK(socd.clean_held(kRight) == kRight);
    CHECK(socd.clean_held(0) == 0);
    CHECK(socd.clean_held(both) == 0);
    CHECK(socd.clean_held(kUp) == kUp);
    socd.reset();
    CHECK(socd.clean_held(kUp | kDown) == 0);
}

TEST_CASE("socd: Neutral, LastInput, and UpPriority modes") {
    {
        SocdCleaner socd(SocdMode::Neutral);
        CHECK(socd.clean_held(kLeft | kRight) == 0);
        CHECK(socd.clean_held(kUp | kDown) == 0);
        CHECK(socd.clean_held(kLeft | kUp) == (kLeft | kUp));
    }
    {
        SocdCleaner socd(SocdMode::LastInput);
        CHECK(socd.clean_held(kLeft) == kLeft);
        CHECK(socd.clean_held(kLeft | kRight) == kRight);
        CHECK(socd.clean_held(kUp) == kUp);
        CHECK(socd.clean_held(kUp | kDown) == kDown);
    }
    {
        SocdCleaner socd(SocdMode::UpPriority);
        CHECK(socd.clean_held(kLeft | kRight) == 0);
        CHECK(socd.clean_held(kUp | kDown) == kUp);
    }
}

TEST_CASE("socd: reset and mode changes clear history, reselecting a mode preserves it") {
    SocdCleaner socd(SocdMode::Gsc2007Rev4);
    CHECK(socd.clean_held(kLeft) == kLeft);
    socd.set_mode(SocdMode::Gsc2007Rev4);
    CHECK(socd.clean_held(kLeft | kRight) == 0);
    CHECK(socd.clean_held(kLeft | kRight) == kRight);
    socd.set_mode(SocdMode::LastInput);
    CHECK(socd.clean_held(kLeft | kRight) == 0);
    CHECK(socd.clean_held(kLeft) == kLeft);
    socd.set_mode(SocdMode::Gsc2007Rev4);
    CHECK(socd.clean_held(kLeft | kRight) == 0);
    CHECK(socd.clean_held(kLeft | kDown) == (kLeft | kDown));
    socd.reset();
    CHECK(socd.clean_held(kRight | kDown) == (kRight | kDown));
    socd.reset();
    CHECK(socd.clean_held(kLeft | kRight) == 0);
}
