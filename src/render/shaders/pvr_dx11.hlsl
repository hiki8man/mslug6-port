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
};

Texture2D<float4> source_texture : register(t0);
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
    out_vertex.position = float4(v.pos.xy * screen_scale + screen_offset, 0.0, 1.0);
    out_vertex.guest_position = v.pos.xy;
    out_vertex.uv = float3(v.uv * depth, depth);
    out_vertex.base = v.base.bgra * depth;
    out_vertex.offset = v.offset.bgra * depth;
    return out_vertex;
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

struct GeometryOutput {
    float4 colour : SV_Target;
    float depth : SV_Depth;
};

GeometryOutput geometry_pixel(Fragment f) {
    if (clip_mode >= 2) {
        const bool inside = all(f.guest_position >= clip_rect.xy) &&
                            all(f.guest_position < clip_rect.zw);
        if (inside != (clip_mode == 2))
            discard;
    }
    const float depth = f.uv.z;
    float4 base = f.base / depth;
    const float4 offset = f.offset / depth;
    if ((mode & 64) == 0)
        base.a = 1.0;
    float4 colour = base;
    if ((mode & 4) != 0) {
        float4 texel = source_texture.Sample(source_sampler, f.uv.xy / depth);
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
    GeometryOutput result;
    result.colour = saturate(colour);
    result.depth = log2(1.0 + max(100000.0 * depth, -0.999999)) / 34.0;
    return result;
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
