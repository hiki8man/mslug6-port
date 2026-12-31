#version 450
// Linear enlargement of the 1x non-sprite frame onto the scanout target.
layout(set = 0, binding = 0) uniform sampler2D image;
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 colour;

void main() {
    colour = texture(image, v_uv);
}
