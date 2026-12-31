#include "dream/render/vk/composite.h"

#include <cstddef>

#include "blit_frag.h"
#include "composite_vert.h"
#include "copy_depth_frag.h"
#include "restore_frag.h"

namespace dream::render::vk {
namespace {

VkShaderModule make_module(VkDevice device, const std::uint32_t* code, std::size_t bytes) {
    VkShaderModuleCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    ci.codeSize = bytes;
    ci.pCode = code;
    VkShaderModule module = VK_NULL_HANDLE;
    vkCreateShaderModule(device, &ci, nullptr, &module);
    return module;
}

VkSampler make_sampler(VkDevice device, VkFilter filter) {
    VkSamplerCreateInfo sci{};
    sci.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    sci.magFilter = filter;
    sci.minFilter = filter;
    sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    sci.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sci.addressModeV = sci.addressModeU;
    sci.addressModeW = sci.addressModeU;
    sci.maxLod = VK_LOD_CLAMP_NONE;
    VkSampler sampler = VK_NULL_HANDLE;
    vkCreateSampler(device, &sci, nullptr, &sampler);
    return sampler;
}

VkPipeline make_pipeline(VkDevice device, VkRenderPass pass, VkPipelineLayout layout,
                         VkShaderModule vs, VkShaderModule fs, bool colour, bool depth) {
    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vs;
    stages[0].pName = "main";
    stages[1] = stages[0];
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = fs;

    VkPipelineVertexInputStateCreateInfo vi{};
    vi.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    VkPipelineInputAssemblyStateCreateInfo ia{};
    ia.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo vp{};
    vp.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    vp.viewportCount = 1;
    vp.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo rs{};
    rs.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode = VK_CULL_MODE_NONE;
    rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms{};
    ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineDepthStencilStateCreateInfo ds{};
    ds.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    ds.depthTestEnable = depth ? VK_TRUE : VK_FALSE;
    ds.depthWriteEnable = depth ? VK_TRUE : VK_FALSE;
    ds.depthCompareOp = VK_COMPARE_OP_ALWAYS;
    VkPipelineColorBlendAttachmentState blend{};
    blend.colorWriteMask = colour ? (VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                     VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT)
                                  : 0;
    VkPipelineColorBlendStateCreateInfo cb{};
    cb.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    cb.attachmentCount = colour ? 1u : 0u;
    cb.pAttachments = colour ? &blend : nullptr;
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
    gpci.layout = layout;
    gpci.renderPass = pass;
    VkPipeline pipeline = VK_NULL_HANDLE;
    vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &gpci, nullptr, &pipeline);
    return pipeline;
}

}  // namespace

Composite::~Composite() {
    destroy();
}

bool Composite::create(Context& ctx, VkFormat depth_format) {
    destroy();
    ctx_ = &ctx;
    VkDevice dev = ctx.device();

    linear_ = make_sampler(dev, VK_FILTER_LINEAR);
    nearest_ = make_sampler(dev, VK_FILTER_NEAREST);
    if (!linear_ || !nearest_) {
        error_ = "could not create the Original Plus composite samplers";
        return false;
    }

    VkDescriptorSetLayoutBinding blit_binding{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1,
                                              VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo blit_dsl{};
    blit_dsl.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    blit_dsl.bindingCount = 1;
    blit_dsl.pBindings = &blit_binding;
    if (vkCreateDescriptorSetLayout(dev, &blit_dsl, nullptr, &blit_layout_) != VK_SUCCESS) {
        error_ = "vkCreateDescriptorSetLayout failed for the Original Plus blit";
        return false;
    }
    const VkDescriptorSetLayoutBinding restore_bindings[3]{
        {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
        {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
        {2, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
    };
    VkDescriptorSetLayoutCreateInfo restore_dsl{};
    restore_dsl.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    restore_dsl.bindingCount = 3;
    restore_dsl.pBindings = restore_bindings;
    if (vkCreateDescriptorSetLayout(dev, &restore_dsl, nullptr, &restore_layout_) != VK_SUCCESS) {
        error_ = "vkCreateDescriptorSetLayout failed for the Original Plus overlay restore";
        return false;
    }

    VkDescriptorPoolSize pool_size{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                                   static_cast<std::uint32_t>(5 * kSlots)};
    VkDescriptorPoolCreateInfo dpci{};
    dpci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    dpci.maxSets = static_cast<std::uint32_t>(3 * kSlots);
    dpci.poolSizeCount = 1;
    dpci.pPoolSizes = &pool_size;
    if (vkCreateDescriptorPool(dev, &dpci, nullptr, &pool_) != VK_SUCCESS) {
        error_ = "vkCreateDescriptorPool failed for the Original Plus composite";
        return false;
    }
    for (std::size_t slot = 0; slot < kSlots; ++slot) {
        VkDescriptorSetAllocateInfo blit_alloc{};
        blit_alloc.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        blit_alloc.descriptorPool = pool_;
        blit_alloc.descriptorSetCount = 1;
        blit_alloc.pSetLayouts = &blit_layout_;
        if (vkAllocateDescriptorSets(dev, &blit_alloc, &blit_sets_[slot]) != VK_SUCCESS ||
            vkAllocateDescriptorSets(dev, &blit_alloc, &depth_sets_[slot]) != VK_SUCCESS) {
            error_ = "vkAllocateDescriptorSets failed for the Original Plus composite";
            return false;
        }
        VkDescriptorSetAllocateInfo restore_alloc = blit_alloc;
        restore_alloc.pSetLayouts = &restore_layout_;
        if (vkAllocateDescriptorSets(dev, &restore_alloc, &restore_sets_[slot]) != VK_SUCCESS) {
            error_ = "vkAllocateDescriptorSets failed for the Original Plus overlay restore";
            return false;
        }
    }

    VkPipelineLayoutCreateInfo blit_pl{};
    blit_pl.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    blit_pl.setLayoutCount = 1;
    blit_pl.pSetLayouts = &blit_layout_;
    if (vkCreatePipelineLayout(dev, &blit_pl, nullptr, &blit_pipeline_layout_) != VK_SUCCESS) {
        error_ = "vkCreatePipelineLayout failed for the Original Plus blit";
        return false;
    }
    VkPipelineLayoutCreateInfo restore_pl = blit_pl;
    restore_pl.pSetLayouts = &restore_layout_;
    if (vkCreatePipelineLayout(dev, &restore_pl, nullptr, &restore_pipeline_layout_) !=
        VK_SUCCESS) {
        error_ = "vkCreatePipelineLayout failed for the Original Plus overlay restore";
        return false;
    }

    vs_ = make_module(dev, composite_vert, sizeof composite_vert);
    blit_fs_ = make_module(dev, blit_frag, sizeof blit_frag);
    restore_fs_ = make_module(dev, restore_frag, sizeof restore_frag);
    depth_fs_ = make_module(dev, copy_depth_frag, sizeof copy_depth_frag);
    if (!vs_ || !blit_fs_ || !restore_fs_ || !depth_fs_) {
        error_ = "the Original Plus composite shaders would not load";
        return false;
    }

    VkAttachmentDescription colour{};
    colour.format = VK_FORMAT_R8G8B8A8_UNORM;
    colour.samples = VK_SAMPLE_COUNT_1_BIT;
    colour.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    colour.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    colour.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    colour.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    colour.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    colour.finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    const VkAttachmentReference colour_ref{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription colour_sub{};
    colour_sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    colour_sub.colorAttachmentCount = 1;
    colour_sub.pColorAttachments = &colour_ref;
    VkSubpassDependency colour_deps[2]{};
    colour_deps[0].srcSubpass = VK_SUBPASS_EXTERNAL;
    colour_deps[0].dstSubpass = 0;
    colour_deps[0].srcStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
                                  VK_PIPELINE_STAGE_TRANSFER_BIT |
                                  VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    colour_deps[0].srcAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT |
                                   VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    colour_deps[0].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    colour_deps[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    colour_deps[1].srcSubpass = 0;
    colour_deps[1].dstSubpass = VK_SUBPASS_EXTERNAL;
    colour_deps[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    colour_deps[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    colour_deps[1].dstStageMask =
        VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
    colour_deps[1].dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT;
    VkRenderPassCreateInfo colour_rp{};
    colour_rp.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    colour_rp.attachmentCount = 1;
    colour_rp.pAttachments = &colour;
    colour_rp.subpassCount = 1;
    colour_rp.pSubpasses = &colour_sub;
    colour_rp.dependencyCount = 2;
    colour_rp.pDependencies = colour_deps;
    if (vkCreateRenderPass(dev, &colour_rp, nullptr, &colour_pass_) != VK_SUCCESS) {
        error_ = "vkCreateRenderPass failed for the Original Plus colour composite";
        return false;
    }

    VkAttachmentDescription depth{};
    depth.format = depth_format;
    depth.samples = VK_SAMPLE_COUNT_1_BIT;
    depth.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    depth.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    depth.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    depth.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    depth.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    depth.finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    const VkAttachmentReference depth_ref{0, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
    VkSubpassDescription depth_sub{};
    depth_sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    depth_sub.pDepthStencilAttachment = &depth_ref;
    VkSubpassDependency depth_deps[2]{};
    depth_deps[0].srcSubpass = VK_SUBPASS_EXTERNAL;
    depth_deps[0].dstSubpass = 0;
    depth_deps[0].srcStageMask =
        VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    depth_deps[0].srcAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    depth_deps[0].dstStageMask =
        VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    depth_deps[0].dstAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    depth_deps[1].srcSubpass = 0;
    depth_deps[1].dstSubpass = VK_SUBPASS_EXTERNAL;
    depth_deps[1].srcStageMask =
        VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    depth_deps[1].srcAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    depth_deps[1].dstStageMask =
        VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    depth_deps[1].dstAccessMask =
        VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    VkRenderPassCreateInfo depth_rp{};
    depth_rp.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    depth_rp.attachmentCount = 1;
    depth_rp.pAttachments = &depth;
    depth_rp.subpassCount = 1;
    depth_rp.pSubpasses = &depth_sub;
    depth_rp.dependencyCount = 2;
    depth_rp.pDependencies = depth_deps;
    if (vkCreateRenderPass(dev, &depth_rp, nullptr, &depth_pass_) != VK_SUCCESS) {
        error_ = "vkCreateRenderPass failed for the Original Plus depth composite";
        return false;
    }

    blit_pipeline_ =
        make_pipeline(dev, colour_pass_, blit_pipeline_layout_, vs_, blit_fs_, true, false);
    restore_pipeline_ =
        make_pipeline(dev, colour_pass_, restore_pipeline_layout_, vs_, restore_fs_, true, false);
    depth_pipeline_ =
        make_pipeline(dev, depth_pass_, blit_pipeline_layout_, vs_, depth_fs_, false, true);
    if (!blit_pipeline_ || !restore_pipeline_ || !depth_pipeline_) {
        error_ = "vkCreateGraphicsPipelines failed for the Original Plus composite";
        return false;
    }
    return true;
}

void Composite::destroy() {
    if (ctx_ && ctx_->device()) {
        VkDevice dev = ctx_->device();
        if (blit_pipeline_)
            vkDestroyPipeline(dev, blit_pipeline_, nullptr);
        if (restore_pipeline_)
            vkDestroyPipeline(dev, restore_pipeline_, nullptr);
        if (depth_pipeline_)
            vkDestroyPipeline(dev, depth_pipeline_, nullptr);
        if (colour_pass_)
            vkDestroyRenderPass(dev, colour_pass_, nullptr);
        if (depth_pass_)
            vkDestroyRenderPass(dev, depth_pass_, nullptr);
        if (vs_)
            vkDestroyShaderModule(dev, vs_, nullptr);
        if (blit_fs_)
            vkDestroyShaderModule(dev, blit_fs_, nullptr);
        if (restore_fs_)
            vkDestroyShaderModule(dev, restore_fs_, nullptr);
        if (depth_fs_)
            vkDestroyShaderModule(dev, depth_fs_, nullptr);
        if (blit_pipeline_layout_)
            vkDestroyPipelineLayout(dev, blit_pipeline_layout_, nullptr);
        if (restore_pipeline_layout_)
            vkDestroyPipelineLayout(dev, restore_pipeline_layout_, nullptr);
        if (pool_)
            vkDestroyDescriptorPool(dev, pool_, nullptr);
        if (blit_layout_)
            vkDestroyDescriptorSetLayout(dev, blit_layout_, nullptr);
        if (restore_layout_)
            vkDestroyDescriptorSetLayout(dev, restore_layout_, nullptr);
        if (linear_)
            vkDestroySampler(dev, linear_, nullptr);
        if (nearest_)
            vkDestroySampler(dev, nearest_, nullptr);
    }
    blit_pipeline_ = restore_pipeline_ = depth_pipeline_ = VK_NULL_HANDLE;
    colour_pass_ = depth_pass_ = VK_NULL_HANDLE;
    vs_ = blit_fs_ = restore_fs_ = depth_fs_ = VK_NULL_HANDLE;
    blit_pipeline_layout_ = restore_pipeline_layout_ = VK_NULL_HANDLE;
    pool_ = VK_NULL_HANDLE;
    blit_sets_.fill(VK_NULL_HANDLE);
    depth_sets_.fill(VK_NULL_HANDLE);
    restore_sets_.fill(VK_NULL_HANDLE);
    blit_layout_ = restore_layout_ = VK_NULL_HANDLE;
    linear_ = nearest_ = VK_NULL_HANDLE;
    ctx_ = nullptr;
}

void Composite::write_image(VkDescriptorSet set, std::uint32_t binding, VkSampler sampler,
                            VkImageView view, VkImageLayout layout) {
    VkDescriptorImageInfo image{sampler, view, layout};
    VkWriteDescriptorSet write{};
    write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    write.dstSet = set;
    write.dstBinding = binding;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    write.pImageInfo = &image;
    vkUpdateDescriptorSets(ctx_->device(), 1, &write, 0, nullptr);
}

void Composite::draw_fullscreen(VkCommandBuffer cmd, VkPipeline pipeline, VkPipelineLayout layout,
                                VkDescriptorSet set, VkRenderPass pass, VkFramebuffer framebuffer,
                                VkExtent2D extent) {
    VkRenderPassBeginInfo rpbi{};
    rpbi.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    rpbi.renderPass = pass;
    rpbi.framebuffer = framebuffer;
    rpbi.renderArea.extent = extent;
    vkCmdBeginRenderPass(cmd, &rpbi, VK_SUBPASS_CONTENTS_INLINE);
    const VkViewport viewport{
        0.0f, 0.0f, static_cast<float>(extent.width), static_cast<float>(extent.height),
        0.0f, 1.0f};
    const VkRect2D scissor{{0, 0}, extent};
    vkCmdSetViewport(cmd, 0, 1, &viewport);
    vkCmdSetScissor(cmd, 0, 1, &scissor);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &set, 0, nullptr);
    vkCmdDraw(cmd, 3, 1, 0, 0);
    vkCmdEndRenderPass(cmd);
}

void Composite::bind_sources(std::size_t slot, VkImageView native, VkImageView depth,
                             VkImageView before, VkImageView output) {
    write_image(blit_sets_[slot], 0, linear_, native, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    write_image(depth_sets_[slot], 0, nearest_, depth,
                VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL);
    write_image(restore_sets_[slot], 0, linear_, before, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    write_image(restore_sets_[slot], 1, linear_, native, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    write_image(restore_sets_[slot], 2, nearest_, output, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
}

void Composite::blit(VkCommandBuffer cmd, std::size_t slot, VkFramebuffer destination,
                     VkExtent2D extent) {
    draw_fullscreen(cmd, blit_pipeline_, blit_pipeline_layout_, blit_sets_[slot], colour_pass_,
                    destination, extent);
}

void Composite::copy_depth(VkCommandBuffer cmd, std::size_t slot, VkFramebuffer destination,
                           VkExtent2D extent) {
    draw_fullscreen(cmd, depth_pipeline_, blit_pipeline_layout_, depth_sets_[slot], depth_pass_,
                    destination, extent);
}

void Composite::restore(VkCommandBuffer cmd, std::size_t slot, VkFramebuffer destination,
                        VkExtent2D extent) {
    draw_fullscreen(cmd, restore_pipeline_, restore_pipeline_layout_, restore_sets_[slot],
                    colour_pass_, destination, extent);
}

}  // namespace dream::render::vk
