#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>

#include "dream/render/display_list.h"
#include "dream/render/texture.h"
#include "dream/runtime/pvr/core.h"
#include "dream/runtime/system.h"

#include "doctest.h"
#include "patch.h"

namespace dream::boot {
namespace {

constexpr std::array kModes{"low", "medium", "high"};

class ChoicePatch final : public Patch {
public:
    ChoicePatch() : Patch({"mode", "Mode", "Test mode", MenuOption::choice(kModes, 1), true}) {}
    bool configure(int value, const PatchOptions&) override {
        selected_ = value;
        return true;
    }
    void request_live_change(int value) override { selected_ = value; }
    std::optional<int> live_value(System&) const override { return selected_; }

private:
    int selected_ = 0;
};

std::unique_ptr<Patch> make_patch() {
    return std::make_unique<ChoicePatch>();
}

TEST_CASE("patch selection survives startup and live synchronization without boolean conversion") {
    constexpr std::array factories{make_patch};
    Patches patches(factories);
    const auto path = "choice-" +
                      std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) +
                      ".toml";
    std::ofstream(path) << "[patches]\nmode = 2\n";
    std::string error;
    const PatchOptions options{"test", false, false};
    REQUIRE(patches.configure(path, {}, options, error));
    auto sys = std::make_unique<System>();
    std::vector<int> received;
    const auto sync = [&] {
        patches.sync_live_values(*sys, [&](std::string_view key, int value) {
            CHECK(key == "mode");
            received.push_back(value);
        });
    };
    sync();
    patches.request_live_change("mode", 3);
    sync();
    patches.request_live_change("mode", 0);
    sync();
    sync();
    patches.request_live_change("mode", 2);
    sync();
    const std::vector<int> expected{2, 0, 2};
    CHECK(received == expected);

    for (const auto* input : {"true", "-1", "3", "4294967297"}) {
        std::ofstream(path) << "[patches]\nmode = " << input << '\n';
        CHECK_FALSE(patches.configure(path, {}, options, error));
        CHECK(error.find("mode") != std::string::npos);
    }
    std::filesystem::remove(path);
}

TEST_CASE("texture filtering is optional for both empty and legacy patch registries") {
    const Patches empty({});
    CHECK(empty.empty());
    CHECK_FALSE(empty.texture_transform().apply);
    constexpr std::array factories{make_patch};
    const Patches legacy(factories);
    CHECK_FALSE(legacy.empty());
    CHECK(legacy.texture_filter() == nullptr);
    CHECK(legacy.texture_transform().matches({}));
    constexpr TextureTransformFilter filter = [](const render::TextureInfo&) { return false; };
    const Patches selected(factories, filter);
    CHECK(selected.texture_filter() == filter);
}

TEST_CASE("only an enabled patch attaches a handoff to this boot's PVR") {
    struct Handoff : NonTexturePatch {
        Handoff() : NonTexturePatch({"handoff", "Handoff", "test", MenuOption::toggle(false)}) {}
        bool active = false;
        bool configure(int value, const PatchOptions&) override {
            active = value != 0;
            return active;
        }
        void on_pvr_ready(pvr::Core& core) override {
            if (active)
                core.texture_handoff = [](std::uint32_t, bool, bool) {
                    return pvr::Core::TextureRanges{};
                };
        }
    };
    constexpr PatchFactory create = []() -> std::unique_ptr<Patch> {
        return std::make_unique<Handoff>();
    };
    constexpr std::array factories{create};
    Patches patches(factories);
    std::string error;
    for (bool enabled : {false, true, false}) {
        auto sys = std::make_unique<System>();
        pvr::Core core(sys->sched, sys->holly, sys->spg, sys->memory);
        REQUIRE(
            patches.configure(PatchSettings{{"handoff", enabled}}, {"test", false, false}, error));
        patches.on_pvr_ready(core);
        CHECK(static_cast<bool>(core.texture_handoff) == enabled);
    }
}

TEST_CASE("non-texture patches preserve GPU texture paths and legacy callbacks") {
    struct CpuPatch final : NonTexturePatch {
        CpuPatch() : NonTexturePatch({"cpu", "CPU", "test", MenuOption::toggle(true)}) {}
        bool configure(int, const PatchOptions&) override { return true; }
    };
    struct PixelPatch final : Patch {
        PixelPatch() : Patch({"pixel", "Pixel", "test", MenuOption::toggle(false), true}) {}
        bool configure(int, const PatchOptions&) override { return false; }
        void on_texture_decoded(const render::TextureInfo&, std::uint64_t hash,
                                std::span<std::uint32_t> pixels) const override {
            pixels[0] += static_cast<std::uint32_t>(hash);
        }
    };
    constexpr PatchFactory cpu = []() -> std::unique_ptr<Patch> {
        return std::make_unique<CpuPatch>();
    };
    constexpr PatchFactory pixel = []() -> std::unique_ptr<Patch> {
        return std::make_unique<PixelPatch>();
    };
    constexpr std::array only_cpu{cpu};
    const Patches cpu_registry(only_cpu);
    CHECK_FALSE(cpu_registry.empty());
    const auto none = cpu_registry.texture_transform();
    CHECK_FALSE(none.apply);
    render::TextureInfo info;
    info.format = render::PixelFormat::Palette4;
    CHECK(render::is_gpu_palette_eligible(info, none.matches(info)));
    info.format = render::PixelFormat::Rgb565;
    CHECK(render::is_native_16bit_eligible(info, none.matches(info)));

    constexpr std::array mixed{cpu, pixel};
    const Patches unfiltered(mixed);
    CHECK(unfiltered.texture_transform().matches(info));
    Patches filtered(mixed, [](const render::TextureInfo& t) { return t.vq; });
    std::string error;
    REQUIRE(filtered.configure({}, {"test", true, false}, error));
    const auto transform = filtered.texture_transform();
    CHECK_FALSE(transform.matches(info));
    info.vq = true;
    REQUIRE(transform.matches(info));
    std::array<std::uint32_t, 1> pixels{42};
    transform.apply(info, 5, pixels);
    CHECK(pixels[0] == 47);
}

render::Frame borrowed_frame() {
    // Three native vertices precede a four-vertex CPU background.
    static constexpr render::VertexRun::Record records[] = {
        {0, 0, 0, 0, 0, 11, 0}, {0, 0, 0, 0, 0, 22, 0}, {0, 0, 0, 0, 0, 33, 0}};
    render::Frame frame;
    frame.runs.push_back({records, nullptr, 3, 0});
    frame.borrowed = 3;
    frame.vertices.resize(4);
    frame.vertices.front().base = 44;
    frame.vertices.back().base = 77;
    return frame;
}

class BackgroundPatch : public Patch {
public:
    BackgroundPatch() : Patch({"bg", "Background", "test", MenuOption::toggle(true)}) {}
    bool configure(int, const PatchOptions&) override { return true; }
    void on_render_background(std::uint32_t state, render::Frame& frame,
                              const render::Polygon& background, const TextureHash&,
                              bool) const override {
        REQUIRE_FALSE(frame.has_native());
        REQUIRE(frame.vertices.size() == 7);
        CHECK(frame.vertices[0].base == 11);
        CHECK(frame.vertices[2].base == 33);
        CHECK(frame.vertices[background.first].base == 44);
        CHECK(frame.vertices.back().base == 77);
        frame.vertices[background.first].base = state;
    }
};

TEST_CASE("legacy background patches receive complete vertices at absolute strip indices") {
    const BackgroundPatch patch;
    const std::array captured{RenderBackgroundPatch{&patch, 123}};
    auto frame = borrowed_frame();
    Patches::on_render_background(captured, frame, {3, 4}, {}, true);
    REQUIRE_FALSE(frame.has_native());
    REQUIRE(frame.vertices.size() == 7);
    CHECK(frame.vertices[3].base == 123);
}

TEST_CASE("a negative background preflight preserves direct vertex submission") {
    struct Skip final : BackgroundPatch {
        mutable bool checked = false;
        bool may_patch_background(std::uint32_t state, const render::Frame& frame,
                                  const render::Polygon& background, const TextureHash& lookup,
                                  bool overscan) const override {
            CHECK(frame.has_native());
            CHECK(background.first == frame.borrowed);
            CHECK(overscan);
            CHECK(lookup(background) == state);
            checked = true;
            return false;
        }
    } patch;
    const std::array captured{RenderBackgroundPatch{&patch, 123}};
    auto frame = borrowed_frame();
    Patches::on_render_background(
        captured, frame, {3, 4}, [](const render::Polygon&) { return 123u; }, true);
    CHECK(patch.checked);
    REQUIRE(frame.has_native());
    CHECK(frame.vertices.size() == 4);
    REQUIRE(frame.vertex_count() == 7);
    std::array<render::Vertex, 7> output{};
    frame.write_vertices(output);
    CHECK(output[0].base == 11);
    CHECK(output[2].base == 33);
    CHECK(output[3].base == 44);
    CHECK(output[6].base == 77);
}

TEST_CASE("patch defaults, legacy keys and type checks are shared by the overlay and boot") {
    static constexpr std::array<std::string_view, 2> old{"a", "b"};
    const PatchMenuEntry flag{"enabled", "switch", "test", MenuOption::toggle(true), false, old};
    const PatchMenuEntry choice{"mode", "mode", "test", MenuOption::choice(kModes, 1)};
    PatchSettings settings;
    CHECK(flag.configured_value(settings).value() == 1);
    CHECK(choice.configured_value(settings).value() == 1);
    settings["a"] = true;
    settings["b"] = false;
    CHECK(flag.configured_value(settings).value() == 0);
    settings["enabled"] = true;
    CHECK(flag.configured_value(settings).value() == 1);
    settings["enabled"] = std::int64_t{1};
    CHECK_FALSE(flag.configured_value(settings));
    settings["mode"] = std::int64_t{0};
    CHECK(choice.configured_value(settings).value() == 0);
}

}  // namespace
}  // namespace dream::boot
