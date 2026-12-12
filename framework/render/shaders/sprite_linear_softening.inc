// SPDX-License-Identifier: GPL-2.0-or-later

vec4 read_pixel(ivec2 position) {
    const uvec2 p = uvec2(clamp(position, ivec2(0, 0), ivec2(sprite_width(), sprite_height()) - 1));
    const vec4 rgba = unpackUnorm4x8(read_source(p.y * sprite_width() + p.x));
    return vec4(rgba.rgb * rgba.a, rgba.a);
}

void scale_sprite(uvec2 thread_position) {
    const ivec2 p = ivec2(thread_position);
    if (p.x >= int(sprite_width()) || p.y >= int(sprite_height()))
        return;

    const int scale = int(output_scale);
    for (int y = 0; y < scale; ++y) {
        for (int x = 0; x < scale; ++x) {
            const ivec2 dst = p * scale + ivec2(x, y);
            const vec2 src = (vec2(dst) + 0.5) / float(scale) - 0.5;
            const ivec2 origin = ivec2(floor(src));
            // Blend across two pixels of the expanded image at each source texel boundary.
            const vec2 weight = clamp((fract(src) - 0.5) * (float(scale) / 2.0) + 0.5, 0.0, 1.0);
            const vec4 top = mix(read_pixel(origin), read_pixel(origin + ivec2(1, 0)), weight.x);
            const vec4 bottom =
                mix(read_pixel(origin + ivec2(0, 1)), read_pixel(origin + ivec2(1, 1)), weight.x);
            const vec4 rgba = mix(top, bottom, weight.y);
            // The sprite sampler expects straight RGBA. Premultiplication during interpolation
            // keeps fully transparent texels from tinting the contour.
            write_scaled(dst, rgba.a > 0.0 ? vec4(rgba.rgb / rgba.a, rgba.a) : vec4(0.0, 0.0, 0.0, 0.0));
        }
    }
}
