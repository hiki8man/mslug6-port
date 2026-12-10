// See present.h.
#include "dream/render/vk/present.h"

#include <algorithm>
#include <cstdio>

#include "dream/render/overlay.h"
#include "dream/render/presentation.h"

#include "present_frag.h"
#include "present_vert.h"
#include "scale_hq_2x_frag.h"

namespace dream::render::vk {

namespace {

constexpr std::size_t kMaxCounterCharacters = 18;
constexpr auto kMaxCounterPixels = kMaxCounterCharacters * kCellWidth * kGlyphHeight;
constexpr VkFormat kFrameFormat = VK_FORMAT_R8G8B8A8_UNORM;

struct PushConstants {
    float texel[2];
    float taps[2];
    float counter_grid[2];
    std::uint32_t nearest;
    std::uint32_t counter_width;
    // One bit per text pixel, tightly packed in row order. No texture upload is needed.
    std::uint32_t counter_mask[(kMaxCounterPixels + 31) / 32];
};
static_assert(sizeof(PushConstants) == 128);  // Vulkan's guaranteed push-constant size

VkShaderModule make_module(VkDevice device, const std::uint32_t* code, std::size_t bytes) {
    VkShaderModuleCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    ci.codeSize = bytes;
    ci.pCode = code;
    VkShaderModule m = VK_NULL_HANDLE;
    vkCreateShaderModule(device, &ci, nullptr, &m);
    return m;
}

}  // namespace

Presenter::~Presenter() {
    destroy();
}

bool Presenter::create(Context& ctx, VkRenderPass render_pass) {
    ctx_ = &ctx;
    VkDevice dev = ctx.device();

    VkDescriptorSetLayoutBinding binding{};
    binding.binding = 0;
    binding.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    binding.descriptorCount = 1;
    binding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    VkDescriptorSetLayoutCreateInfo dslci{};
    dslci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    dslci.bindingCount = 1;
    dslci.pBindings = &binding;
    if (vkCreateDescriptorSetLayout(dev, &dslci, nullptr, &set_layout_) != VK_SUCCESS) {
        error_ = "vkCreateDescriptorSetLayout failed for the presenter";
        return false;
    }
    VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 2 + kMaxExternalViews};
    VkDescriptorPoolCreateInfo dpci{};
    dpci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    dpci.maxSets = size.descriptorCount;
    dpci.poolSizeCount = 1;
    dpci.pPoolSizes = &size;
    if (vkCreateDescriptorPool(dev, &dpci, nullptr, &pool_) != VK_SUCCESS) {
        error_ = "vkCreateDescriptorPool failed for the presenter";
        return false;
    }
    VkDescriptorSetAllocateInfo dsai{};
    dsai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    dsai.descriptorPool = pool_;
    dsai.descriptorSetCount = 1;
    dsai.pSetLayouts = &set_layout_;
    if (vkAllocateDescriptorSets(dev, &dsai, &set_) != VK_SUCCESS) {
        error_ = "vkAllocateDescriptorSets failed for the presenter";
        return false;
    }

    VkSamplerCreateInfo sci{};
    sci.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    sci.magFilter = VK_FILTER_LINEAR;
    sci.minFilter = sci.magFilter;
    sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    sci.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sci.addressModeV = sci.addressModeU;
    sci.addressModeW = sci.addressModeU;
    sci.maxLod = VK_LOD_CLAMP_NONE;
    if (vkCreateSampler(dev, &sci, nullptr, &sampler_) != VK_SUCCESS) {
        error_ = "vkCreateSampler failed for the presenter";
        return false;
    }

    VkPushConstantRange range{VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(PushConstants)};
    VkPipelineLayoutCreateInfo plci{};
    plci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    plci.setLayoutCount = 1;
    plci.pSetLayouts = &set_layout_;
    plci.pushConstantRangeCount = 1;
    plci.pPushConstantRanges = &range;
    if (vkCreatePipelineLayout(dev, &plci, nullptr, &layout_) != VK_SUCCESS) {
        error_ = "vkCreatePipelineLayout failed for the presenter";
        return false;
    }

    vs_ = make_module(dev, present_vert, sizeof present_vert);
    fs_ = make_module(dev, present_frag, sizeof present_frag);
    if (!vs_ || !fs_) {
        error_ = "the presentation shaders would not load";
        return false;
    }
    pipeline_ = make_pipeline(render_pass, fs_);
    if (!pipeline_) {
        error_ = "vkCreateGraphicsPipelines failed for the presenter";
        return false;
    }
    return true;
}

VkPipeline Presenter::make_pipeline(VkRenderPass render_pass, VkShaderModule fragment) const {
    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vs_;
    stages[0].pName = "main";
    stages[1] = stages[0];
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = fragment;

    // No vertex buffer: the triangle's corners come from gl_VertexIndex.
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
    // The finished frame owns every pixel it covers: no depth test, no blending.
    VkPipelineDepthStencilStateCreateInfo ds{};
    ds.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    VkPipelineColorBlendAttachmentState blend{};
    blend.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                           VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    VkPipelineColorBlendStateCreateInfo cb{};
    cb.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    cb.attachmentCount = 1;
    cb.pAttachments = &blend;
    const VkDynamicState dynamic[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dy{};
    dy.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dy.dynamicStateCount = 2;
    dy.pDynamicStates = dynamic;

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
    gpci.renderPass = render_pass;
    VkPipeline pipeline = VK_NULL_HANDLE;
    vkCreateGraphicsPipelines(ctx_->device(), VK_NULL_HANDLE, 1, &gpci, nullptr, &pipeline);
    return pipeline;
}

void Presenter::destroy_image() {
    if (!ctx_ || !ctx_->device())
        return;
    VkDevice dev = ctx_->device();
    if (view_)
        vkDestroyImageView(dev, view_, nullptr);
    if (image_)
        vkDestroyImage(dev, image_, nullptr);
    if (memory_)
        vkFreeMemory(dev, memory_, nullptr);
    view_ = VK_NULL_HANDLE;
    image_ = VK_NULL_HANDLE;
    memory_ = VK_NULL_HANDLE;
    width_ = height_ = 0;
    uploaded_ = false;
}

void Presenter::destroy() {
    if (ctx_ && ctx_->device()) {
        VkDevice dev = ctx_->device();
        destroy_filter();
        destroy_image();
        if (pipeline_)
            vkDestroyPipeline(dev, pipeline_, nullptr);
        if (layout_)
            vkDestroyPipelineLayout(dev, layout_, nullptr);
        if (vs_)
            vkDestroyShaderModule(dev, vs_, nullptr);
        if (fs_)
            vkDestroyShaderModule(dev, fs_, nullptr);
        if (sampler_)
            vkDestroySampler(dev, sampler_, nullptr);
        if (pool_)
            vkDestroyDescriptorPool(dev, pool_, nullptr);
        if (set_layout_)
            vkDestroyDescriptorSetLayout(dev, set_layout_, nullptr);
    }
    pipeline_ = VK_NULL_HANDLE;
    layout_ = VK_NULL_HANDLE;
    vs_ = fs_ = VK_NULL_HANDLE;
    sampler_ = VK_NULL_HANDLE;
    pool_ = VK_NULL_HANDLE;
    set_ = VK_NULL_HANDLE;
    external_images_ = {};
    ext_set_ = VK_NULL_HANDLE;
    ext_width_ = ext_height_ = 0;
    set_layout_ = VK_NULL_HANDLE;
    staging_.destroy();
    ctx_ = nullptr;
}

bool Presenter::ensure_image(std::uint32_t width, std::uint32_t height) {
    if (image_ && width == width_ && height == height_)
        return true;
    destroy_image();
    VkDevice dev = ctx_->device();

    VkImageCreateInfo ici{};
    ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = kFrameFormat;
    ici.extent = {width, height, 1};
    ici.mipLevels = 1;
    ici.arrayLayers = 1;
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.tiling = VK_IMAGE_TILING_OPTIMAL;
    ici.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (vkCreateImage(dev, &ici, nullptr, &image_) != VK_SUCCESS) {
        error_ = "vkCreateImage failed for the presenter";
        return false;
    }
    VkMemoryRequirements req{};
    vkGetImageMemoryRequirements(dev, image_, &req);
    const std::uint32_t type = find_memory_type(ctx_->physical_device(), req.memoryTypeBits,
                                                VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (type == UINT32_MAX) {
        error_ = "no device-local memory for the presenter's image";
        return false;
    }
    VkMemoryAllocateInfo mai{};
    mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.allocationSize = req.size;
    mai.memoryTypeIndex = type;
    if (vkAllocateMemory(dev, &mai, nullptr, &memory_) != VK_SUCCESS) {
        error_ = "vkAllocateMemory failed for the presenter's image";
        return false;
    }
    vkBindImageMemory(dev, image_, memory_, 0);

    VkImageViewCreateInfo vci{};
    vci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    vci.image = image_;
    vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vci.format = kFrameFormat;
    vci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    if (vkCreateImageView(dev, &vci, nullptr, &view_) != VK_SUCCESS) {
        error_ = "vkCreateImageView failed for the presenter";
        return false;
    }

    write_image_descriptor(set_, view_);
    width_ = width;
    height_ = height;
    return true;
}

void Presenter::write_image_descriptor(VkDescriptorSet set, VkImageView view) const {
    VkDescriptorImageInfo dii{};
    dii.sampler = sampler_;
    dii.imageView = view;
    dii.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    VkWriteDescriptorSet write{};
    write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    write.dstSet = set;
    write.dstBinding = 0;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    write.pImageInfo = &dii;
    vkUpdateDescriptorSets(ctx_->device(), 1, &write, 0, nullptr);
}

bool Presenter::upload(VkCommandBuffer cmd, const std::uint32_t* rgba, std::uint32_t width,
                       std::uint32_t height) {
    if (!ctx_ || !rgba || width == 0 || height == 0)
        return false;
    if (!ensure_image(width, height))
        return false;
    const VkDeviceSize bytes = static_cast<VkDeviceSize>(width) * height * 4;
    if (!staging_.ensure(*ctx_, bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT)) {
        error_ = "could not allocate the presenter's staging buffer";
        return false;
    }
    staging_.write(rgba, static_cast<std::size_t>(bytes));

    // The image was either just created (undefined) or read by the fragment shader last frame.
    // Either way it becomes a transfer destination, and the copy waits for that read to finish.
    VkImageMemoryBarrier to_dst{};
    to_dst.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    to_dst.oldLayout =
        uploaded_ ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED;
    to_dst.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    to_dst.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    to_dst.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    to_dst.image = image_;
    to_dst.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    to_dst.srcAccessMask = uploaded_ ? VK_ACCESS_SHADER_READ_BIT : 0;
    to_dst.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    vkCmdPipelineBarrier(
        cmd, uploaded_ ? VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT : VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &to_dst);

    VkBufferImageCopy copy{};
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageExtent = {width, height, 1};
    vkCmdCopyBufferToImage(cmd, staging_.handle(), image_, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1,
                           &copy);

    VkImageMemoryBarrier to_read = to_dst;
    to_read.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    to_read.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    to_read.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    to_read.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                         0, 0, nullptr, 0, nullptr, 1, &to_read);
    uploaded_ = true;
    ext_set_ = VK_NULL_HANDLE;
    filter_.ready = false;
    return true;
}

bool Presenter::bind_external(VkImageView view, std::uint32_t width, std::uint32_t height) {
    if (!ctx_ || view == VK_NULL_HANDLE || width == 0 || height == 0)
        return false;
    // Each view keeps its own descriptor so this never rewrites a set in a pending command buffer.
    auto image = std::find_if(external_images_.begin(), external_images_.end(),
                              [view](const ExternalImage& entry) {
                                  return entry.view == view;
                              });
    if (image == external_images_.end())
        image = std::find_if(external_images_.begin(), external_images_.end(),
                             [](const ExternalImage& entry) { return !entry.view; });
    if (image == external_images_.end())
        return false;
    if (!image->set) {
        VkDescriptorSetAllocateInfo dsai{};
        dsai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        dsai.descriptorPool = pool_;
        dsai.descriptorSetCount = 1;
        dsai.pSetLayouts = &set_layout_;
        if (vkAllocateDescriptorSets(ctx_->device(), &dsai, &image->set) != VK_SUCCESS)
            return false;
    }
    if (!image->view) {
        write_image_descriptor(image->set, view);
        image->view = view;
    }
    ext_width_ = width;
    ext_height_ = height;
    ext_set_ = image->set;
    filter_.ready = false;
    return true;
}

void Presenter::release_external(VkImageView view) noexcept {
    const auto image = std::find_if(external_images_.begin(), external_images_.end(),
                                    [view](const ExternalImage& entry) {
                                        return entry.view == view;
                                    });
    if (image == external_images_.end())
        return;
    if (ext_set_ == image->set)
        ext_set_ = VK_NULL_HANDLE;
    if (filter_.source == image->set) {
        filter_.source = VK_NULL_HANDLE;
        filter_.revision = 0;
        filter_.ready = false;
    }
    image->view = VK_NULL_HANDLE;
}

bool Presenter::create_filter() {
    VkDevice dev = ctx_->device();
    VkAttachmentDescription colour{};
    colour.format = kFrameFormat;
    colour.samples = VK_SAMPLE_COUNT_1_BIT;
    colour.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    colour.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    colour.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    colour.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    colour.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    colour.finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    const VkAttachmentReference ref{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &ref;
    // The same target is reused across swapchain frames. Wait for previous reads, then
    // make the result visible to the presentation shader on this graphics queue.
    const VkSubpassDependency deps[] = {
        {VK_SUBPASS_EXTERNAL, 0,
         VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
         VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
         VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, 0},
        {0, VK_SUBPASS_EXTERNAL, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
         VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
         VK_ACCESS_SHADER_READ_BIT, 0},
    };
    VkRenderPassCreateInfo rpci{};
    rpci.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    rpci.attachmentCount = 1;
    rpci.pAttachments = &colour;
    rpci.subpassCount = 1;
    rpci.pSubpasses = &subpass;
    rpci.dependencyCount = 2;
    rpci.pDependencies = deps;
    if (vkCreateRenderPass(dev, &rpci, nullptr, &filter_.pass) != VK_SUCCESS)
        return false;

    const VkShaderModule fragment = make_module(dev, scale_hq_2x_frag, sizeof scale_hq_2x_frag);
    if (!fragment)
        return false;
    filter_.pipeline = make_pipeline(filter_.pass, fragment);
    vkDestroyShaderModule(dev, fragment, nullptr);
    if (!filter_.pipeline)
        return false;

    VkDescriptorSetAllocateInfo dsai{};
    dsai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    dsai.descriptorPool = pool_;
    dsai.descriptorSetCount = 1;
    dsai.pSetLayouts = &set_layout_;
    return vkAllocateDescriptorSets(dev, &dsai, &filter_.set) == VK_SUCCESS;
}

bool Presenter::ensure_filter_target(VkExtent2D extent) {
    if (filter_.framebuffer && filter_.extent.width == extent.width &&
        filter_.extent.height == extent.height)
        return true;
    VkDevice dev = ctx_->device();
    if (filter_.framebuffer) {
        vkDeviceWaitIdle(dev);
        vkDestroyFramebuffer(dev, filter_.framebuffer, nullptr);
        filter_.framebuffer = VK_NULL_HANDLE;
    }
    if (!filter_.image.create(*ctx_, kFrameFormat, extent,
                              VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                              VK_IMAGE_ASPECT_COLOR_BIT))
        return false;

    const VkImageView view = filter_.image.view();
    VkFramebufferCreateInfo fbci{};
    fbci.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
    fbci.renderPass = filter_.pass;
    fbci.attachmentCount = 1;
    fbci.pAttachments = &view;
    fbci.width = extent.width;
    fbci.height = extent.height;
    fbci.layers = 1;
    if (vkCreateFramebuffer(dev, &fbci, nullptr, &filter_.framebuffer) != VK_SUCCESS)
        return false;
    write_image_descriptor(filter_.set, view);
    filter_.extent = extent;
    return true;
}

void Presenter::destroy_filter() {
    VkDevice dev = ctx_->device();
    if (filter_.framebuffer)
        vkDestroyFramebuffer(dev, filter_.framebuffer, nullptr);
    if (filter_.pipeline)
        vkDestroyPipeline(dev, filter_.pipeline, nullptr);
    if (filter_.pass)
        vkDestroyRenderPass(dev, filter_.pass, nullptr);
    filter_.image.destroy();
    filter_.framebuffer = VK_NULL_HANDLE;
    filter_.pipeline = VK_NULL_HANDLE;
    filter_.pass = VK_NULL_HANDLE;
    filter_.set = VK_NULL_HANDLE;
    filter_.extent = {};
    filter_.source = VK_NULL_HANDLE;
    filter_.revision = 0;
    filter_.ready = false;
    filter_.failed = false;
}

void Presenter::prepare_filter(VkCommandBuffer cmd, VkExtent2D guest, std::uint64_t source_revision) {
    filter_.ready = false;
    if (!scale_hq_2x || filter_.failed || !(ext_set_ || uploaded_))
        return;
    // A cached scanout can still be from the previous filter until the game renders again.
    if (ext_set_ && (ext_width_ != guest.width || ext_height_ != guest.height))
        return;

    const VkDescriptorSet source = ext_set_ ? ext_set_ : set_;
    const VkExtent2D extent{2 * guest.width, 2 * guest.height};
    if (ext_set_ && source_revision && source_revision == filter_.revision &&
        source == filter_.source && extent.width == filter_.extent.width &&
        extent.height == filter_.extent.height) {
        filter_.ready = true;
        return;
    }
    if ((!filter_.pipeline && !create_filter()) || !ensure_filter_target(extent)) {
        destroy_filter();
        filter_.failed = true;
        std::fprintf(stderr, "Could not create the 2xScaleHQ filter. Using original scaling.\n");
        return;
    }

    const VkRect2D area{{0, 0}, extent};
    VkRenderPassBeginInfo begin{};
    begin.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    begin.renderPass = filter_.pass;
    begin.framebuffer = filter_.framebuffer;
    begin.renderArea = area;
    vkCmdBeginRenderPass(cmd, &begin, VK_SUBPASS_CONTENTS_INLINE);
    const VkViewport viewport{
        0.0f, 0.0f, static_cast<float>(extent.width), static_cast<float>(extent.height), 0.0f, 1.0f};
    vkCmdSetViewport(cmd, 0, 1, &viewport);
    vkCmdSetScissor(cmd, 0, 1, &area);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, filter_.pipeline);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 1, &source, 0, nullptr);
    const float texel[] = {1.0f / viewport.width, 1.0f / viewport.height};
    vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof texel, texel);
    vkCmdDraw(cmd, 3, 1, 0, 0);
    vkCmdEndRenderPass(cmd);
    filter_.source = source;
    filter_.revision = source_revision;
    filter_.ready = true;
}

bool Presenter::draw(VkCommandBuffer cmd, VkExtent2D target, VkExtent2D guest,
                     std::string_view counter) {
    const bool ready = ext_set_ || uploaded_;
    const bool filtered = scale_hq_2x && filter_.ready;
    const std::uint32_t src_w = filtered ? filter_.extent.width : (ext_set_ ? ext_width_ : width_);
    const std::uint32_t src_h = filtered ? filter_.extent.height : (ext_set_ ? ext_height_ : height_);
    if (!ready || !pipeline_ || src_w == 0 || src_h == 0)
        return false;
    const auto rect = fit_presentation(target.width, target.height, guest.width, guest.height);
    if (rect.width == 0 || rect.height == 0)
        return false;

    // The fullscreen triangle extends beyond the viewport. Clip it to the same rectangle so
    // the surrounding pixels retain the render pass's clear colour.
    float vp_y = static_cast<float>(rect.y);
    float vp_h = static_cast<float>(rect.height);
    std::uint32_t effective_src_h = src_h;
    if (crop_448p) {
        vp_h = static_cast<float>(rect.height) * (480.0f / 448.0f);
        vp_y = static_cast<float>(rect.y) - static_cast<float>(rect.height) * (16.0f / 448.0f);
        effective_src_h = (src_h * 448u) / 480u;
    }
    const VkViewport viewport{
        static_cast<float>(rect.x), vp_y, static_cast<float>(rect.width), vp_h, 0.0f, 1.0f};
    const VkRect2D scissor{{static_cast<std::int32_t>(rect.x), static_cast<std::int32_t>(rect.y)},
                           {rect.width, rect.height}};
    vkCmdSetViewport(cmd, 0, 1, &viewport);
    vkCmdSetScissor(cmd, 0, 1, &scissor);

    PushConstants push{
        {1.0f / static_cast<float>(src_w), 1.0f / static_cast<float>(src_h)},
        {filtered ? 1.0f : static_cast<float>(src_w) / static_cast<float>(rect.width),
         filtered ? 1.0f : static_cast<float>(src_h) / vp_h},
        {static_cast<float>(guest.width) / 2.0f, static_cast<float>(guest.height) / 2.0f},
        !filtered && !smooth && rect.width % src_w == 0 && effective_src_h > 0 &&
                rect.height % effective_src_h == 0
            ? 1u
            : 0u,
        0,
        {},
    };
    if (!counter.empty()) {
        const auto text = counter.substr(0, kMaxCounterCharacters);
        const unsigned width = text_width(text, 1);
        std::array<std::uint32_t, kMaxCounterPixels> glyphs{};
        TextStyle style;
        style.bg = 0;
        style.scale = 1;
        draw_text(glyphs.data(), width, width, kGlyphHeight, 0, 0, text, style);
        push.counter_width = width;
        for (unsigned i = 0; i < width * kGlyphHeight; ++i) {
            if (glyphs[i])
                push.counter_mask[i / 32] |= 1u << (i % 32);
        }
    }

    const VkDescriptorSet active_set = filtered ? filter_.set : (ext_set_ ? ext_set_ : set_);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 1, &active_set, 0,
                            nullptr);
    vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof push, &push);
    vkCmdDraw(cmd, 3, 1, 0, 0);
    return true;
}

}  // namespace dream::render::vk
