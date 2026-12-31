#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <span>

namespace dream::aw {
struct CartChip;

namespace detail {
// An empty result selects the caller's ordinary resident reader. When supplied,
// consume sees the entire file in order, including bytes hidden by the board.
// Use its digest only on success. The returned view covers visible_size().
using ChipReader = std::function<void(std::span<const std::uint8_t>)>;
std::shared_ptr<const std::uint8_t[]> map_chip(const std::filesystem::path& path,
                                               const CartChip& chip,
                                               const ChipReader& consume = {});
}  // namespace detail
}  // namespace dream::aw
