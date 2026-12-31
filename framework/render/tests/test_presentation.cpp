#include "dream/render/frontend/draw_plan.h"
#include "dream/render/presentation.h"

#include "doctest.h"

TEST_CASE("presentation: the largest 4:3 rectangle fits the client area") {
    using dream::render::fit_presentation;
    struct TestSize {
        std::uint32_t width, height;
        dream::render::PresentationRect expected;
    };
    const TestSize cases[] = {
        {640, 480, {0, 0, 640, 480}},        // native size
        {960, 720, {0, 0, 960, 720}},        // ordinary window, 1.5x
        {1600, 1200, {0, 0, 1600, 1200}},    // ordinary window, 2.5x
        {1920, 1080, {240, 0, 1440, 1080}},  // 2.25x with side borders
        {2560, 1334, {392, 1, 1776, 1332}},  // maximized client beneath the title bar
        {2560, 1440, {320, 0, 1920, 1440}},  // exact 3x with side borders
        {2561, 1441, {320, 0, 1920, 1440}},  // odd pixel dimensions, 3x centred
        {1280, 720, {160, 0, 960, 720}},     // wide surface without room for 2x
        {480, 270, {60, 0, 360, 270}},       // small wide window
        {360, 480, {0, 105, 360, 270}},      // narrow surface during a resize
        {1, 2, {0, 0, 1, 1}},                // less than one exact 4:3 unit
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

TEST_CASE("presentation: valid asymmetric crop ranges use native rows at every scale") {
    using namespace dream::render;
    const PresentationOptions option{{12, 36}, false};
    CHECK(option.crop.available());
    CHECK(option.visible_height() == 432);
    CHECK(option.visible_height(960) == 864);
    CHECK(option.crop.top_uv() == doctest::Approx(0.025f));
    CHECK(option.crop.bottom_uv() == doctest::Approx(0.075f));
    CHECK(option.viewport(1280, 960).height == 864);
    CHECK(option.viewport(1280, 960).y == 48);
    CHECK((VerticalCrop{0, 1}.visible_height() == 479));
    CHECK((VerticalCrop{1, 0}.visible_height() == 479));
    for (const auto crop : {VerticalCrop{}, VerticalCrop{479, 1}, VerticalCrop{0, 480},
                            VerticalCrop{480, 0}, VerticalCrop{0xffffffffu, 2}}) {
        CHECK_FALSE(crop.available());
        CHECK(crop.visible_height() == 480);
        CHECK(crop.top_uv() == 0.0f);
        CHECK(crop.bottom_uv() == 0.0f);
    }
}

TEST_CASE("presentation: stretch fills only the final viewport, including cropped frames") {
    using namespace dream::render;
    for (bool crop : {false, true}) {
        const auto trim = crop ? VerticalCrop{16, 16} : VerticalCrop{};
        const PresentationOptions fit{trim, false};
        const PresentationOptions stretch{trim, true};
        const auto native = fit.viewport(1920, 1080);
        CHECK(native.width == (crop ? 1540 : 1440));
        CHECK(native.x == (crop ? 190 : 240));
        CHECK(stretch.visible_height() == (crop ? 448 : 480));
        for (auto size : {PresentationRect{0, 0, 1920, 1080}, PresentationRect{0, 0, 2561, 1333},
                          PresentationRect{0, 0, 480, 720}}) {
            const auto rect = stretch.viewport(size.width, size.height);
            CHECK(rect.x == 0);
            CHECK(rect.y == 0);
            CHECK(rect.width == size.width);
            CHECK(rect.height == size.height);
        }
        CHECK(stretch.viewport(0, 720).height == 0);
        CHECK(stretch.viewport(1280, 0).width == 0);
        for (auto filter : {VideoFilter::Original, VideoFilter::SpriteXbrzAuto}) {
            const auto plan = frontend::plan_draw(1920, 1080, stretch.crop, 0, filter, true, false,
                                                  true, &kPalette4SpriteLayout);
#ifdef DREAM_NATIVE_SCALE
            const std::uint32_t expected_w = filter == VideoFilter::Original ? 640u : 1280u;
            const std::uint32_t expected_h = filter == VideoFilter::Original ? 480u : 960u;
#else
            const std::uint32_t expected_w = 1280u;
            const std::uint32_t expected_h = 960u;
#endif
            CHECK(plan.width == expected_w);
            CHECK(plan.height == expected_h);
            CHECK(plan.viewport.width == native.width);
            if (filter == VideoFilter::SpriteXbrzAuto)
                CHECK(plan.sprites(plan.width).level == 4);
        }
    }
}

TEST_CASE("presentation: internal resolution rounds down to a half step") {
    using dream::render::fit_presentation;
    using dream::render::render_scale_steps;
    constexpr auto steps = [](unsigned width, unsigned height, unsigned guest_height = 480) {
        return render_scale_steps(fit_presentation(width, height, 640, guest_height).width, 640,
                                  true);
    };
    CHECK(steps(360, 270) == 2);
    CHECK(steps(959, 720) == 2);
    CHECK(steps(960, 720) == 3);
    CHECK(steps(1152, 864) == 3);  // 1.8x window -> 1.5x render
    CHECK(steps(1280, 960) == 4);
    CHECK(steps(1920, 1080) == 4);
    CHECK(steps(1600, 1200) == 5);
    CHECK(steps(2560, 1334) == 5);
    CHECK(steps(1600, 1120, 448) == 5);
    CHECK(steps(2560, 1440) == 6);
    CHECK(steps(3840, 2160) == 8);
}

TEST_CASE("presentation: without xBRZ the internal scale uses whole steps") {
    using dream::render::fit_presentation;
    using dream::render::render_scale_steps;
    CHECK(render_scale_steps(1152, 640, false) == 2);
    CHECK(render_scale_steps(1600, 640, false) == 4);
    CHECK(render_scale_steps(1919, 640, false) == 4);
    CHECK(render_scale_steps(1920, 640, false) == 6);
    CHECK(render_scale_steps(fit_presentation(1920, 1080, 640, 480).width, 640, false) == 4);
    CHECK(render_scale_steps(320, 640, false) == 2);
    CHECK(render_scale_steps(1152, 640, false, 3) == 2);
    CHECK(render_scale_steps(1152, 640, true, 3) == 3);
    CHECK(render_scale_steps(1152, 640, false, 6) == 6);
}

TEST_CASE("sprite xBRZ: fitted viewport and render target both limit the level") {
    using namespace dream::render;
    const auto scale = [](unsigned width, unsigned height, unsigned render_width,
                          unsigned guest_height = 480) {
        const auto viewport = fit_presentation(width, height, 640, guest_height);
        return kPalette4SpriteLayout.scale(SpriteFilter::Xbrz, viewport.width, render_width, 640);
    };
    CHECK(scale(960, 720, 1920) == 3);
    CHECK(scale(1152, 864, 960) == 3);
    CHECK(scale(1280, 720, 1920) == 3);
    CHECK(scale(1280, 960, 1920) == 4);
    CHECK(scale(1920, 1080, 1920) == 4);
    CHECK(scale(2560, 1334, 1920) == 5);
    CHECK(scale(2560, 1440, 1920) == 6);
    CHECK(scale(2560, 1440, 1280) == 4);
    CHECK(scale(2560, 1440, 1600) == 5);
    CHECK(scale(2560, 1440, 640) == 2);
    CHECK(scale(3840, 2160, 2560) == 6);
    CHECK(scale(1920, 1344, 1920, 448) == 6);
}

TEST_CASE("draw plan: only a complete registered layout chooses sprite levels") {
    using namespace dream::render;
    const auto select = [](const SpriteLayout* layout, bool tagged = true) {
        return frontend::plan_draw(1600, 1200, {}, 0, VideoFilter::SpriteXbrzAuto, tagged, false,
                                   true, layout);
    };
    CHECK(select(nullptr).filter == VideoFilter::Original);
#ifdef DREAM_NATIVE_SCALE
    CHECK(select(nullptr).width == 640);
#else
    CHECK(select(nullptr).width == 1280);
#endif
    SpriteLayout custom{kPalette4SpriteLayout.prepare};
    CHECK(select(&custom).sprites(1600).level == 0);
    custom.scale = [](SpriteFilter, unsigned, unsigned, unsigned) noexcept { return 3u; };
    CHECK(select(&custom).sprites(1600).level == 3);
    CHECK(select(&custom, false).sprites(1600).level == 0);
    CHECK(select(&custom, false).width == select(&custom).width);
    custom.scale = [](SpriteFilter, unsigned, unsigned, unsigned) noexcept { return 7u; };
    CHECK(select(&custom).sprites(1600).level == 0);
}

TEST_CASE("draw plan: integer rendering, xBRZ half steps and resize fallback") {
    using namespace dream::render;
    using frontend::plan_draw;
    const auto original = plan_draw(1600, 1200, {}, 0, VideoFilter::Original, true, false, true,
                                    &kPalette4SpriteLayout);
#ifdef DREAM_NATIVE_SCALE
    CHECK(original.width == 640);
    CHECK(original.height == 480);
#else
    CHECK(original.width == 1280);
    CHECK(original.height == 960);
#endif
    CHECK(original.sprites(original.width).level == 0);
    const auto xbrz = plan_draw(1600, 1200, {}, 0, VideoFilter::SpriteXbrzAuto, true, false, true,
                                &kPalette4SpriteLayout);
    CHECK(xbrz.width == 1600);
    CHECK(xbrz.height == 1200);
    CHECK(xbrz.sprites(xbrz.width).level == 5);
    CHECK(xbrz.sprites(960).level == 3);
    CHECK(xbrz.integer_step(xbrz.width) == 1.25f);
    CHECK(xbrz.integer_step(1280) == 0.f);
    const auto capped = plan_draw(2560, 1920, {}, 0, VideoFilter::SpriteXbrzAuto, true, false, true,
                                  &kPalette4SpriteLayout);
    CHECK(capped.sprites(capped.width).level == 6);
}

TEST_CASE("draw plan: no sprite processing on scratch targets or untagged quads") {
    using namespace dream::render;
    using frontend::plan_draw;
    for (auto filter : {VideoFilter::Joined, VideoFilter::OriginalPlus, VideoFilter::SpriteXbrz2x,
                        VideoFilter::LinearSoftening, VideoFilter::SpriteXbrzAuto}) {
        const auto scratch = plan_draw(1920, 1080, VerticalCrop{16, 16}, 6, filter, true, true,
                                       false, &kPalette4SpriteLayout);
        CHECK(scratch.width == 640);
        CHECK(scratch.height == 480);
        CHECK(scratch.writeback);
        CHECK(scratch.sprites(scratch.width).level == 0);
        CHECK(scratch.integer_step(960) == 0.f);
        const auto no_tags =
            plan_draw(1440, 1080, {}, 0, filter, false, false, true, &kPalette4SpriteLayout);
        CHECK(no_tags.sprites(no_tags.width).level == 0);
    }
    const auto soft = plan_draw(640, 448, VerticalCrop{16, 16}, 0, VideoFilter::LinearSoftening,
                                true, false, true, &kPalette4SpriteLayout);
    CHECK(soft.sprites(640).algorithm == SpriteFilter::LinearSoftening);
    CHECK(soft.viewport.height == 448);
    CHECK(soft.height == 480);
}

TEST_CASE("draw plan: joined and plain originals use distinct scales and tagging") {
    using namespace dream::render;
    const auto draw = [](VideoFilter mode, bool tags = true) {
        return frontend::plan_draw(1920, 1080, {}, 4, mode, tags, false, true,
                                   &kPalette4SpriteLayout);
    };
    const auto plain = draw(VideoFilter::Original);
    CHECK(plain.width == 1280);
    CHECK(plain.sprite_layout == nullptr);
    const auto joined = draw(VideoFilter::Joined);
    CHECK(joined.width == 640);
    CHECK(joined.sprites(640).algorithm == SpriteFilter::LinearJoin);
    CHECK(joined.sprites(640).level == 1);
    const auto sharp = draw(VideoFilter::NoSoftening);
    CHECK(sharp.width == 640);
    CHECK(sharp.sprite_layout == nullptr);
    CHECK(forces_point_sampling(sharp.filter));
    const auto fixed = draw(VideoFilter::SpriteXbrz2x);
    CHECK(fixed.width == 640);
    CHECK(fixed.sprites(640).algorithm == SpriteFilter::Xbrz);
    CHECK(fixed.sprites(640).level == 2);
    for (bool tags : {false, true}) {
        const auto enhanced = draw(VideoFilter::OriginalPlus, tags);
        CHECK(enhanced.width == 1440);
        CHECK(enhanced.height == 1080);
        CHECK(enhanced.sprites(enhanced.width).level == (tags ? 1 : 0));
        CHECK(composites_hires_sprites(enhanced.filter));
    }
}
