// Putting the guest's framebuffer on screen (WP2.3 step 6).
//
// The window shows what the video hardware would be scanning out, which is the buffer FB_R_SOF1
// points at, decoded from video memory. Deliberately not "whatever the renderer drew last": a
// title that writes pixels into the framebuffer directly, for a video sequence or a 2D overlay, is
// then shown correctly without the renderer knowing anything about it, and double buffering works
// because the guest nominates the buffer rather than the renderer guessing.
//
// One texture, one triangle restricted to the centred viewport.
#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <string_view>

#include "dream/render/vk/context.h"
#include "dream/render/vk/resources.h"

#include <vulkan/vulkan.h>

namespace dream::render::vk {

class Presenter {
public:
    Presenter() = default;
    ~Presenter();
    Presenter(const Presenter&) = delete;
    Presenter& operator=(const Presenter&) = delete;

    // `render_pass` is the window's, since that is where the triangle is drawn.
    bool create(Context& ctx, VkRenderPass render_pass);
    void destroy();

    // Uploads one decoded framebuffer. `rgba` is width * height pixels, row 0 at the top. Call
    // outside the render pass: it records a copy. A changed size reallocates the image.
    bool upload(VkCommandBuffer cmd, const std::uint32_t* rgba, std::uint32_t width,
                std::uint32_t height);
    // Binds an existing GPU image view (already in VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, e.g.
    // Offscreen::colour_view()) for direct sampling in draw(), avoiding any CPU-side staging copy.
    bool bind_external(VkImageView view, std::uint32_t width, std::uint32_t height);
    // Make the descriptor reusable after all commands that can sample this view have finished.
    void release_external(VkImageView view) noexcept;
    static constexpr std::size_t kMaxExternalViews = 8;
    // Runs the optional filter outside the window render pass. A nonzero revision identifies
    // the contents of an existing GPU frame so repeated presentations can reuse the result.
    void prepare_filter(VkCommandBuffer cmd, VkExtent2D guest, std::uint64_t source_revision = 0);
    // Draws inside a viewport fitted to `target` using the guest's native display dimensions.
    // The optional counter is composited in the fragment shader. Call inside the render pass.
    // False when nothing has been uploaded/bound yet, which leaves the cleared background showing.
    bool draw(VkCommandBuffer cmd, VkExtent2D target, VkExtent2D guest,
              std::string_view counter = {});

    // Force linear filtering even at an exact integer pixel scale.
    bool smooth = false;
    bool scale_hq_2x = false;
    // Crop top and bottom 16 guest lines (480p -> 448p, y = 16..464) when presenting.
    bool crop_448p = false;

    const std::string& error() const noexcept { return error_; }

private:
    bool ensure_image(std::uint32_t width, std::uint32_t height);
    void destroy_image();
    void write_image_descriptor(VkDescriptorSet set, VkImageView view) const;
    VkPipeline make_pipeline(VkRenderPass render_pass, VkShaderModule fragment) const;
    bool create_filter();
    bool ensure_filter_target(VkExtent2D extent);
    void destroy_filter();

    Context* ctx_ = nullptr;
    VkShaderModule vs_ = VK_NULL_HANDLE, fs_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout set_layout_ = VK_NULL_HANDLE;
    VkDescriptorPool pool_ = VK_NULL_HANDLE;
    VkDescriptorSet set_ = VK_NULL_HANDLE;
    struct ExternalImage {
        VkImageView view = VK_NULL_HANDLE;
        VkDescriptorSet set = VK_NULL_HANDLE;
    };
    std::array<ExternalImage, kMaxExternalViews> external_images_{};
    VkDescriptorSet ext_set_ = VK_NULL_HANDLE;
    std::uint32_t ext_width_ = 0, ext_height_ = 0;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkPipeline pipeline_ = VK_NULL_HANDLE;
    VkSampler sampler_ = VK_NULL_HANDLE;
    VkImage image_ = VK_NULL_HANDLE;
    VkDeviceMemory memory_ = VK_NULL_HANDLE;
    VkImageView view_ = VK_NULL_HANDLE;
    HostBuffer staging_;
    std::uint32_t width_ = 0, height_ = 0;
    bool uploaded_ = false;
    struct FilterTarget {
        AttachmentImage image;
        VkRenderPass pass = VK_NULL_HANDLE;
        VkPipeline pipeline = VK_NULL_HANDLE;
        VkFramebuffer framebuffer = VK_NULL_HANDLE;
        VkDescriptorSet set = VK_NULL_HANDLE;
        VkExtent2D extent{};
        VkDescriptorSet source = VK_NULL_HANDLE;
        std::uint64_t revision = 0;
        bool ready = false;
        bool failed = false;
    } filter_;
    std::string error_;
};

}  // namespace dream::render::vk
