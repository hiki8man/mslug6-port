#include "boot/boot_video.h"

#include "video/ninja_live.h"

#ifdef DREAM_WITH_RENDERER

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string_view>
#include <utility>

#include "dream/log.h"
#include "dream/render/background.h"
#include "dream/render/texture.h"

namespace dream::boot {

Live::Live(render::Window& host_window, render::RenderProfile profile)
    : window(host_window), profile_(profile) {}

Live::~Live() {
    if (device_)
        device_->wait_idle();
}

bool Live::start(unsigned scale_steps, bool validation, const std::string& title,
                 const Patches& patches, render::Backend backend) {
    fixed_scale_steps_ = scale_steps;
    if (!window.is_open() && !window.create(title.c_str(), 960, 720, validation, 0.0f, backend)) {
        error = window.error();
        return false;
    }
    imgui.set_crop_locked(patches.requires_full_height());
    device_ = render::frontend::make_device(backend, imgui, profile_.batching);
    if (!device_ || !device_->start(window, validation, vram_, patches.texture_transform())) {
        error = device_ ? device_->error() : "backend not compiled";
        return false;
    }
#ifdef DREAM_NINJA_LIVE
    ninja.mode =
        backend == render::Backend::Direct3D11 ? ninja_mode(profile_.submission) : NinjaMode::Off;
    const char* host = std::getenv("AW_NINJA_HLE");
    host_draw = backend == render::Backend::Direct3D11 && ninja.mode == NinjaMode::Ninja && host &&
                std::string_view(host) == "1";
#endif
    return true;
}

bool Live::report_render_error() {
    error = device_->error();
    if (!reported_error) {
        reported_error = true;
        std::fprintf(stderr, "render: %s\n", error.c_str());
    }
    return false;
}

void Live::update_presentation() {
    presentation_ = imgui.presentation();
    if (presentation_.stretch)
        window.set_aspect_ratio(0, 0);
    else
        window.set_aspect_ratio(kGuestWidth, presentation_.visible_height(kGuestHeight));
}

void Live::select_vram(const std::shared_ptr<const VideoPages>& pages) {
    if (pages == vram_pages_)
        return;
    for (std::size_t c = 0; c < kVideoChunkCount; ++c) {
        if (vram_pages_ && vram_pages_->chunks[c] == pages->chunks[c])
            continue;
        const std::size_t base = c * kVideoPagesPerChunk;
        const auto& next_chunk = *pages->chunks[c];
        const auto* prev_chunk = vram_pages_ ? vram_pages_->chunks[c].get() : nullptr;
        for (std::size_t j = 0; j < kVideoPagesPerChunk;) {
            if (prev_chunk && (*prev_chunk)[j] == next_chunk[j]) {
                ++j;
                continue;
            }
            const auto first = base + j;
            do {
                std::memcpy(vram_.data() + (base + j) * kVideoPageSize, next_chunk[j]->data(),
                            kVideoPageSize);
                ++j;
            } while (j < kVideoPagesPerChunk && (!prev_chunk || (*prev_chunk)[j] != next_chunk[j]));
            invalidate_textures(static_cast<std::uint32_t>(first * kVideoPageSize),
                                static_cast<std::uint32_t>((base + j) * kVideoPageSize));
        }
    }
    vram_pages_ = pages;
}

void Live::set_video_filter(render::VideoFilter filter) {
#ifdef DREAM_NINJA_LIVE
    need_tag_stream.store(render::uses_sprite_tags(filter));
#endif
    video_filter_ = filter;
    if (enable_sprite_tags)
        enable_sprite_tags(render::uses_sprite_tags(filter));
}

bool Live::render(VideoRender& job) {
    stress.stall(VideoStress::Point::Offscreen, job.state.frame);
    if (!device_->wait_pending())
        return report_render_error();
    select_vram(job.state.pages);
    const auto* regs = job.state.regs.data();
    const auto& stream = job.stream;
#ifdef DREAM_NINJA_LIVE
    const bool eligible = !job.writeback && !(regs[0x060 / 4] & 0x01000000u);
    const auto* batch = eligible ? job.ninja.get() : nullptr;
    auto& frame = ninja.decode(decoder, stream, job.sprite_groups, batch);
    // The job (or the presentation slot after the swap) owns the spans.
    // Never cache borrowed pointers after the device finishes recording.
    struct Release {
        render::Frame& frame;
        ~Release() { frame.release_runs(); }
    } release{frame};
#else
    decoder.reset();
    decoder.feed_stream(stream.data(), stream.size(), job.sprite_groups);
    auto& frame = decoder.frame();
#endif
    frame.texture_stride = render::texture_stride_from_regs(regs);
    const bool has_background =
        dream::render::add_background(frame, regs, vram_.data(), vram_.size());
    if (has_background)
        ++backgrounds;
    if (render::forces_point_sampling(video_filter_))
        render::force_point_sampling(frame);

    if (std::getenv("DREAM_TA_SIZE_TRACE"))
        std::fprintf(stderr, "render f=%llu words=%zu polys=%zu verts=%zu first=%08x %08x %08x\n",
                     (unsigned long long)job.state.frame, stream.size(), frame.polygon_count(),
                     frame.vertex_count(), stream.size() > 0 ? stream[0] : 0u,
                     stream.size() > 1 ? stream[1] : 0u, stream.size() > 2 ? stream[2] : 0u);
    const auto format = static_cast<dream::render::PaletteFormat>(regs[0x108 / 4] & 3u);
    if (device_->set_palette(regs + 0x1000 / 4, format))
        ++palette_changes;
    dream::render::FramebufferInfo display, target;
    const bool described = dream::render::describe_framebuffer(regs, display);
    const bool valid_target = dream::render::describe_write_framebuffer(
        regs, described ? display.width : kGuestWidth, described ? display.height : kGuestHeight,
        target);
    const bool to_texture = (regs[0x060 / 4] & 0x01000000u) != 0;
    RenderedTarget* slot =
        valid_target && !to_texture ? &target_for_write(target.address, display.address) : nullptr;
    std::function<void()> textures_ready;
    if (has_background && !job.background_patches.empty()) {
        const bool show_overscan = slot && target.width == kGuestWidth &&
                                   target.height == kGuestHeight &&
                                   !presentation_.crop.available() && !job.writeback;
        textures_ready = [&, show_overscan] {
            const auto& opaque =
                frame.lists[static_cast<unsigned>(dream::render::ListType::Opaque)];
            const auto lookup = [&](const render::Polygon& polygon) {
                return device_->texture_hash(polygon);
            };
            Patches::on_render_background(job.background_patches, frame, opaque.front(), lookup,
                                          show_overscan);
        };
    }

    render::frontend::Slot index;
    if (slot)
        index = static_cast<std::size_t>(slot - targets_.data());
    const auto extent = device_->extent();
    const auto plan = render::frontend::plan_draw(
        extent.width, extent.height, presentation_.crop, fixed_scale_steps_, video_filter_,
        !job.sprite_groups.empty(), valid_target && job.writeback, slot != nullptr, sprite_layout);
    frame.sprite_layout = plan.sprite_layout;
    frame.sprite_linear_join = plan.sprite_layout && render::joins_linear_sprites(plan.filter);
    frame.sprite_hires = render::composites_hires_sprites(plan.filter);
    const auto alpha = static_cast<float>(regs[0x11C / 4] & 0xFFu) / 255.0f;
    render::FogSettings fog{};
    render::describe_fog(regs, fog);
    render::frontend::DrawResult result;
    const render::frontend::DrawRequest request{frame, plan, index, alpha, fog, textures_ready};
    const auto status = device_->draw(request, result);
    if (result.filter_failed)
        set_video_filter(imgui.fallback_video_filter(video_filter_));
    if (status == render::frontend::DrawStatus::Skipped)
        return true;
    if (status == render::frontend::DrawStatus::Failed)
        return report_render_error();
#ifdef DREAM_NINJA_LIVE
    if (ninja.using_commands())
        ++ninja.submitted;
    if (host_draw) {
        static const bool trace = std::getenv("AW_U3_TRACE") != nullptr;
        if (trace) {
            unsigned packets = 0, omitted = 0, origins[4]{}, lists = 0, mixed = 0;
            if (batch) {
                for (const auto& item : batch->strips)
                    lists |= 1u << ((item.material[0] >> 24) & 7);
                for (const auto& run : batch->host) {
                    const auto& r = *run.strip;
                    packets += r.size();
                    ++origins[static_cast<unsigned>(r.source)];
                    omitted += r.size() - r.guest_packets;
                    if (r.guest_packets)
                        mixed |= 1u << ((r.material[0] >> 24) & 7);
                }
                if (batch->raw_strips)
                    mixed = lists;
            }
            std::fprintf(stderr,
                         "AW_U3_DRAW frame=%llu native=%zu raw=%u bypass=%u total=%zu "
                         "whole=%u segmented=%u header=%u fifo=%u sq_saved=%u pure_mask=%u "
                         "restored=%u\n",
                         static_cast<unsigned long long>(job.state.frame),
                         batch ? batch->host.size() : 0, batch ? batch->raw_strips : 0, packets,
                         batch ? std::size_t(batch->words / 8) : stream.size() / 8, origins[0],
                         origins[1], origins[2], origins[3], omitted, lists & ~mixed,
                         job.restored_strips);
        }
    }
#endif
    ++rendered;
    if (slot) {
        slot->address = target.address;
        slot->last_render = rendered;
        slot->guest_frame = job.state.frame;
        std::swap(slot->stream, job.stream);
#ifdef DREAM_NINJA_LIVE
        slot->source = batch && !batch->host.empty() ? job.ninja : nullptr;
#endif
        slot->sprite_groups = std::move(job.sprite_groups);
        slot->width = result.width;
        slot->height = result.height;
        slot->sprite_fallbacks.assign(result.fallbacks.begin(), result.fallbacks.end());
        slot->sprite_cache = result.cache;
        slot->requested_sprite_level = result.requested_level;
        slot->active_sprite_level = result.active_level;
        slot->filtered_sprite_quads = result.filtered_quads;
        slot->sprite_filter = plan.filter;
        if (shown_target_ == slot) {
            shown.width = result.width;
            shown.height = result.height;
        }
    }
    if (plan.writeback && result.pixels)
        write_back(target, result.pixels, result.width, result.height, *job.writeback, to_texture);
    return true;
}

Live::RenderedTarget* Live::rendered_target(std::uint32_t address) {
    for (auto& slot : targets_) {
        if (slot.last_render && slot.address == address)
            return &slot;
    }
    return nullptr;
}

Live::RenderedTarget& Live::target_for_write(std::uint32_t address, std::uint32_t scanout) {
    if (auto* slot = rendered_target(address))
        return *slot;
    RenderedTarget* oldest = nullptr;
    for (auto& slot : targets_) {
        if (!slot.last_render)
            return slot;
        if (&slot != shown_target_ && slot.address != scanout &&
            (!oldest || slot.last_render < oldest->last_render))
            oldest = &slot;
    }
    return *oldest;
}

const std::uint32_t* Live::frame_pixels() {
    if (!shown_target_)
        return pixels.data();
    return device_->readback(static_cast<std::size_t>(shown_target_ - targets_.data()));
}

SlotData Live::save_frame() {
    SlotFrame frame{shown, guest_frame, have_frame, shown_target_ || showing_saved_};
    std::span<const std::uint32_t> source;
    if (have_frame && !shown.blanked) {
        const auto* src = frame_pixels();
        if (!src)
            return {};
        source = {src, static_cast<std::size_t>(shown.width) * shown.height};
    }
    // The in-memory slot and the writer share this immutable image. Keep the
    // previous save usable if readback, validation or allocation fails.
    auto next = frame.encode(source);
    if (next)
        saved_ = next;
    return next;
}

SlotData Live::reset_for_load(SlotData from_disk) {
    const auto& image = from_disk ? from_disk : saved_;
    SlotFrame frame;
    std::vector<std::uint32_t> restored;
    if (!image || !frame.decode(*image, &restored) || !device_->wait_pending())
        return {};
    device_->wait_idle();
    saved_ = image;
    pixels = std::move(restored);
    shown_target_ = nullptr;
    targets_ = {};
    // The next select_vram refreshes every page and invalidates the entire
    // texture range, even if no guest writes have occurred since the restore.
    vram_pages_.reset();
    pending_requests_ = 0;
    fps_mark = {};
    shown = frame.shown;
    guest_frame = frame.frame;
    have_frame = frame.valid;
    showing_saved_ = frame.offscreen;
    return saved_;
}

void Live::show_slot_notice(SlotNotice notice, unsigned number) {
    switch (notice) {
        case SlotNotice::Selected:
            notice_key_ = "state.slot_name";
            break;
        case SlotNotice::SelectionFailed:
            notice_key_ = "state.selection_failed";
            break;
        case SlotNotice::Saving:
            notice_key_ = "state.saving";
            break;
        case SlotNotice::Saved:
            notice_key_ = "state.saved";
            break;
        case SlotNotice::DiskFailed:
            notice_key_ = "state.disk_failed";
            break;
        case SlotNotice::Incompatible:
            notice_key_ = "state.incompatible";
            break;
        case SlotNotice::UnsupportedFormat:
            notice_key_ = "state.format_failed";
            break;
        case SlotNotice::Corrupt:
            notice_key_ = "state.integrity_failed";
            break;
        case SlotNotice::InvalidLayout:
            notice_key_ = "state.layout_failed";
            break;
        case SlotNotice::InvalidResume:
            notice_key_ = "state.resume_failed";
            break;
        case SlotNotice::InvalidPreview:
            notice_key_ = "state.preview_failed";
            break;
        case SlotNotice::Loaded:
            notice_key_ = "state.loaded";
            break;
        case SlotNotice::Upgraded:
            notice_key_ = "state.upgraded";
            break;
        case SlotNotice::UpgradeFailed:
            notice_key_ = "state.upgrade_failed";
            break;
        case SlotNotice::Empty:
            notice_key_ = "state.empty";
            break;
        case SlotNotice::Failed:
            notice_key_ = "state.failed";
            break;
        default:
            return;
    }
    const std::string_view key = notice_key_;
    const bool failed = key.ends_with("failed") || notice == SlotNotice::Incompatible;
    if (failed)
        DREAM_LOG_WARN(State, "%s slot=%u", notice_key_, number);
    else
        DREAM_LOG_INFO(State, "%s slot=%u", notice_key_, number);
    notice_slot_ = number;
    notice_until_ =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(failed ? 3500 : 1500);
}

void Live::invalidate_textures(std::uint32_t begin, std::uint32_t end) {
    device_->invalidate(begin, end);
}

Live::TextureCounts Live::texture_counts() {
    return device_->texture_counts();
}

void Live::write_back(const dream::render::FramebufferInfo& target, const std::uint32_t* source,
                      std::uint32_t width, std::uint32_t height, dream::mem::DcMemory& memory,
                      bool to_texture) {
    const auto w = to_texture ? std::min(target.width, width) : width;
    const auto h = to_texture ? std::min(target.height, height) : height;
    if (!dream::render::encode_framebuffer(target, source, w, h, memory.vram(),
                                           dream::mem::DcMemory::kVramSize, width))
        return;
    if (to_texture)
        ++texture_renders;
    else
        ++written_back;
    const std::uint32_t bytes =
        (target.width + target.modulus) * target.height * bytes_per_written_pixel(target);
    memory.mark_vram_dirty_range(target.address, target.address + bytes);
    if (to_texture || !std::getenv("DREAM_NO_WRITEBACK_INVALIDATE"))
        invalidate_textures(target.address, target.address + bytes);
}

dream::render::ui::ImGuiOverlay::Actions Live::present(const VideoState& display, unsigned requests,
                                                       bool show_menu) {
    dream::render::ui::ImGuiOverlay::Actions actions{};
    guest_frame = display.frame;
    if (requests & VideoQueue::ToggleFps) {
        show_fps = !show_fps;
        fps_mark = {};
    }
    pending_requests_ |= requests & (VideoQueue::Screenshot | VideoQueue::Capture);
    update_counter(display.guest_cycles);

    dream::render::FramebufferInfo fb;
    const bool described = dream::render::describe_framebuffer(display.regs.data(), fb);

    have_frame = false;
    shown_target_ = described && fb.enabled && !fb.blanked ? rendered_target(fb.address) : nullptr;
    // A guest can scan out the same offscreen buffer for several VBlanks
    // before it draws again. Its VRAM copy is absent without writeback.
    showing_saved_ = showing_saved_ && !shown_target_ && described && fb.enabled && !fb.blanked;
    if (fb.blanked) {
        shown = fb;
        if (!described) {
            shown.width = kGuestWidth;
            shown.height = kGuestHeight;
        }
        have_frame = true;
    } else if (shown_target_) {
        shown = fb;
        shown.width = shown_target_->width;
        shown.height = shown_target_->height;
        have_frame = true;
    } else if (showing_saved_) {
        have_frame = true;
    } else if (described && fb.enabled) {
        select_vram(display.pages);
        if (dream::render::decode_framebuffer(fb, vram_.data(), vram_.size(), pixels)) {
            shown = fb;
            have_frame = true;
            ++decoded_frames;
        }
    }
    if (!have_frame)
        return actions;

    stress.stall(VideoStress::Point::Present, display.frame);
    const auto next = presented + 1;
    const bool capture_presented =
        shot_presented && ((pending_requests_ & (VideoQueue::Screenshot | VideoQueue::Capture)) ||
                           (screenshot_at && next == screenshot_at) ||
                           (screenshot_every && next >= screenshot_next &&
                            next >= (screenshot_at ? screenshot_at : 0)) ||
                           (capture_at && next == capture_at));
    const auto draw = draw_window(show_menu, false, capture_presented);
    if (!draw)
        return actions;
    actions = *draw;
    ++presented;
    if (pending_requests_ & VideoQueue::Screenshot)
        screenshot();
    if (pending_requests_ & VideoQueue::Capture)
        capture(display);
    pending_requests_ = 0;
    if (screenshot_at && presented == screenshot_at)
        screenshot();
    if (screenshot_every && presented >= screenshot_next && presented > 0 &&
        presented >= (screenshot_at ? screenshot_at : 0)) {
        screenshot_next = presented + screenshot_every;
        screenshot();
    }
    if (capture_at && presented == capture_at)
        capture(display);
    return actions;
}

dream::render::ui::ImGuiOverlay::Actions Live::redraw(bool show_menu, bool dim_background,
                                                      unsigned requests) {
    if (requests & VideoQueue::ToggleFps) {
        show_fps = !show_fps;
        fps_mark = {};
    }
    return draw_window(show_menu, dim_background, false)
        .value_or(render::ui::ImGuiOverlay::Actions{});
}

std::optional<render::ui::ImGuiOverlay::Actions> Live::draw_window(bool show_menu, bool paused,
                                                                   bool capture_presented) {
    if (notice_key_ && std::chrono::steady_clock::now() >= notice_until_)
        notice_key_ = nullptr;
    const render::frontend::Scanout frame{
        window,
        {show_menu, paused, show_fps, fps_shown, speed_shown, notice_key_, notice_slot_},
        have_frame && !shown.blanked && !shown_target_ ? frame_pixels() : nullptr,
        shown.width,
        shown.height,
        presentation_,
        video_filter_ != render::VideoFilter::SpriteXbrzAuto,
        capture_presented};
    render::frontend::Slot index;
    if (shown_target_)
        index = static_cast<std::size_t>(shown_target_ - targets_.data());
    return device_->present(frame, index, [&] {
        targets_ = {};
        if (shown_target_) {
            shown_target_ = nullptr;
            have_frame = false;
        }
    });
}

void Live::update_counter(std::uint64_t guest_cycles) {
    const auto now = std::chrono::steady_clock::now();
    const double guest_s = static_cast<double>(guest_cycles) / 200e6;
    if (fps_mark == std::chrono::steady_clock::time_point{}) {
        fps_mark = now;
        fps_frames_at_mark = presented;
        fps_guest_at_mark = guest_s;
        return;
    }
    const double elapsed = std::chrono::duration<double>(now - fps_mark).count();
    if (elapsed < 0.5)
        return;
    fps_shown = static_cast<double>(presented - fps_frames_at_mark) / elapsed;
    speed_shown = (guest_s - fps_guest_at_mark) / elapsed;
    fps_mark = now;
    fps_frames_at_mark = presented;
    fps_guest_at_mark = guest_s;
}

unsigned Live::bytes_per_written_pixel(const dream::render::FramebufferInfo& info) {
    switch (info.format) {
        case dream::render::FramebufferFormat::Rgb888:
            return 3;
        case dream::render::FramebufferFormat::Argb8888:
            return 4;
        default:
            return 2;
    }
}

}  // namespace dream::boot

#endif  // DREAM_WITH_RENDERER
