#include "dream/render/presentation.h"

#include "doctest.h"

TEST_CASE("presentation: the largest 4:3 rectangle fits the client area") {
    using dream::render::fit_presentation;
    struct TestSize {
        std::uint32_t width, height;
        dream::render::PresentationRect expected;
    };
    const TestSize cases[] = {
        {640, 480, {0, 0, 640, 480}},          // native size
        {960, 720, {0, 0, 960, 720}},          // ordinary window, 1.5x
        {1600, 1200, {0, 0, 1600, 1200}},     // ordinary window, 2.5x
        {1920, 1080, {240, 0, 1440, 1080}},   // 2.25x with side borders
        {2560, 1334, {392, 1, 1776, 1332}},   // maximized client beneath the title bar
        {2560, 1440, {320, 0, 1920, 1440}},   // exact 3x with side borders
        {2561, 1441, {320, 0, 1920, 1440}},   // odd pixel dimensions, 3x centred
        {1280, 720, {160, 0, 960, 720}},      // wide surface without room for 2x
        {480, 270, {60, 0, 360, 270}},        // small wide window
        {360, 480, {0, 105, 360, 270}},       // narrow surface during a resize
        {1, 2, {0, 0, 1, 1}},               // less than one exact 4:3 unit
        {0, 0, {0, 0, 0, 0}},                // minimized
    };
    for (const auto& test : cases) {
        CAPTURE(test.width);
        CAPTURE(test.height);
        const auto rect = fit_presentation(test.width, test.height, 640, 480);
        CHECK(rect.x == test.expected.x);
        CHECK(rect.y == test.expected.y);
        CHECK(rect.width == test.expected.width);
        CHECK(rect.height == test.expected.height);
    }
}
