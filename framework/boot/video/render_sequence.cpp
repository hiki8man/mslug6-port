#include "boot/video/render_sequence.h"

#include <algorithm>
#include <bit>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <utility>

#include "dream/runtime/pvr/core.h"
#include "dream/runtime/system.h"

namespace dream::boot {
namespace {
using Byte = std::uint8_t;
using Word = std::uint32_t;
constexpr auto kSize = mem::DcMemory::kVramSize;
constexpr Word kPage = 4096;
constexpr Word kEnd = kSize / kPage;
using PageMask = std::array<Byte, kPage / 8>;
constexpr std::array<char, 8> kMagic{'A', 'W', 'S', 'E', 'Q', '0', '0', '1'};
static_assert(std::endian::native == std::endian::little);
constexpr Word kMaxDraws = 256, kMaxWords = 4u << 20;

void put(std::ostream& out, const void* bytes, std::size_t size) {
    if (size && !out.write(static_cast<const char*>(bytes), static_cast<std::streamsize>(size)))
        throw std::runtime_error("cannot write render sequence");
}
void get(std::istream& in, void* bytes, std::size_t size) {
    if (size && !in.read(static_cast<char*>(bytes), static_cast<std::streamsize>(size)))
        throw std::runtime_error("truncated or unreadable render sequence");
}
void check_words(std::size_t n) {
    if (n > kMaxWords || n % 8)
        throw std::runtime_error("invalid TA word count in render sequence");
}

void write_changes(std::ostream& out, const Byte* before, const Byte* now) {
    for (Word page = 0; page < kEnd; ++page, before += kPage, now += kPage) {
        if (!std::memcmp(before, now, kPage))
            continue;
        // A guest upload can share a page with the previous render target.
        // Storing the whole page without a mask would erase the replay's RTT.
        PageMask changed{};
        for (Word i = 0; i < kPage; ++i)
            if (before[i] != now[i])
                changed[i / 8] |= static_cast<Byte>(1u << (i % 8));
        put(out, &page, sizeof(page));
        put(out, changed.data(), changed.size());
        put(out, now, kPage);
    }
    put(out, &kEnd, sizeof(kEnd));
}

void read_changes(std::istream& in, Byte* vram) {
    PageMask mask{};
    std::array<Byte, kPage> bytes{};
    Word next = 0;
    for (;;) {
        Word page;
        get(in, &page, sizeof(page));
        if (page == kEnd)
            return;
        if (page < next || page > kEnd)
            throw std::runtime_error("invalid VRAM page in render sequence");
        next = page + 1;
        get(in, mask.data(), mask.size());
        get(in, bytes.data(), bytes.size());
        for (Word i = 0; i < kPage; ++i)
            if (mask[i / 8] & (1u << (i % 8)))
                vram[page * kPage + i] = bytes[i];
    }
}

void describe_target(SequenceDraw& draw) {
    render::FramebufferInfo display;
    const auto* regs = draw.regs.data();
    const bool described = render::describe_framebuffer(regs, display);
    auto& target = draw.target;
    if (!render::describe_write_framebuffer(regs, described ? display.width : 640u,
                                            described ? display.height : 480u, target))
        throw std::runtime_error("invalid framebuffer format in render sequence");
    const auto bpp = target.format == render::FramebufferFormat::Rgb888     ? 3u
                     : target.format == render::FramebufferFormat::Argb8888 ? 4u
                                                                            : 2u;
    const auto bytes = (target.width + target.modulus) * target.height * bpp;
    if (target.address >= kSize || bytes > kSize - target.address)
        throw std::runtime_error("render sequence target exceeds VRAM");
}
}  // namespace

void SequenceCapture::attach(System& sys, pvr::Core& pvr, const std::string& path,
                             std::uint64_t frame, std::uint64_t prior_frames) {
    if (path.empty() || frame < prior_frames)
        return;
    path_ = path;
    frame_ = frame;
    sys.spg.on_vblank_out = [this, &sys, prior_frames,
                             previous = std::move(sys.spg.on_vblank_out)] {
        if (recording_)
            seal();
        if (!sealed_ && prior_frames + sys.spg.frames() == frame_)
            recording_ = true;
        if (previous)
            previous();
    };
    pvr.on_render = [this, &sys, &pvr, previous = std::move(pvr.on_render)](const auto& words) {
        if (previous)
            previous(words);
        if (recording_)
            append(sys, sys.memory.vram(), pvr.reg_block(), words);
    };
}

void SequenceCapture::append(const System& sys, const Byte* vram, const Word* regs,
                             std::span<const Word> words) {
    failed_ = true;
    if (count_ == kMaxDraws)
        throw std::runtime_error("too many render submissions for one sequence");
    check_words(words.size());
    if (!count_) {
        file_.open(path_, std::ios::binary);
        if (!file_)
            throw std::runtime_error("cannot open render sequence " + path_);
        put(file_, kMagic.data(), kMagic.size());
        put(file_, &frame_, sizeof(frame_));
        put(file_, &count_, sizeof(count_));  // zero marks an unfinished file
        baseline_.resize(kSize);
    }
    const Word n = static_cast<Word>(words.size());
    put(file_, &sys.ctx.cycles, sizeof(sys.ctx.cycles));
    put(file_, &n, sizeof(n));
    put(file_, regs, 0x2000);
    put(file_, words.data(), words.size_bytes());
    if (!count_)
        put(file_, vram, kSize);
    else
        write_changes(file_, baseline_.data(), vram);
    std::memcpy(baseline_.data(), vram, kSize);
    ++count_;
    failed_ = false;
}

void SequenceCapture::after_writeback(const Byte* vram) {
    // A synchronous window render just supplied its own pixels. Recreate
    // them on the replay backend instead of recording them as guest uploads.
    if (recording_ && count_)
        std::memcpy(baseline_.data(), vram, kSize);
}

void SequenceCapture::seal() {
    recording_ = false;
    sealed_ = true;
    if (!count_ || failed_)
        return;
    failed_ = true;
    file_.seekp(static_cast<std::streamoff>(kMagic.size() + sizeof(frame_)));
    put(file_, &count_, sizeof(count_));
    file_.close();
    if (!file_)
        throw std::runtime_error("cannot finish render sequence " + path_);
    failed_ = false;
    std::vector<Byte>().swap(baseline_);
    std::printf("sequence: %s, VBlank %llu, %u draws\n", path_.c_str(),
                static_cast<unsigned long long>(frame_), count_);
}

bool SequenceCapture::finish(bool restarting) {
    if (path_.empty() || (!recording_ && !sealed_ && restarting && !failed_))
        return true;
    if (!sealed_ && count_ && !failed_) {
        try {
            seal();
        } catch (const std::exception& e) {
            std::fprintf(stderr, "sequence: %s\n", e.what());
        }
    }
    if (failed_ || !count_) {
        std::fprintf(stderr, "sequence: %s at VBlank %llu for %s\n",
                     failed_ ? "capture failed" : "no render captured",
                     static_cast<unsigned long long>(frame_), path_.c_str());
        return false;
    }
    return true;
}

void SequenceDraw::write_texture(std::span<Byte> vram, std::span<const Word> rgba, Word width,
                                 Word height) const {
    if (!target.texture)
        return;
    if (!width || !height || rgba.size() / width < height ||
        !render::encode_framebuffer(target, rgba.data(), std::min(width, target.width),
                                    std::min(height, target.height), vram.data(), vram.size(),
                                    width))
        throw std::runtime_error("cannot encode replay texture");
}

void read_sequence(std::istream& input, std::span<Byte> vram, const SequenceVisitor& visit) {
    if (vram.size() != kSize)
        throw std::invalid_argument("expected 8 MiB of private replay VRAM");
    SequenceDraw draw;
    auto magic = kMagic;
    get(input, magic.data(), magic.size());
    if (magic != kMagic)
        throw std::runtime_error("unrecognized render sequence");
    get(input, &draw.frame, sizeof(draw.frame));
    get(input, &draw.count, sizeof(draw.count));
    if (!draw.count || draw.count > kMaxDraws)
        throw std::runtime_error("invalid or unfinished render sequence");
    for (; draw.index < draw.count; ++draw.index) {
        Word n;
        const auto last = draw.cycles;
        get(input, &draw.cycles, sizeof(draw.cycles));
        if (draw.cycles < last)
            throw std::runtime_error("out-of-order render sequence");
        get(input, &n, sizeof(n));
        check_words(n);
        get(input, draw.regs.data(), sizeof(draw.regs));
        describe_target(draw);
        draw.words.resize(n);
        get(input, draw.words.data(), draw.words.size() * sizeof(Word));
        if (draw.index == 0)
            get(input, vram.data(), kSize);
        else
            read_changes(input, vram.data());
        visit(draw);
    }
    if (input.peek() != std::char_traits<char>::eof() || input.bad())
        throw std::runtime_error("unexpected trailing data in render sequence");
}

}  // namespace dream::boot
