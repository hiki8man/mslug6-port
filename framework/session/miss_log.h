#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <span>
#include <string>
#include <utility>

namespace dream {
class System;
namespace boot {
struct BootProfile;

// Lives inside one board's lifetime, outside the simulated machine. The old
// observer and the payload must remain valid until this guard is destroyed.
class TranslationMissLog {
public:
    TranslationMissLog(System&, const BootProfile&, std::span<const char> image);
    TranslationMissLog(const TranslationMissLog&) = delete;
    TranslationMissLog& operator=(const TranslationMissLog&) = delete;
    ~TranslationMissLog();

private:
    using Key = std::pair<std::uint32_t, bool>;
    struct Count {
        std::uint32_t from;
        std::uint64_t pending;
    };
    void record(Key, std::uint32_t from);
    void flush(bool closing) noexcept;

    System& sys_;
    const BootProfile& profile_;
    std::span<const char> image_;
    std::function<void(std::uint32_t, std::uint32_t, bool)> previous_;
    std::map<Key, Count> counts_;
    std::string identity_;
    bool dirty_ = false;
};

}  // namespace boot
}  // namespace dream
