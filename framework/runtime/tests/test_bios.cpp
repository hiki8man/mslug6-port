#include <cstring>

#include "dream/runtime/checkpoint.h"
#include "dream/runtime/hle/bios.h"
#include "dream/runtime/sh4/abi.h"
#include "dream/runtime/sh4/ops.h"

#include "doctest.h"

using namespace dream;
using hle::Bios;

TEST_CASE("bios: Atomiswave SYSINFO and disk fields match the legacy console defaults") {
    System aw;
    Bios bios(aw);
    bios.set_locale(hle::Language::German, hle::Region::Europe, hle::Broadcast::Pal);
    bios.use_atomiswave();
    bios.setup_boot(0x8C010000);
    auto& m = aw.memory;
    CHECK_FALSE(m.has_bios());
    CHECK_FALSE(m.has_flash());
    std::uint8_t expected[24]{};
    std::memset(expected, 0xFF, 8);
    std::memcpy(expected + 8, "00221", 5);
    for (unsigned i = 0; i < sizeof(expected); ++i)
        CHECK(m.read8(Bios::kSysInfoBlock + i) == expected[i]);

    Checkpoint saved;
    m.capture(saved);
    CHECK_FALSE(m.has_bios());
    CHECK_FALSE(m.has_flash());
    {
        // A console-mode capture uses the original in-place byte fields.
        System legacy;
        Bios old(legacy);
        old.set_locale(hle::Language::German, hle::Region::Europe, hle::Broadcast::Pal);
        old.setup_boot(0x8C010000);
        Checkpoint previous;
        legacy.memory.capture(previous);
        CHECK(*saved.image() == *previous.image());
        Checkpoint loaded(previous.image());
        m.capture(loaded);
        loaded.restore();
        CHECK_FALSE(m.has_bios());
        CHECK_FALSE(m.has_flash());
    }

    constexpr auto start =
        mem::DcMemory::kRamSize + mem::DcMemory::kVramSize + mem::DcMemory::kAramSize;
    constexpr auto bios_end = start + mem::DcMemory::kBiosSize;
    // Neither generated bank may accept a truncated input or materialize
    // backing storage before the whole snapshot has been checked.
    {
        auto truncated = std::make_shared<Checkpoint::Buffer>(*saved.image());
        for (auto end : {bios_end + mem::DcMemory::kFlashSize, bios_end}) {
            truncated->resize(end - 1);
            Checkpoint incomplete(truncated);
            CHECK_THROWS_AS(m.capture(incomplete), std::runtime_error);
            CHECK_FALSE(m.has_bios());
            CHECK_FALSE(m.has_flash());
        }
    }

    // Non-default fields in existing full slots must survive a fresh AW boot.
    auto image = std::make_shared<Checkpoint::Buffer>(*saved.image());
    image->at(start + 0x100020) = 0x75;
    image->at(start + mem::DcMemory::kBiosSize + 0x1A056) = 0x4B;
    Checkpoint input(image);
    m.capture(input);
    CHECK_FALSE(m.has_bios());
    CHECK_FALSE(m.has_flash());
    input.restore();
    CHECK(m.has_bios());
    CHECK(m.has_flash());
    auto* rom = m.bios();
    auto* flash = m.flash();
    for (int i = 0; i < 2; ++i) {
        input.restore();
        CHECK(rom == m.bios());
        CHECK(flash == m.flash());
        CHECK(m.read8(0xA0100020u) == 0x75);
        aw.ctx.r[7] = 0;
        bios.sys_system(aw.ctx, m);
        CHECK(m.read8(Bios::kSysInfoBlock) == 0x4B);
        rom[0x100020] = 0;
        flash[0x1A056] = 0;
    }
}

TEST_CASE("bios: Atomiswave rollback spans first use of console FLASHROM services") {
    System aw;
    Bios bios(aw);
    bios.use_atomiswave();
    bios.setup_boot(0x8C010000);
    auto& m = aw.memory;
    Checkpoint before({}, 0, Checkpoint::Scope::Devices);
    m.capture(before);
    auto& c = aw.ctx;
    c.r[4] = 0x18000;
    c.r[5] = 0x8C100100;
    c.r[6] = 1;
    c.r[7] = 2;
    m.write8(c.r[5], 0x5A);
    bios.sys_flashrom(c, m);
    CHECK(c.r[0] == 1);
    CHECK(m.has_flash());
    CHECK_FALSE(m.has_bios());
    Checkpoint after({}, 0, Checkpoint::Scope::Devices);
    m.capture(after);
    CHECK(after.image()->size() == before.image()->size() + mem::DcMemory::kFlashSize);
    auto* flash = m.flash();
    c.r[7] = 1;
    for (int i = 0; i < 2; ++i) {
        before.restore();
        CHECK_FALSE(m.has_flash());
        bios.sys_flashrom(c, m);
        CHECK(m.read8(c.r[5]) == 0xFF);
        before.restore();
        after.restore();
        CHECK(m.has_flash());
        CHECK(flash == m.flash());
        bios.sys_flashrom(c, m);
        CHECK(m.read8(c.r[5]) == 0x5A);
    }
}

TEST_CASE("flash: the factory partition records region, language and broadcast in both copies") {
    // Pinned against Flycast's fixUpDCFlash() (core/hw/flashrom/nvmem.cpp), which writes
    // '0' + the setting at 0x1a002/3/4 and again at 0x1a0a2/3/4. This existed as a defect for a
    // while: format() wrote "00000Dreamcast  " unconditionally, claiming a Japanese console set to
    // Japanese, for USA discs. The offsets are the console's, not ours, so they are asserted
    // literally rather than through a helper that could drift with them.
    System sys;
    hle::Flash flash(sys.memory.flash());
    const std::uint8_t* f = sys.memory.flash();

    flash.format(hle::Language::English, hle::Region::Usa, hle::Broadcast::Ntsc);
    for (std::uint32_t base : {0x1A000u, 0x1A0A0u}) {
        CHECK(std::memcmp(f + base, "00110Dreamcast  ", 16) == 0);
    }

    flash.format(hle::Language::Japanese, hle::Region::Japan, hle::Broadcast::Ntsc);
    for (std::uint32_t base : {0x1A000u, 0x1A0A0u}) {
        CHECK(std::memcmp(f + base, "00000Dreamcast  ", 16) == 0);
    }

    flash.format(hle::Language::German, hle::Region::Europe, hle::Broadcast::Pal);
    for (std::uint32_t base : {0x1A000u, 0x1A0A0u}) {
        CHECK(std::memcmp(f + base, "00221Dreamcast  ", 16) == 0);
    }
}

TEST_CASE("flash: an unwritten partition reads as erased, not as zeros") {
    // Flash erases to all-ones, and the usual way a title asks whether a block was ever written is
    // to test it for 0xFF. format() used to zero the Reserved partition, so that test failed and
    // the title concluded the partition held real data.
    System sys;
    hle::Flash flash(sys.memory.flash());
    flash.format(hle::Language::English, hle::Region::Usa, hle::Broadcast::Ntsc);
    std::uint32_t off = 0, size = 0;
    REQUIRE(hle::Flash::partition(hle::Flash::Reserved, off, size));
    const std::uint8_t* f = sys.memory.flash();
    for (std::uint32_t i = 0; i < size; ++i) REQUIRE(f[off + i] == 0xFF);
}

TEST_CASE("flash: region names map as dcdisc writes them, and anything else falls back to USA") {
    // dcdisc writes the IP.BIN area symbol in full (tools/dcdisc/dcdisc/ipbin.py).
    CHECK(hle::region_from_name("Japan") == hle::Region::Japan);
    CHECK(hle::region_from_name("USA") == hle::Region::Usa);
    CHECK(hle::region_from_name("Europe") == hle::Region::Europe);
    CHECK(hle::region_from_name("") == hle::Region::Usa);
    CHECK(hle::region_from_name("Brazil") == hle::Region::Usa);
    CHECK(hle::broadcast_for(hle::Region::Europe) == hle::Broadcast::Pal);
    CHECK(hle::broadcast_for(hle::Region::Usa) == hle::Broadcast::Ntsc);
}

TEST_CASE("flash: formatted layout has partitions, a valid header and the system settings block") {
    System sys;
    hle::Flash flash(sys.memory.flash());
    flash.format(hle::Language::English);
    std::uint32_t off = 0, size = 0;
    REQUIRE(hle::Flash::partition(hle::Flash::User, off, size));
    CHECK(off == 0x1C000u);
    CHECK(size == 0x4000u);
    CHECK_EQ(std::memcmp(sys.memory.flash() + off, "KATANA_FLASH____", 16), 0);
    CHECK(sys.memory.flash()[off + 16] == 2);
    CHECK_EQ(std::memcmp(sys.memory.flash() + 0x1A005, "Dreamcast  ", 11), 0);
    std::uint8_t blk[60];
    REQUIRE(flash.read_block(hle::Flash::User, hle::Flash::kSyscfgBlock, blk));
    CHECK(blk[5] == 1);  // English
    CHECK(blk[7] == 1);  // autostart
    // The block carries a valid CRC where KallistiOS and the BIOS expect it.
    const std::uint8_t* phys = sys.memory.flash() + off + 64;  // first user block
    CHECK(static_cast<unsigned>(phys[0] | (phys[1] << 8)) == 5u);
    CHECK(static_cast<unsigned>(phys[62] | (phys[63] << 8)) == hle::Flash::crc(phys));
    // Rewriting a logical block keeps a single copy; a new id allocates the next physical block.
    blk[5] = 3;
    REQUIRE(flash.write_block(hle::Flash::User, hle::Flash::kSyscfgBlock, blk));
    std::uint8_t back[60];
    REQUIRE(flash.read_block(hle::Flash::User, hle::Flash::kSyscfgBlock, back));
    CHECK(back[5] == 3);
    REQUIRE(flash.write_block(hle::Flash::User, 0x80, blk));
    CHECK(static_cast<unsigned>(sys.memory.flash()[off + 128] |
                                (sys.memory.flash()[off + 129] << 8)) == 0x80u);
    CHECK(!flash.read_block(hle::Flash::User, 0x81, back));
    CHECK(!flash.read_block(hle::Flash::Factory, 5, back));  // not block-allocated
}

TEST_CASE("bios: vectors, SYSINFO, font and flash syscalls") {
    System sys;
    Bios bios(sys);
    bios.install();
    auto& m = sys.memory;
    auto& c = sys.ctx;
    CHECK(m.read32(Bios::kVecSystem) == Bios::kHookSystem);
    CHECK(m.read32(Bios::kVecGd) == Bios::kHookGd);
    CHECK(sh4::find_function(Bios::kHookGd) != nullptr);
    // SYSINFO_INIT then SYSINFO_ID through the vector, as a game's wrapper would call them.
    c.r[7] = 0;
    sh4::call_indirect(c, m, m.read32(Bios::kVecSystem));
    CHECK(c.r[0] == 0);
    c.r[7] = 3;
    sh4::call_indirect(c, m, m.read32(Bios::kVecSystem));
    CHECK(c.r[0] == Bios::kSysInfoBlock);
    CHECK(m.read8(Bios::kSysInfoBlock + 8) ==
          '0');  // system property bytes from the factory string
    // Font
    c.r[1] = 0;
    sh4::call_indirect(c, m, m.read32(Bios::kVecFont));
    CHECK(c.r[0] == 0xA0100020u);
    // FLASHROM_INFO partition 2, then READ the header magic through the syscall.
    c.r[7] = 0;
    c.r[4] = 2;
    c.r[5] = 0x8C100000;
    sh4::call_indirect(c, m, m.read32(Bios::kVecFlash));
    CHECK(c.r[0] == 0);
    CHECK(m.read32(0x8C100000) == 0x1C000u);
    CHECK(m.read32(0x8C100004) == 0x4000u);
    c.r[7] = 1;
    c.r[4] = 0x1C000;
    c.r[5] = 0x8C100100;
    c.r[6] = 16;
    sh4::call_indirect(c, m, m.read32(Bios::kVecFlash));
    CHECK(m.read8(0x8C100100) == 'K');
    CHECK(m.read8(0x8C10010F) == '_');
    c.r[7] = 0;
    c.r[4] = 7;  // no such partition
    sh4::call_indirect(c, m, m.read32(Bios::kVecFlash));
    CHECK(c.r[0] == 0xFFFFFFFFu);
    CHECK(bios.counts["sysinfo"] == 2);
    CHECK(bios.counts["flashrom"] == 3);
}
