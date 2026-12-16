#include <array>
#include <cstdio>
#include <cstdlib>
#include <optional>

#include "dream/runtime/checkpoint.h"
#include "dream/runtime/sh4/abi.h"
#include "dream/runtime/sh4/ops.h"
#include "dream/runtime/system.h"

#include "game/hooks/runtime.h"
#include "game/patches/registry.h"
#include "patches/patch.h"

namespace dream::mslug6::patches {
namespace {

constexpr std::uint32_t kScriptCursor = 0x8c3fb844u;
constexpr std::uint32_t kFirstSection = 0x8c30945au;
constexpr std::uint32_t kOpenNextSection = 0x8c309462u;
constexpr std::uint32_t kMapLoadState = 0x8cb49e60u;
constexpr std::uint32_t kMainThread = 0x8c00f000u;
constexpr std::uint32_t kStage1LoadState = 0xffffffffu;
constexpr std::uint32_t kOpeningMapAnimation = 0xfffffffeu;
constexpr std::uint32_t kPartition = 1;
constexpr std::uint32_t kPartitionName = 0x8c31f508u;
constexpr std::uint32_t kPartitionTableEntry = 0x8c367790u;
constexpr std::uint32_t kPartitionBuffer = 0x8cb4a2e0u;
constexpr std::uint32_t kPartitionBytes = 1088;
constexpr std::uint32_t kPartitionFileSlot = 0x8cb49e84u;
constexpr std::uint32_t kLoaderFile = 0x8c368bb8u;
constexpr std::uint32_t kLoaderPartition = 0x8c368bbcu;
constexpr std::uint32_t kFileStatus = 1;
constexpr std::uint32_t kFileName = 52;
constexpr std::uint32_t kReadPending = 2;
constexpr std::uint32_t kReadComplete = 3;
constexpr std::uint32_t kOpenPartition = 0x8c0181c4u;
constexpr std::uint32_t kPartitionStatus = 0x8c0182c8u;
constexpr std::uint32_t kCancelLoad = 0x8c018278u;
constexpr std::uint32_t kSrBl = 0x10000000u;
constexpr std::uint32_t kSrImask = 0xf0u;
constexpr char kArchiveName[] = "MS6_MAPANM.afs";

std::optional<std::uint32_t> call_guest(sh4::Ctx& c, Memory& m, std::uint32_t entry,
                                        std::uint32_t arg0 = 0, std::uint32_t arg1 = 0,
                                        std::uint32_t arg3 = 0) {
    const auto sr = sh4::read_sr(c);
    if ((sr & kSrBl) != 0)
        return std::nullopt;
    const auto fn = sh4::find_function(entry, &m);
    if (!fn)
        return std::nullopt;

    // A thread switch cannot resume the temporary register frame. Device events still run
    // while these short archive calls execute, including the normal DMA and audio callbacks.
    const auto before = c;
    sh4::write_sr(c, sr | kSrImask);
    c.r[4] = arg0;
    c.r[5] = arg1;
    c.r[6] = 0;
    c.r[7] = arg3;
    fn(c, m);
    const auto result = c.r[0];
    const auto cycles = c.cycles;
    const auto next_event = c.next_event;
    if (c.fpscr != before.fpscr)
        sh4::write_fpscr(c, before.fpscr);
    c = before;
    c.cycles = cycles;
    c.next_event = next_event == before.next_event ? next_event : cycles;
    return result;
}

bool is_map_archive(Memory& m, std::uint32_t name) {
    constexpr std::uint32_t kRamBase = 0x8c000000u;
    if (name < kRamBase || name > kRamBase + mem::DcMemory::kRamSize - sizeof(kArchiveName))
        return false;
    for (std::uint32_t i = 0; i < sizeof(kArchiveName); ++i)
        if (m.read8(name + i) != static_cast<std::uint8_t>(kArchiveName[i]))
            return false;
    return true;
}

class Section112Patch;
Section112Patch* active = nullptr;

class Section112Patch final : public boot::Patch {
public:
    Section112Patch()
        : Patch({"fast_section_112", "patch.fast_section_112",
                 "Open the 1-1-2 map animation archive during 1-1-1.", MenuOption::toggle(true)}) {}
    ~Section112Patch() override {
        if (active == this)
            active = nullptr;
    }

    bool configure(int value, const boot::PatchOptions& options) override {
        const bool enabled = value != 0;
        enabled_ =
            enabled && options.atomiswave && options.game_id == "mslug6" && !options.accurate_load;
        trace_ = enabled_ && std::getenv("DREAM_MSLUG6_112_TRACE") != nullptr;
        return enabled_;
    }

    void on_machine_ready(System&, aw::Machine*) override {
        if (enabled_)
            active = this;
    }

    void on_guest_vblank(System& sys) override { frame_ = sys.spg.frames(); }

    void capture(Checkpoint& slot) override {
        slot.require(slot.value(static_cast<std::uint8_t>(enabled_)) ==
                     static_cast<std::uint8_t>(enabled_));
        slot.keep(contents_, file_, frame_, attempted_, ready_);
    }

    void tick(sh4::Ctx& c, Memory& m) {
        if (c.gbr != kMainThread)
            return;
        const auto cursor = m.read32(kScriptCursor);
        if (cursor != kFirstSection && cursor != kOpenNextSection) {
            cancel(c, m);
            attempted_ = false;
            ready_ = false;
            return;
        }
        if (file_) {
            if (!owns_request(m)) {
                file_ = 0;
                return;
            }
            if (m.read8(file_ + kFileStatus) < kReadComplete)
                return;

            const auto status = call_guest(c, m, kPartitionStatus, kPartition);
            if (!status || *status == kReadPending)
                return;
            if (*status != kReadComplete) {
                cancel(c, m);
                return;
            }

            file_ = 0;
            ready_ = m.read32(kPartitionTableEntry) == kPartitionBuffer;
            if (ready_) {
                for (std::size_t i = 0; i < contents_.size(); ++i)
                    contents_[i] = m.read32(kPartitionBuffer + static_cast<std::uint32_t>(i * 4));
                trace("archive ready");
            }
            return;
        }

        // The opening map's partition must finish first. ADXF shares one pending partition
        // reader, and the archive uses slot 1's original workspace.
        if (attempted_ || cursor != kFirstSection || m.read32(kMapLoadState) != kStage1LoadState ||
            m.read32(kLoaderPartition) != kStage1LoadState || m.read32(kLoaderFile) != 0 ||
            m.read32(kPartitionFileSlot) != 0 || (sh4::read_sr(c) & kSrBl) != 0)
            return;
        const auto name = m.read32(kPartitionName);
        if (!is_map_archive(m, name) || !sh4::find_function(kOpenPartition, &m))
            return;

        attempted_ = true;
        for (std::uint32_t i = 0; i < kPartitionBytes; i += 4) m.write32(kPartitionBuffer + i, 0);
        const auto status = call_guest(c, m, kOpenPartition, kPartition, name, kPartitionBuffer);
        if (status && *status == 0 && m.read32(kLoaderPartition) == kPartition) {
            file_ = m.read32(kLoaderFile);
            trace("archive preload started");
        }
    }

    bool reuse(sh4::Ctx& c, Memory& m) {
        if (!ready_ || c.gbr != kMainThread || c.r[4] != 1 || c.r[5] != kPartition ||
            m.read32(kScriptCursor) != kOpenNextSection ||
            m.read32(kMapLoadState) != kOpeningMapAnimation || m.read32(kPartitionFileSlot) ||
            m.read32(kPartitionTableEntry) != kPartitionBuffer)
            return false;
        for (std::size_t i = 0; i < contents_.size(); ++i)
            if (contents_[i] != m.read32(kPartitionBuffer + static_cast<std::uint32_t>(i * 4)))
                return false;

        ready_ = false;
        // The original open wrapper returns 255 after ADXF_GetPtStat successfully finishes.
        c.r[0] = 255;
        trace("preloaded partition reused");
        return true;
    }

    void cancel(sh4::Ctx& c, Memory& m) {
        if (file_ && (!owns_request(m) || call_guest(c, m, kCancelLoad)))
            file_ = 0;
    }

private:
    bool owns_request(Memory& m) const {
        return m.read32(kLoaderPartition) == kPartition && m.read32(kLoaderFile) == file_ &&
               m.read32(kPartitionTableEntry) == kPartitionBuffer && file_ >= 0x8c000000u &&
               file_ < 0x8d000000u && is_map_archive(m, file_ + kFileName);
    }

    void trace(const char* action) const {
        if (trace_)
            std::fprintf(stderr, "mslug6 1-1-2: %s at VBlank %llu\n", action,
                         static_cast<unsigned long long>(frame_));
    }

    std::array<std::uint32_t, kPartitionBytes / 4> contents_{};
    std::uint32_t file_ = 0;
    std::uint64_t frame_ = 0;
    bool enabled_ = false;
    bool attempted_ = false;
    bool ready_ = false;
    bool trace_ = false;
};

}  // namespace

void preload_section_112(sh4::Ctx& c, Memory& m) {
    if (active)
        active->tick(c, m);
}

bool reuse_section_112(sh4::Ctx& c, Memory& m) {
    return active && active->reuse(c, m);
}

void cancel_section_112_preload(sh4::Ctx& c, Memory& m) {
    if (active)
        active->cancel(c, m);
}

std::unique_ptr<boot::Patch> make_section_112_patch() {
    return std::make_unique<Section112Patch>();
}

}  // namespace dream::mslug6::patches
