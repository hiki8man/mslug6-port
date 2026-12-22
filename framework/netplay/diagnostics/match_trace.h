#pragma once

#include <array>
#include <filesystem>
#include <functional>
#include <string_view>
#include <vector>

#include "netplay/driver.h"

namespace dream::netplay {

// Two rotating pages of actual SDK batches. Older pages collapse into the
// resolved input timeline needed to reach the start of the detailed tail.
// No machine memory, native pointers, UDP payloads or filenames go on disk.
class MatchTrace {
public:
    using ProbeFactory = std::function<UploadProbe(System&)>;
    MatchTrace(const Boot&, const Parameters&, unsigned seat, const std::string& path);
    void booted(std::uint64_t hash) { initial_ = hash; }
    void process(Driver&, GekkoGameEvent* const*, int count);
    void boundary(int frame) noexcept;
    void failure(Machine&, std::string_view reason) noexcept;
    void finish(Machine&, std::uint64_t hash);
    static int replay(const std::filesystem::path&, Boot, SessionProfile&, const ProbeFactory&);

private:
    static constexpr unsigned page_size = 2048, max_events = 32;
    enum : unsigned {
        preview = 1,
        rollback = 2,
        locked = 4,
        reuse = 8,
        fence = 16,
        incomplete = 32
    };
    struct Event {
        unsigned type, flags;
        int frame;
        Inputs keys;
    };
    struct Batch {
        int confirmed;
        unsigned flags, count;
        std::uint64_t hash;
        std::array<Event, max_events> events;
    };
    enum class Result : unsigned { Complete, Interrupted, GuestFault };
    const Boot& boot_;
    Parameters params_;
    unsigned seat_;
    std::string path_;
    bool enabled_, closed_ = false;
    std::uint64_t initial_ = 0;
    std::vector<Inputs> prefix_;
    std::vector<Batch> older_, active_;
    Batch* append() noexcept;
    void write(Machine&, Result, std::uint64_t final_hash);
    static void dispatch(Driver&, const Batch&);
};

}  // namespace dream::netplay
