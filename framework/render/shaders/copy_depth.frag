#version 450
// Nearest upsample of the 1x depth so opaque wipe bars still hide hires sprites.
layout(set = 0, binding = 0) uniform sampler2D depth_texture;
layout(location = 0) in vec2 v_uv;

void main() {
    const ivec2 size = textureSize(depth_texture, 0);
    const ivec2 native = ivec2(min(v_uv * vec2(size), vec2(size - 1)));
    gl_FragDepth = texelFetch(depth_texture, native, 0).r;
}
