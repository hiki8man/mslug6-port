#include <array>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>

#include "aw/aw_rom_board.h"
#include "doctest.h"

namespace {

struct CartFiles {
    std::filesystem::path dir =
        std::filesystem::temp_directory_path() /
        ("dream-aw-cart-" +
         std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));

    ~CartFiles() {
        std::error_code error;
        std::filesystem::remove(dir / "boot.rom", error);
        std::filesystem::remove(dir / "data.rom", error);
        std::filesystem::remove(dir, error);
    }
};

TEST_CASE("cart ROM offsets and holes come from the game layout") {
    CartFiles files;
    REQUIRE(std::filesystem::create_directory(files.dir));
    constexpr std::array layout = {dream::aw::CartChip{"boot.rom", 0, 0x60},
                                   dream::aw::CartChip{"data.rom", 0x200, 4}};
    std::array<char, 0x60> boot{};
    boot[0] = 0x34;
    boot[1] = 0x12;
    constexpr std::array<char, 4> data{0x78, 0x56, 0x01, 0x23};
    REQUIRE(std::ofstream(files.dir / "boot.rom", std::ios::binary)
                .write(boot.data(), boot.size())
                .good());
    REQUIRE(std::ofstream(files.dir / "data.rom", std::ios::binary)
                .write(data.data(), data.size())
                .good());

    dream::aw::CartImage image;
    std::string error;
    REQUIRE(image.load(files.dir, layout, error));
    CHECK(image.extent() == 0x204);
    CHECK(image.raw16(0) == 0x1234);
    CHECK(image.raw16(0x60) == 0);
    CHECK(image.raw16(0x1FE) == 0);
    CHECK(image.raw16(0x200) == 0x5678);
    CHECK(image.raw16(0x202) == 0x2301);
    CHECK(image.raw16(0x204) == 0);

    auto invalid = layout;
    invalid[1].offset = 0x20;
    CHECK_FALSE(image.load(files.dir, invalid, error));
    invalid = layout;
    invalid[1].size = 2;
    CHECK_FALSE(image.load(files.dir, invalid, error));
    invalid = layout;
    invalid[1].filename = "missing.rom";
    CHECK_FALSE(image.load(files.dir, invalid, error));
    CHECK(image.extent() == 0x204);
    CHECK(image.raw16(0x200) == 0x5678);
}

}  // namespace
