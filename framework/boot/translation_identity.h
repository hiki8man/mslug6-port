#pragma once

#include <algorithm>
#include <cstdint>
#include <string_view>
#include <vector>

#include "dream/runtime/sh4/translation_plan.h"
#include "dream/translator/config/game_config.h"

namespace dream::boot {

// Encode values explicitly, without native struct padding, paths or display strings.
struct Fingerprint {
    std::uint64_t value = 14695981039346656037ull;

    void byte(std::uint8_t v) { value = (value ^ v) * 1099511628211ull; }
    void word(std::uint32_t v) {
        for (unsigned shift = 0; shift < 32; shift += 8)
            byte(static_cast<std::uint8_t>(v >> shift));
    }
    void text(std::string_view s) {
        word(static_cast<std::uint32_t>(s.size()));
        for (unsigned char ch : s)
            byte(ch);
    }
    void addresses(std::vector<std::uint32_t> values) {
        std::sort(values.begin(), values.end());
        values.erase(std::unique(values.begin(), values.end()), values.end());
        word(static_cast<std::uint32_t>(values.size()));
        for (auto address : values)
            word(address);
    }
};

// Discovery seeds can come from different local files. Compare their semantics
// and the functions actually registered, never object bytes or host pointers.
inline void add_translation_plan(Fingerprint& id, const translator::GameConfig& cfg) {
    id.text("aw.sh4.plan.v1");
    id.byte(cfg.pointers);
    id.byte(cfg.sweep);
    id.addresses(cfg.extra_functions);
    id.addresses(cfg.exclude);
    for (const auto* bindings : {&cfg.hle, &cfg.hooks}) {
        id.word(static_cast<std::uint32_t>(bindings->size()));
        for (const auto& [address, name] : *bindings) {
            id.word(address);
            id.text(name);
        }
    }
    id.word(static_cast<std::uint32_t>(cfg.relocations.size()));
    for (const auto& r : cfg.relocations) {
        id.word(r.source);
        id.word(r.size);
        id.word(r.dest);
        id.byte(r.no_fold);
        id.byte(r.overlay);
        id.addresses(r.entries);
    }

    const auto plan = sh4::translation_plan();
    // Link order can differ for overlay entries sharing a physical address.
    std::vector<std::uint64_t> entries;
    entries.reserve(plan.entries.size());
    for (const auto& fn : plan.entries) {
        if (!sh4::is_translation(fn))
            continue;
        Fingerprint entry;
        entry.word(fn.address);
        entry.word(fn.end);
        entry.byte(fn.resume != nullptr);
        entry.byte(fn.signature != nullptr);
        entry.word(fn.signature_words);
        for (std::uint32_t i = 0; i < fn.signature_words; ++i)
            entry.word(fn.signature[i]);
        entries.push_back(entry.value);
    }
    std::sort(entries.begin(), entries.end());
    id.word(static_cast<std::uint32_t>(entries.size()));
    for (auto entry : entries) {
        id.word(static_cast<std::uint32_t>(entry));
        id.word(static_cast<std::uint32_t>(entry >> 32));
    }
    id.word(static_cast<std::uint32_t>(plan.routes.size()));
    for (const auto& [pc, owner] : plan.routes) {
        id.word(pc);
        id.word(owner);
    }
    id.word(plan.hidden_lo);
    id.word(plan.hidden_hi);
    id.word(static_cast<std::uint32_t>(plan.hidden.size()));
    for (const auto& [lo, hi] : plan.hidden) {
        id.word(lo);
        id.word(hi);
    }
}

}  // namespace dream::boot
