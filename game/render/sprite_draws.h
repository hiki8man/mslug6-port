#pragma once

#include <cstdint>
#include <span>
#include <vector>

namespace dream {
class Checkpoint;
class Memory;
}  // namespace dream

namespace dream::mslug6 {

#ifdef DREAM_WITH_RENDERER

class SpriteGroup {
public:
    SpriteGroup() noexcept;
    ~SpriteGroup();

private:
    std::uint32_t previous_;
};

class UnfilteredLayer {
public:
    UnfilteredLayer() noexcept;
    ~UnfilteredLayer();
    UnfilteredLayer(const UnfilteredLayer&) = delete;
    UnfilteredLayer& operator=(const UnfilteredLayer&) = delete;
};

void mark_sprite(std::uint32_t record) noexcept;
void submit_sprite(Memory& memory, std::uint32_t record) noexcept;
void enable_sprite_tags(bool enabled) noexcept;
void capture_sprite_state(Checkpoint& slot);
std::vector<std::uint32_t> capture_sprite_tags(std::span<const std::uint32_t> stream);

#else

struct SpriteGroup {};
struct UnfilteredLayer {};
inline void mark_sprite(std::uint32_t) noexcept {}
inline void submit_sprite(Memory&, std::uint32_t) noexcept {}

#endif

}  // namespace dream::mslug6
