#include <algorithm>
#include <array>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "doctest.h"
#include "rom/rom_setup.h"
#include <miniz.h>

namespace {
namespace fs = std::filesystem;
using namespace dream::rom;

struct TestCartridge {
    fs::path root = fs::temp_directory_path() /
                    ("cart-loader-" +
                     std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::vector<std::uint8_t> epr = std::vector<std::uint8_t>(128);
    std::vector<std::uint8_t> tail{1, 2, 3, 4};
    std::array<ChipSpec, 2> chips{{{{"boot.bin", 0, 128}, 0}, {{"tail.bin", 256, 4, 2}, 0}}};
    Cartridge cart{chips, 0, 112, 4, "payload.bin", 512, 0xff};

    TestCartridge() {
        REQUIRE(fs::create_directories(root / "data"));
        // A synthetic header and four non-executable test bytes.
        constexpr std::string_view magic = "SYSTEM_X_APP";
        std::copy(magic.begin(), magic.end(), epr.begin());
        epr[0x60] = 112;
        epr[0x68] = 4;
        epr[112] = 't';
        epr[113] = 'e';
        epr[114] = 's';
        epr[115] = 't';
        for (unsigned i = 0; i < 128; i += 2) {
            const auto wanted = epr[i] | (epr[i + 1] << 8);
            unsigned raw = 0;
            while (raw <= 65535 && dream::aw::BoardCipher::decrypt(static_cast<std::uint16_t>(raw),
                                                                   i / 2, cart.key) != wanted)
                ++raw;
            REQUIRE(raw <= 65535);
            epr[i] = static_cast<std::uint8_t>(raw);
            epr[i + 1] = static_cast<std::uint8_t>(raw >> 8);
        }
        chips[0].expected_crc = static_cast<std::uint32_t>(mz_crc32(0, epr.data(), epr.size()));
        chips[1].expected_crc = static_cast<std::uint32_t>(mz_crc32(0, tail.data(), tail.size()));
    }
    ~TestCartridge() {
        std::error_code ec;
        fs::remove_all(root, ec);
    }
    void write(const fs::path& path, const std::vector<std::uint8_t>& data) {
        std::ofstream out(path, std::ios::binary);
        REQUIRE(out.write(reinterpret_cast<const char*>(data.data()),
                          static_cast<std::streamsize>(data.size()))
                    .good());
    }
    void loose(const fs::path& dir) {
        fs::create_directories(dir);
        write(dir / "boot.bin", epr);
        write(dir / "tail.bin", tail);
    }
    void zip(const fs::path& path, bool duplicate = false) {
        mz_zip_archive zip{};
        REQUIRE(mz_zip_writer_init_heap(&zip, 0, 0));
        REQUIRE(mz_zip_writer_add_mem(&zip, "set/BOOT.BIN", epr.data(), epr.size(), 1));
        REQUIRE(mz_zip_writer_add_mem(&zip, "set/tail.bin", tail.data(), tail.size(), 0));
        if (duplicate)
            REQUIRE(mz_zip_writer_add_mem(&zip, "nested/boot.bin", epr.data(), epr.size(), 1));
        void* memory = nullptr;
        std::size_t size = 0;
        REQUIRE(mz_zip_writer_finalize_heap_archive(&zip, &memory, &size));
        mz_zip_writer_end(&zip);
        auto* first = static_cast<std::uint8_t*>(memory);
        write(path, {first, first + size});
        mz_free(memory);
    }
    void check() {
        std::string error;
        auto result = load_cartridge(root, cart, error);
        REQUIRE_MESSAGE(result, error);
        CHECK(error.empty());
        CHECK(std::string(result->program.begin(), result->program.end()) == "test");
        CHECK(result->image->raw16(256) == 0x0201);
        CHECK(result->image->raw16(258) == 0xffff);
        CHECK(result->image->raw16(512) == 0);
        CHECK_FALSE(fs::exists(root / "data/payload.bin"));
    }
};

TEST_CASE("portable: large loose chips keep their full CRC and board-visible range") {
    TestCartridge t;
    t.tail.resize(0x40002, 0xAA);
    auto& spec = t.chips[1];
    spec.size = static_cast<std::uint32_t>(t.tail.size());
    spec.mapped_size = 0x10000;
    spec.expected_crc = static_cast<std::uint32_t>(mz_crc32(0, t.tail.data(), t.tail.size()));
    t.cart.region_size = 0x20000;
    std::string error;
    SUBCASE("only hidden bytes in the last CRC chunk differ") {
        t.tail.back() ^= 1;
        t.loose(t.root / "data");
        CHECK_FALSE(load_cartridge(t.root, t.cart, error));
        CHECK_FALSE(error.empty());
    }
    SUBCASE("verified root imports are movable and can be reopened concurrently") {
        t.loose(t.root);
        const auto first = load_cartridge(t.root, t.cart, error);
        REQUIRE_MESSAGE(first, error);
        CHECK_FALSE(fs::exists(t.root / "tail.bin"));
        const auto second = load_cartridge(t.root, t.cart, error);
        const auto third = load_cartridge(t.root, t.cart, error);
        REQUIRE(second);
        REQUIRE(third);
        CHECK(second->program_crc == first->program_crc);
        CHECK(third->image->raw16(256) == 0x0201);
        CHECK(second->image->raw16(256 + 0xFFFE) == 0xAAAA);
        CHECK(third->image->raw16(256 + 0x10000) == 0xFFFF);
    }
}

TEST_CASE("portable: only organize complete verified sources and never overwrite") {
    TestCartridge t;
    const auto data = t.root / "data";
    SUBCASE("loose chips move together") {
        t.loose(t.root);
        t.check();
        CHECK(fs::is_regular_file(data / "boot.bin"));
        CHECK_FALSE(fs::exists(t.root / "tail.bin"));
        t.check();
    }
    SUBCASE("a conflict leaves the entire original set playable") {
        t.loose(t.root);
        t.write(data / "tail.bin", {9});
        t.check();
        CHECK(fs::file_size(data / "tail.bin") == 1);
        CHECK_FALSE(fs::exists(data / "boot.bin"));
        CHECK(fs::exists(t.root / "boot.bin"));
        CHECK(fs::exists(t.root / "tail.bin"));
    }
    SUBCASE("archives are recognized by content and stay compressed") {
        t.zip(t.root / "dump.dat");
        t.write(t.root / "other.zip", {0});
        t.check();
        CHECK_FALSE(fs::exists(t.root / "dump.dat"));
        CHECK(fs::exists(t.root / "other.zip"));
        CHECK(fs::exists(data / "dump.dat"));
        CHECK_FALSE(fs::exists(data / "boot.bin"));
        t.check();
    }
    SUBCASE("ambiguous ZIP members cannot trigger a move") {
        t.zip(t.root / "ambiguous.zip", true);
        std::string error;
        CHECK_FALSE(load_cartridge(t.root, t.cart, error));
        CHECK(fs::exists(t.root / "ambiguous.zip"));
        CHECK_FALSE(fs::exists(data / "ambiguous.zip"));
    }
    SUBCASE("a damaged archive does not hide a later complete source") {
        t.write(data / "a.zip", {'P', 'K', 3, 4, 0, 0});
        t.zip(data / "z.zip");
        t.check();
        CHECK(fs::file_size(data / "a.zip") == 6);
    }
    SUBCASE("legacy cart wins over root and stale extracted bytes are ignored") {
        t.loose(data / "cart");
        t.zip(t.root / "fallback.zip");
        t.write(data / "payload.bin", {42});
        std::string error;
        auto result = load_cartridge(t.root, t.cart, error);
        REQUIRE(result);
        CHECK(result->program.front() == 't');
        CHECK(fs::file_size(data / "payload.bin") == 1);
        CHECK(fs::exists(t.root / "fallback.zip"));
    }
    SUBCASE("no mixing incomplete sets or trusting an unmapped suffix") {
        t.write(t.root / "boot.bin", t.epr);
        t.write(data / "tail.bin", t.tail);
        std::string error;
        CHECK_FALSE(load_cartridge(t.root, t.cart, error));
        t.write(t.root / "tail.bin", {1, 2, 3, 99});
        CHECK_FALSE(load_cartridge(t.root, t.cart, error));
        CHECK(fs::exists(t.root / "boot.bin"));
    }
    SUBCASE("a mismatched program header leaves the archive untouched") {
        t.zip(t.root / "demo.zip");
        t.cart.payload_offset += 2;
        std::string error;
        CHECK_FALSE(load_cartridge(t.root, t.cart, error));
        CHECK(fs::exists(t.root / "demo.zip"));
        CHECK_FALSE(fs::exists(data / "demo.zip"));
    }
}
}  // namespace
