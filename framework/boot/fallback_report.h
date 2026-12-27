#pragma once

#include <cstdint>
#include <map>
#include <span>
#include <utility>

#include "dream/runtime/system.h"

namespace dream::boot {

struct BootProfile;

// One host-side observer per simulated board. Neither rollback nor loading a
// checkpoint rewinds the counts of work actually done by this instance.
class FallbackReport {
public:
    FallbackReport() = default;
    FallbackReport(const FallbackReport&) = delete;
    FallbackReport& operator=(const FallbackReport&) = delete;
    ~FallbackReport();

    // The board, its original payload and the profile must outlive this object.
    void attach(System& sys, const BootProfile& profile, std::span<const char> image,
                bool online = false);

private:
    struct Record {
        std::uint64_t hits = 0, runs = 0, instructions = 0;
        std::uint32_t first_from = 0, last_from = 0;
        bool changed = false;
    };
    using Key = std::pair<std::uint32_t, bool>;  // raw PC and continuation flag
    void miss(Key key, std::uint32_t from);
    bool write() const;

    System* sys_ = nullptr;
    const BootProfile* profile_ = nullptr;
    std::span<const char> image_;
    bool online_ = false;
    std::map<Key, Record> records_;
    std::uint64_t dropped_ = 0;
    decltype(System::on_translation_miss) previous_miss_;
    decltype(System::on_fallback_complete) previous_complete_;
};

}  // namespace dream::boot
