#include "boot/boot_video.h"

#ifdef DREAM_WITH_RENDERER
#include <algorithm>
#include <cstdio>
#include <string>

namespace dream::boot {
namespace {
const char* sprite_fallback_name(render::SpriteFallback reason) {
    using Fallback = render::SpriteFallback;
    switch (reason) {
        case Fallback::None:
            return "none";
        case Fallback::TileLayout:
            return "tile_layout";
        case Fallback::QuadGeometry:
            return "quad_geometry";
        case Fallback::TileRead:
            return "tile_read";
        case Fallback::NoPipeline:
            return "pipeline_unavailable";
        case Fallback::ImageTooLarge:
            return "image_exceeds_byte_limit";
        case Fallback::CacheByteLimit:
            return "cache_byte_limit";
        case Fallback::CacheEntryLimit:
            return "cache_entry_limit";
        case Fallback::StagingAllocation:
            return "staging_allocation";
        case Fallback::ComputeDescriptor:
            return "compute_descriptor";
        case Fallback::SamplerCreation:
            return "sampler_creation";
        case Fallback::ImageAllocation:
            return "image_allocation";
        case Fallback::SampledDescriptor:
            return "sampled_descriptor";
    }
    return "unknown";
}

}  // namespace

void Live::screenshot() {
    char name[64];
    std::snprintf(name, sizeof name, "screenshot-%03u.ppm", screenshots++);
    screenshot_to(name);
    std::printf("wrote %s: presented frame %llu, guest frame %llu\n", name,
                static_cast<unsigned long long>(presented),
                static_cast<unsigned long long>(guest_frame));
}

void Live::screenshot_to(const std::string& name) {
    if (shot_presented) {
        std::vector<std::uint8_t> px;
        std::uint32_t w = 0, h = 0;
        const bool read = device_->read_presented(px, w, h);
        if (read) {
            if (FILE* pf = std::fopen(name.c_str(), "wb")) {
                std::fprintf(pf, "P6\n%u %u\n255\n", w, h);
                std::fwrite(px.data(), 1, px.size(), pf);
                std::fclose(pf);
            }
            return;
        }
        std::fprintf(stderr, "could not read the presented image back\n");
        return;
    }
    const std::uint32_t* src = shown.blanked ? nullptr : frame_pixels();
    if (!src && !shown.blanked)
        return;
    FILE* f = std::fopen(name.c_str(), "wb");
    if (!f)
        return;
    std::fprintf(f, "P6\n%u %u\n255\n", shown.width, shown.height);
    const std::size_t n = static_cast<std::size_t>(shown.width) * shown.height;
    for (std::size_t i = 0; i < n; ++i) {
        const std::uint32_t p = src ? src[i] : 0u;
        const unsigned char rgb[3] = {static_cast<unsigned char>(p),
                                      static_cast<unsigned char>(p >> 8),
                                      static_cast<unsigned char>(p >> 16)};
        std::fwrite(rgb, 1, 3, f);
    }
    std::fclose(f);
}

void Live::capture(const VideoState& display) {
    char stem[64];
    std::snprintf(stem, sizeof stem, "capture-%03u", captures++);
    screenshot_to(std::string(stem) + ".ppm");
    auto words = shown_target_ ? shown_target_->stream.size() : 0;
#ifdef DREAM_NINJA_LIVE
    if (shown_target_ && shown_target_->source)
        words = shown_target_->source->words;
#endif
    if (words) {
        const auto& original = shown_target_->stream;
#ifdef DREAM_NINJA_LIVE
        std::vector<std::uint32_t> expanded;
        if (shown_target_->source) {
            expanded = shown_target_->source->expanded(original);
        }
        const auto& stream = shown_target_->source ? expanded : original;
#else
        const auto& stream = original;
#endif
        if (FILE* f = std::fopen((std::string(stem) + ".ta").c_str(), "wb")) {
            std::fwrite(stream.data(), sizeof(std::uint32_t), stream.size(), f);
            std::fclose(f);
        }
        if (FILE* f = std::fopen((std::string(stem) + ".ta.sprites").c_str(), "wb")) {
            const auto& tags = shown_target_->sprite_groups;
            if (!tags.empty())
                std::fwrite(tags.data(), sizeof(std::uint32_t), tags.size(), f);
            std::fclose(f);
        }
    }
    if (FILE* f = std::fopen((std::string(stem) + ".vram").c_str(), "wb")) {
        for (const auto& chunk : display.pages->chunks)
            for (const auto& page : *chunk) std::fwrite(page->data(), 1, page->size(), f);
        std::fclose(f);
    }
    if (FILE* f = std::fopen((std::string(stem) + ".vram.regs").c_str(), "wb")) {
        std::fwrite(display.regs.data(), sizeof(std::uint32_t), display.regs.size(), f);
        std::fclose(f);
    }
    if (FILE* f = std::fopen((std::string(stem) + ".txt").c_str(), "w")) {
        std::fprintf(f, "guest frame %llu, presented frame %llu\n",
                     static_cast<unsigned long long>(guest_frame),
                     static_cast<unsigned long long>(presented));
        std::fprintf(f, "renders %llu, backgrounds %llu, written back %llu\n",
                     static_cast<unsigned long long>(rendered),
                     static_cast<unsigned long long>(backgrounds),
                     static_cast<unsigned long long>(written_back));
        const auto counts = texture_counts();
        std::fprintf(f, "textures: %u decoded, %u failed, %u overwritten\n", counts.decoded,
                     counts.failed, counts.overwritten);
        std::fprintf(f, "display: %s\n", shown.describe().c_str());
        const char* source = shown_target_ ? "the renderer" : "video memory";
        std::fprintf(f, "source: %s\n", shown.blanked ? "video blank" : source);
        std::fprintf(f, "parameter words: %zu\n", words);
        if (shown_target_) {
            const auto& target = *shown_target_;
            const auto& cache = target.sprite_cache;
            const auto tagged =
                std::count_if(target.sprite_groups.begin(), target.sprite_groups.end(),
                              [](std::uint32_t group) { return group != 0; });
            const char* status = "disabled";
            if (target.active_sprite_level != 0)
                status = target.active_sprite_level == target.requested_sprite_level
                             ? "active"
                             : "lower_level_pipeline";
            else if (render::uses_sprite_tags(target.sprite_filter))
                status = target.requested_sprite_level ? "pipeline_unavailable" : "no_tagged_draws";
            using render::VideoFilter;
            const char* filter_name = "Sprite filter";
            if (target.sprite_filter == VideoFilter::SpriteXbrzAuto ||
                target.sprite_filter == VideoFilter::SpriteXbrz2x)
                filter_name = "xBRZ";
            else if (target.sprite_filter == VideoFilter::LinearSoftening)
                filter_name = "Linear Softening";
            else if (target.sprite_filter == VideoFilter::Joined)
                filter_name = "Linear Join";
            else if (target.sprite_filter == VideoFilter::OriginalPlus)
                filter_name = "Original Plus";
            else if (target.sprite_filter == VideoFilter::NoSoftening)
                filter_name = "Softening Off";
            std::fprintf(f,
                         "%s: %s, render guest frame %llu, requested LV%u, active LV%u, "
                         "%zu tagged packets, %zu filtered quads, %zu fallback quads\n",
                         filter_name, status, static_cast<unsigned long long>(target.guest_frame),
                         target.requested_sprite_level, target.active_sprite_level,
                         static_cast<std::size_t>(tagged), target.filtered_sprite_quads,
                         target.sprite_fallbacks.size());
            if (render::supports_advanced_filters(window.backend()))
                std::fprintf(f,
                             "%s cache: resident LV%u, %zu -> %zu / %zu RGBA bytes, "
                             "%zu / %zu entries, %llu uploads, reset after limit: %s\n",
                             filter_name, cache.level, cache.start_bytes, cache.bytes,
                             cache.byte_limit, cache.entries, cache.entry_limit,
                             static_cast<unsigned long long>(cache.uploads),
                             cache.reset_after_limit ? "yes" : "no");
            for (const auto& fallback : target.sprite_fallbacks) {
                std::fprintf(f,
                             "%s fallback: %s, vertex %u, group %u, TCW 0x%08x, "
                             "requested RGBA bytes %zu\n",
                             filter_name, sprite_fallback_name(fallback.reason),
                             fallback.first_vertex, fallback.group, fallback.tcw,
                             fallback.requested_bytes);
            }
        } else {
            std::fprintf(f, "Sprite filter: no rendered frame for this scanout\n");
        }
        std::fclose(f);
    }
    std::printf("captured %s.{ppm,ta,vram,vram.regs,txt} at guest frame %llu\n", stem,
                static_cast<unsigned long long>(guest_frame));
}

}  // namespace dream::boot
#endif
