#version 450
// SPDX-License-Identifier: GPL-2.0-or-later
// Based on 2xGLSLHqFilter, Copyright (C) 2005 guest(r).
// https://github.com/libretro/glsl-shaders/blob/master/scalehq/shaders/2xScaleHQ.glsl

layout(set = 0, binding = 0) uniform sampler2D image;
layout(push_constant) uniform Filter { vec2 texel; } push;
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 colour;

vec3 point_sample(vec2 uv, ivec2 size) {
    ivec2 p = clamp(ivec2(uv * vec2(size)), ivec2(0), size - 1);
    return texelFetch(image, p, 0).rgb;
}

float channels(vec3 rgb) {
    return rgb.r + rgb.g + rgb.b;
}

float distance_rgb(vec3 a, vec3 b) {
    return channels(abs(a - b));
}

void main() {
    // Sampling by the output grid folds the native nearest-neighbour enlargement
    // into the nine-tap filter. Each neighbour is one texel of that enlarged grid.
    ivec2 size = textureSize(image, 0);
    vec2 dx = vec2(push.texel.x, 0.0);
    vec2 dy = vec2(0.0, push.texel.y);
    vec3 c = point_sample(v_uv, size);
    vec3 nw = point_sample(v_uv - dx - dy, size);
    vec3 ne = point_sample(v_uv + dx - dy, size);
    vec3 sw = point_sample(v_uv - dx + dy, size);
    vec3 se = point_sample(v_uv + dx + dy, size);
    vec3 n = point_sample(v_uv - dy, size);
    vec3 s = point_sample(v_uv + dy, size);
    vec3 w = point_sample(v_uv - dx, size);
    vec3 e = point_sample(v_uv + dx, size);

    float diag1 = distance_rgb(nw, se);
    float diag2 = distance_rgb(ne, sw);
    float weight_nw = distance_rgb(se, c) * diag2;
    float weight_ne = distance_rgb(sw, c) * diag1;
    float weight_sw = distance_rgb(ne, c) * diag1;
    float weight_se = distance_rgb(nw, c) * diag2;
    float sum1 = weight_nw + weight_se;
    float sum2 = weight_ne + weight_sw;
    float centre = max(sum1, sum2) + 0.0001;
    c = (weight_nw * nw + weight_ne * ne + weight_sw * sw + weight_se * se + centre * c) /
        (sum1 + sum2 + centre);

    float vertical = -0.250 / (0.12 * channels(n + s + c) + 0.25);
    float horizontal = -0.250 / (0.12 * channels(w + e + c) + 0.25);
    vec4 distances = vec4(distance_rgb(c, n), distance_rgb(c, e),
                          distance_rgb(c, s), distance_rgb(c, w));
    vec4 weight = clamp(distances * vec4(vertical, horizontal, vertical, horizontal) + 0.325,
                        -0.05, 0.25);
    colour = vec4(weight.x * n + weight.y * e + weight.z * s + weight.w * w +
                      (1.0 - dot(weight, vec4(1.0))) * c,
                  1.0);
}
