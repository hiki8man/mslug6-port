#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>

namespace dream::rom {

// A validated full chip, possibly a slice of a shared 7z solid block.
// Length and the smaller board-visible range come from the cartridge manifest.
struct ChipData {
    std::shared_ptr<const std::uint8_t[]> storage;
    std::size_t offset = 0;
    const std::uint8_t* data() const { return storage.get() + offset; }
};

}  // namespace dream::rom
