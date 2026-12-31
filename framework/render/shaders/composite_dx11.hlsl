// The background and mixed-depth surfaces are always sampled at the
// guest resolution. The sprite target uses the fitted viewport.
Texture2D<float4> before_texture : register(t0);
Texture2D<float4> after_texture : register(t1);
Texture2D<float> depth_texture : register(t0);
SamplerState source_sampler : register(s0);

struct PresentVertex {
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
};

PresentVertex composite_vertex(uint id : SV_VertexID) {
    PresentVertex v;
    v.uv = float2((id << 1) & 2, id & 2);
    v.position = float4(v.uv.x * 2.0 - 1.0, 1.0 - v.uv.y * 2.0, 0.0, 1.0);
    return v;
}

uint2 guest_pixel(float2 uv, uint width, uint height) {
    return min(uint2(uv * float2(width, height)), uint2(width - 1, height - 1));
}

float4 restore_pixel(PresentVertex v) : SV_Target {
    uint width, height;
    after_texture.GetDimensions(width, height);
    const uint2 p = guest_pixel(v.uv, width, height);
    // Preserve the existing high-resolution image wherever the native pass
    // did not alter the colour. No copy of the output is needed.
    if (all(before_texture.Load(int3(p, 0)) == after_texture.Load(int3(p, 0))))
        discard;
    return after_texture.SampleLevel(source_sampler, v.uv, 0);
}

float copy_depth(PresentVertex v) : SV_Depth {
    uint width, height;
    depth_texture.GetDimensions(width, height);
    return depth_texture.Load(int3(guest_pixel(v.uv, width, height), 0));
}
