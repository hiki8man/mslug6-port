#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

namespace dream::translator {

struct GameConfig;

namespace diagnostics {

inline constexpr std::size_t max_records = 4096;

// Local trace/discovery format only. These hashes never enter guest or peer state.
constexpr std::uint64_t mix(std::uint64_t h, std::uint64_t v) {
    return (h ^ v) * 1099511628211ull;
}

// Four independent lanes keep a full RAM scan off the serial multiply path.
inline std::uint64_t fingerprint(const void* ptr, std::size_t n) {
    const auto* p = static_cast<const std::uint8_t*>(ptr);
    std::uint64_t lane[4] = {n, 1, 2, 3};
    while (n >= sizeof lane) {
        std::uint64_t words[4];
        std::memcpy(words, p, sizeof words);
        for (unsigned k = 0; k < 4; ++k) lane[k] = mix(lane[k], words[k]);
        p += sizeof lane;
        n -= sizeof lane;
    }
    auto h = mix(mix(mix(lane[0], lane[1]), lane[2]), lane[3]);
    for (std::size_t k = 0; k < n; ++k) h = mix(h, p[k]);
    return h;
}

std::string candidate_header(const GameConfig& cfg, std::size_t size, std::uint64_t hash);
bool candidate_allowed(const GameConfig& cfg, std::size_t size, std::uint32_t link);

// Append only after validating the complete, explicitly selected report.
bool append_candidates(const std::filesystem::path& path, const GameConfig& cfg,
                       const std::vector<std::uint8_t>& image, std::vector<std::uint32_t>& seeds,
                       std::string& error);

}  // namespace diagnostics
}  // namespace dream::translator
