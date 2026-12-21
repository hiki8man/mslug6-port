#include "dream/render/frontend/presenter.h"

#ifdef DREAM_WITH_VULKAN
#include "dream/render/vk/swapchain.h"
namespace dream::render::frontend {

Presenter::Result Presenter::present_vulkan(vk::Presenter& presenter, VkImageView view,
                                            VkExtent2D guest) const {
    std::uint32_t image = 0;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    auto& swapchain = window.vulkan();
    using FrameStatus = vk::Swapchain::FrameStatus;
    const auto timeout = state.dim_background ? 16'000'000 : 5'000'000;
    auto status = swapchain.begin_frame(image, cmd, timeout);
    // A size change can coincide with the first frame of a session. Retry it
    // once on the new swapchain, without waiting again on a busy GPU.
    if (status == FrameStatus::Recreate && swapchain.recreate_swapchain())
        status = swapchain.begin_frame(image, cmd, timeout);
    if (status != FrameStatus::Ready)
        return std::nullopt;
    bool draw_frame = false;
    if (view) {
        draw_frame = presenter.bind_external(view, width, height);
    } else if (pixels) {
        draw_frame = presenter.upload(cmd, pixels, width, height);
    }
    VkClearValue clears[2]{};
    clears[0].color = {{0.0f, 0.0f, 0.0f, 1.0f}};
    clears[1].depthStencil = {0.0f, 0};
    VkRenderPassBeginInfo rpbi{};
    rpbi.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    rpbi.renderPass = swapchain.render_pass();
    rpbi.framebuffer = swapchain.framebuffer(image);
    rpbi.renderArea.extent = swapchain.extent();
    rpbi.clearValueCount = 2;
    rpbi.pClearValues = clears;
    vkCmdBeginRenderPass(cmd, &rpbi, VK_SUBPASS_CONTENTS_INLINE);
    if (draw_frame)
        presenter.draw(cmd, swapchain.extent(), guest, "");
    const auto actions = overlay.draw_overlay(state, cmd);
    vkCmdEndRenderPass(cmd);
    if (!swapchain.end_frame(image))
        swapchain.recreate_swapchain();
    return actions;
}

}  // namespace dream::render::frontend
#endif
