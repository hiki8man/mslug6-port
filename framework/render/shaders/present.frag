#version 450
// The guest's own framebuffer, decoded to RGBA and uploaded. Whatever put the pixels there, a
// render or a direct write by the title, they arrive here the same way.
//
// Integer enlargement copies each texel. Fractional scaling uses linear sampling and
// supersampled frames still average their extra samples when downsized.
layout(set = 0, binding = 0) uniform sampler2D image;

layout(push_constant) uniform Push {
    vec2 texel;  // one source texel in texture coordinates
    vec2 taps;   // source texels covered per output pixel on each axis
    vec2 counter_grid;  // one counter pixel is two native guest pixels
    uint nearest;
    uint counter_width;
    uint counter_mask[24];
} push;

layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 colour;

// Four per axis is sixteen samples, which covers --scale 4 into any window big enough to be worth
// looking at. Beyond that the extra taps buy less than they cost.
const int kMaxTaps = 4;

vec3 sample_frame() {
    if (push.nearest != 0u) {
        const ivec2 pixel = ivec2(v_uv * vec2(textureSize(image, 0)));
        return texelFetch(image, pixel, 0).rgb;
    }
    // Rounded up, not truncated. A footprint of 2.67 texels wants three taps; taking two leaves a
    // third of it unsampled, which is the aliasing this exists to remove. The small bias keeps a
    // 1:1 image on the single-tap path, where any averaging would only blur it -- without it a
    // footprint of 1.33, which is what --scale 2 produces in a 960x720 window, would round down to
    // one tap and get nothing.
    const ivec2 n = ivec2(clamp(ceil(push.taps - 0.05), vec2(1.0), vec2(float(kMaxTaps))));
    if (n.x == 1 && n.y == 1)
        return texture(image, v_uv).rgb;
    // Taps are spread one source texel apart and centred on the output pixel, so the footprint is
    // the region that pixel actually covers rather than something offset to one side of it.
    const vec2 first = v_uv - 0.5 * (vec2(n) - 1.0) * push.texel;
    vec3 sum = vec3(0.0);
    for (int y = 0; y < n.y; ++y)
        for (int x = 0; x < n.x; ++x)
            sum += texture(image, first + vec2(float(x), float(y)) * push.texel).rgb;
    return sum / float(n.x * n.y);
}

vec3 composite_counter(vec3 rgb) {
    if (push.counter_width == 0u)
        return rgb;

    // A 5x7 font in 6x8 cells, behind the same inset panel as the CPU text overlay.
    const ivec2 cell = ivec2(v_uv * push.counter_grid) - ivec2(3);
    if (cell.x < 0 || cell.y < 0 || cell.x > int(push.counter_width) || cell.y > 8)
        return rgb;
    if (cell.x > 0 && cell.y > 0 && cell.y <= 7) {
        const uint bit_index = uint(cell.y - 1) * push.counter_width + uint(cell.x - 1);
        if ((push.counter_mask[bit_index / 32u] & (1u << (bit_index % 32u))) != 0u)
            return vec3(1.0);
    }
    return rgb * (63.0 / 255.0);
}

void main() {
    colour = vec4(composite_counter(sample_frame()), 1.0);
}
