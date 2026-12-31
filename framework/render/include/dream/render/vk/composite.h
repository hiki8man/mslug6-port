// Original Plus helpers: linearly enlarge the 1x frame, upsample depth, and restore overlays.
#pragma once

#include <array>
#include <cstdint>
#include <string>

#include "dream/render/vk/context.h"

#include <vulkan/vulkan.h>

namespace dream::render::vk {

class Composite {
public:
    static constexpr std::size_t kSlots = 2;

    Composite() = default;
    ~Composite();
    Composite(const Composite&) = delete;
    Composite& operator=(const Composite&) = delete;

    bool create(Context& ctx, VkFormat depth_format);
    void destroy();

    VkRenderPass colour_pass() const noexcept { return colour_pass_; }
    VkRenderPass depth_pass() const noexcept { return depth_pass_; }

    // Update a retired frame slot once, before recording any of its passes. An interleaved
    // sprite/overlay frame can bind the same sets repeatedly.
    void bind_sources(std::size_t slot, VkImageView native, VkImageView depth, VkImageView before,
                      VkImageView output);
    void blit(VkCommandBuffer cmd, std::size_t slot, VkFramebuffer destination, VkExtent2D extent);
    void copy_depth(VkCommandBuffer cmd, std::size_t slot, VkFramebuffer destination,
                    VkExtent2D extent);
    void restore(VkCommandBuffer cmd, std::size_t slot, VkFramebuffer destination,
                 VkExtent2D extent);

    const std::string& error() const noexcept { return error_; }

private:
    void write_image(VkDescriptorSet set, std::uint32_t binding, VkSampler sampler,
                     VkImageView view, VkImageLayout layout);
    void draw_fullscreen(VkCommandBuffer cmd, VkPipeline pipeline, VkPipelineLayout layout,
                         VkDescriptorSet set, VkRenderPass pass, VkFramebuffer framebuffer,
                         VkExtent2D extent);

    Context* ctx_ = nullptr;
    VkSampler linear_ = VK_NULL_HANDLE;
    VkSampler nearest_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout blit_layout_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout restore_layout_ = VK_NULL_HANDLE;
    VkDescriptorPool pool_ = VK_NULL_HANDLE;
    std::array<VkDescriptorSet, kSlots> blit_sets_{};
    std::array<VkDescriptorSet, kSlots> depth_sets_{};
    std::array<VkDescriptorSet, kSlots> restore_sets_{};
    VkPipelineLayout blit_pipeline_layout_ = VK_NULL_HANDLE;
    VkPipelineLayout restore_pipeline_layout_ = VK_NULL_HANDLE;
    VkShaderModule vs_ = VK_NULL_HANDLE;
    VkShaderModule blit_fs_ = VK_NULL_HANDLE;
    VkShaderModule restore_fs_ = VK_NULL_HANDLE;
    VkShaderModule depth_fs_ = VK_NULL_HANDLE;
    VkRenderPass colour_pass_ = VK_NULL_HANDLE;
    VkRenderPass depth_pass_ = VK_NULL_HANDLE;
    VkPipeline blit_pipeline_ = VK_NULL_HANDLE;
    VkPipeline restore_pipeline_ = VK_NULL_HANDLE;
    VkPipeline depth_pipeline_ = VK_NULL_HANDLE;
    std::string error_;
};

}  // namespace dream::render::vk
