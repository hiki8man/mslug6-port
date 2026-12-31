#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>

namespace dream::rom {

// CRC covers the full dump. Storage must expose at least the board-visible
// range and can alias either a read-only file view or a shared 7z solid block.
struct ChipData {
    std::shared_ptr<const std::uint8_t[]> storage;
    std::size_t offset = 0;
    const std::uint8_t* data() const { return storage.get() + offset; }
};

}  // namespace dream::rom
