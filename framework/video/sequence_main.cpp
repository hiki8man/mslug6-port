// Offline inspection and GPU replay. No game, guest system or live VRAM is needed.
#include <algorithm>
#include <cstdio>
#include <fstream>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "dream/render/background.h"
#include "dream/render/display_list.h"
#include "dream/render/texture.h"
#include "dream/runtime/mem/dc_memory.h"
#ifdef DREAM_WITH_RENDERER
#include "dream/render/frontend/device.h"
#endif

#include "video/ninja_commands.h"
#include "video/render_sequence.h"

namespace {
using namespace dream;
using boot::SequenceDraw;
constexpr auto kSize = mem::DcMemory::kVramSize;

#ifdef DREAM_WITH_RENDERER
void write_ppm(const std::string& prefix, const SequenceDraw& draw,
               const render::frontend::DrawResult& image) {
    char suffix[32];
    std::snprintf(suffix, sizeof suffix, "-%03u-%s.ppm", draw.index,
                  draw.target.texture ? "rtt" : "frame");
    const auto path = prefix + suffix;
    auto w = image.width, h = image.height;
    if (draw.target.texture) {
        w = std::min(w, draw.target.width);
        h = std::min(h, draw.target.height);
    }
    std::ofstream out(path, std::ios::binary);
    out << "P6\n" << w << ' ' << h << "\n255\n";
    std::vector<char> row(w * 3);
    for (unsigned y = 0; y < h; ++y) {
        for (unsigned x = 0; x < w; ++x) {
            const auto pixel = image.pixels[y * image.width + x];
            for (unsigned i = 0; i < 3; ++i)
                row[3 * x + i] = static_cast<char>((pixel >> (8 * i)) & 255u);
        }
        out.write(row.data(), static_cast<std::streamsize>(row.size()));
    }
    out.close();
    if (!out)
        throw std::runtime_error("cannot write " + path);
    std::printf("wrote %s\n", path.c_str());
}

void replay(std::istream& input, std::vector<std::uint8_t>& vram, const std::string& prefix,
            const std::string& backend, render::Frame* commands) {
    using namespace render::frontend;
    const auto api = backend.empty() ? render::kDefaultBackend : render::parse_backend(backend);
    if (std::find(render::kBackends.begin(), render::kBackends.end(), api) ==
        render::kBackends.end())
        throw std::runtime_error("unavailable renderer " + backend);
    render::Window window;
    if (!window.create("PVR sequence", 640, 480, false, 0.f, api, true))
        throw std::runtime_error(window.error());
    render::ui::ImGuiOverlay menu;
    auto device = make_device(api, menu);
    if (!device || !device->start(window, false, vram, {}))
        throw std::runtime_error(device ? device->error() : "no render device");
    std::printf("backend=%s\n", render::backend_key(api));
    DrawPlan plan;
    plan.writeback = true;
    render::DisplayList decoder;
    const std::function<void()> ready;
    boot::read_sequence(input, vram, [&](const SequenceDraw& draw) {
        if (!device->wait_pending())
            throw std::runtime_error(device->error());
        // Includes uploads and the previous draw's encoded texture, even on
        // backends with cached texels at the same address and format.
        device->invalidate(0, kSize);
        const auto* regs = draw.regs.data();
        if (!commands) {
            decoder.reset();
            decoder.feed_stream(draw.words.data(), draw.words.size());
        }
        auto& frame = commands ? *commands : decoder.frame();
        frame.texture_stride = render::texture_stride_from_regs(regs);
        render::add_background(frame, regs, vram.data(), vram.size());
        device->set_palette(regs + 0x1000 / 4,
                            static_cast<render::PaletteFormat>(regs[0x108 / 4] & 3u));
        render::FogSettings fog;
        render::describe_fog(regs, fog);
        const auto alpha = static_cast<float>(regs[0x11C / 4] & 0xFFu) / 255.f;
        DrawResult output;
        const DrawRequest request{frame, plan, {}, alpha, fog, ready};
        if (device->draw(request, output) != DrawStatus::Complete || !output.pixels ||
            !output.width || !output.height)
            throw std::runtime_error("failed to read draw " + std::to_string(draw.index) + " " +
                                     device->error());
        const std::size_t pixels = static_cast<std::size_t>(output.width) * output.height;
        draw.write_texture(vram, {output.pixels, pixels}, output.width, output.height);
        write_ppm(prefix, draw, output);
    });
    device->wait_idle();
}
#endif

std::optional<render::Frame> inspect(std::istream& input, std::vector<std::uint8_t>& vram,
                                     const std::string& path) {
    std::optional<render::Frame> commands;
    render::DisplayList decoder;
    unsigned textures = 0;
    boot::read_sequence(input, vram, [&](const SequenceDraw& draw) {
        if (draw.index == 0)
            std::printf("vblank=%llu draws=%u\n", static_cast<unsigned long long>(draw.frame),
                        draw.count);
        decoder.reset();
        decoder.feed_stream(draw.words.data(), draw.words.size());
        const auto& frame = decoder.frame();
        if (!path.empty()) {
            std::ifstream file(path, std::ios::binary);
            if (!file)
                throw std::runtime_error("cannot open " + path);
            commands = boot::verify_ninja_commands(file, draw, frame);
            std::printf("verified Ninja commands=%u vertices=%zu\n", commands->strips,
                        commands->vertices.size());
        }
        textures += draw.target.texture;
        std::printf("%03u cycles=%llu %s %s words=%zu polygons=%zu vertices=%zu unknown=%u\n",
                    draw.index, static_cast<unsigned long long>(draw.cycles),
                    draw.target.texture ? "RTT" : "FB", draw.target.describe().c_str(),
                    draw.words.size(), frame.polygon_count(), frame.vertices.size(),
                    frame.unknown_parameters);
    });
    std::printf("rtt=%u\n", textures);
    return commands;
}
}  // namespace

int main(int argc, char** argv) {
    if (argc < 2 || std::string_view(argv[1]) == "--help") {
        std::printf(
            "usage: dream_render_sequence FILE [--commands FILE.awcm] "
            "[--inspect | --out PREFIX [--backend NAME]]\n");
        return argc < 2 ? 2 : 0;
    }
    try {
        std::string prefix, backend, path;
        bool check_only = false;
        for (int i = 2; i < argc; ++i) {
            const std::string_view key = argv[i];
            if (key == "--inspect")
                check_only = true;
            else if (key == "--commands" && path.empty() && i + 1 < argc && *argv[i + 1])
                path = argv[++i];
            else if (key == "--out" && i + 1 < argc && *argv[i + 1])
                prefix = argv[++i];
            else if (key == "--backend" && i + 1 < argc && *argv[i + 1])
                backend = argv[++i];
            else
                throw std::runtime_error("invalid option " + std::string(key));
        }
        if ((check_only && !prefix.empty()) || (!backend.empty() && prefix.empty()))
            throw std::runtime_error("use --inspect or --out PREFIX [--backend NAME]");
        std::ifstream input(argv[1], std::ios::binary);
        if (!input)
            throw std::runtime_error("cannot open " + std::string(argv[1]));
        std::vector<std::uint8_t> vram(kSize);
        // Validate the entire input before creating a device or writing images.
        auto commands = inspect(input, vram, path);
        if (!prefix.empty()) {
#ifdef DREAM_WITH_RENDERER
            input.clear();
            input.seekg(0);
            replay(input, vram, prefix, backend, commands ? &*commands : nullptr);
#else
            throw std::runtime_error("GPU replay needs a build with a window renderer");
#endif
        }
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "sequence: %s\n", e.what());
        return 1;
    }
}
