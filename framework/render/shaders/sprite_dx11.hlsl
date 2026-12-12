// D3D11 bindings and GLSL syntax aliases for the shared sprite kernels.
StructuredBuffer<uint> source : register(t0);
RWTexture2D<float4> scaled : register(u0);
cbuffer Sprite : register(b0) {
    uint width, height, output_scale;
};

#define uvec2 uint2
#define uvec4 uint4
#define ivec2 int2
#define ivec4 int4
#define vec2 float2
#define vec3 float3
#define vec4 float4
#define fract frac
#define mix lerp

uint sprite_width() { return width; }
uint sprite_height() { return height; }
uint read_source(uint index) { return source[index]; }
void write_scaled(int2 pos, float4 value) { scaled[pos] = value; }
bool all_equal(int2 lhs, int2 rhs) { return all(lhs == rhs); }
float4 unpackUnorm4x8(uint p) {
    return float4(p & 255u, (p >> 8) & 255u, (p >> 16) & 255u, p >> 24) / 255.0;
}

#if defined(SPRITE_linear_softening)
#include "sprite_linear_softening.inc"
#elif defined(SPRITE_scale_nx_plus)
#include "sprite_scale_nx_plus.inc"
#elif defined(SPRITE_xbrz)
#include "sprite_xbrz.inc"
#endif

[numthreads(8, 8, 1)]
void main(uint3 thread_id : SV_DispatchThreadID) { scale_sprite(thread_id.xy); }
