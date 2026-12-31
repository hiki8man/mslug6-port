#include "state/slot_store.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <exception>
#include <fstream>
#include <string>
#include <utility>

#include "state/writer_lock.h"
#include <miniz.h>

namespace dream::boot {
namespace {
namespace fs = std::filesystem;

// AWSTATE\0, version, identity (u64), machine and video lengths (raw, packed),
// CRC32 over all preceding header bytes and both zlib streams. All words LE.
using Header = std::array<std::uint8_t, 40>;
constexpr std::array<std::uint8_t, 8> kMagic{'A', 'W', 'S', 'T', 'A', 'T', 'E', 0};
constexpr std::uint32_t kVersion = 1;
constexpr std::uint32_t kMachineLimit = 64u << 20;
constexpr std::uint32_t kVideoLimit = 128u << 20;
constexpr std::size_t kCacheBudget = 96u << 20;

void put(Header& header, unsigned offset, std::uint32_t value) {
    for (unsigned i = 0; i < 4; ++i)
        header[offset + i] = static_cast<std::uint8_t>(value >> (8 * i));
}

std::uint32_t get(const Header& header, unsigned offset) {
    std::uint32_t value = 0;
    for (unsigned i = 0; i < 4; ++i)
        value |= static_cast<std::uint32_t>(header[offset + i]) << (8 * i);
    return value;
}

std::uint32_t checksum(const Header& header, const SlotBytes& machine, const SlotBytes& video) {
    auto crc = mz_crc32(MZ_CRC32_INIT, header.data(), 36);
    crc = mz_crc32(crc, machine.data(), machine.size());
    return static_cast<std::uint32_t>(mz_crc32(crc, video.data(), video.size()));
}

bool pack(const SlotBytes& bytes, SlotBytes& packed) {
    const auto size = static_cast<mz_ulong>(bytes.size());
    mz_ulong length = mz_compressBound(size);
    packed.resize(length);
    if (mz_compress2(packed.data(), &length, bytes.data(), size, 1) != MZ_OK)
        return false;
    packed.resize(length);
    return true;
}

SlotData unpack(const SlotBytes& packed, std::uint32_t raw) {
    auto bytes = std::make_shared<SlotBytes>(raw);
    mz_ulong length = raw;
    auto used = static_cast<mz_ulong>(packed.size());
    if (mz_uncompress2(bytes->data(), &length, packed.data(), &used) != MZ_OK || length != raw ||
        used != packed.size())
        return {};
    return bytes;
}

// Never overwrite a different backup. A matching one may be left over after a failed
// replacement. Compare the original bytes and verify the checksum from the actual load.
bool preserve_original(const fs::path& path, std::uint32_t expected) {
    auto backup = path;
    backup += ".bak";
    std::error_code ec;
    if (!fs::is_regular_file(fs::symlink_status(path, ec)))
        return false;
    std::ifstream original(path, std::ios::binary);
    Header header{}, copy{};
    if (!original.read(reinterpret_cast<char*>(header.data()), header.size()) ||
        get(header, 36) != expected)
        return false;
    fs::copy_file(path, backup, fs::copy_options::skip_existing, ec);
    if (ec || !fs::is_regular_file(fs::symlink_status(backup, ec)))
        return false;

    std::ifstream saved(backup, std::ios::binary);
    if (!saved.read(reinterpret_cast<char*>(copy.data()), copy.size()) || header != copy)
        return false;
    auto crc = mz_crc32(MZ_CRC32_INIT, header.data(), 36);
    std::array<char, 16384> a{}, b{};
    do {
        original.read(a.data(), a.size());
        saved.read(b.data(), b.size());
        const auto n = original.gcount();
        if (n != saved.gcount() ||
            !std::equal(a.begin(), a.begin() + static_cast<std::ptrdiff_t>(n), b.begin()))
            return false;
        crc = mz_crc32(crc, reinterpret_cast<const unsigned char*>(a.data()),
                       static_cast<std::size_t>(n));
    } while (original && saved);
    return original.eof() && saved.eof() && !original.bad() && !saved.bad() && crc == expected;
}

template <class Write>
bool write_atomic(const fs::path& path, Write write,
                  std::optional<SlotUpgrade> protection = std::nullopt) {
    const auto directory = path.parent_path();
    fs::create_directories(directory);
    // Compression runs before the lock. Serialize the source check, backup and
    // publication against F7 from another instance using the same slot.
    const auto name = L"Local\\AW.SlotStore.v1." + path.filename().wstring();
    WriterLock writer(directory, name.c_str(), true);
    if (!writer.locked)
        return false;
    auto temporary = path;
    temporary += ".";
    temporary += std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    temporary += ".tmp";
    std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
    if (!out)
        return false;
    write(out);
    out.close();
    std::error_code ec;
    if (out && protection && protection->from_legacy_directory) {
        // The old directory is read-only. Do not clobber a newer primary
        // created by another process between the load and publication.
#ifdef _WIN32
        if (MoveFileW(temporary.c_str(), path.c_str()))
            return true;
#else
        fs::create_hard_link(temporary, path, ec);
        if (!ec) {
            fs::remove(temporary, ec);
            return true;
        }
#endif
    } else if (out && (!protection || preserve_original(path, protection->checksum))) {
        fs::rename(temporary, path, ec);
        if (!ec)
            return true;
    }
    fs::remove(temporary, ec);
    return false;
}

bool write_image(const fs::path& path, std::uint64_t identity, const SlotImage& image,
                 std::optional<SlotUpgrade> protection) {
    SlotBytes machine, video;
    if (!pack(*image.machine, machine) || !pack(*image.video, video))
        return false;
    Header header{};
    std::copy(kMagic.begin(), kMagic.end(), header.begin());
    put(header, 8, kVersion);
    put(header, 12, static_cast<std::uint32_t>(identity));
    put(header, 16, static_cast<std::uint32_t>(identity >> 32));
    put(header, 20, static_cast<std::uint32_t>(image.machine->size()));
    put(header, 24, static_cast<std::uint32_t>(machine.size()));
    put(header, 28, static_cast<std::uint32_t>(image.video->size()));
    put(header, 32, static_cast<std::uint32_t>(video.size()));
    put(header, 36, checksum(header, machine, video));

    return write_atomic(
        path,
        [&](std::ofstream& out) {
            out.write(reinterpret_cast<const char*>(header.data()), header.size());
            out.write(reinterpret_cast<const char*>(machine.data()),
                      static_cast<std::streamsize>(machine.size()));
            out.write(reinterpret_cast<const char*>(video.data()),
                      static_cast<std::streamsize>(video.size()));
        },
        protection);
}

bool valid_sizes(std::uint32_t raw, std::uint32_t packed, std::uint32_t limit) {
    return raw && raw <= limit && packed && packed <= mz_compressBound(raw);
}

SlotResult read_image(const fs::path& path, std::uint64_t identity, SlotImage& image, bool prefetch,
                      SlotCompatibility accepts, bool legacy_directory) {
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in)
        return !fs::exists(path) ? SlotResult::Empty : SlotResult::Failed;
    const auto length = in.tellg();
    in.seekg(0);
    Header header{};
    if (!in.read(reinterpret_cast<char*>(header.data()), header.size()))
        return in.eof() ? SlotResult::Corrupt : SlotResult::Failed;
    if (!std::equal(kMagic.begin(), kMagic.end(), header.begin()) || get(header, 8) != kVersion)
        return SlotResult::UnsupportedFormat;
    const auto stored = get(header, 12) | (static_cast<std::uint64_t>(get(header, 16)) << 32);
    if (stored != identity && (!accepts || !accepts(stored, identity)))
        return SlotResult::Incompatible;

    const auto machine_size = get(header, 20), machine_packed = get(header, 24);
    const auto video_size = get(header, 28), video_packed = get(header, 32);
    if (!valid_sizes(machine_size, machine_packed, kMachineLimit) ||
        !valid_sizes(video_size, video_packed, kVideoLimit) ||
        length != static_cast<std::streamoff>(header.size() + machine_packed + video_packed))
        return SlotResult::Corrupt;
    // A valid but very large frame can still be loaded on demand. Don't
    // allocate and inflate it twice when it cannot fit in the cache.
    if (prefetch && machine_size + video_size > kCacheBudget)
        return SlotResult::None;
    SlotBytes machine(machine_packed), video(video_packed);
    if (!in.read(reinterpret_cast<char*>(machine.data()), machine_packed) ||
        !in.read(reinterpret_cast<char*>(video.data()), video_packed))
        return SlotResult::Failed;
    if (checksum(header, machine, video) != get(header, 36))
        return SlotResult::Corrupt;
    SlotImage next{unpack(machine, machine_size), unpack(video, video_size)};
    if (!next.machine || !next.video)
        return SlotResult::Corrupt;
    if (stored != identity)
        next.upgrade = SlotUpgrade{get(header, 36), legacy_directory};
    image = std::move(next);
    return SlotResult::Saved;
}

}  // namespace

SlotStore::SlotStore(fs::path directory, std::uint64_t identity, fs::path legacy,
                     SlotCompatibility accepts)
    : directory_(std::move(directory)),
      legacy_(std::move(legacy)),
      identity_(identity),
      accepts_(accepts) {
    std::ifstream in(read_path(directory_ / "current"), std::ios::binary);
    char digit = 0;
    if (in.get(digit) && digit >= '1' && digit <= '9' &&
        in.peek() == std::ifstream::traits_type::eof())
        current_ = static_cast<unsigned>(digit - '0');
}

SlotStore::~SlotStore() {
    finish();
}

fs::path SlotStore::path(unsigned number) const {
    return directory_ / ("slot" + std::to_string(number) + ".state");
}

fs::path SlotStore::read_path(const fs::path& primary) const {
    // An unreadable, damaged or incompatible primary must never resurrect an
    // older snapshot. Check each filename independently, including "current".
    std::error_code ec;
    if (!legacy_.empty() && fs::symlink_status(primary, ec).type() == fs::file_type::not_found)
        return legacy_ / primary.filename();
    return primary;
}

bool SlotStore::start_writer() {
    if (closing_ || directory_.empty())
        return false;
    if (!writer_.joinable()) {
        try {
            writer_ = std::thread(&SlotStore::run, this);
        } catch (const std::exception&) {
            return false;
        }
    }
    return true;
}

bool SlotStore::select(unsigned number) {
    if (!valid_slot(number))
        return false;
    std::lock_guard lock(mutex_);
    if (closing_)
        return false;
    if (current_ == number)
        return true;
    if (!start_writer())
        return false;
    current_ = number;
    selection_pending_ = true;
    prefetch_ = number;
    selection_failed_ = false;
    ready_.notify_one();
    return true;
}

void SlotStore::prefetch_current() {
    std::lock_guard lock(mutex_);
    if (start_writer()) {
        prefetch_ = current_;
        ready_.notify_one();
    }
}

SlotInfo SlotStore::info(unsigned number) {
    if (!valid_slot(number))
        return {SlotInfo::Unavailable};
    {
        std::lock_guard lock(mutex_);
        const auto& entry = slots_[number - 1];
        if (entry.image.machine)
            return {entry.failed ? SlotInfo::Memory : SlotInfo::Saving};
    }
    std::error_code ec;
    const auto modified = fs::last_write_time(read_path(path(number)), ec);
    if (ec)
        return {ec == std::errc::no_such_file_or_directory ? SlotInfo::Empty
                                                           : SlotInfo::Unavailable};
    return {SlotInfo::Disk, modified};
}

bool SlotStore::save(unsigned number, SlotImage image) {
    return enqueue(number, std::move(image), false);
}

bool SlotStore::upgrade(unsigned number, SlotImage image) {
    return enqueue(number, std::move(image), true);
}

bool SlotStore::enqueue(unsigned number, SlotImage image, bool upgrading) {
    if (upgrading != image.needs_upgrade() || (upgrading && !accepts_))
        return false;
    if (!valid_slot(number) || !image.machine || !image.video || image.machine->empty() ||
        image.video->empty() || image.machine->size() > kMachineLimit ||
        image.video->size() > kVideoLimit)
        return false;
    std::lock_guard lock(mutex_);
    if (!start_writer())
        return false;
    auto& entry = slots_[number - 1];
    if (upgrading && entry.image.machine)
        return false;
    if (!entry.queued) {
        queue_.push_back(number);
        entry.queued = true;
    }
    ++entry.generation;
    if (prefetch_ == number)
        prefetch_ = 0;
    for (auto& cached : cache_) {
        if (cached.number == number)
            cached = {};
    }
    // A manual save may replace a queued upgrade. It must still back up the old slot.
    if (upgrading)
        entry.protection = std::exchange(image.upgrade, std::nullopt);
    entry.upgrading = upgrading;
    entry.image = std::move(image);
    entry.failed = false;
    entry.result = SlotResult::None;
    ready_.notify_one();
    return true;
}

SlotCompletion SlotStore::poll() {
    std::lock_guard lock(mutex_);
    if (std::exchange(selection_failed_, false))
        return {SlotResult::Failed, 0};
    for (unsigned i = 0; i < slots_.size(); ++i) {
        auto& result = slots_[i].result;
        if (result != SlotResult::None)
            return {std::exchange(result, SlotResult::None), i + 1};
    }
    return {};
}

void SlotStore::run() {
    for (;;) {
        SlotImage image;
        unsigned number;
        bool selecting;
        std::optional<SlotUpgrade> protection;
        {
            std::unique_lock lock(mutex_);
            ready_.wait(lock, [&] {
                return closing_ || selection_pending_ || !queue_.empty() || prefetch_;
            });
            selecting = std::exchange(selection_pending_, false);
            if (selecting) {
                number = current_;
            } else if (!queue_.empty()) {
                number = queue_.front();
                queue_.pop_front();
                auto& entry = slots_[number - 1];
                entry.queued = false;
                image = entry.image;
                protection = entry.protection;
            } else {
                // Never delay a queued save or start a speculative read at exit.
                if (closing_)
                    return;
                reading_ = std::exchange(prefetch_, 0u);
                lock.unlock();
                read(reading_, image, true);
                lock.lock();
                reading_ = 0;
                ready_.notify_all();
                continue;
            }
        }
        bool saved = false;
        Stamp written;
        try {
            if (selecting) {
                saved = write_atomic(directory_ / "current", [number](std::ofstream& out) {
                    out.put(static_cast<char>('0' + number));
                });
            } else {
                const auto file = path(number);
                saved = write_image(file, identity_, image, protection);
                if (saved)
                    written = stamp(file);
            }
        } catch (const std::exception&) {
            // Report errors through poll(). Keep the last good file intact.
        }
        std::lock_guard lock(mutex_);
        if (selecting) {
            selection_failed_ = !saved && !selection_pending_;
        } else {
            auto& entry = slots_[number - 1];
            // Protection follows a coalesced manual save only through this write batch.
            if (saved || !entry.queued)
                entry.protection.reset();
            // A newer snapshot may have arrived while this one was being compressed.
            if (!entry.queued) {
                if (saved) {
                    remember(number, written, image);
                    entry.image = {};
                }
                if (entry.upgrading) {
                    // A failed import leaves the original disk image authoritative.
                    entry.image = {};
                    entry.result = saved ? SlotResult::Upgraded : SlotResult::UpgradeFailed;
                } else {
                    entry.failed = !saved;
                    entry.result = saved ? SlotResult::Saved : SlotResult::Failed;
                }
            }
        }
    }
}

SlotStore::Stamp SlotStore::stamp(const fs::path& file) const {
    std::error_code ec;
    const auto modified = fs::last_write_time(file, ec);
    if (ec)
        return {};
    const auto size = fs::file_size(file, ec);
    return ec ? Stamp{}
              : Stamp{modified, size, !legacy_.empty() && file == legacy_ / file.filename()};
}

// Called under mutex_. The active slot often shares both buffers with the cache.
void SlotStore::remember(unsigned number, Stamp version, const SlotImage& image) {
    const auto bytes = [](const SlotImage& item) {
        return item.machine ? item.machine->size() + item.video->size() : std::size_t{0};
    };
    if (!version.size || bytes(image) > kCacheBudget || closing_)
        return;
    if (cache_[0].number != number && cache_[0].number)
        cache_[1] = std::move(cache_[0]);
    cache_[0] = {number, version, image};
    if (cache_[1].number == number || bytes(cache_[1].image) > kCacheBudget - bytes(image))
        cache_[1] = {};
}

SlotResult SlotStore::read(unsigned number, SlotImage& image, bool prefetch) {
    try {
        auto& entry = slots_[number - 1];
        std::uint64_t generation;
        {
            std::unique_lock lock(mutex_);
            if (!prefetch) {
                // Join an active read, or claim a queued one immediately.
                ready_.wait(lock, [&] { return reading_ != number || entry.image.machine; });
                if (prefetch_ == number)
                    prefetch_ = 0;
            }
            if (entry.image.machine) {
                image = entry.image;
                return SlotResult::Saved;
            }
            generation = entry.generation;
        }

        const auto primary = path(number);
        const auto file = read_path(primary);
        const auto before = stamp(file);
        {
            std::lock_guard lock(mutex_);
            for (auto& cached : cache_) {
                if (cached.number != number)
                    continue;
                if (cached.stamp != before) {
                    cached = {};
                    break;
                }
                image = cached.image;
                if (&cached != &cache_[0])
                    std::swap(cached, cache_[0]);
                return SlotResult::Saved;
            }
        }
        SlotImage decoded;
        const auto result =
            read_image(file, identity_, decoded, prefetch, accepts_, file != primary);
        const auto after = stamp(read_path(primary));
        std::lock_guard lock(mutex_);
        if (generation != entry.generation) {
            // A save overtook the disk read. Never republish the old bytes.
            if (!entry.image.machine)
                return SlotResult::Failed;
            image = entry.image;
            return SlotResult::Saved;
        }
        if (result != SlotResult::Saved)
            return result;
        if (before != after)
            return SlotResult::Failed;
        if (!prefetch || current_ == number)
            remember(number, after, decoded);
        image = std::move(decoded);
        return SlotResult::Saved;
    } catch (const std::exception&) {
        return SlotResult::Failed;
    }
}

SlotResult SlotStore::load(unsigned number, SlotImage& image) {
    return valid_slot(number) ? read(number, image, false) : SlotResult::Failed;
}

void SlotStore::finish() {
    {
        std::lock_guard lock(mutex_);
        closing_ = true;
        cache_ = {};
    }
    ready_.notify_all();
    if (writer_.joinable())
        writer_.join();
}

}  // namespace dream::boot
