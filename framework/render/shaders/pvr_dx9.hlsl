// Shader Model 3.0 version of the original PowerVR draw and presentation.
float4 projection : register(c0);

struct Vertex {
    float3 position : POSITION0;
    float2 uv : TEXCOORD0;
    float4 base : COLOR0;
    float4 offset_colour : COLOR1;
};

struct Fragment {
    float4 position : POSITION0;
    float3 uv : TEXCOORD0;
    float2 guest_position : TEXCOORD1;
    float4 base : TEXCOORD2;
    float4 offset_colour : TEXCOORD3;
};

Fragment geometry_vertex(Vertex v) {
    Fragment out_vertex;
    float depth = v.position.z;
    out_vertex.position = float4(v.position.xy * projection.xy + projection.zw, 0.0, 1.0);
    out_vertex.guest_position = v.position.xy;
    out_vertex.uv = float3(v.uv * depth, depth);
    out_vertex.base = v.base * depth;
    out_vertex.offset_colour = v.offset_colour * depth;
    return out_vertex;
}

sampler2D source_texture : register(s0);
sampler2D fog_texture : register(s1);
sampler2D palette_texture : register(s2);
float4 clip_rect : register(c1);
float4 shading : register(c2);  // textured, shading instruction, ignore texture alpha, use alpha
float4 effects : register(c3);  // offset, clamp, fog control, clip mode
float4 alpha_test : register(c4);  // enable, alpha reference, fog density, linear sampling
float4 sprite_tile : register(c5);  // pixel origin, then (inverse side, tile size) or (mask, -scale)
float4 table_colour : register(c6);
float4 vertex_colour : register(c7);
float4 clamp_min : register(c8);
float4 clamp_max : register(c9);
float4 palette_params : register(c10);  // mode (0/1/2), palette_base, inv_width, inv_height

float fog_factor(float depth) {
    float z = clamp(depth * alpha_test.z, 1.0, 255.9999);
    float exponent = floor(log2(z));
    float mantissa = (z / exp2(exponent) - 1.0) * 16.0;
    float index = floor(mantissa) + exponent * 16.0;
    float2 factors = tex2Dlod(fog_texture, float4((index + 0.5) / 128.0, 0.5, 0.0, 0.0)).rg;
    return lerp(factors.x, factors.y, frac(mantissa));
}

struct GeometryOutput {
    float4 colour : COLOR0;
    float depth : DEPTH0;
};

float4 sprite_pixel(float2 p) {
    float4 rgba = tex2Dlod(source_texture, float4((p + 0.5) / 256.0, 0.0, 0.0));
    return float4(rgba.rgb * rgba.a, rgba.a);
}

// Evaluate the same expanded texel as sprite_linear_softening.comp directly
// in the pixel shader. The one-texel border supplies the neighbouring tiles.
float4 softened_sprite(float2 uv) {
    float2 local = uv * 16.0;
    if (sprite_tile.z > 0.0) {
        float row = floor(sprite_tile.z / 256.0);
        float2 origin = float2(sprite_tile.z - row * 256.0, row);
        float2 texel = clamp(floor(local + 0.0001), 0.0, 15.0);
        if (sprite_pixel(origin + texel).a > 0.5)
            discard;
    }

    float scale = -sprite_tile.w;
    float2 dst = clamp(floor(local * scale), 0.0, 16.0 * scale - 1.0);
    float2 src = (dst + 0.5) / scale - 0.5;
    float2 p = sprite_tile.xy + floor(src);
    float2 weight = saturate((frac(src) - 0.5) * (scale * 0.5) + 0.5);
    float4 top = lerp(sprite_pixel(p), sprite_pixel(p + float2(1, 0)), weight.x);
    float4 bottom = lerp(sprite_pixel(p + float2(0, 1)), sprite_pixel(p + 1.0), weight.x);
    float4 rgba = lerp(top, bottom, weight.y);
    rgba.rgb /= max(rgba.a, 1e-7);
    return floor(saturate(rgba) * 255.0 + 0.5) / 255.0;
}

float4 sample_palette_entry(float raw_idx) {
    float idx = fmod(clamp(floor(raw_idx * 255.0 + 0.5), 0.0, 255.0) + palette_params.y, 1024.0);
    return tex2Dlod(palette_texture, float4((idx + 0.5) / 1024.0, 0.5, 0.0, 0.0));
}

float4 sample_palette_bilinear(float2 uv) {
    float2 inv_sz = palette_params.zw;
    float2 sz = 1.0 / inv_sz;
    float2 p = uv * sz - 0.5;
    float2 f = floor(p);
    float2 w = p - f;
    float2 base_uv = (f + 0.5) * inv_sz;
    float2 du = float2(inv_sz.x, 0.0);
    float2 dv = float2(0.0, inv_sz.y);
    float4 c00 = sample_palette_entry(tex2Dlod(source_texture, float4(base_uv, 0.0, 0.0)).r);
    float4 c10 = sample_palette_entry(tex2Dlod(source_texture, float4(base_uv + du, 0.0, 0.0)).r);
    float4 c01 = sample_palette_entry(tex2Dlod(source_texture, float4(base_uv + dv, 0.0, 0.0)).r);
    float4 c11 =
        sample_palette_entry(tex2Dlod(source_texture, float4(base_uv + du + dv, 0.0, 0.0)).r);
    return lerp(lerp(c00, c10, w.x), lerp(c01, c11, w.x), w.y);
}

float4 sample_guest_texture(float2 uv) {
    if (sprite_tile.w > 0.0) {
        // Clamp after perspective division so bilinear taps stay inside this tile.
        float2 local = clamp(uv * sprite_tile.w, 0.5, sprite_tile.w - 0.5);
        // Adding the atlas origin first can round a coordinate just below
        // a texel boundary onto the next texel. Resolve point samples locally.
        if (!alpha_test.w)
            local = floor(local) + 0.5;
        uv = (sprite_tile.xy + local) * sprite_tile.z;
    }
    return tex2Dlod(source_texture, float4(uv, 0.0, 0.0));
}

GeometryOutput geometry_pixel(Fragment f) {
    if (effects.w >= 2.0) {
        bool inside = all(f.guest_position >= clip_rect.xy)
                      && all(f.guest_position < clip_rect.zw);
        if (inside != (effects.w == 2.0))
            discard;
    }

    float depth = f.uv.z;
    float4 base = f.base / depth;
    float4 offset_colour = f.offset_colour / depth;
    if (!shading.w)
        base.a = 1.0;
    float4 colour = base;
    if (shading.x) {
        float2 uv = f.uv.xy / depth;
        float4 texel;
        [branch] if (sprite_tile.w < 0.0)
            texel = softened_sprite(uv);
        else if (palette_params.x == 1.0)
            texel = sample_palette_entry(tex2Dlod(source_texture, float4(uv, 0.0, 0.0)).r);
        else if (palette_params.x == 2.0)
            texel = sample_palette_bilinear(uv);
        else
            texel = sample_guest_texture(uv);
        if (shading.z)
            texel.a = 1.0;
        if (shading.y == 0.0)
            colour = texel;
        else if (shading.y == 1.0)
            colour = float4(texel.rgb * base.rgb, texel.a);
        else if (shading.y == 2.0)
            colour = float4(lerp(base.rgb, texel.rgb, texel.a), base.a);
        else
            colour = texel * base;
    }
    if (effects.x)
        colour.rgb += offset_colour.rgb;
    if (effects.y)
        colour = clamp(colour, clamp_min, clamp_max);
    if (effects.z == 0.0)
        colour.rgb = lerp(colour.rgb, table_colour.rgb, fog_factor(depth));
    else if (effects.z == 1.0 && effects.x)
        colour.rgb = lerp(colour.rgb, vertex_colour.rgb, offset_colour.a);
    else if (effects.z == 3.0)
        colour = float4(table_colour.rgb, fog_factor(depth));
    if (alpha_test.x && colour.a < alpha_test.y)
        discard;

    GeometryOutput result;
    result.colour = saturate(colour);
    result.depth = log2(1.0 + max(100000.0 * depth, -0.999999)) / 34.0;
    return result;
}

struct PresentVertex {
    float4 position : POSITION0;
    float2 uv : TEXCOORD0;
};

float4 present_scale : register(c1);  // UV top, UV bottom
float4 present_taps : register(c0);  // pixel width and height, horizontal and vertical taps

PresentVertex present_vertex(float2 corner : POSITION0) {
    PresentVertex v;
    v.position = float4(corner * projection.xy + projection.zw, 0.0, 1.0);
    v.uv = float2(corner.x, lerp(present_scale.x, present_scale.y, corner.y));
    return v;
}

float4 present_pixel(float2 uv : TEXCOORD0) : COLOR0 {
    float2 taps = present_taps.zw;
    float2 texel = present_taps.xy;
    float2 first = uv - 0.5 * (taps - 1.0) * texel;
    float3 colour = 0.0;
    // Each tap samples the already rendered framebuffer. D3D9 uses a
    // different pixel centre, handled by the vertex projection above.
    [loop] for (int y = 0; y < int(taps.y); ++y)
        [loop] for (int x = 0; x < int(taps.x); ++x)
            colour += tex2Dlod(source_texture,
                               float4(first + float2(x, y) * texel, 0.0, 0.0)).rgb;
    return float4(colour / (taps.x * taps.y), 1.0);
}
