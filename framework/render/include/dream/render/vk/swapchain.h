#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "dream/render/vk/context.h"
#include "dream/render/vk/resources.h"
#include "dream/render/window.h"

namespace dream::render::vk {

// Lifetime is bounded by the SDL window. Only the Vulkan backend owns these resources.
class Swapchain {
public:
    explicit Swapchain(const Window& host) noexcept : host_(host) {}
    ~Swapchain();
    Swapchain(const Swapchain&) = delete;
    Swapchain& operator=(const Swapchain&) = delete;

    bool create(bool want_validation);
    const std::string& error() const noexcept { return error_; }

    // Acquires the next image. Returns false when the swapchain needs rebuilding (a resize), in
    // which case the caller should call recreate_swapchain() and try again.
    bool begin_frame(std::uint32_t& image_index, VkCommandBuffer& cmd);
    enum class FrameStatus { Ready, Busy, Recreate };
    FrameStatus begin_frame(std::uint32_t& image_index, VkCommandBuffer& cmd,
                            std::uint64_t timeout_ns);
    bool end_frame(std::uint32_t image_index);
    bool recreate_swapchain();
    // Copies the last presented image into `out` as 8-bit RGB rows, top to bottom. For
    // screenshots and for tests that want to look at what was drawn.
    bool read_pixels(std::vector<std::uint8_t>& out, std::uint32_t& width, std::uint32_t& height);

    Context& context() noexcept { return ctx_; }
    std::uint32_t image_count() const noexcept {
        return static_cast<std::uint32_t>(images_.size());
    }
    VkRenderPass render_pass() const noexcept { return render_pass_; }
    VkFramebuffer framebuffer(std::uint32_t i) const noexcept { return framebuffers_[i]; }
    VkExtent2D extent() const noexcept { return extent_; }

private:
    const Window& host_;
    std::string error_;
    bool create_swapchain();
    void destroy_swapchain();
    VkPresentModeKHR choose_present_mode() const;
    Window::DrawableExtent swapchain_size_{};
    Context ctx_;
    VkSurfaceKHR surface_ = VK_NULL_HANDLE;
    VkSwapchainKHR swapchain_ = VK_NULL_HANDLE;
    VkFormat format_ = VK_FORMAT_UNDEFINED;
    VkExtent2D extent_{};
    std::vector<VkImage> images_;
    std::vector<VkImageView> views_;
    std::vector<VkFramebuffer> framebuffers_;
    VkRenderPass render_pass_ = VK_NULL_HANDLE;
    AttachmentImage depth_;
    VkFormat depth_format_ = VK_FORMAT_UNDEFINED;
    VkCommandPool pool_ = VK_NULL_HANDLE;
    std::vector<VkCommandBuffer> cmds_;
    std::vector<VkFence> fences_;
    std::vector<VkSemaphore> acquired_, rendered_;
    std::uint32_t frame_ = 0;
    std::uint32_t last_presented_ = 0;
};

}  // namespace dream::render::vk
