#include <array>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>

#include "dream/runtime/checkpoint.h"

#include "aw/aw_flash.h"
#include "aw/aw_rom_board.h"
#include "aw/aw_sram.h"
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
