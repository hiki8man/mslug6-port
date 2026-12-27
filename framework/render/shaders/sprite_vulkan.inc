layout(local_size_x = 8, local_size_y = 8) in;
layout(constant_id = 0) const uint output_scale = 2u;
layout(set = 0, binding = 0, std430) readonly buffer SourcePixels { uint pixels[]; } source;
layout(set = 0, binding = 1, rgba8) uniform writeonly image2D scaled;
layout(push_constant) uniform Sprite { uint width, height, offset; } params;

uint sprite_width() { return params.width; }
uint sprite_height() { return params.height; }
uint read_source(uint index) { return source.pixels[params.offset + index]; }
uint read_source_pixel(uvec2 p) { return source.pixels[params.offset + p.y * params.width + p.x]; }
void write_scaled(ivec2 pos, vec4 value) { imageStore(scaled, pos, value); }
bool all_equal(ivec2 lhs, ivec2 rhs) { return all(equal(lhs, rhs)); }
