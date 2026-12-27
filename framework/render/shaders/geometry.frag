// Geometry shading (WP2.3 steps 3 to 5).
//
// Depth is emitted linearly as 1/w * 2^-24 from geometry.vert for D32_SFLOAT attachments,
// matching the PowerVR's 1/w interpolation without writing gl_FragDepth.
//
// How the texture and the vertex colour combine is the TSP word's shading instruction. The four
// modes are the hardware's: "decal" means the texture replaces the colour, "modulate" means it
// multiplies it, and the two "alpha" variants also use the vertex colour's alpha.
//
// Fog follows the TSP word's two fog bits (render/fog.h). Table fog looks the depth up in the
// hardware's 128-entry table and blends the colour towards FOG_COL_RAM; per-vertex fog blends
// towards FOG_COL_VERT by the offset colour's alpha; table mode 2 replaces the colour with
// FOG_COL_RAM and takes its alpha from the table. Reference: Flycast's fog_mode2 (GPL-2.0, ADR 1).
#version 450

layout(push_constant) uniform Push {
    vec2 scale;
    vec2 offset;
    int mode;         // bit 0-1 shading instruction, 2 textured, 3 ignore texture alpha,
                      // 4 offset colour, 5 alpha test, 6 use alpha, 7-8 fog control,
                      // 9 colour clamp, 10 premultiplied sprite sampler, 11 sprite ownership mask,
                      // 12 point-sampled atlas tile, 13-14 GPU palette mode (0 off, 1 near, 2 lin)
    float alpha_ref;  // punch-through threshold, from the hardware's own register
    float texture_step;  // target pixels between integer-grid texture samples
    float palette_base;  // first palette entry in palette_tex for GPU palette textures
    vec4 clip;        // user clip rectangle in guest pixels: x0, y0, x1, y1
    int clip_mode;    // 2: draw only inside it, 3: only outside, otherwise ignored
    vec4 texture_uv_bounds;  // polygon's texture region for extra taps or sprite ownership
    uvec4 sprite_skip[2];
    vec4 sprite_tile;  // Origin in texels, inverse atlas side, tile side (zero for standalone).
}
push;

layout(set = 0, binding = 0) uniform sampler2D tex;

layout(set = 1, binding = 0) uniform Fog {
    vec4 table_colour;   // FOG_COL_RAM
    vec4 vertex_colour;  // FOG_COL_VERT
    vec4 clamp_min;      // FOG_CLAMP_MIN
    vec4 clamp_max;      // FOG_CLAMP_MAX
    vec4 params;         // x: FOG_DENSITY
    vec4 table[64];      // entry i: table[i / 2], start and end factor in .xy or .zw
}
fog;
layout(set = 1, binding = 1) uniform sampler2D palette_tex;

// The table index is built from the exponent and mantissa of the scaled 1/w, sixteen entries per
// doubling, as fog_table_index() does on the host. The fraction interpolates within the entry.
float fog_factor(float inv_w) {
    const float z = clamp(inv_w * fog.params.x, 1.0, 255.9999);
    const float e = floor(log2(z));
    const float m = z * 16.0 / exp2(e) - 16.0;
    const int index = int(floor(m) + e * 16.0);
    const vec4 pair = fog.table[index >> 1];
    const vec2 entry = (index & 1) == 0 ? pair.xy : pair.zw;
    return mix(entry.x, entry.y, fract(m));
}

layout(location = 0) in vec4 v_base;
layout(location = 1) in vec4 v_offset;
layout(location = 2) in vec3 v_uv;
layout(location = 3) in vec2 v_pos;

layout(location = 0) out vec4 o_colour;

vec2 source_uv(vec2 uv) {
    if (push.sprite_tile.w == 0.0)
        return uv;
    // Keep linear taps inside this tile. Resolve point samples before the
    // larger atlas origin can round a coordinate across a texel boundary.
    vec2 local = clamp(uv * push.sprite_tile.w, 0.5, push.sprite_tile.w - 0.5);
    if ((push.mode & 4096) != 0)
        local = floor(local) + 0.5;
    return (push.sprite_tile.xy + local) * push.sprite_tile.z;
}

vec4 sample_palette_entry(float raw_idx) {
    int idx = int(clamp(floor(raw_idx * 255.0 + 0.5), 0.0, 255.0)) + int(push.palette_base);
    return texelFetch(palette_tex, ivec2(idx & 1023, 0), 0);
}

vec4 sample_palette_bilinear(vec2 uv) {
    vec2 sz = vec2(textureSize(tex, 0));
    vec2 p = uv * sz - 0.5;
    vec2 f = floor(p);
    vec2 w = p - f;
    vec2 base_uv = (f + 0.5) / sz;
    vec2 du = vec2(1.0 / sz.x, 0.0);
    vec2 dv = vec2(0.0, 1.0 / sz.y);
    vec4 c00 = sample_palette_entry(textureLod(tex, base_uv, 0.0).r);
    vec4 c10 = sample_palette_entry(textureLod(tex, base_uv + du, 0.0).r);
    vec4 c01 = sample_palette_entry(textureLod(tex, base_uv + dv, 0.0).r);
    vec4 c11 = sample_palette_entry(textureLod(tex, base_uv + du + dv, 0.0).r);
    return mix(mix(c00, c10, w.x), mix(c01, c11, w.x), w.y);
}

vec4 sample_grid_texel(vec3 uv_w, vec2 fallback_uv, vec2 dx, vec2 dy, vec4 bounds,
                       bool use_texture_alpha) {
    vec2 uv = uv_w.z > 0.0 ? uv_w.xy / uv_w.z : fallback_uv;
    uv = clamp(uv, bounds.xy, bounds.zw);
    int pal_mode = (push.mode >> 13) & 3;
    vec4 tap;
    if (pal_mode == 1)
        tap = sample_palette_entry(textureGrad(tex, uv, dx, dy).r);
    else if (pal_mode == 2)
        tap = sample_palette_bilinear(uv);
    else
        tap = textureGrad(tex, source_uv(uv), dx, dy);
    if (use_texture_alpha)
        tap.rgb *= tap.a;
    return tap;
}

vec4 sample_integer_texture_grid() {
    // Position in the integer grid with its first pixel centre at zero. Interpolate between
    // those grid samples while leaving depth and polygon coverage at the actual fragment.
    float step_size = push.texture_step;
    vec2 weight = fract(gl_FragCoord.xy / step_size - 0.5);
    vec3 step_x = dFdxFine(v_uv) * step_size;
    vec3 step_y = dFdyFine(v_uv) * step_size;
    vec3 top_left = v_uv - step_x * weight.x - step_y * weight.y;
    vec2 uv = v_uv.xy / v_uv.z;
    // Keep extra taps inside the region's edge texels. Sampling exactly at the far
    // edge of an atlas cell selects its neighbour even with nearest filtering.
    vec2 extent = push.sprite_tile.w > 0.0 ? push.sprite_tile.ww : vec2(textureSize(tex, 0));
    vec2 lo = push.texture_uv_bounds.xy;
    vec2 hi = push.texture_uv_bounds.zw;
    vec2 middle = (lo + hi) * 0.5;
    vec2 first = (floor(lo * extent) + 0.5) / extent;
    vec2 last = (ceil(hi * extent) - 0.5) / extent;
    vec4 bounds = vec4(min(max(lo, first), middle), max(min(hi, last), middle));
    // The original sampler still decides how each grid sample reads the guest texture.
    float scale = push.sprite_tile.w > 0.0 ? push.sprite_tile.w * push.sprite_tile.z : 1.0;
    vec2 dx = dFdxFine(uv) * step_size * scale;
    vec2 dy = dFdyFine(uv) * step_size * scale;
    bool use_texture_alpha = (push.mode & 8) == 0;
    vec4 tl = sample_grid_texel(top_left, uv, dx, dy, bounds, use_texture_alpha);
    vec4 tr = sample_grid_texel(top_left + step_x, uv, dx, dy, bounds, use_texture_alpha);
    vec4 bl = sample_grid_texel(top_left + step_y, uv, dx, dy, bounds, use_texture_alpha);
    vec4 br = sample_grid_texel(top_left + step_x + step_y, uv, dx, dy, bounds, use_texture_alpha);
    vec4 filtered = mix(mix(tl, tr, weight.x), mix(bl, br, weight.x), weight.y);
    if (use_texture_alpha)
        filtered.rgb = filtered.a > 0.0 ? filtered.rgb / filtered.a : vec3(0.0);
    return filtered;
}

void main() {
    vec4 integer_grid_texel;
    if (push.texture_step > 0.0)
        integer_grid_texel = sample_integer_texture_grid();

    // The user clip. Ikaruga draws its 3D scene inside the play field only, so the HUD columns on
    // either side stay black.
    if (push.clip_mode >= 2) {
        const bool inside = all(greaterThanEqual(v_pos, push.clip.xy)) && all(lessThan(v_pos, push.clip.zw));
        if (inside != (push.clip_mode == 2))
            discard;
    }
    const float inv_w = v_uv.z;
    const vec2 uv = v_uv.xy / inv_w;
    if ((push.mode & 2048) != 0) {
        // Select the owner on the original texel grid, independently of the
        // continuous UVs used for filtering the shared texture.
        const vec2 local = (uv - push.texture_uv_bounds.xy) /
                           (push.texture_uv_bounds.zw - push.texture_uv_bounds.xy);
        const uvec2 texel = uvec2(clamp(floor(local * 16.0 + 0.0001), 0.0, 15.0));
        const uint index = texel.y * 16u + texel.x;
        if ((push.sprite_skip[index / 128u][(index / 32u) % 4u] & (1u << (index % 32u))) != 0u)
            discard;
    }
    vec4 base = v_base / inv_w;
    vec4 offset_colour = v_offset / inv_w;
    // "Use alpha" clear means the surface is opaque however its colours are encoded: the vertex
    // alpha is data for something else and must not reach the blender. Crazy Taxi's title logo is
    // in the translucent list with this clear on every polygon, and honouring the alpha instead
    // blends the whole logo into the background.
    if ((push.mode & 64) == 0)
        base.a = 1.0;
    vec4 colour = base;

    if ((push.mode & 4) != 0) {
        int pal_mode = (push.mode >> 13) & 3;
        vec4 texel;
        if (push.texture_step > 0.0)
            texel = integer_grid_texel;
        else if (pal_mode == 1)
            texel = sample_palette_entry(texture(tex, uv).r);
        else if (pal_mode == 2)
            texel = sample_palette_bilinear(uv);
        else
            texel = texture(tex, source_uv(uv));
        if ((push.mode & 1024) != 0)
            texel.rgb = texel.a > 0.0 ? texel.rgb / texel.a : vec3(0.0);
        if ((push.mode & 8) != 0)
            texel.a = 1.0;
        const int shading = push.mode & 3;
        if (shading == 0) {  // decal
            colour = vec4(texel.rgb, texel.a);
        } else if (shading == 1) {  // modulate
            colour = vec4(texel.rgb * base.rgb, texel.a);
        } else if (shading == 2) {  // decal, blended by the texture's alpha
            colour = vec4(mix(base.rgb, texel.rgb, texel.a), base.a);
        } else {  // modulate, alphas multiplied
            colour = vec4(texel.rgb * base.rgb, texel.a * base.a);
        }
    }
    if ((push.mode & 16) != 0)
        colour.rgb += offset_colour.rgb;
    if ((push.mode & 512) != 0)
        colour = clamp(colour, fog.clamp_min, fog.clamp_max);

    const int fog_control = (push.mode >> 7) & 3;
    if (fog_control == 0) {
        colour.rgb = mix(colour.rgb, fog.table_colour.rgb, fog_factor(inv_w));
    } else if (fog_control == 1) {
        if ((push.mode & 16) != 0)
            colour.rgb = mix(colour.rgb, fog.vertex_colour.rgb, offset_colour.a);
    } else if (fog_control == 3) {
        colour = vec4(fog.table_colour.rgb, fog_factor(inv_w));
    }

    // Punch-through polygons are opaque geometry with holes in it: the hardware keeps or discards
    // a pixel outright rather than blending, so the list can be drawn with depth writes on and in
    // any order. Anything at or below the threshold is not drawn at all.
    if ((push.mode & 32) != 0 && colour.a < push.alpha_ref)
        discard;

    o_colour = clamp(colour, 0.0, 1.0);
}
