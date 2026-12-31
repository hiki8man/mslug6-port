#include "native/sdk.h"

#include <cstring>

#include "dream/runtime/mem/dc_memory.h"

namespace dream::native::sdk {
namespace {
thread_local Observer current;
}  // namespace

Observe::Observe(Observer observer) noexcept : previous_(current) {
    current = observer;
}

Observe::~Observe() {
    current = previous_;
}

void observe_texture(std::uint32_t caller_return, std::uint32_t number) noexcept {
    if (current.texture)
        current.texture(current.user, caller_return, number);
    if (current.graphics)
        current.graphics(current.user, Texture{caller_return, number});
}

void observe_draw(const Draw& draw) noexcept {
    if (current.draw)
        current.draw(current.user, draw);
    if (current.graphics)
        current.graphics(current.user, draw);
}

bool observing_graphics() noexcept {
    return current.graphics || current.recorder || current.draw || current.texture;
}

GraphicsRecorder* graphics_recorder() noexcept {
    return current.recorder;
}

void observe_graphics(const GraphicsRequest& request) noexcept {
    if (const auto* texture = std::get_if<Texture>(&request)) {
        if (current.texture)
            current.texture(current.user, texture->caller_return, texture->number);
    } else if (const auto* draw = std::get_if<Draw>(&request)) {
        if (current.draw)
            current.draw(current.user, *draw);
    }
    if (current.graphics)
        current.graphics(current.user, request);
}

bool read_vertex(mem::DcMemory& memory, const Draw& draw, std::uint32_t index,
                 Vertex& out) noexcept {
    using mem::DcMemory;
    unsigned words = 0;
    switch (draw.format) {
        case DrawFormat::Polygon:
        case DrawFormat::Polygon3DEx:
            words = 4;
            break;
        case DrawFormat::TextureEx:
        case DrawFormat::Texture3DEx:
            words = 6;
            break;
        case DrawFormat::TextureHEx:
        case DrawFormat::Texture3DHEx:
            words = 7;
            break;
        default:
            return false;
    }
    const unsigned stride = words * 4;
    if (index >= draw.count || (draw.vertices & 3) || draw.count > DcMemory::kRamSize / stride ||
        !memory.stable_poll_address(draw.vertices, stride * draw.count))
        return false;
    // Do not issue a guest load. An observation must not trigger MMIO, alter
    // the translation cache, or appear in the instruction's memory journal.
    const auto* base = memory.ram() + (draw.vertices & (DcMemory::kRamSize - 1));
    std::uint32_t w[7]{};
    std::memcpy(w, base + stride * index, stride);
    out = {w[0], w[1], w[2], words == 4 ? 0u : w[3], w[4], words == 4 ? w[3] : w[5], w[6]};
    return true;
}

}  // namespace dream::native::sdk
