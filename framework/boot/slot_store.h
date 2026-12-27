#pragma once

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

namespace dream::boot {

using SlotBytes = std::vector<std::uint8_t>;
using SlotData = std::shared_ptr<const SlotBytes>;

using SlotCompatibility = bool (*)(std::uint64_t stored, std::uint64_t current);

struct SlotUpgrade {
    std::uint32_t checksum;
    bool from_legacy_directory;
};

struct SlotImage {
    SlotData machine;
    SlotData video;
    // Only an explicitly approved identity pair can request an upgrade.
    std::optional<SlotUpgrade> upgrade{};
    bool needs_upgrade() const { return upgrade.has_value(); }
};

enum class SlotResult {
    None,
    Saved,
    Empty,
    Incompatible,
    Failed,
    UnsupportedFormat,
    Corrupt,
    Upgraded,
    UpgradeFailed
};

inline constexpr unsigned kSlotCount = 9;
constexpr bool valid_slot(unsigned number) {
    return number >= 1 && number <= kSlotCount;
}
constexpr unsigned adjacent_slot(unsigned current, bool next) {
    return next ? (current == kSlotCount ? 1 : current + 1)
                : (current == 1 ? kSlotCount : current - 1);
}

struct SlotCompletion {
    SlotResult result = SlotResult::None;
    unsigned number = 0;  // zero identifies a failed selection write
};

struct SlotInfo {
    enum Kind { Empty, Disk, Saving, Memory, Unavailable } kind = Empty;
    std::filesystem::file_time_type modified{};
};

// One writer per session. Requests carry a fixed number even if the selection
// changes before the guest or the compression worker gets to them.
class SlotStore {
public:
    // Missing files may be read from legacy. All writes target directory.
    SlotStore(std::filesystem::path directory, std::uint64_t identity,
              std::filesystem::path legacy = {}, SlotCompatibility accepts = nullptr);
    ~SlotStore();

    unsigned current() const { return current_.load(); }
    bool select(unsigned number);
    // Warm the initial selection once the window opens. Later selections
    // replace any outstanding request on the same background worker.
    void prefetch_current();
    SlotInfo info(unsigned number);
    bool save(unsigned number, SlotImage image);
    // Call only after both the game and video have been restored successfully.
    bool upgrade(unsigned number, SlotImage image);
    SlotCompletion poll();
    SlotResult load(unsigned number, SlotImage& image);
    void finish();

private:
    std::filesystem::path path(unsigned number) const;
    std::filesystem::path read_path(const std::filesystem::path& primary) const;
    bool start_writer();
    bool enqueue(unsigned number, SlotImage image, bool upgrading);
    void run();
    SlotResult read(unsigned number, SlotImage& image, bool prefetch);

    struct Stamp {
        std::filesystem::file_time_type modified{};
        std::uintmax_t size = 0;
        bool legacy = false;
        bool operator==(const Stamp&) const = default;
    };
    struct Cached {
        unsigned number = 0;
        Stamp stamp;
        SlotImage image;
    };
    Stamp stamp(const std::filesystem::path& file) const;
    void remember(unsigned number, Stamp stamp, const SlotImage& image);
    // Only validated immutable bytes are shared. Restore actions and GPU
    // resources stay on their respective threads.
    std::array<Cached, 2> cache_{};
    unsigned prefetch_ = 0;
    unsigned reading_ = 0;

    struct Entry {
        // Shared with an in-flight write. Keep the newest image readable until
        // it reaches disk, including when the drive cannot accept a write.
        SlotImage image;
        std::uint64_t generation = 0;
        std::optional<SlotUpgrade> protection;
        bool upgrading = false;
        bool queued = false;
        bool failed = false;
        SlotResult result = SlotResult::None;
    };
    const std::filesystem::path directory_;
    const std::filesystem::path legacy_;
    const std::uint64_t identity_;
    const SlotCompatibility accepts_;
    std::atomic<unsigned> current_{1};
    std::mutex mutex_;
    std::condition_variable ready_;
    std::thread writer_;
    std::array<Entry, kSlotCount> slots_{};
    std::deque<unsigned> queue_;
    bool selection_pending_ = false;
    bool selection_failed_ = false;
    bool closing_ = false;
};

}  // namespace dream::boot
