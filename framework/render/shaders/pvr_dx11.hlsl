// PowerVR geometry and presentation, matching geometry.vert, geometry.frag and present.frag.
cbuffer Frame : register(b0) {
    float2 screen_scale;
    float2 screen_offset;
    float4 table_colour;
    float4 vertex_colour;
    float4 clamp_min;
    float4 clamp_max;
    float4 fog_params;
    float4 fog_table[64];
};

cbuffer Draw : register(b1) {
    float4 clip_rect;
    uint mode;
    uint clip_mode;
    float alpha_ref;
    float texture_step;
    float4 texture_uv_bounds;
    uint4 sprite_skip[2];
    float4 sprite_tile;  // Origin in texels, inverse atlas side, tile side.
    uint palette_base;
    uint3 palette_padding;
};

Texture2D<float4> source_texture : register(t0);
Texture2D<float4> palette_texture : register(t1);
SamplerState source_sampler : register(s0);

struct Vertex {
    float3 pos : POSITION;
    float2 uv : TEXCOORD0;
    float4 base : COLOR0;
    float4 offset : COLOR1;
};

struct Fragment {
    float4 position : SV_Position;
    float3 uv : TEXCOORD0;
    float2 guest_position : TEXCOORD1;
    float4 base : COLOR0;
    float4 offset : COLOR1;
};

Fragment geometry_vertex(Vertex v) {
    Fragment out_vertex;
    const float depth = v.pos.z;
    const float z = saturate(depth * (1.0 / 16777216.0));
    out_vertex.position = float4(v.pos.xy * screen_scale + screen_offset, z, 1.0);
    out_vertex.guest_position = v.pos.xy;
    out_vertex.uv = float3(v.uv * depth, depth);
    out_vertex.base = v.base.bgra * depth;
    out_vertex.offset = v.offset.bgra * depth;
    return out_vertex;
}

// Keep the guest UV and perspective interpolation unchanged. Each strip owns
// its vertices, and all vertices of a tile carry the same integer pixel origin.
Fragment atlas_vertex(Vertex v, uint2 tile : TEXCOORD1,
                      out nointerpolation float2 origin : TEXCOORD2) {
    origin = float2(tile);
    return geometry_vertex(v);
}

float fog_factor(float depth) {
    const float z = clamp(depth * fog_params.x, 1.0, 255.9999);
    const float exponent = floor(log2(z));
    const float mantissa = (z / exp2(exponent) - 1.0) * 16.0;
    const uint index = uint(mantissa) + uint(exponent) * 16;
    const float4 pair = fog_table[index / 2];
    const float2 factors = (index & 1) == 0 ? pair.xy : pair.zw;
    return lerp(factors.x, factors.y, frac(mantissa));
}

float2 source_uv(float2 uv, float2 origin) {
    if (sprite_tile.w == 0.0)
        return uv;
    // Keep both bilinear taps inside the current tile. Resolve nearest texels
    // before the atlas origin can round a local coordinate across a boundary.
    float2 local = clamp(uv * sprite_tile.w, 0.5, sprite_tile.w - 0.5);
    if ((mode & 4096) != 0)
        local = floor(local) + 0.5;
    return (origin + local) * sprite_tile.z;
}

float4 sprite_pixel(float2 p) {
    const uint2 q = uint2(clamp(floor(p), 0.0, 255.0));
    const float4 rgba = source_texture.Load(int3(int2(q), 0));
    return float4(rgba.rgb * rgba.a, rgba.a);
}

// Universal pixel-shader linear softening (same math as D3D9/OpenGL),
// used as a fallback when D3D11 compute sprite filters are unavailable.
float4 softened_sprite(float2 uv) {
    const float2 local = uv * 16.0;
    if (sprite_tile.z > 0.0) {
        const float row = floor(sprite_tile.z / 256.0);
        const float2 origin = float2(sprite_tile.z - row * 256.0, row);
        const float2 texel = clamp(floor(local + 0.0001), 0.0, 15.0);
        if (sprite_pixel(origin + texel).a > 0.5)
            discard;
    }
    const float scale = -sprite_tile.w;
    const float2 dst = clamp(floor(local * scale), 0.0, 16.0 * scale - 1.0);
    const float2 src = (dst + 0.5) / scale - 0.5;
    const float2 p = sprite_tile.xy + floor(src);
    const float2 weight = saturate((frac(src) - 0.5) * (scale * 0.5) + 0.5);
    const float4 top = lerp(sprite_pixel(p), sprite_pixel(p + float2(1, 0)), weight.x);
    const float4 bottom = lerp(sprite_pixel(p + float2(0, 1)), sprite_pixel(p + 1.0), weight.x);
    float4 rgba = lerp(top, bottom, weight.y);
    rgba.rgb /= max(rgba.a, 1e-7);
    return floor(saturate(rgba) * 255.0 + 0.5) / 255.0;
}

float4 sample_palette_entry(float raw_idx) {
    const int idx = int(clamp(floor(raw_idx * 255.0 + 0.5), 0.0, 255.0)) + int(palette_base);
    return palette_texture.Load(int3(idx & 1023, 0, 0));
}

float4 sample_palette_bilinear(float2 uv) {
    uint width, height;
    source_texture.GetDimensions(width, height);
    const float2 sz = float2(width, height);
    const float2 p = uv * sz - 0.5;
    const float2 f = floor(p);
    const float2 w = p - f;
    const float2 base_uv = (f + 0.5) / sz;
    const float2 du = float2(1.0 / sz.x, 0.0);
    const float2 dv = float2(0.0, 1.0 / sz.y);
    const float4 c00 = sample_palette_entry(source_texture.SampleLevel(source_sampler, base_uv, 0).r);
    const float4 c10 =
        sample_palette_entry(source_texture.SampleLevel(source_sampler, base_uv + du, 0).r);
    const float4 c01 =
        sample_palette_entry(source_texture.SampleLevel(source_sampler, base_uv + dv, 0).r);
    const float4 c11 =
        sample_palette_entry(source_texture.SampleLevel(source_sampler, base_uv + du + dv, 0).r);
    return lerp(lerp(c00, c10, w.x), lerp(c01, c11, w.x), w.y);
}

float4 sample_grid_texel(float3 uv_w, float2 fallback_uv, float2 dx, float2 dy, float4 bounds,
                         bool use_texture_alpha) {
    const float2 uv = uv_w.z > 0.0 ? uv_w.xy / uv_w.z : fallback_uv;
    const float scale = sprite_tile.w > 0.0 ? sprite_tile.w * sprite_tile.z : 1.0;
    const float2 clamped = clamp(uv, bounds.xy, bounds.zw);
    const uint pal_mode = (mode >> 13) & 3u;
    float4 tap;
    if (pal_mode == 1u)
        tap = sample_palette_entry(
            source_texture.SampleGrad(source_sampler, clamped, dx * scale, dy * scale).r);
    else if (pal_mode == 2u)
        tap = sample_palette_bilinear(clamped);
    else
        tap = source_texture.SampleGrad(source_sampler, source_uv(clamped, sprite_tile.xy),
                                        dx * scale, dy * scale);
    if (use_texture_alpha)
        tap.rgb *= tap.a;
    return tap;
}

float4 sample_integer_texture_grid(Fragment f) {
    const float2 weight = frac(f.position.xy / texture_step - 0.5);
    const float3 step_x = ddx_fine(f.uv) * texture_step;
    const float3 step_y = ddy_fine(f.uv) * texture_step;
    const float3 top_left = f.uv - step_x * weight.x - step_y * weight.y;
    const float2 uv = f.uv.xy / f.uv.z;
    uint width, height;
    source_texture.GetDimensions(width, height);
    const float2 extent = sprite_tile.w > 0.0 ? sprite_tile.ww : float2(width, height);
    const float2 lo = texture_uv_bounds.xy, hi = texture_uv_bounds.zw;
    const float2 middle = (lo + hi) * 0.5;
    const float2 first = (floor(lo * extent) + 0.5) / extent;
    const float2 last = (ceil(hi * extent) - 0.5) / extent;
    const float4 bounds = float4(min(max(lo, first), middle), max(min(hi, last), middle));
    const float2 dx = ddx_fine(uv) * texture_step, dy = ddy_fine(uv) * texture_step;
    const bool use_texture_alpha = (mode & 8) == 0;
    const float4 tl = sample_grid_texel(top_left, uv, dx, dy, bounds, use_texture_alpha);
    const float4 tr = sample_grid_texel(top_left + step_x, uv, dx, dy, bounds, use_texture_alpha);
    const float4 bl = sample_grid_texel(top_left + step_y, uv, dx, dy, bounds, use_texture_alpha);
    const float4 br = sample_grid_texel(top_left + step_x + step_y, uv, dx, dy, bounds,
                                       use_texture_alpha);
    float4 filtered = lerp(lerp(tl, tr, weight.x), lerp(bl, br, weight.x), weight.y);
    if (use_texture_alpha)
        filtered.rgb = filtered.a > 0.0 ? filtered.rgb / filtered.a : 0.0;
    return filtered;
}

float4 shade_geometry(Fragment f, float2 origin) {
    float4 grid_texel = 0.0;
    if (texture_step > 0.0)
        grid_texel = sample_integer_texture_grid(f);
    if (clip_mode >= 2) {
        const bool inside = all(f.guest_position >= clip_rect.xy) &&
                            all(f.guest_position < clip_rect.zw);
        if (inside != (clip_mode == 2))
            discard;
    }
    const float depth = f.uv.z;
    const float2 uv = f.uv.xy / depth;
    if ((mode & 2048) != 0) {
        const float2 local = (uv - texture_uv_bounds.xy) /
                             (texture_uv_bounds.zw - texture_uv_bounds.xy);
        const uint2 texel = uint2(clamp(floor(local * 16.0 + 0.0001), 0.0, 15.0));
        const uint index = texel.y * 16u + texel.x;
        const uint4 words = index < 128u ? sprite_skip[0] : sprite_skip[1];
        const uint shift = (index >> 5u) & 3u;
        const uint word = shift == 0u ? words.x
                        : shift == 1u ? words.y
                        : shift == 2u ? words.z
                                      : words.w;
        if ((word & (1u << (index & 31u))) != 0u)
            discard;
    }
    float4 base = f.base / depth;
    const float4 offset = f.offset / depth;
    if ((mode & 64) == 0)
        base.a = 1.0;
    float4 colour = base;
    if ((mode & 4) != 0) {
        const uint pal_mode = (mode >> 13) & 3u;
        float4 texel;
        if (texture_step > 0.0)
            texel = grid_texel;
        else if (sprite_tile.w < 0.0)
            texel = softened_sprite(uv);
        else if (pal_mode == 1u)
            texel = sample_palette_entry(source_texture.Sample(source_sampler, uv).r);
        else if (pal_mode == 2u)
            texel = sample_palette_bilinear(uv);
        else
            texel = source_texture.Sample(source_sampler, source_uv(uv, origin));
        if ((mode & 1024) != 0)
            texel.rgb = texel.a > 0.0 ? texel.rgb / texel.a : 0.0;
        if ((mode & 8) != 0)
            texel.a = 1.0;
        const uint shading = mode & 3;
        if (shading == 0)
            colour = texel;
        else if (shading == 1)
            colour = float4(texel.rgb * base.rgb, texel.a);
        else if (shading == 2)
            colour = float4(lerp(base.rgb, texel.rgb, texel.a), base.a);
        else
            colour = texel * base;
    }
    if ((mode & 16) != 0)
        colour.rgb += offset.rgb;
    if ((mode & 512) != 0)
        colour = clamp(colour, clamp_min, clamp_max);
    const uint fog = (mode >> 7) & 3;
    if (fog == 0)
        colour.rgb = lerp(colour.rgb, table_colour.rgb, fog_factor(depth));
    else if (fog == 1 && (mode & 16) != 0)
        colour.rgb = lerp(colour.rgb, vertex_colour.rgb, offset.a);
    else if (fog == 3)
        colour = float4(table_colour.rgb, fog_factor(depth));
    if ((mode & 32) != 0 && colour.a < alpha_ref)
        discard;
    return saturate(colour);
}

float4 geometry_pixel(Fragment f) : SV_Target {
    return shade_geometry(f, sprite_tile.xy);
}

float4 atlas_pixel(Fragment f, nointerpolation float2 origin : TEXCOORD2) : SV_Target {
    return shade_geometry(f, sprite_tile.xy + origin);
}

struct PresentVertex {
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
};

PresentVertex present_vertex(uint id : SV_VertexID) {
    PresentVertex v;
    const float2 uv = float2((id << 1) & 2, id & 2);
    v.position = float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, 0.0, 1.0);
    v.uv = lerp(clip_rect.xy, clip_rect.zw, uv);
    return v;
}

float4 present_pixel(PresentVertex v) : SV_Target {
    const int2 taps = int2(mode, clip_mode);
    const float2 texel = screen_scale;
    const float2 first = v.uv - 0.5 * (float2(taps) - 1.0) * texel;
    float3 colour = 0.0;
    for (int y = 0; y < taps.y; ++y)
        for (int x = 0; x < taps.x; ++x)
            colour += source_texture.SampleLevel(source_sampler, first + float2(x, y) * texel, 0).rgb;
    return float4(colour / float(taps.x * taps.y), 1.0);
}
