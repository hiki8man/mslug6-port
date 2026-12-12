#include "dream/render/vk/swapchain.h"

#include <algorithm>
#include <cstdio>

#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>

namespace dream::render::vk {
namespace {
constexpr std::uint32_t kFramesInFlight = 2;
}

bool Swapchain::create(bool want_validation) {
    std::uint32_t ext_count = 0;
    const char* const* sdl_exts = SDL_Vulkan_GetInstanceExtensions(&ext_count);
    if (!sdl_exts || !ext_count) {
        error_ = std::string("SDL_Vulkan_GetInstanceExtensions: ") + SDL_GetError();
        return false;
    }
    std::vector<const char*> extensions(sdl_exts, sdl_exts + ext_count);
    if (!ctx_.create(extensions, want_validation)) {
        error_ = ctx_.error();
        return false;
    }

    if (!SDL_Vulkan_CreateSurface(host_.sdl_window(), ctx_.instance(), nullptr, &surface_)) {
        error_ = std::string("SDL_Vulkan_CreateSurface: ") + SDL_GetError();
        return false;
    }
    VkBool32 supported = VK_FALSE;
    vkGetPhysicalDeviceSurfaceSupportKHR(ctx_.physical_device(), ctx_.queue_family(), surface_,
                                         &supported);
    if (!supported) {
        error_ = "the graphics queue cannot present to this surface";
        return false;
    }

    VkCommandPoolCreateInfo pci{};
    pci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pci.queueFamilyIndex = ctx_.queue_family();
    if (vkCreateCommandPool(ctx_.device(), &pci, nullptr, &pool_) != VK_SUCCESS) {
        error_ = "vkCreateCommandPool failed";
        return false;
    }

    cmds_.resize(kFramesInFlight);
    VkCommandBufferAllocateInfo cai{};
    cai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cai.commandPool = pool_;
    cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cai.commandBufferCount = kFramesInFlight;
    if (vkAllocateCommandBuffers(ctx_.device(), &cai, cmds_.data()) != VK_SUCCESS) {
        error_ = "vkAllocateCommandBuffers failed";
        return false;
    }

    fences_.resize(kFramesInFlight);
    acquired_.resize(kFramesInFlight);
    rendered_.resize(kFramesInFlight);
    for (std::uint32_t i = 0; i < kFramesInFlight; ++i) {
        VkFenceCreateInfo fci{};
        fci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
        fci.flags = VK_FENCE_CREATE_SIGNALED_BIT;
        VkSemaphoreCreateInfo sci{};
        sci.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
        if (vkCreateFence(ctx_.device(), &fci, nullptr, &fences_[i]) != VK_SUCCESS ||
            vkCreateSemaphore(ctx_.device(), &sci, nullptr, &acquired_[i]) != VK_SUCCESS ||
            vkCreateSemaphore(ctx_.device(), &sci, nullptr, &rendered_[i]) != VK_SUCCESS) {
            error_ = "could not create Vulkan frame synchronization";
            return false;
        }
    }
    return create_swapchain();
}

Swapchain::~Swapchain() {
    if (ctx_.device()) {
        vkDeviceWaitIdle(ctx_.device());
        destroy_swapchain();
        for (VkFence f : fences_) vkDestroyFence(ctx_.device(), f, nullptr);
        for (VkSemaphore s : acquired_) vkDestroySemaphore(ctx_.device(), s, nullptr);
        for (VkSemaphore s : rendered_) vkDestroySemaphore(ctx_.device(), s, nullptr);
        cmds_.clear();
        fences_.clear();
        acquired_.clear();
        rendered_.clear();
        if (pool_) {
            vkDestroyCommandPool(ctx_.device(), pool_, nullptr);
            pool_ = VK_NULL_HANDLE;
        }
    }
    if (surface_ && ctx_.instance()) {
        vkDestroySurfaceKHR(ctx_.instance(), surface_, nullptr);
        surface_ = VK_NULL_HANDLE;
    }
}

// FIFO is the only mode the specification requires a surface to support, so everything else is
// asked for and accepted only if the surface offers it. Silently falling back is deliberate: this
// is reached from a measurement flag, and a benchmark option that can refuse to open a window is
// worse than one that quietly measures the default.
VkPresentModeKHR Swapchain::choose_present_mode() const {
    if (host_.present_mode() == Window::PresentMode::Fifo)
        return VK_PRESENT_MODE_FIFO_KHR;
    const VkPresentModeKHR want = host_.present_mode() == Window::PresentMode::Mailbox
                                      ? VK_PRESENT_MODE_MAILBOX_KHR
                                      : VK_PRESENT_MODE_IMMEDIATE_KHR;
    std::uint32_t count = 0;
    vkGetPhysicalDeviceSurfacePresentModesKHR(ctx_.physical_device(), surface_, &count, nullptr);
    std::vector<VkPresentModeKHR> modes(count);
    if (count)
        vkGetPhysicalDeviceSurfacePresentModesKHR(ctx_.physical_device(), surface_, &count,
                                                  modes.data());
    for (VkPresentModeKHR m : modes)
        if (m == want)
            return want;
    std::fprintf(stderr, "present mode not available on this surface; using vsync\n");
    return VK_PRESENT_MODE_FIFO_KHR;
}

bool Swapchain::create_swapchain() {
    swapchain_size_ = host_.drawable_extent();
    VkSurfaceCapabilitiesKHR caps{};
    vkGetPhysicalDeviceSurfaceCapabilitiesKHR(ctx_.physical_device(), surface_, &caps);

    std::uint32_t format_count = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(ctx_.physical_device(), surface_, &format_count, nullptr);
    std::vector<VkSurfaceFormatKHR> formats(format_count);
    vkGetPhysicalDeviceSurfaceFormatsKHR(ctx_.physical_device(), surface_, &format_count,
                                         formats.data());
    if (formats.empty()) {
        error_ = "Vulkan surface has no supported formats";
        return false;
    }
    VkSurfaceFormatKHR chosen = formats[0];
    for (const auto& f : formats)
        if (f.format == VK_FORMAT_B8G8R8A8_UNORM &&
            f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR)
            chosen = f;
    format_ = chosen.format;

    extent_ = caps.currentExtent;
    if (extent_.width == 0xFFFFFFFFu) {
        const auto w = swapchain_size_.width;
        const auto h = swapchain_size_.height;
        if (!w || !h)
            return true;
        extent_.width = std::clamp(w, caps.minImageExtent.width, caps.maxImageExtent.width);
        extent_.height = std::clamp(h, caps.minImageExtent.height, caps.maxImageExtent.height);
    }
    if (extent_.width == 0 || extent_.height == 0)
        return true;  // minimised: nothing to build yet

    std::uint32_t image_count = caps.minImageCount + 1;
    if (caps.maxImageCount != 0)
        image_count = std::min(image_count, caps.maxImageCount);

    VkSwapchainCreateInfoKHR sci{};
    sci.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
    sci.surface = surface_;
    sci.minImageCount = image_count;
    sci.imageFormat = format_;
    sci.imageColorSpace = chosen.colorSpace;
    sci.imageExtent = extent_;
    sci.imageArrayLayers = 1;
    // TRANSFER_SRC so read_pixels() can copy the presented image out for a screenshot.
    sci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    sci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    sci.preTransform = caps.currentTransform;
    sci.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    sci.presentMode = choose_present_mode();
    sci.clipped = VK_TRUE;
    if (vkCreateSwapchainKHR(ctx_.device(), &sci, nullptr, &swapchain_) != VK_SUCCESS) {
        error_ = "vkCreateSwapchainKHR failed";
        return false;
    }

    std::uint32_t count = 0;
    vkGetSwapchainImagesKHR(ctx_.device(), swapchain_, &count, nullptr);
    images_.resize(count);
    vkGetSwapchainImagesKHR(ctx_.device(), swapchain_, &count, images_.data());

    // Colour and depth. The renderer writes depth from the fragment shader (the hardware's depth
    // is 1/w), so a depth attachment is needed even for opaque geometry.
    depth_format_ = pick_depth_format(ctx_.physical_device());
    if (depth_format_ == VK_FORMAT_UNDEFINED) {
        error_ = "no supported depth format";
        return false;
    }
    if (!depth_.create(ctx_, depth_format_, extent_, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
                       VK_IMAGE_ASPECT_DEPTH_BIT)) {
        error_ = "could not create the depth buffer";
        return false;
    }

    VkAttachmentDescription attachments[2]{};
    attachments[0].format = format_;
    attachments[0].samples = VK_SAMPLE_COUNT_1_BIT;
    attachments[0].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    attachments[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    attachments[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachments[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachments[0].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    attachments[0].finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    attachments[1].format = depth_format_;
    attachments[1].samples = VK_SAMPLE_COUNT_1_BIT;
    attachments[1].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    attachments[1].storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachments[1].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachments[1].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachments[1].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    attachments[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;

    VkAttachmentReference colour_ref{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkAttachmentReference depth_ref{1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &colour_ref;
    subpass.pDepthStencilAttachment = &depth_ref;
    VkSubpassDependency dep{};
    dep.srcSubpass = VK_SUBPASS_EXTERNAL;
    dep.srcStageMask =
        VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT;
    dep.dstStageMask =
        VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT;
    dep.dstAccessMask =
        VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    VkRenderPassCreateInfo rci{};
    rci.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    rci.attachmentCount = 2;
    rci.pAttachments = attachments;
    rci.subpassCount = 1;
    rci.pSubpasses = &subpass;
    rci.dependencyCount = 1;
    rci.pDependencies = &dep;
    vkCreateRenderPass(ctx_.device(), &rci, nullptr, &render_pass_);

    views_.resize(count);
    framebuffers_.resize(count);
    for (std::uint32_t i = 0; i < count; ++i) {
        VkImageViewCreateInfo vci{};
        vci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        vci.image = images_[i];
        vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
        vci.format = format_;
        vci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCreateImageView(ctx_.device(), &vci, nullptr, &views_[i]);
        const VkImageView fb_attachments[2] = {views_[i], depth_.view()};
        VkFramebufferCreateInfo fci{};
        fci.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
        fci.renderPass = render_pass_;
        fci.attachmentCount = 2;
        fci.pAttachments = fb_attachments;
        fci.width = extent_.width;
        fci.height = extent_.height;
        fci.layers = 1;
        vkCreateFramebuffer(ctx_.device(), &fci, nullptr, &framebuffers_[i]);
    }
    return true;
}

void Swapchain::destroy_swapchain() {
    if (!ctx_.device())
        return;
    vkDeviceWaitIdle(ctx_.device());
    for (VkFramebuffer f : framebuffers_) vkDestroyFramebuffer(ctx_.device(), f, nullptr);
    for (VkImageView v : views_) vkDestroyImageView(ctx_.device(), v, nullptr);
    framebuffers_.clear();
    views_.clear();
    images_.clear();
    depth_.destroy();
    if (render_pass_) {
        vkDestroyRenderPass(ctx_.device(), render_pass_, nullptr);
        render_pass_ = VK_NULL_HANDLE;
    }
    if (swapchain_) {
        vkDestroySwapchainKHR(ctx_.device(), swapchain_, nullptr);
        swapchain_ = VK_NULL_HANDLE;
    }
}

bool Swapchain::recreate_swapchain() {
    const auto size = host_.drawable_extent();
    if (!size.width && !size.height)
        return true;
    destroy_swapchain();
    return create_swapchain();
}

bool Swapchain::begin_frame(std::uint32_t& image_index, VkCommandBuffer& cmd) {
    return begin_frame(image_index, cmd, UINT64_MAX) == FrameStatus::Ready;
}

Swapchain::FrameStatus Swapchain::begin_frame(std::uint32_t& image_index, VkCommandBuffer& cmd,
                                              std::uint64_t timeout_ns) {
    const auto size = host_.drawable_extent();
    if (!size.width && !size.height)
        return FrameStatus::Busy;
    if (!swapchain_ || size.width != swapchain_size_.width || size.height != swapchain_size_.height)
        return FrameStatus::Recreate;
    const VkResult ready = vkWaitForFences(ctx_.device(), 1, &fences_[frame_], VK_TRUE, timeout_ns);
    if (ready == VK_TIMEOUT)
        return FrameStatus::Busy;
    if (ready != VK_SUCCESS)
        return FrameStatus::Recreate;
    const VkResult r = vkAcquireNextImageKHR(ctx_.device(), swapchain_, timeout_ns,
                                             acquired_[frame_], VK_NULL_HANDLE, &image_index);
    if (r == VK_TIMEOUT || r == VK_NOT_READY)
        return FrameStatus::Busy;
    if (r == VK_ERROR_OUT_OF_DATE_KHR)
        return FrameStatus::Recreate;
    // SUBOPTIMAL still acquires an image and signals the semaphore.
    if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) {
        error_ = "vkAcquireNextImageKHR failed";
        return FrameStatus::Recreate;
    }
    vkResetFences(ctx_.device(), 1, &fences_[frame_]);
    cmd = cmds_[frame_];
    vkResetCommandBuffer(cmd, 0);
    VkCommandBufferBeginInfo bi{};
    bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(cmd, &bi);
    return FrameStatus::Ready;
}

bool Swapchain::end_frame(std::uint32_t image_index) {
    VkCommandBuffer cmd = cmds_[frame_];
    vkEndCommandBuffer(cmd);
    const VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    VkSubmitInfo si{};
    si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.waitSemaphoreCount = 1;
    si.pWaitSemaphores = &acquired_[frame_];
    si.pWaitDstStageMask = &wait_stage;
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd;
    si.signalSemaphoreCount = 1;
    si.pSignalSemaphores = &rendered_[frame_];
    vkQueueSubmit(ctx_.queue(), 1, &si, fences_[frame_]);

    VkPresentInfoKHR pi{};
    pi.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
    pi.waitSemaphoreCount = 1;
    pi.pWaitSemaphores = &rendered_[frame_];
    pi.swapchainCount = 1;
    pi.pSwapchains = &swapchain_;
    pi.pImageIndices = &image_index;
    const VkResult r = vkQueuePresentKHR(ctx_.queue(), &pi);
    last_presented_ = image_index;
    frame_ = (frame_ + 1) % kFramesInFlight;
    return r == VK_SUCCESS;
}

bool Swapchain::read_pixels(std::vector<std::uint8_t>& out, std::uint32_t& width,
                            std::uint32_t& height) {
    if (images_.empty())
        return false;
    vkDeviceWaitIdle(ctx_.device());
    width = extent_.width;
    height = extent_.height;
    const VkDeviceSize bytes = static_cast<VkDeviceSize>(width) * height * 4;

    HostBuffer staging;
    if (!staging.ensure(ctx_, bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT))
        return false;

    // The image last presented is the one before the frame counter's current slot.
    const std::uint32_t last = (frame_ + kFramesInFlight - 1) % kFramesInFlight;
    VkCommandBuffer cmd = cmds_[last];
    vkResetCommandBuffer(cmd, 0);
    VkCommandBufferBeginInfo bi{};
    bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(cmd, &bi);

    VkImage image = images_[last_presented_];
    VkImageMemoryBarrier to_src{};
    to_src.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    to_src.oldLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    to_src.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    to_src.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    to_src.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    to_src.image = image;
    to_src.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    to_src.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
                         0, nullptr, 0, nullptr, 1, &to_src);

    VkBufferImageCopy copy{};
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageExtent = {width, height, 1};
    vkCmdCopyImageToBuffer(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, staging.handle(), 1,
                           &copy);

    VkImageMemoryBarrier back = to_src;
    back.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    back.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    back.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    back.dstAccessMask = 0;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0,
                         0, nullptr, 0, nullptr, 1, &back);
    vkEndCommandBuffer(cmd);

    VkSubmitInfo si{};
    si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd;
    vkQueueSubmit(ctx_.queue(), 1, &si, VK_NULL_HANDLE);
    vkQueueWaitIdle(ctx_.queue());

    // The swapchain format is BGRA; hand back RGB.
    out.resize(static_cast<std::size_t>(width) * height * 3);
    const auto* src = static_cast<const std::uint8_t*>(staging.mapped());
    if (!src)
        return false;
    for (std::size_t i = 0, n = static_cast<std::size_t>(width) * height; i < n; ++i) {
        out[i * 3 + 0] = src[i * 4 + 2];
        out[i * 3 + 1] = src[i * 4 + 1];
        out[i * 3 + 2] = src[i * 4 + 0];
    }
    return true;
}

}  // namespace dream::render::vk
