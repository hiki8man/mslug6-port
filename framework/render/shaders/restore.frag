#version 450
// HUD and other overlays drawn after sprites stay on top of the hires sprite redraw.
layout(set = 0, binding = 0) uniform sampler2D before_texture;
layout(set = 0, binding = 1) uniform sampler2D after_texture;
layout(set = 0, binding = 2) uniform sampler2D output_texture;
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 colour;

void main() {
    const ivec2 native_size = textureSize(after_texture, 0);
    const ivec2 native = ivec2(min(v_uv * vec2(native_size), vec2(native_size - 1)));
    const vec4 before = texelFetch(before_texture, native, 0);
    const vec4 after = texelFetch(after_texture, native, 0);
    if (any(notEqual(before, after)))
        colour = texture(after_texture, v_uv);
    else
        colour = texelFetch(output_texture, ivec2(gl_FragCoord.xy), 0);
}
