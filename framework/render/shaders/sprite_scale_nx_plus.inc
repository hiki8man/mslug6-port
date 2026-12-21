// SPDX-License-Identifier: GPL-2.0-or-later
// Scale2x pixel selection rules: https://www.scale2x.it/algorithm
// ScaleNxPlus subpixel sampling. See THIRD_PARTY_NOTICES.md.

uint read_pixel(ivec2 p) {
    const uvec2 pixel = uvec2(clamp(p, ivec2(0, 0), ivec2(sprite_width(), sprite_height()) - 1));
    return read_source(pixel.y * sprite_width() + pixel.x);
}

vec4 premultiply(uint p) {
    const vec4 rgba = unpackUnorm4x8(p);
    return vec4(rgba.rgb * rgba.a, rgba.a);
}

uvec4 scale2x_block(uint center, uint north, uint west, uint east, uint south) {
    if (north == south || west == east)
        return uvec4(center, center, center, center);
    return uvec4(north == west ? north : center, north == east ? north : center,
                 south == west ? south : center, south == east ? south : center);
}

uvec4 read_scale2x_block(ivec2 p) {
    return scale2x_block(read_pixel(p), read_pixel(p + ivec2(0, -1)),
                         read_pixel(p + ivec2(-1, 0)), read_pixel(p + ivec2(1, 0)),
                         read_pixel(p + ivec2(0, 1)));
}

void write_plus_block(ivec2 dst, uvec4 pixels) {
    const vec4 nw = premultiply(pixels.x), ne = premultiply(pixels.y);
    const vec4 sw = premultiply(pixels.z), se = premultiply(pixels.w);
    for (int i = 0; i < 4; ++i) {
        const ivec2 subpixel = ivec2(i & 1, i >> 1);
        const vec2 weight = vec2(subpixel) * 0.5 + 0.25;
        const vec4 rgba = mix(mix(nw, ne, weight.x), mix(sw, se, weight.x), weight.y);
        const vec4 straight = rgba.a > 0.0 ? vec4(rgba.rgb / rgba.a, rgba.a) : vec4(0.0, 0.0, 0.0, 0.0);
        write_scaled(dst + subpixel, straight);
    }
}

void scale_sprite(uvec2 thread_position) {
    const ivec2 p = ivec2(thread_position);
    if (p.x >= int(sprite_width()) || p.y >= int(sprite_height()))
        return;

    const uvec4 center = read_scale2x_block(p);
    if (output_scale == 2u) {
        write_plus_block(p * 2, center);
        return;
    }

    // Reconstruct the adjacent texels of the first Scale2x pass in registers, including
    // the clamped border of that intermediate image. Apply Plus only in the second pass.
    const uvec2 north = p.y > 0 ? read_scale2x_block(p + ivec2(0, -1)).zw : center.xy;
    const uvec2 west = p.x > 0 ? read_scale2x_block(p + ivec2(-1, 0)).yw : center.xz;
    const uvec2 east = p.x + 1 < int(sprite_width())
                           ? read_scale2x_block(p + ivec2(1, 0)).xz : center.yw;
    const uvec2 south = p.y + 1 < int(sprite_height())
                            ? read_scale2x_block(p + ivec2(0, 1)).xy : center.zw;
    const ivec2 dst = p * 4;
    write_plus_block(dst, scale2x_block(center.x, north.x, west.x, center.y, center.z));
    write_plus_block(dst + ivec2(2, 0),
                     scale2x_block(center.y, north.y, center.x, east.x, center.w));
    write_plus_block(dst + ivec2(0, 2),
                     scale2x_block(center.z, center.x, west.y, center.w, south.x));
    write_plus_block(dst + ivec2(2, 2),
                     scale2x_block(center.w, center.y, center.z, east.y, south.y));
}
