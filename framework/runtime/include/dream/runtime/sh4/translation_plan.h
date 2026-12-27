#pragma once

#include <map>
#include <span>

#include "dream/runtime/sh4/abi.h"

namespace dream::sh4 {

// Inspect between registrations, on the simulation thread. Lazy BIOS hooks
// have no translated range and may first appear during a session's cold boot.
inline bool is_translation(const FunctionEntry& entry) noexcept {
    return entry.end || entry.resume || entry.signature;
}

struct TranslationPlan {
    std::span<const FunctionEntry> entries;
    const std::map<std::uint32_t, std::uint32_t>& routes;
    std::uint32_t hidden_lo, hidden_hi;
    std::span<const std::pair<std::uint32_t, std::uint32_t>> hidden;
};
TranslationPlan translation_plan() noexcept;

// Pin the process-wide dispatch policy, including developer overrides.
// Each live copy owns one pin, so nesting and moving a session are safe.
struct TranslationPin {
    TranslationPin() noexcept;
    TranslationPin(const TranslationPin&) noexcept : TranslationPin() {}
    TranslationPin& operator=(const TranslationPin&) noexcept = default;
    ~TranslationPin();
};

}  // namespace dream::sh4
