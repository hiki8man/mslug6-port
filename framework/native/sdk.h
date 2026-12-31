#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <variant>

#include "dream/runtime/sdk.h"

namespace dream::mem {
class DcMemory;
}

namespace dream::native::sdk {

// Optional, owned by a single simulation thread. Passing nullptr leaves
// profiling off. Reason::None means success and Reason::Count is the sentinel.
template <class Reason>
struct Counts {
    std::array<std::uint64_t, static_cast<std::size_t>(Reason::Count)> values{};

    std::uint64_t hits() const noexcept { return values[static_cast<std::size_t>(Reason::None)]; }
    std::uint64_t attempts() const noexcept {
        std::uint64_t total = 0;
        for (auto n : values) total += n;
        return total;
    }
};

template <class Reason, class Handler>
bool measure(Counts<Reason>* counters, Handler handler) noexcept {
    if (!counters)
        return handler(nullptr);
    Reason reason = Reason::None;
    const bool handled = handler(&reason);
    ++counters->values[static_cast<std::size_t>(reason)];
    return handled;
}

// Entry observations describe requests, not completed draws or stable object
// IDs. No guest pointers are exposed as host pointers. The adapter calls these
// at the original entry only, before deciding between AOT and native execution.
enum class DrawFormat : std::uint8_t {
    TextureEx,
    TextureHEx,
    Polygon,
    Texture3DEx,
    Texture3DHEx,
    Polygon3DEx
};
struct Draw {
    DrawFormat format;
    std::uint32_t caller_return;
    std::uint32_t vertices;
    std::uint32_t count;
    std::uint32_t flags;
};

// Public SDK calls, in submission order. These are snapshots of arguments,
// not host handles. A batch may contain multiple independent strips.
struct Texture {
    std::uint32_t caller_return, number;
};
struct Palette {
    std::uint32_t caller_return, bank;
};
struct RenderState {
    std::uint32_t caller_return, key, value;
};
struct Upload {
    std::uint32_t caller_return, source, destination, bytes;
};
struct Begin {
    std::uint32_t caller_return, flags;
    DrawFormat format;
};
struct End {
    std::uint32_t caller_return;
};
using GraphicsRequest = std::variant<Texture, Palette, RenderState, Upload, Begin, Draw, End>;

// Preserve the guest's raw IEEE-754 bits, packed colors and vertex order.
// Polygon has no UV, and only TextureHEx has a second color.
struct Vertex {
    std::uint32_t x, y, z, u, v, color, offset_color;
};
bool read_vertex(mem::DcMemory& memory, const Draw& draw, std::uint32_t index,
                 Vertex& out) noexcept;

class GraphicsRecorder;

struct Observer {
    void* user = nullptr;
    void (*texture)(void*, std::uint32_t caller_return, std::uint32_t number) noexcept = nullptr;
    void (*draw)(void*, const Draw&) noexcept = nullptr;
    void (*graphics)(void*, const GraphicsRequest&) noexcept = nullptr;
    // Optional storage for numbered requests (native/graphics.h). Owned by the caller.
    GraphicsRecorder* recorder = nullptr;
};

// Install on the simulation thread. The scope may nest, but must not migrate
// between threads. Do not retain pointers to a draw or feed it back into the guest.
class Observe {
public:
    explicit Observe(Observer observer) noexcept;
    ~Observe();
    Observe(const Observe&) = delete;
    Observe& operator=(const Observe&) = delete;

private:
    Observer previous_;
};
void observe_texture(std::uint32_t caller_return, std::uint32_t number) noexcept;
void observe_draw(const Draw& draw) noexcept;
bool observing_graphics() noexcept;
GraphicsRecorder* graphics_recorder() noexcept;
void observe_graphics(const GraphicsRequest& request) noexcept;

}  // namespace dream::native::sdk
