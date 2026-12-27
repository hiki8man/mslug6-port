#include <array>
#include <chrono>
#include <filesystem>
#include <fstream>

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
    constexpr std::array factories{make_patch};
    const Patches legacy(factories);
    CHECK_FALSE(legacy.empty());
    CHECK(legacy.texture_filter() == nullptr);
    constexpr TextureTransformFilter filter = [](const render::TextureInfo&) { return false; };
    const Patches selected(factories, filter);
    CHECK(selected.texture_filter() == filter);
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
