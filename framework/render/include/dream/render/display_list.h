// Display-list decoding (WP2.3 step 2): the PowerVR2 Tile Accelerator's parameter stream turned
// into triangle strips with full render state. Device-independent on purpose, so it is unit-tested
// on every CI runner with no GPU and no window; the Vulkan backend consumes what this produces.
//
// The hardware receives 32-byte parameter chunks through a FIFO. Each chunk is one of: a polygon
// header (which opens a strip and sets the render state), a sprite header, a modifier-volume
// header, a vertex, or an end-of-list marker. Some headers and vertices are 64 bytes, and which
// ones depends on bits of the parameter control word, so the parser is a small state machine.
// Vertex layout varies further with the colour type, whether the polygon is textured, whether the
// texture coordinates are 16-bit, and whether two volumes are in use: sixteen combinations.
//
// Reference: Flycast's core/hw/pvr/ta_vtx.cpp and ta_structs.h (GPL-2.0, ADR 1). The structures
// here are our own, chosen so a strip is contiguous and the backend can draw it without a second
// pass.
#pragma once

#include <array>
#include <bit>
#include <cstdint>
#include <span>
#include <vector>

namespace dream::render {

// The five display lists, in the order the hardware numbers them.
enum class ListType : unsigned {
    Opaque = 0,
    OpaqueModifier = 1,
    Translucent = 2,
    TranslucentModifier = 3,
    PunchThrough = 4,
    Count = 5
};
constexpr unsigned kListCount = 5;

// A vertex as the renderer wants it. Screen-space x and y in pixels, z is 1/w (larger is nearer),
// colours are ARGB8888 whatever the source encoding was.
struct Vertex {
    float x = 0, y = 0, z = 0;
    float u = 0, v = 0;
    std::uint32_t base = 0;    // base colour
    std::uint32_t offset = 0;  // offset (specular) colour, 0 when the polygon has none
};

inline bool texture_repeats(float u, float v) noexcept {
    constexpr float slack = 1.f / 64;
    return u < -slack || u > 1.f + slack || v < -slack || v > 1.f + slack;
}

// One triangle strip, with the raw hardware words that describe how to draw it. The backend
// decodes those words itself; keeping them raw here means this layer does not have to model
// blending, depth or texture state, and cannot get them subtly wrong.
struct Polygon {
    std::uint32_t first = 0;  // absolute index, including any borrowed prefix
    std::uint32_t count = 0;  // vertices in the strip (>= 3), a triangle strip
    std::uint32_t pcw = 0;    // parameter control word
    std::uint32_t isp = 0;    // ISP/TSP instruction word: depth, culling
    std::uint32_t tsp = 0;    // TSP instruction word: blending, filtering, fog
    std::uint32_t tcw = 0;    // texture control word: format and address
    // Second volume, for two-volume polygons; 0xFFFFFFFF when unused.
    std::uint32_t tsp1 = 0xFFFFFFFFu, tcw1 = 0xFFFFFFFFu;
    std::uint32_t tile_clip = 0;  // user tile clip mode, from the parameter control word
    // The user clip rectangle in force at the header, in pixels, right and bottom exclusive. Mode 2
    // draws only inside it, mode 3 only outside; 0 ignores it.
    std::uint16_t clip_x0 = 0, clip_y0 = 0, clip_x1 = 0, clip_y1 = 0;
    std::uint32_t sprite_group = 0;  // Optional game-provided display-only metadata.
    float native_depth = 0;          // Same maximum reciprocal depth as the TA translucency sort.
    bool native_tiles = false;
};

// One immutable strip owned by the calling render job. A native record omits
// the packet control word. A raw run includes it (one 32-byte packet per vertex).
struct VertexRun {
    using Record = std::array<std::uint32_t, 7>;
    const Record* records = nullptr;
    const std::uint32_t* packets = nullptr;
    std::uint32_t count = 0, pcw = 0;

    const std::uint32_t* words(std::size_t i) const noexcept {
        return records ? records[i].data() : packets + i * 8 + 1;
    }
    template <class Emit>
    void visit(Emit&& emit) const {
        const bool textured = pcw & 8;
        const bool offset = textured && (pcw & 4);
        for (std::size_t i = 0; i < count; ++i) {
            const auto* p = words(i);
            emit(Vertex{std::bit_cast<float>(p[0]), std::bit_cast<float>(p[1]),
                        std::bit_cast<float>(p[2]), textured ? std::bit_cast<float>(p[3]) : 0.f,
                        textured ? std::bit_cast<float>(p[4]) : 0.f, p[5], offset ? p[6] : 0u});
        }
    }
};

// A modifier volume triangle (shadows and volume effects). These are not strips: each is three
// independent vertices with position only.
struct ModifierTriangle {
    float x[3] = {}, y[3] = {}, z[3] = {};
    std::uint32_t isp = 0;
};

struct SpriteLayout;

// Everything one render needs.
struct Frame {
    // Only live submissions have a borrowed prefix. The ordinary vertex
    // vector holds the tail (e.g. a background) until a CPU consumer needs it.
    std::vector<VertexRun> runs;
    std::size_t borrowed = 0;
    std::vector<Vertex> vertices;
    std::array<std::vector<Polygon>, kListCount> lists;
    std::vector<ModifierTriangle> modifiers;
    // The depth range the frame actually uses, for the projection the backend sets up.
    float min_z = 0, max_z = 0;
    // Diagnostics, and what the headless tests assert on.
    std::uint32_t strips = 0, sprites = 0, dropped_vertices = 0, unknown_parameters = 0;

    // Display metadata supplied by the active game, never produced by TA decoding.
    const SpriteLayout* sprite_layout = nullptr;
    bool sprite_linear_join = false;
    bool sprite_hires = false;
    // Global TEXT_CONTROL row pitch, in texels, sampled for this render.
    std::uint32_t texture_stride = 0;

    void clear();
    bool has_native() const noexcept { return borrowed != 0; }
    std::size_t vertex_count() const noexcept { return borrowed + vertices.size(); }
    void release_runs() noexcept {
        runs.clear();
        borrowed = 0;
    }
    template <class Emit>
    void for_each_vertex(Emit&& emit) const {
        for (const auto& run : runs) run.visit(emit);
        for (const auto& vertex : vertices) emit(vertex);
    }
    void write_vertices(std::span<Vertex> dest) const noexcept;
    void materialize_vertices();
    std::size_t polygon_count() const noexcept;
};

// Whether a strip actually repeats its texture, meaning any of its vertices carries a texture
// coordinate outside the unit square. This is the difference between a texture the hardware wraps
// and one the game merely maps once across the polygon, and it decides how the backend addresses
// the texture's edge.
//
// It matters only above the guest's own resolution. At 640x480 every pixel centre lands on a texel
// centre and no sample ever reaches past the edge, so wrapping is unobservable. Drawing the same
// geometry at twice the size puts the outermost half-texel outside the texture, where repeat
// addressing fetches the opposite edge and leaves a seam along every quad boundary: Crazy Taxi's
// title screen is 240 quads sharing one 16x16 texture, and at --scale 2 every one of them was
// outlined. Clamping instead is right whenever the polygon never leaves the unit square, and does
// not touch the interior boundary between two quads that share a larger texture.
bool polygon_tiles(const Frame& frame, const Polygon& polygon);

// Feed it the same 32-byte chunks the Tile Accelerator FIFO receives.
class DisplayList {
public:
    DisplayList() { reset(); }

    void reset();
    void feed(const std::uint32_t words[8]);
    // Convenience for a buffered stream (pvr::Core keeps one).
    void feed_stream(const std::uint32_t* words, std::size_t count,
                     std::span<const std::uint32_t> sprite_groups = {});

    const Frame& frame() const noexcept { return frame_; }
    Frame& frame() noexcept { return frame_; }
    // True while a list is open (between a first parameter and its end-of-list marker).
    bool list_open() const noexcept { return list_ < kListCount; }

private:
    // Which 64-byte second half we are waiting for, if any.
    enum class Pending : unsigned { None, PolyHeader, Vertex, SpriteVertex, ModifierVertex };

    void handle_header(const std::uint32_t w[8]);
    void handle_vertex(const std::uint32_t w[8], bool have_second_half,
                       const std::uint32_t second[8]);
    void handle_sprite_vertex(const std::uint32_t w[8], const std::uint32_t second[8]);
    void handle_modifier_vertex(const std::uint32_t first[8], const std::uint32_t second[8]);
    void end_strip();
    void close_list();
    void note_z(float z) noexcept;

    Frame frame_;
    unsigned list_ = kListCount;  // kListCount: no list open
    Polygon current_{};           // the strip being built
    std::uint32_t sprite_group_ = 0;
    // A polygon header stays in force until another header or the end of the list: one header can
    // be followed by several strips, each closed by an end-of-strip flag.
    bool header_active_ = false;
    Pending pending_ = Pending::None;
    std::uint32_t held_[8]{};  // first half of a 64-byte parameter

    // Face colours, used by the intensity colour modes. Colour type 3 keeps the previous
    // polygon's face colour rather than carrying its own.
    std::uint32_t face_base_ = 0xFFFFFFFFu, face_offset_ = 0;
    // Sprite state: the header's colours apply to all four corners.
    std::uint32_t sprite_base_ = 0xFFFFFFFFu, sprite_offset_ = 0;
    bool in_sprite_ = false;
    // The last user tile clip parameter, in pixels: a rectangle of 32-pixel tiles.
    std::uint16_t clip_x0_ = 0, clip_y0_ = 0, clip_x1_ = 0, clip_y1_ = 0;
};

// Drop TSP FilterMode bits 13-14 so textured polygons sample with point filtering.
inline void force_point_sampling(Frame& frame) {
    constexpr std::uint32_t kFilterMask = ~(3u << 13);
    for (auto& list : frame.lists)
        for (auto& polygon : list) {
            polygon.tsp &= kFilterMask;
            if (polygon.tsp1 != 0xffffffffu)
                polygon.tsp1 &= kFilterMask;
        }
}

}  // namespace dream::render
