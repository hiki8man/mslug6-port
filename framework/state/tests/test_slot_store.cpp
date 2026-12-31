#include <chrono>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <thread>

#include "doctest.h"
#include "state/slot_store.h"
#include "state/writer_lock.h"

namespace {
namespace fs = std::filesystem;
using namespace dream::boot;
constexpr std::uint64_t kIdentity = 0x123456789abcdef0ull;

struct TestSlot {
    fs::path dir = fs::temp_directory_path() /
                   ("dream-slot-" +
                    std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::path path = dir / "states" / "slot1.state";

    TestSlot() { REQUIRE(fs::create_directory(dir)); }
    ~TestSlot() {
        std::error_code ec;
        for (unsigned i = 1; i <= kSlotCount; ++i)
            fs::remove(path.parent_path() / ("slot" + std::to_string(i) + ".state"), ec);
        fs::remove(path.parent_path() / "current", ec);
        fs::remove(path.parent_path(), ec);
        fs::remove(dir, ec);
    }
};

SlotImage make_image(std::uint8_t tag) {
    auto machine = std::make_shared<SlotBytes>(512 * 1024, tag);
    auto video = std::make_shared<SlotBytes>(2048, 0);
    video->back() = tag;
    return {machine, video};
}

TEST_CASE("state file: save, replace and reopen after the writer shuts down") {
    TestSlot file;
    SlotImage loaded;
    const auto last = make_image(31);
    {
        SlotStore writer(file.path.parent_path(), kIdentity);
        CHECK(writer.load(1, loaded) == SlotResult::Empty);
        CHECK(writer.poll().result == SlotResult::None);
        REQUIRE(writer.save(1, make_image(1)));
        REQUIRE(writer.load(1, loaded) == SlotResult::Saved);
        CHECK(loaded.machine->front() == 1);
        for (std::uint8_t i = 2; i < 31; ++i) REQUIRE(writer.save(1, make_image(i)));
        REQUIRE(writer.save(1, last));
        writer.finish();
        const auto done = writer.poll();
        CHECK(done.result == SlotResult::Saved);
        CHECK(done.number == 1);
        CHECK(writer.poll().result == SlotResult::None);
        CHECK(fs::file_size(file.path) < loaded.machine->size());
    }
    SlotStore reader(file.path.parent_path(), kIdentity);
    REQUIRE(reader.load(1, loaded) == SlotResult::Saved);
    CHECK(*loaded.machine == *last.machine);
    CHECK(*loaded.video == *last.video);
    CHECK_FALSE(reader.save(1, {last.machine, {}}));
    reader.finish();
    CHECK_FALSE(reader.save(1, last));
    for (const auto& entry : fs::directory_iterator(file.path.parent_path()))
        CHECK(entry.path() == file.path);
}

TEST_CASE("state slots: repeated saves coalesce per number and all nine survive restart") {
    TestSlot file;
    SlotImage loaded;
    {
        SlotStore store(file.path.parent_path(), kIdentity);
        CHECK(store.current() == 1);
        CHECK(store.info(9).kind == SlotInfo::Empty);
        CHECK_FALSE(store.select(0));
        CHECK_FALSE(store.select(10));
        CHECK_FALSE(store.save(0, make_image(11)));
        CHECK(store.load(10, loaded) == SlotResult::Failed);
        for (unsigned round = 0; round < 3; ++round) {
            for (unsigned n = 1; n <= kSlotCount; ++n) {
                REQUIRE(store.select(n));
                const auto tag = static_cast<std::uint8_t>(n + round * 10);
                REQUIRE(store.save(n, make_image(tag)));
                REQUIRE(store.select(adjacent_slot(n, true)));
                REQUIRE(store.load(n, loaded) == SlotResult::Saved);
                CHECK(loaded.machine->front() == tag);
                CHECK(loaded.video->back() == tag);
            }
        }
        REQUIRE(store.select(7));
        store.finish();
        for (unsigned n = 1; n <= kSlotCount; ++n) {
            auto completed = store.poll();
            CHECK(completed.number == n);
            CHECK(completed.result == SlotResult::Saved);
        }
        CHECK(store.poll().result == SlotResult::None);
    }
    SlotStore reader(file.path.parent_path(), kIdentity);
    REQUIRE(reader.current() == 7);
    CHECK(adjacent_slot(1, false) == 9);
    CHECK(adjacent_slot(9, true) == 1);
    for (unsigned n = 1; n <= kSlotCount; ++n) {
        CHECK(reader.info(n).kind == SlotInfo::Disk);
        REQUIRE(reader.load(n, loaded) == SlotResult::Saved);
        CHECK(loaded.machine->front() == n + 20);
        CHECK(loaded.video->back() == n + 20);
    }
}

TEST_CASE(
    "state slots: selection alone creates no snapshot and invalid selection falls back to one") {
    TestSlot file;
    const auto dir = file.path.parent_path();
    {
        SlotStore store(dir, kIdentity);
        REQUIRE(store.select(9));
    }
    CHECK_FALSE(fs::exists(file.path));
    CHECK_FALSE(fs::exists(dir / "slot9.state"));
    CHECK(SlotStore(dir, kIdentity).current() == 9);
    for (const char* invalid : {"", "0", "10", "9x", "x"}) {
        std::ofstream(dir / "current", std::ios::binary) << invalid;
        CHECK(SlotStore(dir, kIdentity).current() == 1);
    }
}

TEST_CASE("state slots: two recently read pairs are reused and a third evicts the oldest") {
    TestSlot file;
    const auto dir = file.path.parent_path();
    {
        SlotStore writer(dir, kIdentity);
        for (unsigned i = 1; i <= 3; ++i)
            REQUIRE(writer.save(i, make_image(static_cast<std::uint8_t>(i))));
    }
    SlotStore store(dir, kIdentity);
    store.prefetch_current();
    SlotImage one, two, loaded;
    REQUIRE(store.load(1, one) == SlotResult::Saved);
    REQUIRE(store.load(2, two) == SlotResult::Saved);
    REQUIRE(store.load(1, loaded) == SlotResult::Saved);
    CHECK(loaded.machine == one.machine);
    CHECK(loaded.video == one.video);
    REQUIRE(store.load(3, loaded) == SlotResult::Saved);
    REQUIRE(store.load(1, loaded) == SlotResult::Saved);
    CHECK(loaded.machine == one.machine);
    REQUIRE(store.load(2, loaded) == SlotResult::Saved);
    CHECK(loaded.machine != two.machine);
    CHECK(*loaded.machine == *two.machine);
    CHECK(*loaded.video == *two.video);
}

TEST_CASE("state slots: legacy files are a read-only fallback per slot and selection") {
    TestSlot old, portable;
    const auto legacy = old.path.parent_path();
    const auto primary = portable.path.parent_path();
    {
        SlotStore writer(legacy, kIdentity);
        REQUIRE(writer.select(3));
        REQUIRE(writer.save(1, make_image(12)));
        REQUIRE(writer.save(3, make_image(32)));
    }
    const auto original_time = fs::last_write_time(old.path);
    SlotImage loaded;
    {
        SlotStore reader(primary, kIdentity, legacy);
        REQUIRE(reader.current() == 3);
        reader.prefetch_current();
        REQUIRE(reader.info(3).kind == SlotInfo::Disk);
        REQUIRE(reader.load(3, loaded) == SlotResult::Saved);
        CHECK(loaded.machine->front() == 32);
        CHECK(reader.info(2).kind == SlotInfo::Empty);
        REQUIRE_FALSE(fs::exists(primary));
        REQUIRE(reader.select(1));
        REQUIRE(reader.save(1, make_image(77)));
        reader.finish();
        REQUIRE(reader.poll().result == SlotResult::Saved);
    }
    SlotStore reader(primary, kIdentity, legacy);
    CHECK(reader.current() == 1);
    REQUIRE(reader.load(1, loaded) == SlotResult::Saved);
    CHECK(loaded.machine->front() == 77);
    REQUIRE(reader.load(3, loaded) == SlotResult::Saved);
    CHECK(loaded.machine->front() == 32);
    CHECK_FALSE(fs::exists(primary / "slot3.state"));
    SlotStore untouched(legacy, kIdentity);
    CHECK(untouched.current() == 3);
    REQUIRE(untouched.load(1, loaded) == SlotResult::Saved);
    CHECK(loaded.machine->front() == 12);
    CHECK(fs::last_write_time(old.path) == original_time);
}

TEST_CASE("state slots: a present primary never falls back, even with an identical stamp") {
    TestSlot old, portable;
    const auto legacy = old.path.parent_path();
    const auto primary = portable.path.parent_path();
    {
        SlotStore writer(legacy, kIdentity);
        REQUIRE(writer.select(7));
        REQUIRE(writer.save(1, make_image(23)));
    }
    SlotStore reader(primary, kIdentity, legacy);
    SlotImage loaded;
    REQUIRE(reader.load(1, loaded) == SlotResult::Saved);
    const auto snapshot = loaded.machine;
    REQUIRE(fs::create_directory(primary));
    std::ofstream(primary / "current", std::ios::binary) << "bad";
    CHECK(SlotStore(primary, kIdentity, legacy).current() == 1);
    REQUIRE(fs::copy_file(old.path, portable.path));
    {
        std::fstream file(portable.path, std::ios::in | std::ios::out | std::ios::binary);
        file.seekp(8);
        file.put(2);
        REQUIRE(file.good());
    }
    fs::last_write_time(portable.path, fs::last_write_time(old.path));
    REQUIRE(reader.load(1, loaded) == SlotResult::UnsupportedFormat);
    CHECK(loaded.machine == snapshot);
    fs::resize_file(portable.path, 4);
    REQUIRE(reader.load(1, loaded) == SlotResult::Corrupt);
    CHECK(loaded.machine == snapshot);
    {
        SlotStore writer(primary, kIdentity + 1);
        REQUIRE(writer.save(1, make_image(55)));
    }
    REQUIRE(reader.load(1, loaded) == SlotResult::Incompatible);
    CHECK(loaded.machine == snapshot);
    REQUIRE(fs::remove(portable.path));
    REQUIRE(reader.load(1, loaded) == SlotResult::Saved);
    CHECK(loaded.machine->front() == 23);
}

TEST_CASE("state slots: a new save wins over prefetch and a changed disk file is rechecked") {
    TestSlot file;
    const auto dir = file.path.parent_path();
    {
        SlotStore writer(dir, kIdentity);
        REQUIRE(writer.save(1, make_image(10)));
    }
    SlotStore store(dir, kIdentity);
    store.prefetch_current();
    const auto newer = make_image(11);
    REQUIRE(store.save(1, newer));
    SlotImage image;
    REQUIRE(store.load(1, image) == SlotResult::Saved);
    CHECK(image.machine == newer.machine);
    CHECK(image.video == newer.video);
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (store.info(1).kind == SlotInfo::Saving && std::chrono::steady_clock::now() < until)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    REQUIRE(store.info(1).kind == SlotInfo::Disk);
    REQUIRE(store.load(1, image) == SlotResult::Saved);
    CHECK(image.machine == newer.machine);
    const auto modified = fs::last_write_time(file.path);
    {
        SlotStore external(dir, kIdentity);
        REQUIRE(external.save(1, make_image(12)));
    }
    fs::last_write_time(file.path, modified + std::chrono::seconds(5));
    REQUIRE(store.load(1, image) == SlotResult::Saved);
    CHECK(image.machine->front() == 12);
    fs::resize_file(file.path, 32);
    CHECK(store.load(1, image) == SlotResult::Corrupt);
    CHECK(image.machine->front() == 12);
    REQUIRE(fs::remove(file.path));
    CHECK(store.load(1, image) == SlotResult::Empty);
}

TEST_CASE("state file: wrong version, wrong game and invalid lengths never replace the output") {
    TestSlot file;
    SlotStore store(file.path.parent_path(), kIdentity);
    REQUIRE(store.save(1, make_image(12)));
    store.finish();
    REQUIRE(store.poll().result == SlotResult::Saved);
    const auto original = make_image(20);
    SlotImage output = original;
    SlotStore other(file.path.parent_path(), kIdentity ^ (1ull << 60));
    CHECK(other.load(1, output) == SlotResult::Incompatible);
    SlotBytes bytes(static_cast<std::size_t>(fs::file_size(file.path)));
    REQUIRE(bytes.size() > 40);
    {
        std::ifstream in(file.path, std::ios::binary);
        in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        REQUIRE(in.good());
    }
    auto check_bad = [&](std::span<const std::uint8_t> broken, SlotResult expected) {
        std::ofstream out(file.path, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(broken.data()),
                  static_cast<std::streamsize>(broken.size()));
        out.close();
        REQUIRE(out.good());
        CHECK(store.load(1, output) == expected);
        CHECK(output.machine == original.machine);
        CHECK(output.video == original.video);
    };
    auto bad = bytes;
    bad[0] ^= 1;
    check_bad(bad, SlotResult::UnsupportedFormat);
    bad = bytes;
    bad[8] = 2;
    check_bad(bad, SlotResult::UnsupportedFormat);
    bad = bytes;
    bad[23] = 0xff;  // oversized raw length
    check_bad(bad, SlotResult::Corrupt);
    bad = bytes;
    bad[40] ^= 1;
    check_bad(bad, SlotResult::Corrupt);
    bad = bytes;
    bad.back() ^= 1;
    check_bad(bad, SlotResult::Corrupt);
    bad = bytes;
    bad.push_back(0);
    check_bad(bad, SlotResult::Corrupt);
    const std::span original_bytes{bytes};
    check_bad(original_bytes.first(bytes.size() - 1), SlotResult::Corrupt);
    check_bad(original_bytes.first(8), SlotResult::Corrupt);
}

TEST_CASE(
    "state file: failed replacement leaves the destination intact and removes the temp file") {
    TestSlot file;
    REQUIRE(fs::create_directories(file.path));
    SlotStore writer(file.path.parent_path(), kIdentity);
    REQUIRE(writer.save(1, make_image(2)));
    writer.finish();
    CHECK(writer.poll().result == SlotResult::Failed);
    CHECK(writer.info(1).kind == SlotInfo::Memory);
    SlotImage loaded;
    REQUIRE(writer.load(1, loaded) == SlotResult::Saved);
    CHECK(loaded.machine->front() == 2);
    CHECK(writer.load(2, loaded) == SlotResult::Empty);
    CHECK(fs::is_directory(file.path));
    for (const auto& entry : fs::directory_iterator(file.path.parent_path()))
        CHECK(entry.path() == file.path);
}
}  // namespace

namespace {
constexpr std::uint64_t kLegacyIdentity = 0xfedcba9876543210ull;

bool accepts_legacy_slot(std::uint64_t stored, std::uint64_t current) {
    return stored == kLegacyIdentity && current == kIdentity;
}

struct LegacySlot : TestSlot {
    fs::path backup = path.parent_path() / "slot1.state.bak";
    SlotImage image = make_image(42);

    LegacySlot() {
        SlotStore writer(path.parent_path(), kLegacyIdentity);
        REQUIRE(writer.save(1, image));
        writer.finish();
        REQUIRE(writer.poll().result == SlotResult::Saved);
    }
    ~LegacySlot() {
        std::error_code ec;
        fs::remove(backup, ec);
    }
};

SlotBytes slot_file_bytes(const fs::path& path) {
    SlotBytes bytes(static_cast<std::size_t>(fs::file_size(path)));
    std::ifstream in(path, std::ios::binary);
    in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    REQUIRE(in.good());
    return bytes;
}

TEST_CASE("state upgrade: a legacy identity is accepted only for the registered target") {
    LegacySlot file;
    const auto dir = file.path.parent_path();
    const auto original = slot_file_bytes(file.path);
    const auto prior = make_image(17);
    SlotImage loaded = prior;
    SlotStore unregistered(dir, kIdentity);
    CHECK(unregistered.load(1, loaded) == SlotResult::Incompatible);
    SlotStore wrong_target(dir, kIdentity ^ 1u, {}, accepts_legacy_slot);
    CHECK(wrong_target.load(1, loaded) == SlotResult::Incompatible);
    CHECK(loaded.machine == prior.machine);
    CHECK(loaded.video == prior.video);
    CHECK_FALSE(loaded.needs_upgrade());
    CHECK(slot_file_bytes(file.path) == original);
    CHECK_FALSE(fs::exists(file.backup));
}

TEST_CASE("state upgrade: prefetch and load alone never rewrite a legacy file") {
    LegacySlot file;
    const auto original = slot_file_bytes(file.path);
    SlotStore store(file.path.parent_path(), kIdentity, {}, accepts_legacy_slot);
    store.prefetch_current();
    SlotImage loaded, cached;
    REQUIRE(store.load(1, loaded) == SlotResult::Saved);
    REQUIRE(loaded.needs_upgrade());
    CHECK(*loaded.machine == *file.image.machine);
    CHECK(*loaded.video == *file.image.video);
    REQUIRE(store.load(1, cached) == SlotResult::Saved);
    CHECK(cached.needs_upgrade());
    CHECK(cached.machine == loaded.machine);
    CHECK(cached.video == loaded.video);
    store.finish();
    CHECK(slot_file_bytes(file.path) == original);
    CHECK_FALSE(fs::exists(file.backup));
}

TEST_CASE("state upgrade: explicit conversion keeps the original and reopens without a rule") {
    LegacySlot file;
    const auto dir = file.path.parent_path();
    const auto original = slot_file_bytes(file.path);
    {
        SlotStore store(dir, kIdentity, {}, accepts_legacy_slot);
        SlotImage loaded;
        REQUIRE(store.load(1, loaded) == SlotResult::Saved);
        REQUIRE(loaded.needs_upgrade());
        REQUIRE(store.upgrade(1, loaded));
        store.finish();
    }
    REQUIRE(slot_file_bytes(file.backup) == original);
    const auto converted = slot_file_bytes(file.path);
    REQUIRE(converted != original);
    {
        SlotStore current(dir, kIdentity);
        SlotImage loaded;
        REQUIRE(current.load(1, loaded) == SlotResult::Saved);
        CHECK_FALSE(loaded.needs_upgrade());
        CHECK(*loaded.machine == *file.image.machine);
        CHECK(*loaded.video == *file.image.video);
    }
    SlotStore again(dir, kIdentity, {}, accepts_legacy_slot);
    SlotImage loaded;
    REQUIRE(again.load(1, loaded) == SlotResult::Saved);
    CHECK_FALSE(loaded.needs_upgrade());
    again.finish();
    CHECK(slot_file_bytes(file.path) == converted);
    CHECK(slot_file_bytes(file.backup) == original);
}

TEST_CASE("state upgrade: legacy file checksums still protect valid compressed streams") {
    LegacySlot file;
    auto damaged = slot_file_bytes(file.path);
    REQUIRE(damaged.size() > 40);
    damaged[36] ^= 1;  // CRC only. Both payloads can still be decompressed.
    {
        std::ofstream out(file.path, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(damaged.data()),
                  static_cast<std::streamsize>(damaged.size()));
        out.close();
        REQUIRE(out.good());
    }
    SlotStore store(file.path.parent_path(), kIdentity, {}, accepts_legacy_slot);
    const auto prior = make_image(17);
    SlotImage loaded = prior;
    CHECK(store.load(1, loaded) == SlotResult::Corrupt);
    CHECK(loaded.machine == prior.machine);
    CHECK(loaded.video == prior.video);
    CHECK_FALSE(loaded.needs_upgrade());
    store.finish();
    CHECK(slot_file_bytes(file.path) == damaged);
    CHECK_FALSE(fs::exists(file.backup));
}

TEST_CASE("state upgrade: a matching backup can be reused after an interrupted conversion") {
    LegacySlot file;
    const auto original = slot_file_bytes(file.path);
    REQUIRE(fs::copy_file(file.path, file.backup));
    SlotStore store(file.path.parent_path(), kIdentity, {}, accepts_legacy_slot);
    SlotImage loaded;
    REQUIRE(store.load(1, loaded) == SlotResult::Saved);
    REQUIRE(store.upgrade(1, loaded));
    store.finish();
    CHECK(store.poll().result == SlotResult::Upgraded);
    CHECK(slot_file_bytes(file.backup) == original);
    CHECK(slot_file_bytes(file.path) != original);
}

TEST_CASE("state upgrade: an immediate manual save still preserves the pre-upgrade bytes") {
    LegacySlot file;
    const auto dir = file.path.parent_path();
    const auto original = slot_file_bytes(file.path);
    SlotStore store(dir, kIdentity, {}, accepts_legacy_slot);
    SlotImage loaded;
    REQUIRE(store.load(1, loaded) == SlotResult::Saved);
    REQUIRE(store.upgrade(1, loaded));
    REQUIRE(store.save(1, make_image(37)));
    store.finish();
    CHECK(store.poll().result == SlotResult::Saved);
    CHECK(slot_file_bytes(file.backup) == original);
    SlotStore reader(dir, kIdentity);
    REQUIRE(reader.load(1, loaded) == SlotResult::Saved);
    CHECK(loaded.machine->front() == 37);
    CHECK_FALSE(loaded.needs_upgrade());
}

TEST_CASE("state upgrade: a failed coalesced save does not block a later explicit save") {
    LegacySlot file;
    const auto dir = file.path.parent_path();
    const auto original = slot_file_bytes(file.path);
    REQUIRE(fs::create_directory(file.backup));
    SlotStore store(dir, kIdentity, {}, accepts_legacy_slot);
    SlotImage loaded;
    REQUIRE(store.load(1, loaded) == SlotResult::Saved);
    {
        // Hold publication so both requests belong to the same batch.
        WriterLock guard(dir, L"Local\\AW.SlotStore.v1.slot1.state", true);
        REQUIRE(guard.locked);
        REQUIRE(store.upgrade(1, loaded));
        REQUIRE(store.save(1, make_image(73)));
    }
    SlotCompletion done;
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    do {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        done = store.poll();
    } while (done.result == SlotResult::None && std::chrono::steady_clock::now() < until);
    REQUIRE(done.result == SlotResult::Failed);
    CHECK(slot_file_bytes(file.path) == original);
    REQUIRE(store.load(1, loaded) == SlotResult::Saved);
    CHECK(loaded.machine->front() == 73);
    REQUIRE(store.save(1, make_image(88)));
    store.finish();
    CHECK(store.poll().result == SlotResult::Saved);
    SlotStore reader(dir, kIdentity);
    REQUIRE(reader.load(1, loaded) == SlotResult::Saved);
    CHECK(loaded.machine->front() == 88);
}

TEST_CASE("state upgrade: conflicting backups leave both paths untouched") {
    LegacySlot file;
    const auto original = slot_file_bytes(file.path);
    bool directory = false;
    SUBCASE("a different file") {
        std::ofstream out(file.backup, std::ios::binary);
        out << "previous backup";
        out.close();
        REQUIRE(out.good());
    }
    SUBCASE("a directory") {
        directory = true;
        REQUIRE(fs::create_directory(file.backup));
    }
    const auto backup = directory ? SlotBytes{} : slot_file_bytes(file.backup);
    SlotStore store(file.path.parent_path(), kIdentity, {}, accepts_legacy_slot);
    SlotImage loaded;
    REQUIRE(store.load(1, loaded) == SlotResult::Saved);
    REQUIRE(loaded.needs_upgrade());
    REQUIRE(store.upgrade(1, loaded));
    store.finish();
    CHECK(store.poll().result == SlotResult::UpgradeFailed);
    CHECK(slot_file_bytes(file.path) == original);
    if (directory) {
        CHECK(fs::is_directory(file.backup));
        CHECK(fs::is_empty(file.backup));
    } else {
        CHECK(slot_file_bytes(file.backup) == backup);
    }
}

TEST_CASE("state upgrade: old directory keeps the original and only the primary receives a copy") {
    LegacySlot file;
    TestSlot target;
    const auto original = slot_file_bytes(file.path);
    const auto dir = target.path.parent_path();
    SlotStore store(dir, kIdentity, file.path.parent_path(), accepts_legacy_slot);
    store.prefetch_current();
    SlotImage loaded;
    REQUIRE(store.load(1, loaded) == SlotResult::Saved);
    REQUIRE(loaded.needs_upgrade());
    CHECK_FALSE(fs::exists(target.path));
    CHECK_FALSE(store.save(1, loaded));
    REQUIRE(store.upgrade(1, loaded));
    store.finish();
    CHECK(store.poll().result == SlotResult::Upgraded);
    CHECK(slot_file_bytes(file.path) == original);
    CHECK_FALSE(fs::exists(file.backup));
    CHECK_FALSE(fs::exists(dir / "slot1.state.bak"));
    SlotStore current(dir, kIdentity);
    REQUIRE(current.load(1, loaded) == SlotResult::Saved);
    CHECK_FALSE(loaded.needs_upgrade());
    CHECK(*loaded.machine == *file.image.machine);
    CHECK(*loaded.video == *file.image.video);
}

TEST_CASE("state upgrade: a manual save from a second instance wins before backup") {
    LegacySlot file;
    const auto dir = file.path.parent_path();
    SlotStore store(dir, kIdentity, {}, accepts_legacy_slot);
    SlotImage loaded;
    REQUIRE(store.load(1, loaded) == SlotResult::Saved);
    REQUIRE(loaded.needs_upgrade());
    SlotStore other(dir, kIdentity);
    REQUIRE(other.save(1, make_image(96)));
    other.finish();
    const auto newer = slot_file_bytes(file.path);
    REQUIRE(store.upgrade(1, loaded));
    store.finish();
    CHECK(store.poll().result == SlotResult::UpgradeFailed);
    CHECK(slot_file_bytes(file.path) == newer);
    CHECK_FALSE(fs::exists(file.backup));
}

TEST_CASE("state upgrade: a new primary wins over a pending old-directory import") {
    LegacySlot file;
    TestSlot target;
    const auto original = slot_file_bytes(file.path);
    const auto dir = target.path.parent_path();
    SlotStore store(dir, kIdentity, file.path.parent_path(), accepts_legacy_slot);
    SlotImage loaded;
    REQUIRE(store.load(1, loaded) == SlotResult::Saved);
    REQUIRE(loaded.needs_upgrade());
    SlotStore other(dir, kIdentity);
    REQUIRE(other.save(1, make_image(96)));
    other.finish();
    const auto newer = slot_file_bytes(target.path);
    REQUIRE(store.upgrade(1, loaded));
    store.finish();
    CHECK(store.poll().result == SlotResult::UpgradeFailed);
    CHECK(slot_file_bytes(target.path) == newer);
    CHECK(slot_file_bytes(file.path) == original);
    CHECK_FALSE(fs::exists(file.backup));
    CHECK_FALSE(fs::exists(dir / "slot1.state.bak"));
}
}  // namespace
