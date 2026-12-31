#pragma once

#include <optional>
#include <string_view>

namespace dream::render {

// Build-time defaults for the host renderer. These never enter guest or network state.
enum class Submission { TA, Kamui, Ninja };
enum class BatchMode { Off, Strict, Atlas };

struct RenderProfile {
    Submission submission = Submission::TA;
    BatchMode batching = BatchMode::Off;
};

constexpr std::optional<BatchMode> batch_mode(BatchMode fallback, const char* override_value) {
    if (!override_value)
        return fallback;
    const std::string_view value(override_value);
    if (value == "off")
        return BatchMode::Off;
    if (value == "strict")
        return BatchMode::Strict;
    if (value == "atlas")
        return BatchMode::Atlas;
    return std::nullopt;
}

}  // namespace dream::render
