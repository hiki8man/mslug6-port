#include "dream/runtime/pvr/core.h"

#include <cstdlib>
#include <cstring>
#include <unordered_map>

#include "dream/runtime/checkpoint.h"
#include "dream/runtime/pvr/draw_trace.h"
#include "dream/runtime/pvr/host_draw.h"

namespace dream::pvr {

// The TA stream is a running stream keyed by the guest's ISP parameter buffer base (TA_ISP_BASE /
// PARAM_BASE). A game with two parameter buffers can transfer
// Frame A into TA_ISP_BASE=A, then writes TA_ISP_BASE=B + TA_LIST_INIT before STARTRENDER
// (PARAM_BASE=A). During loading transitions, Frame B can be DMA'd
// into Buffer B before STARTRENDER(A) fires. Keying saved streams by ISP base keeps Frame A and
// Frame B separate instead of concatenating both into Frame A and leaving Frame B empty (1 black
// frame). DREAM_TA_LEGACY_RESET=1 restores the old single-stream reset behavior for comparison.
namespace {
// on_render predates snapshots and only passes a TA stream. Bind the borrowed
// ranges to this render call, not the renderer, to cover both launch paths.
struct ScreenTextures {
    const std::uint32_t* regs;
    Core::TextureRanges ranges;
    static thread_local const ScreenTextures* current;
    const ScreenTextures* previous = current;
    ScreenTextures(const std::uint32_t* regs_, Core::TextureRanges ranges_)
        : regs(regs_), ranges(ranges_) {
        current = this;
    }
    ~ScreenTextures() { current = previous; }
};
thread_local const ScreenTextures* ScreenTextures::current = nullptr;

bool ta_list_model() {
    static const bool legacy = std::getenv("DREAM_TA_LEGACY_RESET") != nullptr;
    return !legacy;
}

struct IspBank {
    std::uint32_t active_base = 0;
    std::unordered_map<std::uint32_t, std::vector<std::uint32_t>> saved;
};

IspBank& isp_bank(const Core* core) {
    static std::unordered_map<const Core*, IspBank> banks;
    return banks[core];
}

// Checkpoints keep ordinary TA words so a load can resume with native drawing disabled.
// Rebuild only the snapshot copy. The live list may still be referenced by a pending render.
std::vector<std::uint32_t> capture_stream(Checkpoint& slot, const std::vector<std::uint32_t>& words,
                                          std::uint32_t isp, bool saved) {
    if (!slot.reading() && !words.empty()) {
        if (auto* host = HostDraw::current()) {
            auto copy = words;
            host->restore_stream(copy, isp, saved);
            return slot.sequence(copy);
        }
    }
    return slot.sequence(words);
}
}  // namespace

// ---- Ta ----------------------------------------------------------------------------------------

namespace {
inline unsigned para_type(std::uint32_t pcw) {
    return (pcw >> 29) & 7u;
}
inline unsigned list_type(std::uint32_t pcw) {
    return (pcw >> 24) & 7u;
}
inline bool pcw_texture(std::uint32_t pcw) {
    return (pcw >> 3) & 1u;
}
inline bool pcw_offset(std::uint32_t pcw) {
    return (pcw >> 2) & 1u;
}
inline unsigned pcw_col_type(std::uint32_t pcw) {
    return (pcw >> 4) & 3u;
}
inline bool pcw_volume(std::uint32_t pcw) {
    return (pcw >> 6) & 1u;
}
inline bool is_modvol_list(unsigned list) {
    return (list & 1u) != 0;
}
}  // namespace

bool Ta::header_is_64(std::uint32_t pcw) noexcept {
    const unsigned col = pcw_col_type(pcw);
    if (!pcw_volume(pcw))
        return col == 2 && pcw_texture(pcw) && pcw_offset(pcw);  // polygon type 2
    return col == 2;                                             // polygon type 4
}

bool Ta::vertex_is_64(std::uint32_t pcw) noexcept {
    if (!pcw_texture(pcw))
        return false;
    return pcw_col_type(pcw) == 1 || pcw_volume(pcw);  // vertex types 5, 6, 11..14
}

void Ta::capture(Checkpoint& slot, std::uint32_t isp) {
    slot.keep(lists, current_list, state_, pending_v64_);
    slot.remember(stream, capture_stream(slot, stream, isp, false));
}

void Ta::reset() noexcept {
    state_ = kNs;
    current_list = 7;
    pending_v64_ = false;
    lists = {};
    stream.clear();
}

// CH2 can copy consecutive 32-byte polygon data in one operation. Never
// speculate past an event, a second parameter half, or an unknown state.
unsigned Ta::feed_plain(const std::uint8_t* source, unsigned packets) {
    if (state_ != kPlv32 || current_list >= 5 || is_modvol_list(current_list))
        return 0;
    unsigned n = 0, headers = 0;
    for (; n < packets; ++n) {
        std::uint32_t pcw;
        std::memcpy(&pcw, source + 32 * n, sizeof pcw);
        if (para_type(pcw) == kVertex)
            continue;
        if (para_type(pcw) != kPolygonOrModVol || header_is_64(pcw) || vertex_is_64(pcw))
            break;
        ++headers;
    }
    if (!n)
        return 0;
    const auto first = stream.size();
    stream.resize(first + n * 8);
    std::memcpy(stream.data() + first, source, 32 * n);
    chunks += n;
    auto& stats = lists[current_list];
    stats.chunks += n;
    stats.polygons += headers;
    stats.vertices += n - headers;
    return n;
}

void Ta::feed(const std::uint32_t words[8]) {
    ++chunks;
    stream.insert(stream.end(), words, words + 8);
    // Second halves of 64-byte parameters carry no control word.
    switch (state_) {
        case kPlhv32:
            state_ = kPlv32;
            return;
        case kPlhv64:
            state_ = kPlv64;
            return;
        case kPlv64H:
            state_ = kPlv64;
            return;
        case kMlv64H:
            state_ = kMlv64;
            return;
        default:
            break;
    }
    const std::uint32_t pcw = words[0];
    const unsigned type = para_type(pcw);
    switch (type) {
        case kEndOfList: {
            const unsigned list = current_list == 7 ? list_type(pcw) : current_list;
            if (list < 5) {
                ++lists[list].ends;
                if (on_list_end)
                    on_list_end(list);
            }
            current_list = 7;
            state_ = kNs;
            return;
        }
        case kUserTileClip:
        case kObjectListSet:
            if (current_list < 5)
                ++lists[current_list].chunks;
            return;  // 32 bytes, no state change
        case kPolygonOrModVol: {
            if (current_list == 7)
                current_list = list_type(pcw);
            if (current_list < 5)
                ++lists[current_list].chunks;
            if (is_modvol_list(current_list)) {
                if (current_list < 5)
                    ++lists[current_list].modvols;
                state_ = kMlv64;
                return;
            }
            if (current_list < 5)
                ++lists[current_list].polygons;
            const bool v64 = vertex_is_64(pcw);
            if (header_is_64(pcw))
                state_ = v64 ? kPlhv64 : kPlhv32;
            else
                state_ = v64 ? kPlv64 : kPlv32;
            return;
        }
        case kSprite:
            if (current_list == 7)
                current_list = list_type(pcw);
            if (current_list < 5) {
                ++lists[current_list].sprites;
                ++lists[current_list].chunks;
            }
            state_ = kPlv64;  // sprite vertices are 64 bytes
            return;
        case kVertex:
            if (current_list < 5) {
                ++lists[current_list].vertices;
                ++lists[current_list].chunks;
            }
            switch (state_) {
                case kPlv32:
                    return;
                case kPlv64:
                    state_ = kPlv64H;
                    return;
                case kMlv64:
                    state_ = kMlv64H;
                    return;
                default:
                    ++invalid;
                    return;  // vertex outside a list
            }
        default:
            ++invalid;
            return;
    }
}

// ---- Core --------------------------------------------------------------------------------------

Core::Core(sched::Scheduler& sched, holly::Intc& holly, Spg& spg, mem::DcMemory& memory)
    : sched_(sched), holly_(holly), spg_(spg), memory_(memory) {
    render_event_ = sched_.add("pvr-render", [this](std::uint64_t, std::uint64_t) {
        ++renders_done;
        holly_.raise(holly::Irq::RenderDone);
        holly_.raise(holly::Irq::RenderDoneIsp);
        holly_.raise(holly::Irq::RenderDoneVideo);
    });
    ta.on_list_end = [this](unsigned list) {
        static const holly::Irq irqs[5] = {holly::Irq::OpaqueDone, holly::Irq::OpaqueModDone,
                                           holly::Irq::TransDone, holly::Irq::TransModDone,
                                           holly::Irq::PunchThruDone};
        holly_.raise(irqs[list]);
    };
    reset();
}

void Core::capture(Checkpoint& slot) {
    // TA_LIST_INIT can have switched banks before STARTRENDER consumes the previous list.
    auto& bank = isp_bank(this);
    ta.capture(slot, bank.active_base);
    slot.keep(bank.active_base, regs_, yuv_mb_, yuv_fill_, yuv_index_, fifo_fill_, seen_ta_data_);
    decltype(bank.saved) lists;
    const auto count = slot.count(bank.saved.size(), 65536);
    auto it = bank.saved.cbegin();
    const std::vector<std::uint32_t> empty;
    for (std::uint32_t i = 0; i < count; ++i) {
        const auto key = slot.value(slot.reading() ? 0u : it->first);
        auto words = capture_stream(slot, slot.reading() ? empty : it->second, key, true);
        slot.require(lists.emplace(key, std::move(words)).second);
        if (!slot.reading())
            ++it;
    }
    slot.remember(bank.saved, std::move(lists));
    slot.bytes(fifo_buf_, sizeof fifo_buf_);
    if (HostDraw::current())
        slot.on_restore([] {
            if (auto* host = HostDraw::current())
                host->reset();
        });
    if (DrawTrace::current())
        slot.on_restore([this] {
            if (auto* trace = DrawTrace::current())
                trace->event(DrawTrace::Restore, {isp_bank(this).active_base,
                                                  static_cast<std::uint32_t>(ta.stream.size()),
                                                  static_cast<std::uint32_t>(spg_.frames())});
        });
}

void Core::reset() {
    if (on_list_change)
        on_list_change(0, ListChange::Reset);
    if (auto* host = HostDraw::current())
        host->reset();
    if (auto* trace = DrawTrace::current())
        trace->event(DrawTrace::Reset);
    regs_.fill(0);
    regs_[kId >> 2] = 0x17FD11DBu;
    regs_[kRevision >> 2] = 0x00000011u;
    regs_[kSoftReset >> 2] = 0x00000007u;
    ta.reset();
    auto& bank = isp_bank(this);
    bank.active_base = 0;
    bank.saved.clear();
    fifo_fill_ = 0;
    seen_ta_data_ = false;
}

void Core::visit_pending_streams(const PendingVisitor& visit) const {
    if (!ta_list_model())
        return;
    const auto inspect = [&](std::uint32_t isp, const auto& words, bool saved) {
        if (words.empty())
            return;
        if (auto* host = HostDraw::current()) {
            // Native strips can reserve empty words. As with checkpoint capture,
            // expand a private copy, leaving the compact live list untouched.
            auto copy = words;
            host->restore_stream(copy, isp, saved);
            visit(isp, saved, copy);
        } else {
            visit(isp, saved, words);
        }
    };
    const auto& bank = isp_bank(this);
    inspect(bank.active_base, ta.stream, false);
    for (const auto& [isp, words] : bank.saved) inspect(isp, words, true);
}

Core::TextureRanges Core::screen_textures(const std::uint32_t* regs) noexcept {
    const auto* draw = ScreenTextures::current;
    return draw && draw->regs == regs ? draw->ranges : TextureRanges{};
}

void Core::start_render() {
    ++renders;
    const auto submit = [this](auto& words, DrawTrace::Source source, std::uint32_t base) {
        auto* host = HostDraw::current();
        if (host)
            host->render(words, base, source == DrawTrace::Saved, source == DrawTrace::Fallback);
        struct EndRender {
            HostDraw* host;
            ~EndRender() {
                if (host)
                    host->end_render();
            }
        } end{host};
        if (auto* trace = DrawTrace::current())
            trace->event(DrawTrace::Render,
                         {static_cast<std::uint32_t>(spg_.frames()), base, regs_[kFbWSof1 >> 2],
                          regs_[kParamBase >> 2] & 0x00FFFFE0u, source},
                         words);
        if (texture_handoff && source != DrawTrace::Legacy) {
            const bool screen = !(reg(kFbWSof1) & 0x01000000u);
            const auto ranges = texture_handoff(base, source == DrawTrace::Saved, screen);
            ScreenTextures scope(reg_block(), screen ? ranges : TextureRanges{});
            if (on_render)
                on_render(words);
        } else if (on_render) {
            on_render(words);
        }
    };
    if (!ta_list_model()) {
        submit(ta.stream, DrawTrace::Legacy, regs_[kTaIspBase >> 2] & 0x00FFFFE0u);
        const std::uint64_t cycles = render_base_cycles + render_cycles_per_word * ta.stream.size();
        sched_.request(render_event_, cycles);
        return;
    }

    auto& bank = isp_bank(this);
    const std::uint32_t param_base = regs_[kParamBase >> 2] & 0x00FFFFE0u;
    std::size_t stream_words = 0;

    if (param_base == bank.active_base && !ta.stream.empty()) {
        stream_words = ta.stream.size();
        submit(ta.stream, DrawTrace::Active, bank.active_base);
        ta.reset();
        if (on_list_change && bank.saved.contains(param_base))
            on_list_change(param_base, ListChange::DropSaved);
        bank.saved.erase(param_base);
    } else if (auto it = bank.saved.find(param_base);
               it != bank.saved.end() && !it->second.empty()) {
        stream_words = it->second.size();
        submit(it->second, DrawTrace::Saved, param_base);
        bank.saved.erase(it);
    } else {
        stream_words = ta.stream.size();
        submit(ta.stream, DrawTrace::Fallback, bank.active_base);
        ta.reset();
    }

    const std::uint64_t cycles = render_base_cycles + render_cycles_per_word * stream_words;
    sched_.request(render_event_, cycles);
}

std::uint32_t Core::read(std::uint32_t addr, unsigned) {
    if (addr >= kRegBase && addr < kRegEnd) {
        const std::uint32_t off = addr - kRegBase;
        if (off >= Spg::kRegLo - kRegBase && off < Spg::kRegHi - kRegBase)
            return spg_.read(addr, 4);
        if (addr == Spg::kStatus)
            return spg_.read(addr, 4);
        return regs_[off >> 2];
    }
    return 0;  // the FIFO paths are write-only
}

void Core::fifo_word(std::uint32_t addr, std::uint32_t value) {
    // Individual 32-bit writes assemble a 32-byte chunk in address order.
    fifo_buf_[(addr >> 2) & 7u] = value;
    if (((addr >> 2) & 7u) == 7u) {
        if (!seen_ta_data_) {
            seen_ta_data_ = true;
            if (on_first_ta_data)
                on_first_ta_data();
        }
        ta.feed(fifo_buf_);
        regs_[kTaItpCurrent >> 2] += 32;
    }
}

unsigned Core::write_plain(const std::uint8_t* source, unsigned packets) {
    if (!seen_ta_data_)
        return 0;
    const auto n = ta.feed_plain(source, packets);
    regs_[kTaItpCurrent >> 2] += n * 32;
    return n;
}

bool Core::write_native(std::uint32_t pcw, unsigned vertex_count, bool continuation) {
    // A first-data callback can inspect TA_ITP_CURRENT, rewrite the next packet or
    // interrupt execution. Leave the whole strip to the regular path in that case.
    if (!HostDraw::current() || !ta_list_model() || (!seen_ta_data_ && on_first_ta_data) ||
        !vertex_count || vertex_count >= mem::DcMemory::kRamSize / 32 ||
        para_type(pcw) != kPolygonOrModVol || Ta::header_is_64(pcw) || Ta::vertex_is_64(pcw))
        return false;
    const auto list = list_type(pcw);
    if (list >= ta.lists.size() || is_modvol_list(list) ||
        (ta.current_list != 7 && ta.current_list != list))
        return false;
    if (ta.state_ != Ta::kNs && ta.state_ != Ta::kPlv32 && ta.state_ != Ta::kPlv64)
        return false;  // the next burst belongs to the second half of a parameter

    if (continuation && (ta.current_list != list || ta.state_ != Ta::kPlv32))
        return false;
    const auto packets = (continuation ? 0 : 1) + vertex_count;
    ta.stream.resize(ta.stream.size() + packets * 8);
    seen_ta_data_ = true;
    ta.current_list = list;
    ta.state_ = Ta::kPlv32;
    ta.chunks += packets;
    auto& stats = ta.lists[list];
    stats.chunks += packets;
    if (!continuation)
        ++stats.polygons;
    stats.vertices += vertex_count;
    regs_[kTaItpCurrent >> 2] += packets * 32;
    return true;
}

void Core::write_burst(std::uint32_t addr, const std::uint32_t* words) {
    if (addr >= kFifoBase && addr < kYuvBase) {
        if (!seen_ta_data_) {
            seen_ta_data_ = true;
            if (on_first_ta_data)
                on_first_ta_data();
        }
        ta.feed(words);
        regs_[kTaItpCurrent >> 2] += 32;
        return;
    }
    for (unsigned i = 0; i < 8; ++i) write(addr + 4 * i, words[i], 4);
}

// The converter takes 4:2:0 macroblocks as a byte stream: 64 bytes of U (8x8), then 64 of V, then
// 256 of Y as four 8x8 blocks in the order top-left, top-right, bottom-left, bottom-right. Each
// macroblock covers 16x16 pixels and becomes 4:2:2 texels, two pixels to a 32-bit word, written at
// TA_YUV_TEX_BASE into the 64-bit view of texture memory as the texture path above does.
void Core::yuv_word(std::uint32_t value) {
    ++yuv_words;
    for (unsigned b = 0; b < 4; ++b) {
        if (yuv_fill_ >= yuv_mb_.size())
            break;
        yuv_mb_[yuv_fill_++] = static_cast<std::uint8_t>(value >> (8 * b));
    }
    if (yuv_fill_ < yuv_mb_.size())
        return;
    yuv_fill_ = 0;
    yuv_macroblock();
}

void Core::yuv_macroblock() {
    const std::uint32_t ctrl = regs_[kTaYuvTexCtrl >> 2];
    const std::uint32_t mbs_x = (ctrl & 0x3Fu) + 1;  // texture width in macroblocks
    const std::uint32_t mbs_y = ((ctrl >> 8) & 0x3Fu) + 1;
    const std::uint32_t base = regs_[kTaYuvTexBase >> 2] & 0x00FFFFF8u;
    const std::uint32_t pitch = mbs_x * 16 * 2;  // bytes per output row
    const std::uint32_t mbx = yuv_index_ % mbs_x;
    const std::uint32_t mby = (yuv_index_ / mbs_x) % mbs_y;

    const std::uint8_t* u = yuv_mb_.data();
    const std::uint8_t* v = u + 64;
    const std::uint8_t* y = v + 64;
    // Y sample at (x, row) within the macroblock, picking the right 8x8 block.
    const auto luma = [y](unsigned x, unsigned row) -> std::uint32_t {
        const unsigned block = (row >= 8 ? 2u : 0u) + (x >= 8 ? 1u : 0u);
        return y[block * 64 + (row & 7u) * 8 + (x & 7u)];
    };

    for (unsigned row = 0; row < 16; ++row) {
        for (unsigned x = 0; x < 16; x += 2) {
            const unsigned c = (row >> 1) * 8 + (x >> 1);  // chroma is half resolution both ways
            const std::uint32_t word = static_cast<std::uint32_t>(u[c]) | (luma(x, row) << 8) |
                                       (static_cast<std::uint32_t>(v[c]) << 16) |
                                       (luma(x + 1, row) << 24);
            const std::uint32_t off = base + (mby * 16 + row) * pitch + (mbx * 16 + x) * 2;
            memory_.write32(0x04000000u | (off & 0x00FFFFFCu), word);
            ++texture_words;
        }
    }

    if (++yuv_index_ >= mbs_x * mbs_y)
        yuv_index_ = 0;  // the guest reprograms base/ctrl per frame; wrap rather than run off
    regs_[kTaYuvTexCnt >> 2] = yuv_index_;
}

void Core::write(std::uint32_t addr, std::uint32_t value, unsigned size) {
    if (addr >= kFifoBase && addr < kYuvBase) {
        fifo_word(addr, value);
        return;
    }
    if (addr >= kYuvBase && addr < kTexBase) {  // YUV converter input
        yuv_word(value);
        return;
    }
    if (addr >= kTexBase && addr < kFifoEnd) {  // texture path: lands in the 64-bit VRAM view
        ++texture_words;
        memory_.write32(0x04000000u | (addr & 0x00FFFFFCu), value);
        return;
    }
    if (addr < kRegBase || addr >= kRegEnd)
        return;
    const std::uint32_t off = addr - kRegBase;
    if ((off >= Spg::kRegLo - kRegBase && off < Spg::kRegHi - kRegBase) || addr == Spg::kStatus) {
        spg_.write(addr, value, size);
        return;
    }
    switch (off) {
        case kId:
        case kRevision:
        case kTaYuvTexCnt:
            return;  // read-only
        case kTaYuvTexBase:
        case kTaYuvTexCtrl:
            // A new destination or geometry starts a new texture: drop any partial macroblock and
            // begin again at the top left, as the hardware does when the guest reprograms these.
            regs_[off >> 2] = value;
            yuv_fill_ = 0;
            yuv_index_ = 0;
            regs_[kTaYuvTexCnt >> 2] = 0;
            return;
        case kStartRender:
            start_render();
            return;
        case kTaListInit:
            if (value >> 31) {
                ++list_inits;
                if (auto* trace = DrawTrace::current())
                    trace->event(DrawTrace::List,
                                 {regs_[kTaIspBase >> 2] & 0x00FFFFE0u,
                                  ta_list_model() ? DrawTrace::Init : DrawTrace::LegacyInit,
                                  static_cast<std::uint32_t>(ta.stream.size())});
                if (!ta_list_model()) {
                    if (auto* host = HostDraw::current())
                        host->discard_active();
                    ta.reset();
                } else {
                    auto& bank = isp_bank(this);
                    const std::uint32_t next_base = regs_[kTaIspBase >> 2] & 0x00FFFFE0u;
                    if (!ta.stream.empty()) {
                        if (auto* host = HostDraw::current())
                            host->save_bank(bank.active_base);
                        if (on_list_change)
                            on_list_change(bank.active_base, ListChange::SaveActive);
                        bank.saved[bank.active_base] = std::move(ta.stream);
                        ta.reset();
                    }
                    bank.active_base = next_base;
                }
                regs_[kTaNextOpb >> 2] = regs_[kTaNextOpbInit >> 2];
                regs_[kTaItpCurrent >> 2] = regs_[kTaIspBase >> 2];
            }
            return;
        case kTaListCont:
            if (on_list_change)
                on_list_change(isp_bank(this).active_base, ListChange::DropActive);
            if (auto* host = HostDraw::current())
                host->discard_active();
            if (auto* trace = DrawTrace::current())
                trace->event(DrawTrace::List, {0, DrawTrace::Clear, 0});
            ta.reset();
            return;
        case kSoftReset:
            regs_[off >> 2] = value;
            if ((value & 1u) && !ta_list_model()) {
                if (auto* host = HostDraw::current())
                    host->discard_active();
                if (auto* trace = DrawTrace::current())
                    trace->event(DrawTrace::List, {0, DrawTrace::Clear, 0});
                ta.reset();
            }
            return;
        case kFbRCtrl: {
            const bool changed = ((regs_[off >> 2] ^ value) >> 23) & 1u;
            regs_[off >> 2] = value;
            if (changed)
                spg_.set_vclk_div((value >> 23) & 1u);
            return;
        }
        case kFbRSof1:
            regs_[off >> 2] = value & 0x00FFFFFCu;
            ++frame_swaps;
            return;
        case kFbRSof2:
            regs_[off >> 2] = value & 0x00FFFFFCu;
            return;
        case kFbWSof1:
        case kFbWSof2:
            regs_[off >> 2] = value & 0x01FFFFFCu;
            return;
        default:
            regs_[off >> 2] = value;
            return;
    }
}

}  // namespace dream::pvr
