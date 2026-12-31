// Opaque geometry (WP2.3 step 3). The Tile Accelerator's coordinates are already in screen space,
// so there is no model or view transform: x and y are pixels, and z is 1/w (larger is nearer).
//
// The rasteriser is given w = 1, which means it does not perspective-divide. Perspective
// correction is done by hand, as the hardware's own interpolation works that way: attributes are
// multiplied by 1/w here and divided by it in the fragment shader.
#version 450

layout(push_constant) uniform Push {
    vec2 scale;   // 2 / the region of the guest screen being shown
    vec2 offset;
    int mode;         // used by the fragment shader
    float alpha_ref;  // used by the fragment shader
    float texture_step;
    vec4 clip;        // used by the fragment shader
    int clip_mode;
    vec4 texture_uv_bounds;
} push;

layout(location = 0) in vec3 in_pos;   // x, y in pixels; z is 1/w
layout(location = 1) in vec2 in_uv;
#ifdef AW_VK_PACKED
layout(location = 2) in uint in_base;
layout(location = 3) in uint in_offset;

// Reproduce round-to-nearest float(channel) / 255 without the one-ULP errors from
// multiplying by a rounded reciprocal. The binary fraction repeats the normalized
// byte, so the first 24 bits round up for every nonzero channel.
vec4 colour(uint argb) {
    uvec4 c = (uvec4(argb) >> uvec4(16, 8, 0, 24)) & 255u;
    uvec4 shift = uvec4(ivec4(7) - findMSB(c));
    uvec4 mantissa = (c << shift) * 0x010101u + min(c, 1u);
    return vec4(mantissa) * uintBitsToFloat((uvec4(127u - 24u) - shift) << 23u);
}
#else
layout(location = 2) in vec4 in_base;  // ARGB unpacked to RGBA floats by the vertex format
layout(location = 3) in vec4 in_offset;
#endif

layout(location = 0) out vec4 v_base;
layout(location = 1) out vec4 v_offset;
layout(location = 2) out vec3 v_uv;  // xy over w, and 1/w in z
layout(location = 3) out vec2 v_pos;  // x, y in guest pixels, for the user clip

void main() {
    const float inv_w = in_pos.z;
#ifdef AW_VK_PACKED
    v_base = colour(in_base) * inv_w;
    v_offset = colour(in_offset) * inv_w;
#else
    v_base = in_base * inv_w;
    v_offset = in_offset * inv_w;
#endif
    v_uv = vec3(in_uv * inv_w, inv_w);
    v_pos = in_pos.xy;
    // Write linear 1/w depth in the vertex stage for D32_SFLOAT targets (2^-24 maps [0, 16M] into
    // [0, 1] while keeping IEEE float32 mantissa precision and removing gl_FragDepth).
    const float depth = clamp(inv_w * (1.0 / 16777216.0), 0.0, 1.0);
    gl_Position = vec4(in_pos.xy * push.scale + push.offset, depth, 1.0);
}
