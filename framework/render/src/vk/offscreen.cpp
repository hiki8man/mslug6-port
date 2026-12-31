// See offscreen.h.
#include "dream/render/vk/offscreen.h"

#include <cstddef>
#include <span>

namespace dream::render::vk {
namespace {

bool create_geometry_pass(VkDevice device, VkFormat depth_format, bool clear, bool preserve_depth,
                          VkRenderPass* pass) {
    VkAttachmentDescription attachments[2]{};
    attachments[0].format = VK_FORMAT_R8G8B8A8_UNORM;
    attachments[0].samples = VK_SAMPLE_COUNT_1_BIT;
    attachments[0].loadOp = clear ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
    attachments[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    attachments[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachments[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachments[0].initialLayout =
        clear ? VK_IMAGE_LAYOUT_UNDEFINED : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    attachments[0].finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    attachments[1].format = depth_format;
    attachments[1].samples = VK_SAMPLE_COUNT_1_BIT;
    attachments[1].loadOp = clear ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
    attachments[1].storeOp =
        preserve_depth ? VK_ATTACHMENT_STORE_OP_STORE : VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachments[1].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachments[1].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachments[1].initialLayout =
        clear ? VK_IMAGE_LAYOUT_UNDEFINED : VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    attachments[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;

    const VkAttachmentReference colour_ref{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    const VkAttachmentReference depth_ref{1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &colour_ref;
    subpass.pDepthStencilAttachment = &depth_ref;
    VkSubpassDependency deps[2]{};
    deps[0].srcSubpass = VK_SUBPASS_EXTERNAL;
    deps[0].dstSubpass = 0;
    deps[0].srcStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT |
                           VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                           VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
                           VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    deps[0].srcAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT |
                            VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
                            VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    deps[0].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                           VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
                           VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    deps[0].dstAccessMask =
        VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
        VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;

    deps[1].srcSubpass = 0;
    deps[1].dstSubpass = VK_SUBPASS_EXTERNAL;
    deps[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                           VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
                           VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    deps[1].srcAccessMask =
        VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    deps[1].dstStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT |
                           VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
                           VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    deps[1].dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT |
                            VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
                            VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;

    VkRenderPassCreateInfo rpci{};
    rpci.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    rpci.attachmentCount = 2;
    rpci.pAttachments = attachments;
    rpci.subpassCount = 1;
    rpci.pSubpasses = &subpass;
    rpci.dependencyCount = 2;
    rpci.pDependencies = deps;
    return vkCreateRenderPass(device, &rpci, nullptr, pass) == VK_SUCCESS;
}

}  // namespace

Offscreen::~Offscreen() {
    destroy();
}

bool Offscreen::create_copy(Context& ctx, std::uint32_t width, std::uint32_t height) {
    destroy();
    ctx_ = &ctx;
    extent_ = {width, height};
    if (!colour_.create(ctx, VK_FORMAT_R8G8B8A8_UNORM, extent_,
                        VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                        VK_IMAGE_ASPECT_COLOR_BIT)) {
        error_ = "could not create the overlay copy";
        return false;
    }
    return true;
}

bool Offscreen::create(Context& ctx, std::uint32_t width, std::uint32_t height,
                       Composite* composite) {
    destroy();
    ctx_ = &ctx;
    composite_ = composite;
    extent_ = {width, height};
    if (width == 0 || height == 0) {
        error_ = "an offscreen target needs a non-empty size";
        return false;
    }

    // SAMPLED_BIT lets Presenter sample the offscreen image directly on the GPU without a
    // per-frame host readback; TRANSFER_SRC_BIT remains for on-demand readback (screenshots,
    // render-to-texture, framebuffer writeback).
    if (!colour_.create(ctx, VK_FORMAT_R8G8B8A8_UNORM, extent_,
                        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                            VK_IMAGE_USAGE_SAMPLED_BIT,
                        VK_IMAGE_ASPECT_COLOR_BIT)) {
        error_ = "could not create the offscreen colour attachment";
        return false;
    }
    depth_format_ = pick_depth_format(ctx.physical_device());
    if (depth_format_ == VK_FORMAT_UNDEFINED ||
        !depth_.create(
            ctx, depth_format_, extent_,
            VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT |
                (composite ? VK_IMAGE_USAGE_SAMPLED_BIT : VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT),
            VK_IMAGE_ASPECT_DEPTH_BIT)) {
        error_ = "could not create the offscreen depth attachment";
        return false;
    }

    if (!create_geometry_pass(ctx.device(), depth_format_, true, composite != nullptr,
                              &render_pass_) ||
        (composite &&
         !create_geometry_pass(ctx.device(), depth_format_, false, true, &load_pass_))) {
        error_ = "vkCreateRenderPass failed for the offscreen target";
        return false;
    }

    const VkImageView views[2] = {colour_.view(), depth_.view()};
    VkFramebufferCreateInfo fbci{};
    fbci.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
    fbci.renderPass = render_pass_;
    fbci.attachmentCount = 2;
    fbci.pAttachments = views;
    fbci.width = width;
    fbci.height = height;
    fbci.layers = 1;
    if (vkCreateFramebuffer(ctx.device(), &fbci, nullptr, &framebuffer_) != VK_SUCCESS) {
        error_ = "vkCreateFramebuffer failed for the offscreen target";
        return false;
    }
    if (composite_) {
        VkFramebufferCreateInfo colour_fb = fbci;
        colour_fb.renderPass = composite_->colour_pass();
        colour_fb.attachmentCount = 1;
        colour_fb.pAttachments = &views[0];
        if (vkCreateFramebuffer(ctx.device(), &colour_fb, nullptr, &colour_framebuffer_) !=
            VK_SUCCESS) {
            error_ = "vkCreateFramebuffer failed for the Original Plus colour target";
            return false;
        }
        VkFramebufferCreateInfo depth_fb = colour_fb;
        depth_fb.renderPass = composite_->depth_pass();
        depth_fb.pAttachments = &views[1];
        if (vkCreateFramebuffer(ctx.device(), &depth_fb, nullptr, &depth_framebuffer_) !=
            VK_SUCCESS) {
            error_ = "vkCreateFramebuffer failed for the Original Plus depth target";
            return false;
        }
    }

    VkCommandPoolCreateInfo cpci{};
    cpci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    cpci.queueFamilyIndex = ctx.queue_family();
    cpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    if (vkCreateCommandPool(ctx.device(), &cpci, nullptr, &pool_) != VK_SUCCESS) {
        error_ = "vkCreateCommandPool failed for the offscreen target";
        return false;
    }
    VkCommandBufferAllocateInfo cbai{};
    cbai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cbai.commandPool = pool_;
    cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cbai.commandBufferCount = 1;
    if (vkAllocateCommandBuffers(ctx.device(), &cbai, &cmd_) != VK_SUCCESS) {
        error_ = "vkAllocateCommandBuffers failed for the offscreen target";
        return false;
    }
    VkFenceCreateInfo fci{};
    fci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    if (vkCreateFence(ctx.device(), &fci, nullptr, &fence_) != VK_SUCCESS) {
        error_ = "vkCreateFence failed for the offscreen target";
        return false;
    }
    if (!readback_.ensure(ctx, static_cast<VkDeviceSize>(width) * height * 4,
                          VK_BUFFER_USAGE_TRANSFER_DST_BIT)) {
        error_ = "could not allocate the readback buffer";
        return false;
    }
    return true;
}

void Offscreen::destroy() {
    if (ctx_ && ctx_->device()) {
        VkDevice dev = ctx_->device();
        if (submitted_ && fence_)
            vkWaitForFences(dev, 1, &fence_, VK_TRUE, 1'000'000'000ull);
        if (fence_)
            vkDestroyFence(dev, fence_, nullptr);
        if (pool_)
            vkDestroyCommandPool(dev, pool_, nullptr);  // frees cmd_ with it
        if (framebuffer_)
            vkDestroyFramebuffer(dev, framebuffer_, nullptr);
        if (colour_framebuffer_)
            vkDestroyFramebuffer(dev, colour_framebuffer_, nullptr);
        if (depth_framebuffer_)
            vkDestroyFramebuffer(dev, depth_framebuffer_, nullptr);
        if (render_pass_)
            vkDestroyRenderPass(dev, render_pass_, nullptr);
        if (load_pass_)
            vkDestroyRenderPass(dev, load_pass_, nullptr);
    }
    fence_ = VK_NULL_HANDLE;
    pool_ = VK_NULL_HANDLE;
    cmd_ = VK_NULL_HANDLE;
    framebuffer_ = VK_NULL_HANDLE;
    colour_framebuffer_ = VK_NULL_HANDLE;
    depth_framebuffer_ = VK_NULL_HANDLE;
    render_pass_ = VK_NULL_HANDLE;
    load_pass_ = VK_NULL_HANDLE;
    readback_.destroy();
    colour_.destroy();
    depth_.destroy();
    have_pixels_ = false;
    has_image_ = false;
    submitted_ = false;
    composite_ = nullptr;
    ctx_ = nullptr;
}

bool Offscreen::wait_pending() {
    if (!submitted_)
        return true;
    if (vkWaitForFences(ctx_->device(), 1, &fence_, VK_TRUE, 1'000'000'000ull) != VK_SUCCESS) {
        error_ = "the GPU did not finish the frame within a second";
        return false;
    }
    submitted_ = false;
    return true;
}

bool Offscreen::begin_commands() {
    if (!ctx_ || !cmd_)
        return false;
    if (!wait_pending())
        return false;
    vkResetCommandBuffer(cmd_, 0);
    VkCommandBufferBeginInfo bi{};
    bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (vkBeginCommandBuffer(cmd_, &bi) != VK_SUCCESS) {
        error_ = "vkBeginCommandBuffer failed";
        return false;
    }
    return true;
}

void Offscreen::begin_geometry(VkCommandBuffer cmd, bool clear) {
    VkClearValue clears[2]{};
    clears[0].color = {{0.0f, 0.0f, 0.0f, 1.0f}};
    clears[1].depthStencil = {0.0f, 0};  // the hardware's depth grows towards the viewer
    VkRenderPassBeginInfo rpbi{};
    rpbi.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    rpbi.renderPass = clear ? render_pass_ : load_pass_;
    rpbi.framebuffer = framebuffer_;
    rpbi.renderArea.extent = extent_;
    rpbi.clearValueCount = clear ? 2u : 0u;
    rpbi.pClearValues = clear ? clears : nullptr;
    vkCmdBeginRenderPass(cmd, &rpbi, VK_SUBPASS_CONTENTS_INLINE);
    const VkViewport viewport{
        0.0f, 0.0f, static_cast<float>(extent_.width), static_cast<float>(extent_.height),
        0.0f, 1.0f};
    const VkRect2D scissor{{0, 0}, extent_};
    vkCmdSetViewport(cmd, 0, 1, &viewport);
    vkCmdSetScissor(cmd, 0, 1, &scissor);
}

void Offscreen::end_pass(VkCommandBuffer cmd) {
    vkCmdEndRenderPass(cmd);
    has_image_ = true;
}

void Offscreen::barrier_colour(VkCommandBuffer cmd, VkImageLayout old_layout,
                               VkImageLayout new_layout, VkAccessFlags src_access,
                               VkAccessFlags dst_access, VkPipelineStageFlags src_stage,
                               VkPipelineStageFlags dst_stage) {
    VkImageMemoryBarrier barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    barrier.oldLayout = old_layout;
    barrier.newLayout = new_layout;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = colour_.image();
    barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    barrier.srcAccessMask = src_access;
    barrier.dstAccessMask = dst_access;
    vkCmdPipelineBarrier(cmd, src_stage, dst_stage, 0, 0, nullptr, 0, nullptr, 1, &barrier);
}

void Offscreen::barrier_depth(VkCommandBuffer cmd, VkImageLayout old_layout,
                              VkImageLayout new_layout, VkAccessFlags src_access,
                              VkAccessFlags dst_access, VkPipelineStageFlags src_stage,
                              VkPipelineStageFlags dst_stage) {
    VkImageMemoryBarrier barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    barrier.oldLayout = old_layout;
    barrier.newLayout = new_layout;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = depth_.image();
    barrier.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1};
    if (depth_format_ == VK_FORMAT_D24_UNORM_S8_UINT ||
        depth_format_ == VK_FORMAT_D32_SFLOAT_S8_UINT)
        barrier.subresourceRange.aspectMask |= VK_IMAGE_ASPECT_STENCIL_BIT;
    barrier.srcAccessMask = src_access;
    barrier.dstAccessMask = dst_access;
    vkCmdPipelineBarrier(cmd, src_stage, dst_stage, 0, 0, nullptr, 0, nullptr, 1, &barrier);
}

bool Offscreen::copy_colour(VkCommandBuffer cmd, Offscreen& source) {
    if (source.extent_.width != extent_.width || source.extent_.height != extent_.height)
        return false;
    source.barrier_colour(
        cmd, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT,
        VK_ACCESS_TRANSFER_READ_BIT,
        VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT);
    barrier_colour(
        cmd, has_image_ ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, has_image_ ? VK_ACCESS_SHADER_READ_BIT : 0,
        VK_ACCESS_TRANSFER_WRITE_BIT,
        has_image_ ? VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT : VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT);
    VkImageCopy copy{};
    copy.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.dstSubresource = copy.srcSubresource;
    copy.extent = {extent_.width, extent_.height, 1};
    vkCmdCopyImage(cmd, source.colour_.image(), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                   colour_.image(), VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
    source.barrier_colour(cmd, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                          VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_TRANSFER_READ_BIT,
                          VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                          VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
    barrier_colour(cmd, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                   VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT,
                   VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                   VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
    has_image_ = true;
    return true;
}

bool Offscreen::finish_readback(VkCommandBuffer cmd) {
    barrier_colour(
        cmd, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT,
        VK_ACCESS_TRANSFER_READ_BIT,
        VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT);

    VkBufferImageCopy copy{};
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageExtent = {extent_.width, extent_.height, 1};
    vkCmdCopyImageToBuffer(cmd, colour_.image(), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                           readback_.handle(), 1, &copy);

    barrier_colour(cmd, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                   VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_TRANSFER_READ_BIT,
                   VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                   VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
    return true;
}

bool Offscreen::submit(bool do_readback) {
    if (vkEndCommandBuffer(cmd_) != VK_SUCCESS) {
        error_ = "vkEndCommandBuffer failed";
        return false;
    }

    vkResetFences(ctx_->device(), 1, &fence_);
    VkSubmitInfo si{};
    si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd_;
    if (vkQueueSubmit(ctx_->queue(), 1, &si, fence_) != VK_SUCCESS) {
        error_ = "vkQueueSubmit failed";
        return false;
    }
    submitted_ = true;
    has_image_ = true;
    if (do_readback) {
        if (!wait_pending())
            return false;
        have_pixels_ = true;
    } else {
        have_pixels_ = false;
    }
    ++frames;
    return true;
}

bool Offscreen::render(Renderer& renderer, const Frame& frame, const FrameGeometry& geometry,
                       bool do_readback, const std::function<void()>& textures_ready) {
    if (!begin_commands())
        return false;

    renderer.prepare(cmd_, frame);  // texture uploads happen outside the render pass
    if (textures_ready)
        textures_ready();

    begin_geometry(cmd_, true);
    renderer.draw(cmd_, frame, geometry, extent_);
    end_pass(cmd_);

    if (do_readback && !finish_readback(cmd_))
        return false;
    return submit(do_readback);
}

bool Offscreen::render_hires(Renderer& renderer, const Frame& frame, const FrameGeometry& geometry,
                             Offscreen& native, Offscreen& native_before, Offscreen& output_copy,
                             Composite& composite, bool do_readback,
                             const std::function<void()>& textures_ready) {
    if (!composite_ || !colour_framebuffer_ || !depth_framebuffer_) {
        error_ = "Original Plus needs the Vulkan composite targets";
        return false;
    }
    if (native.width() != 640 || native.height() != 480 || native_before.width() != 640 ||
        native_before.height() != 480 || output_copy.width() != width() ||
        output_copy.height() != height()) {
        error_ = "Original Plus composite targets have the wrong size";
        return false;
    }
    if (!begin_commands())
        return false;

    renderer.prepare(cmd_, frame);
    if (textures_ready)
        textures_ready();

    // Use exactly the normal sorted draw stream, including compact/native inputs and
    // materialization fallback. Vertex upload and sprite lookup happen once per frame.
    Renderer::DrawState state;
    if (!renderer.prepare_draw(frame, geometry, state)) {
        error_ = "could not prepare the layered Vulkan frame";
        return false;
    }
    const std::span<const Renderer::DrawItem> ordered(renderer.items_);
    static_assert(Composite::kSlots == Renderer::kFramesInFlight);
    const auto slot = renderer.frame_slot();
    composite.bind_sources(slot, native.colour_view(), native.depth_.view(),
                           native_before.colour_view(), output_copy.colour_view());

    // Draw the native background once. Each following sprite run contributes to native
    // depth as well as the high-resolution image. Ordinary runs after sprites restore
    // just the pixels they actually changed, preserving foreground occlusion.
    std::size_t index = 0;
    while (index < ordered.size() && !ordered[index].poly->sprite_group) ++index;
    native.begin_geometry(cmd_, true);
    renderer.draw_run(cmd_, frame, geometry, state, ordered.first(index));
    native.end_pass(cmd_);
    composite.blit(cmd_, slot, colour_framebuffer_, extent_);

    while (index < ordered.size()) {
        const bool sprites = ordered[index].poly->sprite_group != 0;
        std::size_t end = index + 1;
        while (end < ordered.size() && (ordered[end].poly->sprite_group != 0) == sprites) ++end;
        const auto run = ordered.subspan(index, end - index);
        if (sprites) {
            // Seed both paths with the same pre-run depth. Copying after the native draw
            // would make a strict GREATER sprite fail against its own depth on redraw.
            constexpr auto tests = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
                                   VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
            native.barrier_depth(cmd_, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
                                 VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL,
                                 VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                                 VK_ACCESS_SHADER_READ_BIT, tests,
                                 VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
            composite.copy_depth(cmd_, slot, depth_framebuffer_, extent_);
            native.barrier_depth(cmd_, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL,
                                 VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
                                 VK_ACCESS_SHADER_READ_BIT,
                                 VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
                                     VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                                 VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, tests);
        } else if (!native_before.copy_colour(cmd_, native)) {
            error_ = "could not keep the overlay source";
            return false;
        }
        native.begin_geometry(cmd_, false);
        renderer.draw_run(cmd_, frame, geometry, state, run);
        native.end_pass(cmd_);
        if (sprites) {
            begin_geometry(cmd_, false);
            renderer.draw_run(cmd_, frame, geometry, state, run);
            end_pass(cmd_);
        } else {
            if (!output_copy.copy_colour(cmd_, *this)) {
                error_ = "could not keep the scanout copy";
                return false;
            }
            composite.restore(cmd_, slot, colour_framebuffer_, extent_);
        }
        index = end;
    }

    if (do_readback && !finish_readback(cmd_))
        return false;
    return submit(do_readback);
}

bool Offscreen::readback() {
    if (have_pixels_)
        return true;
    if (!ctx_ || !cmd_ || !has_image_)
        return false;
    if (!begin_commands())
        return false;
    if (!finish_readback(cmd_))
        return false;
    if (vkEndCommandBuffer(cmd_) != VK_SUCCESS) {
        error_ = "vkEndCommandBuffer failed for readback";
        return false;
    }
    vkResetFences(ctx_->device(), 1, &fence_);
    VkSubmitInfo si{};
    si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd_;
    if (vkQueueSubmit(ctx_->queue(), 1, &si, fence_) != VK_SUCCESS) {
        error_ = "vkQueueSubmit failed for readback";
        return false;
    }
    submitted_ = true;
    if (!wait_pending())
        return false;
    have_pixels_ = true;
    return true;
}

const std::uint32_t* Offscreen::pixels() const noexcept {
    if (!have_pixels_)
        return nullptr;
    return static_cast<const std::uint32_t*>(readback_.mapped());
}

}  // namespace dream::render::vk
