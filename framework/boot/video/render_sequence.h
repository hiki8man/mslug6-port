#pragma once

#include <array>
#include <cstdint>
#include <fstream>
#include <functional>
#include <span>
#include <string>
#include <vector>

#include "dream/render/framebuffer.h"

namespace dream {
class System;
namespace pvr {
class Core;
}
}  // namespace dream

namespace dream::boot {

// Captures one VBlank interval on the guest thread. The baseline is private so
// capture never consumes the dirty bits used by the window's video snapshots.
class SequenceCapture {
public:
    void attach(System& sys, pvr::Core& pvr, const std::string& path, std::uint64_t frame,
                std::uint64_t prior_frames);
    void after_writeback(const std::uint8_t* vram);
    bool finish(bool restarting);

private:
    void append(const System& sys, const std::uint8_t* vram, const std::uint32_t* regs,
                std::span<const std::uint32_t> words);
    void seal();

    std::ofstream file_;
    std::string path_;
    std::vector<std::uint8_t> baseline_;
    std::uint64_t frame_ = 0;
    std::uint32_t count_ = 0;
    bool recording_ = false, sealed_ = false, failed_ = false;
};

struct SequenceDraw {
    std::uint64_t frame = 0, cycles = 0;
    std::uint32_t index = 0, count = 0;
    std::array<std::uint32_t, 0x2000 / 4> regs{};
    std::vector<std::uint32_t> words;
    render::FramebufferInfo target;

    void write_texture(std::span<std::uint8_t> vram, std::span<const std::uint32_t> rgba,
                       std::uint32_t width, std::uint32_t height) const;
};

// The caller owns scratch VRAM. Only recorded changes are applied between
// submissions, so a visitor can write a texture that the next draw will see.
using SequenceVisitor = std::function<void(const SequenceDraw&)>;
void read_sequence(std::istream& input, std::span<std::uint8_t> vram, const SequenceVisitor& visit);

}  // namespace dream::boot
