// See renderer.h.
#include "dream/render/vk/renderer.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <optional>
#include <vector>

#include "dream/render/tsp.h"

#include "geometry_frag.h"
#include "geometry_packed_vert.h"
#include "geometry_vert.h"

namespace dream::render::vk {

namespace {

// Vertex layout handed to the shaders: position (x, y, 1/w), texture coordinates, base colour and
// offset colour as floats. A packed native frame keeps the two ARGB words instead.
constexpr std::size_t kFloatsPerVertex = 3 + 2 + 4 + 4;
static_assert(sizeof(Vertex) == 28 && offsetof(Vertex, u) == 12 && offsetof(Vertex, base) == 20 &&
              offsetof(Vertex, offset) == 24);

using SubmissionClock = std::chrono::steady_clock;

void accumulate_ns(SubmissionClock::time_point& start, unsigned long long& total) {
    const auto now = SubmissionClock::now();
    total += std::chrono::duration_cast<std::chrono::nanoseconds>(now - start).count();
    start = now;
}

// ISP/TSP instruction word (Flycast's ISP_TSP union): the fields that decide pipeline state.
constexpr std::uint32_t isp_depth_mode(std::uint32_t isp) {
    return (isp >> 29) & 7u;
}
constexpr std::uint32_t isp_cull_mode(std::uint32_t isp) {
    return (isp >> 27) & 3u;
}
constexpr std::uint32_t isp_z_write_disable(std::uint32_t isp) {
    return (isp >> 26) & 1u;
}

// The hardware's eight depth comparisons, in its own order. The depth buffer holds a logarithm of
// 1/w, so "nearer" is a larger value and the senses are the reverse of the usual convention.
VkCompareOp depth_compare(std::uint32_t mode) {
    switch (mode) {
        case 0:
            return VK_COMPARE_OP_NEVER;
        case 1:
            return VK_COMPARE_OP_LESS;
        case 2:
            return VK_COMPARE_OP_EQUAL;
        case 3:
            return VK_COMPARE_OP_LESS_OR_EQUAL;
        case 4:
            return VK_COMPARE_OP_GREATER;
        case 5:
            return VK_COMPARE_OP_NOT_EQUAL;
        case 6:
            return VK_COMPARE_OP_GREATER_OR_EQUAL;
        default:
            return VK_COMPARE_OP_ALWAYS;
    }
}

// Culling is by signed area on the hardware, with two thresholds we cannot express directly. Modes
// 2 and 3 are the ordinary back-face and front-face cases; 0 and 1 disable it.
VkCullModeFlags cull_flags(std::uint32_t mode) {
    switch (mode) {
        case 2:
            return VK_CULL_MODE_FRONT_BIT;
        case 3:
            return VK_CULL_MODE_BACK_BIT;
        default:
            return VK_CULL_MODE_NONE;
    }
}

void unpack_colour(std::uint32_t argb, float* out) {
    out[0] = static_cast<float>((argb >> 16) & 0xFFu) / 255.0f;  // r
    out[1] = static_cast<float>((argb >> 8) & 0xFFu) / 255.0f;   // g
    out[2] = static_cast<float>(argb & 0xFFu) / 255.0f;          // b
    out[3] = static_cast<float>((argb >> 24) & 0xFFu) / 255.0f;  // a
}

VkShaderModule make_module(VkDevice device, const std::uint32_t* code, std::size_t bytes) {
    VkShaderModuleCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    ci.codeSize = bytes;
    ci.pCode = code;
    VkShaderModule m = VK_NULL_HANDLE;
    vkCreateShaderModule(device, &ci, nullptr, &m);
    return m;
}

struct PushConstants {
    float scale[2];
    float offset[2];
    std::int32_t mode;
    float alpha_ref;
    float texture_step;
    float palette_base;  // first palette entry for GPU-palette draws
    float clip[4];       // the user clip rectangle in guest pixels: x0, y0, x1, y1
    std::int32_t clip_mode;
    std::uint32_t clip_padding[3];
    float texture_uv_bounds[4];
    std::array<std::uint32_t, 8> sprite_skip;
    std::array<float, 4> sprite_tile;
};
static_assert(offsetof(PushConstants, texture_uv_bounds) == 64);
static_assert(offsetof(PushConstants, sprite_skip) == 80);
static_assert(offsetof(PushConstants, sprite_tile) == 112);
static_assert(sizeof(PushConstants) == 128);

// The fog uniform block, std140. Each table entry is the factor where its stretch of depth starts
// and where it ends; the end equals the next entry's start, and the shader interpolates between
// the two. Two entries share a vec4.
struct FogUniform {
    float table_colour[4];
    float vertex_colour[4];
    float clamp_min[4];
    float clamp_max[4];
    float params[4];  // x: density
    float table[64][4];
};

void unpack_rgba(std::uint32_t rgba, float* out) {
    for (int i = 0; i < 4; ++i) out[i] = static_cast<float>((rgba >> (8 * i)) & 0xFFu) / 255.0f;
}

FogUniform fog_uniform(const FogSettings& fog) {
    FogUniform u{};
    unpack_rgba(fog.table_colour, u.table_colour);
    unpack_rgba(fog.vertex_colour, u.vertex_colour);
    // FOG_CLAMP_MIN and MAX are ARGB, the order of the vertex colours.
    unpack_colour(fog.clamp_min, u.clamp_min);
    unpack_colour(fog.clamp_max, u.clamp_max);
    u.params[0] = fog.density;
    for (std::size_t i = 0; i < 128; ++i) {
        u.table[i / 2][(i & 1) * 2] = static_cast<float>(fog.factor[i]) / 255.0f;
        u.table[i / 2][(i & 1) * 2 + 1] = static_cast<float>(fog.delta[i]) / 255.0f;
    }
    return u;
}

// Parameter control word and TSP fields the fragment shader needs.
constexpr std::uint32_t pcw_texture(std::uint32_t p) {
    return (p >> 3) & 1u;
}
constexpr std::uint32_t pcw_offset(std::uint32_t p) {
    return (p >> 2) & 1u;
}
// The hardware's eight blend factors. Index 2 and 3 mean "the other colour", which is the
// destination colour for a source factor and the source colour for a destination factor; the rest
// are the same on both sides.
VkBlendFactor src_factor(std::uint32_t instr) {
    switch (instr) {
        case 0:
            return VK_BLEND_FACTOR_ZERO;
        case 1:
            return VK_BLEND_FACTOR_ONE;
        case 2:
            return VK_BLEND_FACTOR_DST_COLOR;
        case 3:
            return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
        case 4:
            return VK_BLEND_FACTOR_SRC_ALPHA;
        case 5:
            return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        case 6:
            return VK_BLEND_FACTOR_DST_ALPHA;
        default:
            return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
    }
}
VkBlendFactor dst_factor(std::uint32_t instr) {
    switch (instr) {
        case 0:
            return VK_BLEND_FACTOR_ZERO;
        case 1:
            return VK_BLEND_FACTOR_ONE;
        case 2:
            return VK_BLEND_FACTOR_SRC_COLOR;
        case 3:
            return VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
        case 4:
            return VK_BLEND_FACTOR_SRC_ALPHA;
        case 5:
            return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        case 6:
            return VK_BLEND_FACTOR_DST_ALPHA;
        default:
            return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
    }
}

}  // namespace

Renderer::~Renderer() {
    destroy();
}

bool Renderer::create(Context& ctx, VkRenderPass render_pass) {
    ctx_ = &ctx;
    render_pass_ = render_pass;
    const auto* timings = std::getenv("AW_U4_TIMINGS");
    timings_ = timings && std::strcmp(timings, "1") == 0;
    const auto* packed = std::getenv("AW_U4_VK_PACKED");
    packed_enabled_ = !packed || std::strcmp(packed, "0") != 0;
    vs_ = make_module(ctx.device(), geometry_vert, sizeof geometry_vert);
    fs_ = make_module(ctx.device(), geometry_frag, sizeof geometry_frag);
    if (!vs_ || !fs_) {
        error_ = "failed to create the geometry shader modules";
        return false;
    }

    // One combined image sampler: the polygon's texture.
    VkDescriptorSetLayoutBinding binding{};
    binding.binding = 0;
    binding.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    binding.descriptorCount = 1;
    binding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    VkDescriptorSetLayoutCreateInfo dslci{};
    dslci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    dslci.bindingCount = 1;
    dslci.pBindings = &binding;
    if (vkCreateDescriptorSetLayout(ctx.device(), &dslci, nullptr, &set_layout_) != VK_SUCCESS) {
        error_ = "vkCreateDescriptorSetLayout failed";
        return false;
    }
    if (!textures_.create(ctx, set_layout_)) {
        error_ = textures_.error();
        return false;
    }

    // Set 1: the fog uniform block and the 1024x1 GPU palette lookup texture, bound once per frame.
    const VkDescriptorSetLayoutBinding fog_bindings[2]{
        {0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
        {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
    };
    VkDescriptorSetLayoutCreateInfo fog_dslci{};
    fog_dslci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    fog_dslci.bindingCount = 2;
    fog_dslci.pBindings = fog_bindings;
    if (vkCreateDescriptorSetLayout(ctx.device(), &fog_dslci, nullptr, &fog_layout_) !=
        VK_SUCCESS) {
        error_ = "vkCreateDescriptorSetLayout (fog) failed";
        return false;
    }
    const VkDescriptorPoolSize pool_sizes[2]{
        {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, static_cast<std::uint32_t>(kFramesInFlight)},
        {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, static_cast<std::uint32_t>(kFramesInFlight)},
    };
    VkDescriptorPoolCreateInfo dpci{};
    dpci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    dpci.maxSets = static_cast<std::uint32_t>(kFramesInFlight);
    dpci.poolSizeCount = 2;
    dpci.pPoolSizes = pool_sizes;
    if (vkCreateDescriptorPool(ctx.device(), &dpci, nullptr, &fog_pool_) != VK_SUCCESS) {
        error_ = "vkCreateDescriptorPool (fog) failed";
        return false;
    }
    const FogUniform none = fog_uniform(FogSettings{});
    const VkDescriptorImageInfo pal_info = textures_.palette_descriptor_info();
    for (std::size_t i = 0; i < kFramesInFlight; ++i) {
        VkDescriptorSetAllocateInfo dsai{};
        dsai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        dsai.descriptorPool = fog_pool_;
        dsai.descriptorSetCount = 1;
        dsai.pSetLayouts = &fog_layout_;
        // Sized once here: the descriptor points at this buffer, so it must never be reallocated.
        if (vkAllocateDescriptorSets(ctx.device(), &dsai, &fog_sets_[i]) != VK_SUCCESS ||
            !fog_buffers_[i].ensure(ctx, sizeof(FogUniform), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT)) {
            error_ = "cannot set up the fog uniform buffer";
            return false;
        }
        fog_buffers_[i].write(&none, sizeof none);
        std::memcpy(last_fog_bytes_[i].data(), &none, sizeof none);
        have_fog_[i] = true;
        VkDescriptorBufferInfo dbi{fog_buffers_[i].handle(), 0, sizeof(FogUniform)};
        VkWriteDescriptorSet wds[2]{};
        wds[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        wds[0].dstSet = fog_sets_[i];
        wds[0].dstBinding = 0;
        wds[0].descriptorCount = 1;
        wds[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        wds[0].pBufferInfo = &dbi;
        wds[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        wds[1].dstSet = fog_sets_[i];
        wds[1].dstBinding = 1;
        wds[1].descriptorCount = 1;
        wds[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        wds[1].pImageInfo = &pal_info;
        vkUpdateDescriptorSets(ctx.device(), 2, wds, 0, nullptr);
    }

    VkPushConstantRange range{};
    range.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    range.size = sizeof(PushConstants);
    const VkDescriptorSetLayout set_layouts[] = {set_layout_, fog_layout_};
    VkPipelineLayoutCreateInfo plci{};
    plci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    plci.setLayoutCount = 2;
    plci.pSetLayouts = set_layouts;
    plci.pushConstantRangeCount = 1;
    plci.pPushConstantRanges = &range;
    if (vkCreatePipelineLayout(ctx.device(), &plci, nullptr, &layout_) != VK_SUCCESS) {
        error_ = "vkCreatePipelineLayout failed";
        return false;
    }
    return true;
}

bool Renderer::ensure_packed_shader() {
    if (packed_vs_)
        return true;
    VkFormatProperties props{};
    vkGetPhysicalDeviceFormatProperties(ctx_->physical_device(), VK_FORMAT_R32_UINT, &props);
    if (!(props.bufferFeatures & VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT))
        return false;
    packed_vs_ = make_module(ctx_->device(), geometry_packed_vert, sizeof geometry_packed_vert);
    return packed_vs_ != VK_NULL_HANDLE;
}

VkPipeline Renderer::pipeline_for(const PipelineKey& key) {
    if (auto it = pipelines_.find(key); it != pipelines_.end())
        return it->second;

    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = key.packed ? packed_vs_ : vs_;
    stages[0].pName = "main";
    stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = fs_;
    stages[1].pName = "main";

    VkVertexInputBindingDescription binding{};
    binding.binding = 0;
    binding.stride = key.packed ? sizeof(Vertex) : kFloatsPerVertex * sizeof(float);
    binding.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
    std::array<VkVertexInputAttributeDescription, 4> attributes{{
        {0, 0, VK_FORMAT_R32G32B32_SFLOAT, 0},
        {1, 0, VK_FORMAT_R32G32_SFLOAT, 3 * sizeof(float)},
        {2, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 5 * sizeof(float)},
        {3, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 9 * sizeof(float)},
    }};
    if (key.packed) {
        attributes[2] = {2, 0, VK_FORMAT_R32_UINT, offsetof(Vertex, base)};
        attributes[3] = {3, 0, VK_FORMAT_R32_UINT, offsetof(Vertex, offset)};
    }
    VkPipelineVertexInputStateCreateInfo vi{};
    vi.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    vi.vertexBindingDescriptionCount = 1;
    vi.pVertexBindingDescriptions = &binding;
    vi.vertexAttributeDescriptionCount = static_cast<std::uint32_t>(attributes.size());
    vi.pVertexAttributeDescriptions = attributes.data();

    VkPipelineInputAssemblyStateCreateInfo ia{};
    ia.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;

    VkPipelineViewportStateCreateInfo vp{};
    vp.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    vp.viewportCount = 1;
    vp.scissorCount = 1;

    VkPipelineRasterizationStateCreateInfo rs{};
    rs.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode = cull_flags(key.cull_mode);
    rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    rs.lineWidth = 1.0f;

    VkPipelineMultisampleStateCreateInfo ms{};
    ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

    VkPipelineDepthStencilStateCreateInfo ds{};
    ds.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    ds.depthTestEnable = VK_TRUE;
    ds.depthWriteEnable = key.depth_write ? VK_TRUE : VK_FALSE;
    ds.depthCompareOp = depth_compare(key.depth_mode);

    VkPipelineColorBlendAttachmentState blend{};
    blend.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                           VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    if (key.blend) {
        blend.blendEnable = VK_TRUE;
        blend.srcColorBlendFactor = src_factor(key.src_blend);
        blend.dstColorBlendFactor = dst_factor(key.dst_blend);
        blend.colorBlendOp = VK_BLEND_OP_ADD;
        blend.srcAlphaBlendFactor = blend.srcColorBlendFactor;
        blend.dstAlphaBlendFactor = blend.dstColorBlendFactor;
        blend.alphaBlendOp = VK_BLEND_OP_ADD;
    }
    VkPipelineColorBlendStateCreateInfo cb{};
    cb.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    cb.attachmentCount = 1;
    cb.pAttachments = &blend;

    const VkDynamicState dynamics[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dy{};
    dy.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dy.dynamicStateCount = 2;
    dy.pDynamicStates = dynamics;

    VkGraphicsPipelineCreateInfo gpci{};
    gpci.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    gpci.stageCount = 2;
    gpci.pStages = stages;
    gpci.pVertexInputState = &vi;
    gpci.pInputAssemblyState = &ia;
    gpci.pViewportState = &vp;
    gpci.pRasterizationState = &rs;
    gpci.pMultisampleState = &ms;
    gpci.pDepthStencilState = &ds;
    gpci.pColorBlendState = &cb;
    gpci.pDynamicState = &dy;
    gpci.layout = layout_;
    gpci.renderPass = render_pass_;

    VkPipeline pipeline = VK_NULL_HANDLE;
    if (vkCreateGraphicsPipelines(ctx_->device(), VK_NULL_HANDLE, 1, &gpci, nullptr, &pipeline) !=
        VK_SUCCESS) {
        if (!key.packed)
            error_ = "vkCreateGraphicsPipelines failed";
        return VK_NULL_HANDLE;
    }
    pipelines_.emplace(key, pipeline);
    pipelines = static_cast<std::uint32_t>(pipelines_.size());
    return pipeline;
}

void Renderer::set_memory(const std::uint8_t* vram, std::size_t vram_size,
                          const std::uint32_t* palette_ram, PaletteFormat palette_format) {
    textures_.set_memory(vram, vram_size, palette_ram, palette_format);
    frame_textures_.clear();
}

// Textures are decoded and uploaded before the render pass begins, because a copy cannot be
// recorded inside one. The descriptor sets are remembered for the draw that follows.
void Renderer::prepare(VkCommandBuffer upload, const Frame& frame) {
    auto start = timings_ ? SubmissionClock::now() : SubmissionClock::time_point{};
    prepared_native_ = frame.has_native();
    frame_slot_ = next_slot();
    textures_.begin_frame(frame_slot_);
    frame_textures_.clear();
    frame_sprites_.clear();
    sprite_fallbacks_.clear();
    fallback_set_ = textures_.fallback(upload);
    if (filter_sprites) {
        if (frame.has_native()) {
            // The sprite atlas needs random access to CPU positions and UVs.
            Frame cpu = frame;
            cpu.materialize_vertices();
            prepare_sprites(upload, cpu);
        } else {
            prepare_sprites(upload, frame);
        }
    }
    textures_.prepare_frame(
        upload, frame, [&](const Polygon& p) { return frame_sprites_.contains(p.first); },
        frame_textures_);
    if (timings_)
        accumulate_ns(start, submission_.texture_ns);
}

std::uint64_t Renderer::texture_hash(const Polygon& polygon) const noexcept {
    const auto it = frame_textures_.find(SpriteAtlas::key(polygon));
    return it == frame_textures_.end() || !it->second.set
               ? 0
               : textures_.content_hash(it->second, polygon.tcw);
}

bool Renderer::upload_vertices(const Frame& frame, bool packed) {
    const auto count = frame.vertex_count();
    const auto stride = packed ? sizeof(Vertex) : kFloatsPerVertex * sizeof(float);
    if (!count || count > std::numeric_limits<std::size_t>::max() / stride)
        return false;
    const auto bytes = count * stride;
    auto& vertex_buffer = vertices_[frame_slot_];
    if (!vertex_buffer.ensure(*ctx_, bytes, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT))
        return false;

    // The frontend retired this slot's fence before prepare(). Stream native strips and
    // the CPU background tail straight into coherent, persistently mapped storage. The
    // queue submission makes these stores visible without a flush or transfer command.
    if (packed) {
        frame.write_vertices({static_cast<Vertex*>(vertex_buffer.mapped()), count});
        return true;
    }
    const bool direct = frame.has_native();
    if (!direct)
        staging_.resize(count * kFloatsPerVertex);
    float* out = direct ? static_cast<float*>(vertex_buffer.mapped()) : staging_.data();
    const auto pack = [&](const Vertex& v) {
        out[0] = v.x;
        out[1] = v.y;
        out[2] = v.z;
        out[3] = v.u;
        out[4] = v.v;
        unpack_colour(v.base, out + 5);
        unpack_colour(v.offset, out + 9);
        out += kFloatsPerVertex;
    };
    if (direct) {
        frame.for_each_vertex(pack);
        return true;
    }
    for (const Vertex& v : frame.vertices) pack(v);
    for (const auto& [first, binding] : frame_sprites_) {
        if (first > count || count - first < 4)
            return false;
        for (unsigned corner = 0; corner < 4; ++corner) {
            const auto base = (first + corner) * kFloatsPerVertex;
            staging_[base + 3] = (corner & 2u) ? binding.region.u1 : binding.region.u0;
            staging_[base + 4] = (corner & 1u) ? binding.region.v1 : binding.region.v0;
        }
    }
    vertex_buffer.write(staging_.data(), bytes);
    return true;
}

Renderer::PipelineKey Renderer::DrawState::key(const Polygon& p, bool blended,
                                               bool compact) const noexcept {
    PipelineKey key{};
    key.depth_mode = isp_depth_mode(p.isp) & 7u;
    // Translucent surfaces test depth without hiding surfaces behind them.
    key.depth_write = (blended || isp_z_write_disable(p.isp)) ? 0u : 1u;
    key.cull_mode = isp_cull_mode(p.isp) & 3u;
    key.blend = blended && allow_blend ? 1u : 0u;
    key.src_blend = tsp_src_instr(p.tsp) & 7u;
    key.dst_blend = tsp_dst_instr(p.tsp) & 7u;
    key.packed = compact;
    return key;
}

void Renderer::draw(VkCommandBuffer cmd, const Frame& source, const FrameGeometry& geometry,
                    VkExtent2D target) {
    (void)target;
    DrawState state;
    if (prepare_draw(source, geometry, state))
        draw_run(cmd, source, geometry, state, items_);
}

bool Renderer::prepare_draw(const Frame& source, const FrameGeometry& geometry, DrawState& state) {
    drawn_polygons = 0;
    drawn_vertices = 0;
    textured_polygons = 0;
    blended_polygons = 0;
    punch_through_polygons = 0;
    items_.clear();
    if (!source.vertex_count())
        return true;

    auto start = timings_ ? SubmissionClock::now() : SubmissionClock::time_point{};
    state.trace_polygons = std::getenv("DREAM_POLY_TRACE") != nullptr;
    // Keep CPU-only consumers away from both the native prefix and write-combined memory.
    // Rebuild after textures_ready(), which may have edited the background vertices.
    if (source.has_native() &&
        (state.trace_polygons || geometry.integer_texture_step > 0.0f || !frame_sprites_.empty())) {
        state.cpu.emplace(source);
        state.cpu->materialize_vertices();
    }
    const Frame& frame = state.cpu ? *state.cpu : source;
    const bool direct = frame.has_native();
    if (prepared_native_ && !direct)
        ++submission_.fallback;

    const FogUniform fog = fog_uniform(geometry.fog);
    static_assert(sizeof(FogUniform) == 1104);
    if (!have_fog_[frame_slot_] ||
        std::memcmp(&fog, last_fog_bytes_[frame_slot_].data(), sizeof fog) != 0) {
        fog_buffers_[frame_slot_].write(&fog, sizeof fog);
        std::memcpy(last_fog_bytes_[frame_slot_].data(), &fog, sizeof fog);
        have_fog_[frame_slot_] = true;
    }
    if (timings_)
        accumulate_ns(start, submission_.setup_ns);

    // Opaque geometry only in this step. Punch-through and translucent lists need the alpha test
    // and the sorted pass, which are steps 4 and 5.
    // The hardware draws the lists in a fixed order and the game relies on it: opaque geometry
    // first, then punch-through (opaque with holes, so it can also write depth), then translucent
    // blended over the result.
    //
    // Translucent polygons are sorted back to front per strip. That is the fallback the hardware
    // does not need: a real PowerVR sorts per pixel, so two translucent surfaces that intersect
    // come out right and a per-strip sort cannot. Per-pixel sorting is a later refinement
    // (docs/runtime-render.md); a per-strip sort is what most Dreamcast rendering used for years
    // and is right for all but intersecting transparency.
    state.allow_blend = std::getenv("DREAM_NO_BLEND") == nullptr;
    // Resolve the entire frame before binding a vertex buffer. If any optional pipeline
    // fails, every strip (including earlier ones) uses the original 52-byte input layout.
    bool packed = direct && packed_enabled_ && ensure_packed_shader();
    items_.reserve(frame.polygon_count());
    const auto add_list = [&](ListType list, bool blended, bool alpha_test) {
        for (const Polygon& p : frame.lists[static_cast<unsigned>(list)]) {
            float nearest = direct ? p.native_depth : 0.0f;
            if (!direct) {
                for (std::uint32_t i = 0; i < p.count; ++i)
                    nearest = std::max(nearest, frame.vertices[p.first + i].z);
            }
            VkPipeline pipeline = VK_NULL_HANDLE;
            if (packed) {
                pipeline = pipeline_for(state.key(p, blended, true));
                packed = pipeline != VK_NULL_HANDLE;
            }
            items_.push_back({&p, nearest, blended, alpha_test, pipeline});
        }
    };
    add_list(ListType::Opaque, false, false);
    add_list(ListType::PunchThrough, false, true);
    const std::size_t translucent_start = items_.size();
    add_list(ListType::Translucent, true, false);
    // Back to front: the farthest surface has the smallest 1/w and must be drawn first.
    std::stable_sort(items_.begin() + static_cast<std::ptrdiff_t>(translucent_start), items_.end(),
                     [](const DrawItem& a, const DrawItem& b) { return a.depth < b.depth; });
    if (timings_)
        accumulate_ns(start, submission_.sort_ns);

    if (packed && !upload_vertices(frame, true))
        packed = false;
    if (direct && packed_enabled_ && !packed) {
        packed_enabled_ = false;
        ++submission_.packed_failures;
    }
    if (!packed && !upload_vertices(frame, false))
        return false;
    if (direct) {
        ++submission_.direct;
        submission_.packed += packed;
        submission_.vertices += frame.vertex_count();
    }
    state.packed = packed;
    if (timings_)
        accumulate_ns(start, submission_.upload_ns);

    // Reading the process environment for every strip dominates sprite-heavy frames.
    state.trace_draw = std::getenv("DREAM_DRAW_TRACE") != nullptr;
    if (state.trace_draw)
        std::fprintf(stderr, "draw: polys=%zu opaque=%zu punch=%zu translucent=%zu verts=%zu\n",
                     frame.polygon_count(), frame.lists[0].size(), frame.lists[1].size(),
                     frame.lists[2].size(), frame.vertex_count());
    if (timings_)
        ++submission_.frames;
    return true;
}

void Renderer::draw_run(VkCommandBuffer cmd, const Frame& source, const FrameGeometry& geometry,
                        const DrawState& state, std::span<const DrawItem> items) {
    if (items.empty())
        return;
    auto start = timings_ ? SubmissionClock::now() : SubmissionClock::time_point{};
    const Frame& frame = state.cpu ? *state.cpu : source;
    const bool trace_draw = state.trace_draw;
    // The guest draws to its own framebuffer size; the window may be any size, and the viewport
    // the caller set already stretches one to the other.
    PushConstants push{};
    push.scale[0] = 2.0f / geometry.width;
    push.scale[1] = 2.0f / geometry.height;
    push.offset[0] = -1.0f - 2.0f * geometry.left / geometry.width;
    push.offset[1] = -1.0f - 2.0f * geometry.top / geometry.height;

    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 1, 1,
                            &fog_sets_[frame_slot_], 0, nullptr);
    const VkDeviceSize zero = 0;
    VkBuffer buffer = vertices_[frame_slot_].handle();
    vkCmdBindVertexBuffers(cmd, 0, 1, &buffer, &zero);
    VkPipeline bound = VK_NULL_HANDLE;
    VkDescriptorSet bound_texture = VK_NULL_HANDLE;
    PushConstants last_push{};
    bool have_push = false;
    for (const DrawItem& item : items) {
        const Polygon& p = *item.poly;
        const auto sprite = frame_sprites_.find(p.first);
        VkPipeline pipeline =
            state.packed ? item.packed_pipeline : pipeline_for(state.key(p, item.blended, false));
        if (!pipeline) {
            if (trace_draw) {
                const auto key = state.key(p, item.blended, state.packed);
                std::fprintf(stderr,
                             "draw: no pipeline depth=%u write=%u cull=%u blend=%u src=%u dst=%u\n",
                             key.depth_mode, key.depth_write, key.cull_mode, key.blend,
                             key.src_blend, key.dst_blend);
            }
            continue;
        }
        if (pipeline != bound) {
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
            bound = pipeline;
        }
        // A polygon whose texture could not be decoded draws untextured rather than not at all:
        // a flat shape in the right place says more during bring-up than a hole.
        VkDescriptorSet set = VK_NULL_HANDLE;
        push.sprite_tile = {};
        push.palette_base = 0.0f;
        std::int32_t palette_mode = 0;
        if (sprite != frame_sprites_.end()) {
            set = sprite->second.set;
        } else if (pcw_texture(p.pcw)) {
            const auto it = frame_textures_.find(SpriteAtlas::key(p));
            if (it != frame_textures_.end()) {
                set = textures_.find_descriptor(it->second, p.tsp);
                push.sprite_tile = it->second.tile;
                if (it->second.gpu_palette) {
                    const auto fmt = static_cast<PixelFormat>((p.tcw >> 27) & 7u);
                    push.palette_base = static_cast<float>(palette_base_from_tcw(p.tcw, fmt));
                    palette_mode = tsp_filter_mode(p.tsp) ? 2 : 1;
                }
            } else if (trace_draw)
                std::fprintf(stderr, "draw: no set for tcw=%08x tsp=%08x list-type=%u\n", p.tcw,
                             p.tsp, static_cast<unsigned>(p.pcw >> 24 & 7));
        }
        push.mode = 0;
        push.texture_step = set && !p.sprite_group ? geometry.integer_texture_step : 0.0f;
        if (push.texture_step > 0.0f) {
            const auto* vertices = frame.vertices.data() + p.first;
            auto& bounds = push.texture_uv_bounds;
            bounds[0] = bounds[2] = vertices[0].u;
            bounds[1] = bounds[3] = vertices[0].v;
            for (std::uint32_t i = 1; i < p.count; ++i) {
                bounds[0] = std::min(bounds[0], vertices[i].u);
                bounds[1] = std::min(bounds[1], vertices[i].v);
                bounds[2] = std::max(bounds[2], vertices[i].u);
                bounds[3] = std::max(bounds[3], vertices[i].v);
            }
        }
        if (set) {
            push.mode = static_cast<std::int32_t>(tsp_shading_instruction(p.tsp)) | 4;
            if (sprite != frame_sprites_.end()) {
                if (textures_.scaled_sprites_are_premultiplied())
                    push.mode |= 1024;
                const auto& binding = sprite->second;
                if (std::ranges::any_of(binding.region.skip_texels,
                                        [](auto bits) { return bits != 0; })) {
                    push.mode |= 2048;
                    push.texture_uv_bounds[0] = binding.region.u0;
                    push.texture_uv_bounds[1] = binding.region.v0;
                    push.texture_uv_bounds[2] = binding.region.u1;
                    push.texture_uv_bounds[3] = binding.region.v1;
                    push.sprite_skip = binding.region.skip_texels;
                }
            }
            if (push.sprite_tile[3] > 0.0f && !tsp_filter_mode(p.tsp))
                push.mode |= 4096;
            push.mode |= palette_mode << 13;
            if (tsp_ignore_texture_alpha(p.tsp))
                push.mode |= 8;
            ++textured_polygons;
        } else {
            set = fallback_set_;
        }
        if (set && set != bound_texture) {
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 1, &set, 0,
                                    nullptr);
            bound_texture = set;
        }
        if (state.trace_polygons) {
            float x0 = 1e9f, x1 = -1e9f, y0 = 1e9f, y1 = -1e9f;
            for (std::uint32_t i = 0; i < p.count; ++i) {
                const Vertex& q = frame.vertices[p.first + i];
                x0 = std::min(x0, q.x);
                x1 = std::max(x1, q.x);
                y0 = std::min(y0, q.y);
                y1 = std::max(y1, q.y);
            }
            std::fprintf(
                stderr,
                "poly tcw=%08x tsp=%08x pcw=%08x x=[%g,%g] y=[%g,%g] n=%u z=%g wz=[%g,%g,%g,%g]\n",
                p.tcw, p.tsp, p.pcw, x0, x1, y0, y1, p.count, item.depth,
                p.count > 0 ? frame.vertices[p.first].z : 0.0f,
                p.count > 1 ? frame.vertices[p.first + 1].z : 0.0f,
                p.count > 2 ? frame.vertices[p.first + 2].z : 0.0f,
                p.count > 3 ? frame.vertices[p.first + 3].z : 0.0f);
        }
        if (pcw_offset(p.pcw))
            push.mode |= 16;
        if (item.alpha_test) {
            push.mode |= 32;
            ++punch_through_polygons;
        }
        if (tsp_use_alpha(p.tsp))
            push.mode |= 64;
        push.mode |= static_cast<std::int32_t>(tsp_fog_control(p.tsp) << 7);
        if (tsp_colour_clamp(p.tsp))
            push.mode |= 512;
        if (item.blended)
            ++blended_polygons;
        push.alpha_ref = geometry.alpha_ref;
        push.clip_mode = static_cast<std::int32_t>(p.tile_clip);
        push.clip[0] = p.clip_x0;
        push.clip[1] = p.clip_y0;
        push.clip[2] = p.clip_x1;
        push.clip[3] = p.clip_y1;
        if (!have_push || std::memcmp(&push, &last_push, sizeof push) != 0) {
            vkCmdPushConstants(cmd, layout_,
                               VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                               sizeof push, &push);
            last_push = push;
            have_push = true;
        }
        vkCmdDraw(cmd, p.count, 1, p.first, 0);
        ++drawn_polygons;
        drawn_vertices += p.count;
    }
    if (timings_)
        accumulate_ns(start, submission_.submit_ns);
}

void Renderer::destroy() {
    if (!ctx_ || !ctx_->device())
        return;
    if (submission_.direct || submission_.fallback)
        std::fprintf(stderr,
                     "AW_U4_VK direct=%llu vertices=%llu fallback=%llu packed=%llu "
                     "expanded=%llu packed_failures=%llu\n",
                     submission_.direct, submission_.vertices, submission_.fallback,
                     submission_.packed, submission_.direct - submission_.packed,
                     submission_.packed_failures);
    if (timings_ && submission_.frames)
        std::fprintf(stderr,
                     "AW_U4_VK_TIME frames=%llu texture_ns=%llu upload_ns=%llu setup_ns=%llu "
                     "sort_ns=%llu submit_ns=%llu\n",
                     submission_.frames, submission_.texture_ns, submission_.upload_ns,
                     submission_.setup_ns, submission_.sort_ns, submission_.submit_ns);
    submission_ = {};
    vkDeviceWaitIdle(ctx_->device());
    for (auto& [key, pipeline] : pipelines_) vkDestroyPipeline(ctx_->device(), pipeline, nullptr);
    pipelines_.clear();
    textures_.destroy();
    if (set_layout_) {
        vkDestroyDescriptorSetLayout(ctx_->device(), set_layout_, nullptr);
        set_layout_ = VK_NULL_HANDLE;
    }
    for (auto& vb : vertices_) vb.destroy();
    for (auto& fb : fog_buffers_) fb.destroy();
    if (fog_pool_) {
        vkDestroyDescriptorPool(ctx_->device(), fog_pool_, nullptr);  // frees fog_sets_
        fog_pool_ = VK_NULL_HANDLE;
        fog_sets_.fill(VK_NULL_HANDLE);
    }
    if (fog_layout_) {
        vkDestroyDescriptorSetLayout(ctx_->device(), fog_layout_, nullptr);
        fog_layout_ = VK_NULL_HANDLE;
    }
    if (layout_) {
        vkDestroyPipelineLayout(ctx_->device(), layout_, nullptr);
        layout_ = VK_NULL_HANDLE;
    }
    if (vs_) {
        vkDestroyShaderModule(ctx_->device(), vs_, nullptr);
        vs_ = VK_NULL_HANDLE;
    }
    if (packed_vs_) {
        vkDestroyShaderModule(ctx_->device(), packed_vs_, nullptr);
        packed_vs_ = VK_NULL_HANDLE;
    }
    if (fs_) {
        vkDestroyShaderModule(ctx_->device(), fs_, nullptr);
        fs_ = VK_NULL_HANDLE;
    }
    ctx_ = nullptr;
    have_fog_.fill(false);
    frame_slot_ = kFramesInFlight - 1;
}

}  // namespace dream::render::vk
