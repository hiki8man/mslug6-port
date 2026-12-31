// Rendering a frame at the guest's own resolution (WP2.3 step 6).
//
// The renderer draws into an image of its own rather than straight into the window. Two reasons,
// and both matter more than the extra copy costs:
//
//   * The guest expects the frame to end up in video memory, at the address FB_W_SOF1 names. A
//     title that renders geometry and then writes pixels over it, or samples what it just drew as
//     a texture, only works when the rendered frame is really there. That needs the pixels back on
//     the host, which needs somewhere to read them from.
//   * Render size and window size stop being the same number. Drawing at two or four times the
//     guest's resolution is then a change to one argument rather than a change to the design.
//
// The readback is synchronous: record, submit, wait. A frame is a megabyte or so and the guest is
// blocked on the render anyway, which is exactly what the hardware makes it do.
#pragma once

#include <cstdint>
#include <functional>
#include <string>

#include "dream/render/vk/composite.h"
#include "dream/render/vk/context.h"
#include "dream/render/vk/renderer.h"
#include "dream/render/vk/resources.h"

#include <vulkan/vulkan.h>

namespace dream::render::vk {

class Offscreen {
public:
    Offscreen() = default;
    ~Offscreen();
    Offscreen(const Offscreen&) = delete;
    Offscreen& operator=(const Offscreen&) = delete;

    // Colour and depth attachments at `width` by `height`, a render pass that leaves the colour
    // image ready to copy, and the command buffer and fence used to submit one frame.
    bool create(Context& ctx, std::uint32_t width, std::uint32_t height,
                Composite* composite = nullptr);
    // Staging images for overlay comparisons only need a sampled colour copy.
    bool create_copy(Context& ctx, std::uint32_t width, std::uint32_t height);
    bool can_composite() const noexcept { return composite_ != nullptr; }
    void destroy();

    // The render pass the renderer's pipelines are built against. Valid after create().
    VkRenderPass render_pass() const noexcept { return render_pass_; }
    VkExtent2D extent() const noexcept { return extent_; }
    std::uint32_t width() const noexcept { return extent_.width; }
    std::uint32_t height() const noexcept { return extent_.height; }

    // Draws one decoded frame. When `readback` is true (default), copies the result into the
    // host-visible readback buffer and waits for completion so pixels() is immediately valid.
    // When `readback` is false, leaves the image in SHADER_READ_ONLY_OPTIMAL on the GPU for
    // direct sampling by Presenter without stalling on vkWaitForFences.
    // `textures_ready` runs after texture preparation and before vertices are uploaded.
    bool render(Renderer& renderer, const Frame& frame, const FrameGeometry& geometry,
                bool readback = true, const std::function<void()>& textures_ready = {});

    // Original Plus: non-sprites stay 1x, then the frame is linearly enlarged and tagged sprites
    // are redrawn at the scanout size.
    bool render_hires(Renderer& renderer, const Frame& frame, const FrameGeometry& geometry,
                      Offscreen& native, Offscreen& native_before, Offscreen& output_copy,
                      Composite& composite, bool readback = true,
                      const std::function<void()>& textures_ready = {});

    // Wait for the shared renderer's resources to be reusable before drawing to another target.
    bool wait_pending();

    // Copies the last rendered image back to host memory on demand (e.g. screenshot or
    // render-to-texture hold). No-op if pixels() is already up to date.
    bool readback();

    // Direct GPU view of the colour attachment, in VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
    // after a successful render().
    VkImageView colour_view() const noexcept { return colour_.view(); }
    bool has_image() const noexcept { return has_image_; }

    // The last rendered frame as RGBA8888, width() * height() pixels, row 0 at the top. Null
    // before the first successful render() with readback or readback() call.
    const std::uint32_t* pixels() const noexcept;

    const std::string& error() const noexcept { return error_; }
    std::uint64_t frames = 0;

private:
    bool begin_commands();
    bool submit(bool readback);
    void begin_geometry(VkCommandBuffer cmd, bool clear);
    void end_pass(VkCommandBuffer cmd);
    void barrier_colour(VkCommandBuffer cmd, VkImageLayout old_layout, VkImageLayout new_layout,
                        VkAccessFlags src_access, VkAccessFlags dst_access,
                        VkPipelineStageFlags src_stage, VkPipelineStageFlags dst_stage);
    void barrier_depth(VkCommandBuffer cmd, VkImageLayout old_layout, VkImageLayout new_layout,
                       VkAccessFlags src_access, VkAccessFlags dst_access,
                       VkPipelineStageFlags src_stage, VkPipelineStageFlags dst_stage);
    bool copy_colour(VkCommandBuffer cmd, Offscreen& source);
    bool finish_readback(VkCommandBuffer cmd);

    Context* ctx_ = nullptr;
    Composite* composite_ = nullptr;
    VkExtent2D extent_{};
    VkFormat depth_format_ = VK_FORMAT_UNDEFINED;
    AttachmentImage colour_, depth_;
    VkRenderPass render_pass_ = VK_NULL_HANDLE;
    VkRenderPass load_pass_ = VK_NULL_HANDLE;
    VkFramebuffer framebuffer_ = VK_NULL_HANDLE;
    VkFramebuffer colour_framebuffer_ = VK_NULL_HANDLE;
    VkFramebuffer depth_framebuffer_ = VK_NULL_HANDLE;
    VkCommandPool pool_ = VK_NULL_HANDLE;
    VkCommandBuffer cmd_ = VK_NULL_HANDLE;
    VkFence fence_ = VK_NULL_HANDLE;
    HostBuffer readback_;
    bool have_pixels_ = false;
    bool has_image_ = false;
    bool submitted_ = false;
    std::string error_;
};

}  // namespace dream::render::vk
