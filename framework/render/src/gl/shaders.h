#pragma once

namespace dream::render::gl {

// PowerVR interpolates attributes multiplied by reciprocal W. Keep the original
// guest coordinates for user clipping and reconstruct the attributes per pixel.
inline constexpr auto kGeometryVertex = R"GLSL(#version 330 core
layout(location = 0) in vec3 position;
layout(location = 1) in vec2 uv;
layout(location = 2) in vec4 base;
layout(location = 3) in vec4 offset_colour;
out vec3 vertex_uv;
out vec2 guest_position;
out vec4 vertex_base;
out vec4 vertex_offset;
void main() {
    float depth = position.z;
    gl_Position = vec4(position.xy * vec2(2.0 / 640.0, -2.0 / 480.0)
                       + vec2(-1.0, 1.0), 0.0, 1.0);
    guest_position = position.xy;
    vertex_uv = vec3(uv * depth, depth);
    vertex_base = base.bgra * depth;
    vertex_offset = offset_colour.bgra * depth;
}
)GLSL";

inline constexpr auto kGeometryFragment = R"GLSL(#version 330 core
layout(std140) uniform Fog {
    vec4 table_colour;
    vec4 vertex_colour;
    vec4 clamp_min;
    vec4 clamp_max;
    vec4 params;
    vec4 table[64];
};
uniform sampler2D source_texture;
uniform sampler2D palette_texture;
uniform vec4 clip_rect;
// xy is the origin in texels. zw is the inverse page side and tile side for
// ordinary tiles, or the ownership mask offset and negative scale for softening.
uniform vec4 sprite_tile;
uniform uvec2 flags;
uniform float alpha_ref;
in vec3 vertex_uv;
in vec2 guest_position;
in vec4 vertex_base;
in vec4 vertex_offset;
out vec4 pixel;
float fog_factor(float depth) {
    float z = clamp(depth * params.x, 1.0, 255.9999);
    float exponent = floor(log2(z));
    float mantissa = (z / exp2(exponent) - 1.0) * 16.0;
    uint index = uint(mantissa) + uint(exponent) * 16u;
    vec4 pair = table[index / 2u];
    vec2 factors = (index & 1u) == 0u ? pair.xy : pair.zw;
    return mix(factors.x, factors.y, fract(mantissa));
}
vec4 sprite_pixel(ivec2 p) {
    vec4 rgba = texelFetch(source_texture, p, 0);
    return vec4(rgba.rgb * rgba.a, rgba.a);
}
vec4 softened_sprite(vec2 uv) {
    vec2 local = uv * 16.0;
    if (sprite_tile.z > 0.0) {
        int offset = int(sprite_tile.z);
        int side = textureSize(source_texture, 0).x;
        ivec2 mask = ivec2(offset % side, offset / side);
        ivec2 cell = ivec2(clamp(floor(local + 0.0001), 0.0, 15.0));
        if (texelFetch(source_texture, mask + cell, 0).a > 0.5)
            discard;
    }
    // Reconstruct the single RGBA8 texel that the expanded sprite would
    // contribute. The gutter contains adjoining tiles at internal seams.
    float scale = -sprite_tile.w;
    vec2 dst = floor(clamp(local * scale, 0.0, 16.0 * scale - 1.0));
    vec2 src = (dst + 0.5) / scale - 0.5;
    ivec2 p = ivec2(sprite_tile.xy) + ivec2(floor(src));
    vec2 weight = clamp((fract(src) - 0.5) * (scale / 2.0) + 0.5, 0.0, 1.0);
    vec4 top = mix(sprite_pixel(p), sprite_pixel(p + ivec2(1, 0)), weight.x);
    vec4 bottom = mix(sprite_pixel(p + ivec2(0, 1)), sprite_pixel(p + ivec2(1, 1)), weight.x);
    vec4 rgba = mix(top, bottom, weight.y);
    if (rgba.a <= 0.0)
        return vec4(0.0);
    return floor(vec4(rgba.rgb / rgba.a, rgba.a) * 255.0 + 0.5) / 255.0;
}
vec4 sample_palette_entry(float raw_idx, uint pal_base) {
    int idx = (int(clamp(floor(raw_idx * 255.0 + 0.5), 0.0, 255.0)) + int(pal_base)) & 1023;
    return texelFetch(palette_texture, ivec2(idx, 0), 0);
}
vec4 sample_palette_bilinear(vec2 uv, uint pal_base) {
    vec2 sz = vec2(textureSize(source_texture, 0));
    vec2 p = uv * sz - 0.5;
    vec2 f = floor(p);
    vec2 w = p - f;
    vec2 base_uv = (f + 0.5) / sz;
    vec2 du = vec2(1.0 / sz.x, 0.0);
    vec2 dv = vec2(0.0, 1.0 / sz.y);
    vec4 c00 = sample_palette_entry(textureLod(source_texture, base_uv, 0.0).r, pal_base);
    vec4 c10 = sample_palette_entry(textureLod(source_texture, base_uv + du, 0.0).r, pal_base);
    vec4 c01 = sample_palette_entry(textureLod(source_texture, base_uv + dv, 0.0).r, pal_base);
    vec4 c11 = sample_palette_entry(textureLod(source_texture, base_uv + du + dv, 0.0).r, pal_base);
    return mix(mix(c00, c10, w.x), mix(c01, c11, w.x), w.y);
}
void main() {
    uint clip_mode = flags.y;
    if (clip_mode >= 2u) {
        bool inside = all(greaterThanEqual(guest_position, clip_rect.xy))
                      && all(lessThan(guest_position, clip_rect.zw));
        if (inside != (clip_mode == 2u))
            discard;
    }
    uint mode = flags.x;
    float depth = vertex_uv.z;
    vec4 base = vertex_base / depth;
    vec4 offset_colour = vertex_offset / depth;
    if ((mode & 64u) == 0u)
        base.a = 1.0;
    vec4 colour = base;
    if ((mode & 4u) != 0u) {
        vec2 uv = vertex_uv.xy / depth;
        if (sprite_tile.w > 0.0) {
            // Keep linear samples inside the tile. Resolve point samples before
            // adding the larger atlas origin to avoid boundary rounding.
            vec2 local = clamp(uv * sprite_tile.w, 0.5, sprite_tile.w - 0.5);
            if ((mode & 1024u) == 0u)
                local = floor(local) + 0.5;
            uv = (sprite_tile.xy + local) * sprite_tile.z;
        }
        uint pal_mode = (mode >> 11u) & 3u;
        uint pal_base = (mode >> 13u) & 1023u;
        vec4 texel;
        if (sprite_tile.w < 0.0)
            texel = softened_sprite(uv);
        else if (pal_mode == 1u)
            texel = sample_palette_entry(texture(source_texture, uv).r, pal_base);
        else if (pal_mode == 2u)
            texel = sample_palette_bilinear(uv, pal_base);
        else
            texel = texture(source_texture, uv);
        if ((mode & 8u) != 0u)
            texel.a = 1.0;
        uint shading = mode & 3u;
        if (shading == 0u)
            colour = texel;
        else if (shading == 1u)
            colour = vec4(texel.rgb * base.rgb, texel.a);
        else if (shading == 2u)
            colour = vec4(mix(base.rgb, texel.rgb, texel.a), base.a);
        else
            colour = texel * base;
    }
    if ((mode & 16u) != 0u)
        colour.rgb += offset_colour.rgb;
    if ((mode & 512u) != 0u)
        colour = clamp(colour, clamp_min, clamp_max);
    uint fog_control = (mode >> 7u) & 3u;
    if (fog_control == 0u)
        colour.rgb = mix(colour.rgb, table_colour.rgb, fog_factor(depth));
    else if (fog_control == 1u && (mode & 16u) != 0u)
        colour.rgb = mix(colour.rgb, vertex_colour.rgb, offset_colour.a);
    else if (fog_control == 3u)
        colour = vec4(table_colour.rgb, fog_factor(depth));
    if ((mode & 32u) != 0u && colour.a < alpha_ref)
        discard;
    pixel = clamp(colour, 0.0, 1.0);
    gl_FragDepth = log2(1.0 + max(100000.0 * depth, -0.999999)) / 34.0;
}
)GLSL";

inline constexpr auto kPresentVertex = R"GLSL(#version 330 core
uniform vec2 vertical_uv;
out vec2 uv;
void main() {
    vec2 corner = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
    gl_Position = vec4(corner * 2.0 - 1.0, 0.0, 1.0);
    uv = vec2(corner.x, mix(vertical_uv.x, vertical_uv.y, corner.y));
}
)GLSL";

inline constexpr auto kPresentFragment = R"GLSL(#version 330 core
uniform sampler2D source_texture;
uniform vec2 texel;
uniform ivec2 taps;
in vec2 uv;
out vec4 pixel;
void main() {
    vec2 first = uv - 0.5 * (vec2(taps) - 1.0) * texel;
    vec3 colour = vec3(0.0);
    for (int y = 0; y < taps.y; ++y)
        for (int x = 0; x < taps.x; ++x)
            colour += textureLod(source_texture, first + vec2(x, y) * texel, 0.0).rgb;
    pixel = vec4(colour / float(taps.x * taps.y), 1.0);
}
)GLSL";

}  // namespace dream::render::gl
