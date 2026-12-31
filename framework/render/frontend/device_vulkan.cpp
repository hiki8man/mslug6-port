#include <array>
#include <cstdio>
#include <memory>
#include <utility>

#include "dream/render/frontend/device.h"
#include "dream/render/frontend/presenter.h"
#include "dream/render/vk/composite.h"
#include "dream/render/vk/offscreen.h"
#include "dream/render/vk/renderer.h"
#include "dream/render/vk/resources.h"
#include "dream/render/vk/swapchain.h"

namespace dream::render::frontend {
namespace {
static_assert(kTargetCapacity <= vk::Presenter::kMaxExternalViews);

class VulkanDevice final : public Device {
public:
    explicit VulkanDevice(ui::ImGuiOverlay& menu) : overlay_(menu) {}

    ~VulkanDevice() override { wait_idle(); }

    bool start(Window& window, bool, std::span<const std::uint8_t> vram,
               TextureTransform transform) override {
        if (!window.has_vulkan()) {
            error_ = "Vulkan swapchain unavailable";
            return false;
        }
        swapchain_ = &window.vulkan();
        auto& context = swapchain_->context();
        if (!scratch_.create(context, kGuestWidth, kGuestHeight))
            error_ = scratch_.error();
        else if (!renderer_.create(context, scratch_.render_pass()))
            error_ = renderer_.error();
        else if (!presenter_.create(context, swapchain_->render_pass()))
            error_ = presenter_.error();
        else if (!overlay_.init(window))
            error_ = "Vulkan overlay initialization failed";
        else {
            renderer_.textures().set_texture_transform(std::move(transform));
            renderer_.set_memory(vram.data(), vram.size(), nullptr, PaletteFormat::Argb1555);
            std::printf("window: %s\n", context.caps().device_name.c_str());
            return true;
        }
        return false;
    }

    void wait_idle() override {
        if (swapchain_ && swapchain_->context().device())
            vkDeviceWaitIdle(swapchain_->context().device());
        slot_targets_.fill(nullptr);
    }

    bool wait_pending() override {
        vk::Offscreen* pending = slot_targets_[renderer_.next_slot()];
        if (!pending || pending->wait_pending())
            return true;
        error_ = pending->error();
        return false;
    }

    PresentationRect extent() const override {
        const auto size = swapchain_->extent();
        return {0, 0, size.width, size.height};
    }
    void invalidate(std::uint32_t begin, std::uint32_t end) override {
        renderer_.textures().invalidate_range(begin, end);
    }
    bool set_palette(const std::uint32_t* words, PaletteFormat format) override {
        return renderer_.textures().set_palette(words, format);
    }
    std::uint64_t texture_hash(const Polygon& polygon) const override {
        return renderer_.texture_hash(polygon);
    }
    TextureCounts texture_counts() override {
        const auto& cache = renderer_.textures();
        return {cache.decoded, cache.failed, cache.overwritten};
    }

    DrawStatus draw(const DrawRequest& request, DrawResult& result) override {
        const auto& plan = request.plan;
        vk::FrameGeometry geometry{};
        geometry.alpha_ref = request.alpha_ref;
        geometry.fog = request.fog;
        renderer_.filter_sprites = false;
        auto* image = &scratch_;
        std::unique_ptr<vk::Offscreen> replacement;
        bool hires = request.target && request.frame.sprite_hires &&
                     (plan.width != kGuestWidth || plan.height != kGuestHeight);
        if (hires && !prepare_layers(plan.width, plan.height)) {
            // Sampled depth and composite targets are optional. Keep the normal draw alive.
            result.filter_failed = true;
            hires = false;
        }
        if (request.target) {
            image = images_[*request.target].get();
            if (!image || image->width() != plan.width || image->height() != plan.height ||
                (hires && !image->can_composite())) {
                replacement = std::make_unique<vk::Offscreen>();
                auto& context = swapchain_->context();
                if (!replacement->create(context, plan.width, plan.height,
                                         hires ? &composite_ : nullptr)) {
                    error_ = replacement->error();
                    if (hires) {
                        result.filter_failed = true;
                        hires = false;
                    }
                    if (!image)
                        return DrawStatus::Failed;
                    replacement.reset();
                } else {
                    // The old target can be sampled by a present after its draw fence.
                    if (image && vkQueueWaitIdle(context.queue()) != VK_SUCCESS) {
                        error_ = "could not retire the old Vulkan target";
                        return DrawStatus::Failed;
                    }
                    image = replacement.get();
                }
            }
            const auto filter = plan.sprites(image->width());
            result.requested_level = filter.level;
            if (filter.level && !result.filter_failed) {
                renderer_.filter_sprites =
                    renderer_.textures().prepare_sprite_filter(filter.algorithm, filter.level);
                result.filter_failed = !renderer_.filter_sprites;
            }
            if (!result.filter_failed)
                geometry.integer_texture_step = plan.integer_step(image->width());
        }
        const bool drawn = hires ? image->render_hires(renderer_, request.frame, geometry, native_,
                                                       native_before_, *output_copy_, composite_,
                                                       plan.writeback, request.textures_ready)
                                 : image->render(renderer_, request.frame, geometry, plan.writeback,
                                                 request.textures_ready);
        if (!drawn) {
            error_ = image->error();
            return DrawStatus::Failed;
        }
        slot_targets_[renderer_.frame_slot()] = image;
        if (replacement) {
            auto& previous = images_[*request.target];
            if (previous) {
                for (auto& target : slot_targets_) {
                    if (target == previous.get())
                        target = nullptr;
                }
                presenter_.release_external(previous->colour_view());
            }
            previous = std::move(replacement);
        }
        result.width = image->width();
        result.height = image->height();
        if (request.target) {
            result.fallbacks = renderer_.sprite_fallbacks();
            result.cache = renderer_.textures().sprite_cache_stats();
            result.filtered_quads = renderer_.filtered_sprite_quads();
            result.active_level = renderer_.filter_sprites ? result.cache.level : 0;
        }
        if (plan.writeback)
            result.pixels = image->pixels();
        return DrawStatus::Complete;
    }

    PresentResult present(const Scanout& frame, Slot target,
                          const std::function<void()>&) override {
        presenter_.presentation = frame.presentation;
        presenter_.smooth = frame.smooth;
        const auto view = target ? images_[*target]->colour_view() : VK_NULL_HANDLE;
        return Presenter{frame, overlay_}.present_vulkan(presenter_, view,
                                                         {kGuestWidth, kGuestHeight});
    }
    const std::uint32_t* readback(std::size_t slot) override {
        auto& image = *images_[slot];
        return image.readback() ? image.pixels() : nullptr;
    }
    bool read_presented(std::vector<std::uint8_t>& rgb, std::uint32_t& width,
                        std::uint32_t& height) override {
        return swapchain_->read_pixels(rgb, width, height);
    }

private:
    // Native, sprite-free games need neither the extra attachments nor the composite pipelines.
    bool prepare_layers(std::uint32_t width, std::uint32_t height) {
        auto& context = swapchain_->context();
        if (!layers_ready_) {
            if (!composite_.create(context, vk::pick_depth_format(context.physical_device()))) {
                error_ = composite_.error();
                return false;
            }
            if (!native_.create(context, kGuestWidth, kGuestHeight, &composite_)) {
                error_ = native_.error();
                return false;
            }
            if (!native_before_.create_copy(context, kGuestWidth, kGuestHeight)) {
                error_ = native_before_.error();
                return false;
            }
            layers_ready_ = true;
        }
        if (output_copy_ && output_copy_->width() == width && output_copy_->height() == height)
            return true;
        auto copy = std::make_unique<vk::Offscreen>();
        if (!copy->create_copy(context, width, height)) {
            error_ = copy->error();
            return false;
        }
        // The other in-flight slot may still sample this shared comparison image.
        if (output_copy_ && vkQueueWaitIdle(context.queue()) != VK_SUCCESS) {
            error_ = "could not retire the old Vulkan comparison image";
            return false;
        }
        output_copy_ = std::move(copy);
        return true;
    }

    vk::Swapchain* swapchain_ = nullptr;
    bool layers_ready_ = false;
    vk::Composite composite_;
    vk::Renderer renderer_;
    vk::Presenter presenter_;
    std::array<std::unique_ptr<vk::Offscreen>, kTargetCapacity> images_;
    vk::Offscreen scratch_;
    vk::Offscreen native_;
    vk::Offscreen native_before_;
    std::unique_ptr<vk::Offscreen> output_copy_;
    std::array<vk::Offscreen*, vk::Renderer::kFramesInFlight> slot_targets_{};
    ui::OverlayDevice overlay_;
};
}  // namespace

std::unique_ptr<Device> make_vulkan_device(ui::ImGuiOverlay& menu) {
    return std::make_unique<VulkanDevice>(menu);
}
}  // namespace dream::render::frontend
