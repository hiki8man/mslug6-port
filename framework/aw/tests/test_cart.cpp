#include <array>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <thread>

#include "dream/runtime/checkpoint.h"

#include "aw/aw_flash.h"
#include "aw/aw_rom_board.h"
#include "aw/aw_sram.h"
#include "aw/chip_storage.h"
#include "aw/g1_dma.h"
#include "doctest.h"

namespace {

TEST_CASE("G1 cartridge DMA uses bus timing until an adapter enables fast loading") {
    using dream::aw::G1Dma;
    struct Source final : dream::aw::BoardDmaSource {
        std::array<std::uint8_t, 32> bytes{};
        bool block(const std::uint8_t*& base, std::uint32_t& limit) override {
            base = bytes.data();
            limit = 32;
            return true;
        }
        void advance(std::uint32_t) override {}
    } source;
    source.bytes.fill(0x5a);
    dream::mem::DcMemory mem;
    dream::sched::Scheduler clock;
    dream::sh4::Intc cpu;
    dream::holly::Intc holly(cpu);
    G1Dma dma(clock, holly, mem, source);
    constexpr auto base = G1Dma::kBase;
    constexpr auto dest = 0x0c000000u;
    constexpr auto irq = dream::holly::Irq::GdromDma;
    constexpr auto chunk = G1Dma::kStepBytes;
    CHECK_FALSE(dma.fast_load());
    SUBCASE("explicit fast mode") {
        dma.set_fast_load(true);
    }
    SUBCASE("explicit hardware override") {
        dma.set_fast_load(true);
        dma.set_fast_load(false);
    }
    SUBCASE("unmodified board") {}
    dma.write(base + 0x04, dest, 4);
    dma.write(base + 0x08, chunk + 32, 4);
    dma.write(base + 0x14, 1, 4);
    dma.write(base + 0x18, 1, 4);
    const auto delay = dma.fast_load() ? G1Dma::kFastLoadCycles : chunk * G1Dma::kCyclesPerByte;
    clock.advance(delay - 1);
    CHECK(dma.read(base + 0x18, 4) == 1);
    CHECK_FALSE(holly.raised(irq));
    CHECK(dma.stats().bytes == 0);
    clock.advance(1);
    if (!dma.fast_load()) {
        CHECK(dma.stats().bytes == chunk);
        CHECK(mem.read32(dest) == 0x5a5a5a5au);
        CHECK(mem.read32(dest + chunk) == 0);
        clock.advance(32 * G1Dma::kCyclesPerByte - 1);
        CHECK(dma.read(base + 0x18, 4) == 1);
        CHECK_FALSE(holly.raised(irq));
        clock.advance(1);
    }
    CHECK(dma.stats().bytes == chunk + 32);
    CHECK(mem.read32(dest + chunk) == 0x5a5a5a5au);
    CHECK(dma.read(base + 0x18, 4) == 0);
    CHECK(holly.raised(irq));
}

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

void program_flash(dream::aw::Flash& flash, std::uint32_t offset, std::uint8_t byte) {
    flash.write(0x555, 0xAA, 1);
    flash.write(0x2AA, 0x55, 1);
    flash.write(0x555, 0xA0, 1);
    flash.write(offset, byte, 1);
}

TEST_CASE("battery images replace only the requested file and preserve their raw format") {
    namespace fs = std::filesystem;
    CartFiles files;
    REQUIRE(fs::create_directory(files.dir));
    const auto path = files.dir / "boot.rom";
    const auto other = files.dir / "data.rom";
    for (bool flash : {false, true}) {
        dream::aw::Flash bios;
        dream::aw::Sram ram;
        const auto save = [&](const fs::path& dest) { return flash ? bios.save(dest) : ram.save(dest); };
        REQUIRE(save(path));
        std::error_code ec;
        fs::create_hard_link(path, other, ec);
        // Keep an alias to the old inode where supported. In-place truncation
        // would write through that alias even when the new file has the right size.
        const bool linked = !ec;
        program_flash(bios, 0, 0x5A);
        ram.write(ram.kBase, 0x5A, 1);
        REQUIRE(save(path));
        CHECK(fs::file_size(path) == (flash ? bios.kSize : ram.kSize));
        CHECK(std::ifstream(path, std::ios::binary).get() == 0x5A);
        if (linked) {
            CHECK(std::ifstream(other, std::ios::binary).get() == (flash ? 0xFF : 0));
            CHECK(fs::remove(other));
        }
        CHECK_FALSE(save(files.dir));
        CHECK_FALSE(save(path / "child"));
        CHECK(std::ifstream(path, std::ios::binary).get() == 0x5A);
        for (const auto& entry : fs::directory_iterator(files.dir))
            CHECK(entry.path() == path);
    }
}

TEST_CASE("two boards sharing battery files never see a truncated or mixed image") {
    using dream::aw::Flash;
    using dream::aw::Sram;
    CartFiles files;
    REQUIRE(std::filesystem::create_directory(files.dir));
    const auto path = files.dir / "boot.rom";
    const auto ram_path = files.dir / "data.rom";
    const auto run = [&](std::uint8_t value) -> std::string {
        Flash source;
        Sram ram;
        program_flash(source, 0, value);
        program_flash(source, Flash::kSize - 1, value);
        ram.write(Sram::kBase, value, 1);
        ram.write(Sram::kBase + Sram::kSize - 1, value, 1);
        for (unsigned i = 0; i < 12; ++i) {
            if (!source.save(path) || !ram.save(ram_path))
                return "save failed";
            Flash loaded;
            Sram loaded_ram;
            std::string error;
            if (!loaded.load(path, error) || !loaded_ram.load(ram_path, error))
                return error;
            const auto first = loaded.read(0, 1);
            if ((first != 0x5A && first != 0xA5) || loaded.read(Flash::kSize - 1, 1) != first)
                return "incomplete flash, first byte " + std::to_string(first);
            const auto byte = loaded_ram.read(Sram::kBase, 1);
            if ((byte != 0x5A && byte != 0xA5) ||
                loaded_ram.read(Sram::kBase + Sram::kSize - 1, 1) != byte)
                return "incomplete SRAM, first byte " + std::to_string(byte);
        }
        return {};
    };
    std::string second;
    std::thread worker([&] { second = run(0xA5); });
    const auto first = run(0x5A);
    worker.join();
    CHECK(first == "");
    CHECK(second == "");
    for (const auto& entry : std::filesystem::directory_iterator(files.dir))
        CHECK((entry.path() == path || entry.path() == ram_path));
}

TEST_CASE("missing and malformed battery files are distinct") {
    CartFiles files;
    REQUIRE(std::filesystem::create_directory(files.dir));
    const auto path = files.dir / "boot.rom";
    dream::aw::Flash flash;
    dream::aw::Sram ram;
    std::string error;
    REQUIRE(flash.load(path, error));
    REQUIRE(ram.load(path, error));
    CHECK(flash.read(0, 1) == 0xFF);
    CHECK(ram.read(ram.kBase, 1) == 0);
    program_flash(flash, 0, 0x12);
    ram.write(ram.kBase, 0x34, 1);
    REQUIRE(std::ofstream(path, std::ios::binary).put(0).good());
    CHECK_FALSE(flash.load(path, error));
    CHECK_FALSE(ram.load(path, error));
    CHECK(flash.read(0, 1) == 0x12);
    CHECK(ram.read(ram.kBase, 1) == 0x34);
}

TEST_CASE("a checkpoint rewinds guest SRAM and flash but preserves newer battery writes") {
    dream::aw::Sram sram;
    dream::aw::Flash flash;
    constexpr auto base = dream::aw::Sram::kBase;
    const auto program = [&] {
        flash.write(0x555, 0xAA, 1);
        flash.write(0x2AA, 0x55, 1);
        flash.write(0x555, 0xA0, 1);
    };
    sram.write(base, 0x1234, 2);
    program();  // capture between the program command and the data byte
    dream::Checkpoint slot;
    sram.capture(slot);
    flash.capture(slot);
    flash.write(0x10000, 0x89, 1);
    sram.write(base, 0x5678, 2);
    for (int i = 0; i < 2; ++i) {
        slot.restore();
        CHECK(sram.read(base, 4) == 0x1234);
        CHECK(flash.read(0x10000, 2) == 0xFFFF);
        flash.write(0x10001, 0x37, 1);
        CHECK(flash.read(0x10001, 1) == 0x37);
        sram.write(base + 2, 0xABCD, 2);
    }
    slot.restore();
    sram.begin_boot();
    flash.begin_boot();
    CHECK(sram.read(base, 4) == 0xABCD5678u);
    CHECK(flash.read(0x10000, 2) == 0x3789);
}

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

TEST_CASE("a loose chip can be shared and outlive the board that loaded it") {
    CartFiles files;
    REQUIRE(std::filesystem::create_directory(files.dir));
    const auto path = files.dir / "data.rom";
    constexpr std::array layout = {dream::aw::CartChip{"data.rom", 0, 0x40002, 0x10000}};
    {
        std::ofstream out(path, std::ios::binary);
        out.seekp(0xFFFE);
        out.put('x').put('y');
        out.seekp(0x40001);
        REQUIRE(out.put('z').good());
    }
    std::string error;
    dream::aw::CartImage image, copy;
    REQUIRE(image.load(files.dir, layout, error));
    copy = image;
    image = {};
    REQUIRE(image.load(files.dir, layout, error));
    CHECK(image.raw16(0xFFFE) == 0x7978);
    CHECK(copy.raw16(0xFFFE) == 0x7978);
    CHECK(copy.extent() == 0x10000);
    CHECK(copy.raw16(0x10000) == 0);

    // Only platforms and drives that support mapping lock source files.
    std::size_t seen = 0;
    auto view = dream::aw::detail::map_chip(path, layout[0], [&](auto bytes) {
        seen += bytes.size();
        if (seen == layout[0].size)
            CHECK(bytes.back() == 'z');
    });
    // Fixed-drive test runs can require the view. A silent resident fallback
    // would otherwise pass every data comparison and hide a memory regression.
#ifdef _WIN32
    if (const auto* mode = std::getenv("AW_CART_STORAGE")) {
        if (std::string_view(mode) == "mapped")
            REQUIRE(view != nullptr);
        if (std::string_view(mode) == "resident") {
            CHECK(view == nullptr);
            CHECK(seen == 0);
        }
    }
#endif
    if (view) {
        CHECK(seen == layout[0].size);
        CHECK(view[0xFFFF] == 'y');
        view.reset();
        image = {};
        CHECK_FALSE(std::ofstream(path, std::ios::binary | std::ios::app).good());
    }
    copy = {};
    CHECK(std::ofstream(path, std::ios::binary | std::ios::app).good());
}

TEST_CASE("cart mappings can hide file suffixes while keeping the full dump length") {
    CartFiles files;
    REQUIRE(std::filesystem::create_directory(files.dir));
    std::array<char, 0x60> boot{};
    boot.fill(0x11);
    REQUIRE(std::ofstream(files.dir / "boot.rom", std::ios::binary)
                .write(boot.data(), boot.size())
                .good());
    constexpr std::array<char, 4> data{0x34, 0x12, 0x34, 0x12};
    REQUIRE(std::ofstream(files.dir / "data.rom", std::ios::binary)
                .write(data.data(), data.size())
                .good());
    std::array layout = {dream::aw::CartChip{"boot.rom", 0, 0x60, 0x5C},
                         dream::aw::CartChip{"data.rom", 0x5C, 4, 2}};
    dream::aw::CartImage image;
    std::string error;
    REQUIRE(image.load(files.dir, layout, error));
    CHECK(image.raw16(0x5A) == 0x1111);
    CHECK(image.raw16(0x5C) == 0x1234);
    CHECK(image.raw16(0x5E) == 0);
    CHECK(image.extent() == 0x5E);

    SUBCASE("region fill applies to internal gaps and the tail only") {
        layout[1].offset = 0x100;
        REQUIRE(image.load(files.dir, layout, error, {0x200, 0xFF}));
        CHECK(image.extent() == 0x200);
        CHECK(image.raw16(0x5C) == 0xFFFF);
        CHECK(image.raw16(0xFE) == 0xFFFF);
        CHECK(image.raw16(0x100) == 0x1234);
        CHECK(image.raw16(0x102) == 0xFFFF);
        CHECK(image.raw16(0x1FE) == 0xFFFF);
        CHECK(image.raw16(0x200) == 0);
        REQUIRE(image.load(files.dir, layout, error));
        CHECK(image.extent() == 0x102);
        CHECK(image.raw16(0xFE) == 0);
    }
    SUBCASE("the full dump is required even for a partially visible chip") {
        std::filesystem::resize_file(files.dir / "data.rom", 2);
        CHECK_FALSE(image.load(files.dir, layout, error, {0x200, 0xFF}));
        CHECK(image.extent() == 0x5E);
        CHECK(image.raw16(0x5C) == 0x1234);
        CHECK(image.raw16(0x5E) == 0);
    }
    SUBCASE("reject invalid regions, overlaps, short headers and wrapping ranges") {
        CHECK_FALSE(image.load(files.dir, layout, error, {0x5C, 0}));
        CHECK_FALSE(image.load(files.dir, layout, error, {0x101, 0}));
        CHECK_FALSE(image.load(files.dir, layout, error, {0x100, 1}));
        layout[0].mapped_size = 0x5A;
        CHECK_FALSE(image.load(files.dir, layout, error));
        layout[0].mapped_size = 0x5E;
        CHECK_FALSE(image.load(files.dir, layout, error));
        layout[0].mapped_size = 0x5C;
        layout[1].mapped_size = 1;
        CHECK_FALSE(image.load(files.dir, layout, error));
        layout[1].mapped_size = 6;
        CHECK_FALSE(image.load(files.dir, layout, error));
        layout[1].mapped_size = 2;
        layout[1].offset = 0xFFFFFFFEu;
        CHECK_FALSE(image.load(files.dir, layout, error));
    }
}

}  // namespace
