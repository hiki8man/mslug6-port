#pragma once
#include <cstdint>

namespace dream::aica {
// The simulation thread alone installs a listener while collecting a real
// VBlank. Device restores and the output mixer never call this hook.
struct WriteListener {
    virtual void written(std::uint32_t offset, std::uint32_t value, unsigned size) = 0;
    static inline thread_local WriteListener* current = nullptr;

protected:
    ~WriteListener() = default;
};
}  // namespace dream::aica
