#include "patch.h"

#include <cstdio>
#include <cstdlib>

#include "dream/runtime/sh4/abi.h"
#include "dream/runtime/sh4/deferred_rte.h"
#include "dream/runtime/sh4/ops.h"
#include "dream/runtime/system.h"

namespace dream::boot {
namespace {

// ax3001's Nindows2 idle loop resumes here after the yield call. The generated calls from
// this loop through the task switch propagate a pending RTE back to the runtime dispatcher.
constexpr std::uint32_t kIdleLoopResume = 0x8c01c64eu;
constexpr std::uint32_t kIdleThreadContext = 0x8c364aa0u;
constexpr std::uint32_t kRestoreTaskRte = 0x8c037950u;
constexpr std::uint32_t kYieldResume = 0x8c01c416u;
constexpr std::uint32_t kYieldCallerResume = 0x8c01c4e0u;
constexpr std::uint32_t kYieldStackBytes = 24;

constexpr std::uint32_t kScriptCursor = 0x8c3fb844u;
constexpr std::uint32_t kOpenSection112Animation = 0x8c309462u;
constexpr std::uint32_t kMapAnimationLoadState = 0x8cb49e60u;
constexpr std::uint32_t kOpeningMapAnimation = 0xfffffffeu;

constexpr std::uint32_t kMainThreadContext = 0x8c00f000u;
constexpr std::uint32_t kCriPartitionHandle = 0x8c368bb8u;
constexpr std::uint32_t kCriPartitionId = 0x8c368bbcu;
constexpr std::uint32_t kMapArchivePartition = 1;
constexpr std::uint32_t kGdExecServer = 0x8c0394f2u;
constexpr std::uint32_t kGdServerBusy = 0x8c25e448u;
constexpr std::uint32_t kSbGdst = 0xa05f7418u;
constexpr std::uint32_t kGfsExecOne = 0x8c030654u;
constexpr std::uint32_t kCriReadCompletion = 0x8c018c70u;
constexpr std::uint32_t kArchiveHeaderBytes = 2048;
constexpr std::uint32_t kGuestRamBase = 0x8c000000u;
constexpr std::uint32_t kFileObjectExtent = 0x80u;
constexpr char kMapArchiveName[] = "MS6_MAPANM.afs";

// Fields used by ADXF_GetPtStat and the underlying GFS read request.
constexpr std::uint32_t kStatusOffset = 1;
constexpr std::uint32_t kGfsModeOffset = 2;
constexpr std::uint32_t kGfsRequestOffset = 4;
constexpr std::uint32_t kBufferOffset = 36;
constexpr std::uint32_t kRequestedBytesOffset = 40;
constexpr std::uint32_t kAdxfNameOffset = 52;
constexpr std::uint32_t kGfsBytesReadOffset = 52;
constexpr std::uint8_t kReadPending = 2;
constexpr std::uint8_t kReadComplete = 3;
constexpr std::uint32_t kSrBlMask = 0x10000000u;
constexpr std::uint32_t kSrImaskAll = 0x000000f0u;

bool waiting_for_section_112(Memory& memory) {
    return memory.read32(kScriptCursor) == kOpenSection112Animation &&
           memory.read32(kMapAnimationLoadState) == kOpeningMapAnimation;
}

bool is_file_object_in_ram(std::uint32_t addr) {
    return addr >= kGuestRamBase &&
           addr <= kGuestRamBase + mem::DcMemory::kRamSize - kFileObjectExtent &&
           (addr & 3u) == 0;
}

bool match_map_archive(Memory& memory, std::uint32_t& out_file, std::uint32_t& out_request) {
    const auto file = memory.read32(kCriPartitionHandle);
    if (!is_file_object_in_ram(file) || memory.read32(kCriPartitionId) != kMapArchivePartition ||
        memory.read8(file + kStatusOffset) != kReadPending ||
        memory.read32(file + kRequestedBytesOffset) != kArchiveHeaderBytes)
        return false;

    for (std::uint32_t i = 0; i < sizeof(kMapArchiveName); ++i) {
        if (memory.read8(file + kAdxfNameOffset + i) != kMapArchiveName[i])
            return false;
    }

    const auto request = memory.read32(file + kGfsRequestOffset);
    if (!is_file_object_in_ram(request) ||
        memory.read32(request + kBufferOffset) != memory.read32(file + kBufferOffset) ||
        memory.read32(request + kRequestedBytesOffset) != kArchiveHeaderBytes)
        return false;

    out_file = file;
    out_request = request;
    return true;
}

bool call_guest_masked(sh4::Ctx& c, Memory& memory, std::uint32_t addr, std::uint32_t arg0) {
    const auto before_sr = sh4::read_sr(c);
    if ((before_sr & kSrBlMask) != 0)
        return false;
    const auto fn = sh4::find_function(addr, &memory);
    if (!fn)
        return false;

    // Mask SH-4 interrupts across this brief (~500-1500 cycle) server step so the scheduler
    // still ticks AICA/timers/DMA at cycle-accurate rates while preventing a Nindows2 thread
    // switch from preempting the temporary register frame.
    const auto before = c;
    sh4::write_sr(c, before_sr | kSrImaskAll);
    c.r[4] = arg0;
    fn(c, memory);
    const auto cycles = c.cycles;
    const auto next_event = c.next_event;
    const bool polled = (next_event != before.next_event);
    if (c.fpscr != before.fpscr)
        sh4::write_fpscr(c, before.fpscr);
    c = before;
    sh4::write_sr(c, before_sr);
    c.cycles = cycles;
    // If the scheduler polled while masked, let the immediately following guest prologue
    // check for any newly pending interrupt right away.
    c.next_event = polled ? cycles : next_event;
    return true;
}

class Section112Patch;
Section112Patch* g_active_section_112 = nullptr;

class Section112Patch final : public Patch {
public:
    Section112Patch() : Patch("fast_section_112", true) {}
    ~Section112Patch() override { arm(false); }

    bool configure(bool enabled, const PatchOptions& options) override {
        arm(false);
        enabled_ = enabled && options.game_id == "mslug6" && options.atomiswave &&
                   options.paced_window && !options.accurate_load;
        trace_ = enabled_ && std::getenv("DREAM_MSLUG6_112_TRACE") != nullptr;
        deferred_returns_ = 0;
        archive_completions_ = 0;
        return enabled_;
    }

    void on_guest_vblank(System& sys) override {
        arm(enabled_ && waiting_for_section_112(sys.memory));
    }

    void on_run_stopped(std::uint64_t frame) override {
        arm(false);
        if (trace_)
            std::fprintf(stderr, "mslug6 1-1-2: %llu idle returns deferred, "
                                 "%llu archive completions advanced through frame %llu\n",
                         static_cast<unsigned long long>(deferred_returns_),
                         static_cast<unsigned long long>(archive_completions_),
                         static_cast<unsigned long long>(frame));
    }

    void poll_archive(sh4::Ctx& c, Memory& memory) {
        if (c.gbr != kMainThreadContext || c.r[4] != kMapArchivePartition ||
            !waiting_for_section_112(memory))
            return;

        std::uint32_t file = 0;
        std::uint32_t request = 0;
        if (!match_map_archive(memory, file, request))
            return;

        // Run the GD -> GFS -> ADXF server chain in forward order for this 2 KB archive
        // header read instead of waiting 1 extra VBlank per layer due to CRI's reverse
        // polling order (ADXF_ExecServer runs before GFS_ExecServer).
        if (memory.read8(request + kStatusOffset) == kReadPending &&
            memory.read8(request + kGfsModeOffset) == 1 &&
            memory.read32(kSbGdst) == 0 &&
            memory.read32(kGdServerBusy) == 0) {
            call_guest_masked(c, memory, kGdExecServer, 0);
        }

        if (memory.read8(request + kStatusOffset) == kReadPending &&
            memory.read8(request + kGfsModeOffset) == 1 &&
            memory.read32(kSbGdst) == 0) {
            call_guest_masked(c, memory, kGfsExecOne, request);
        }

        if (memory.read8(request + kStatusOffset) == kReadComplete &&
            memory.read32(request + kGfsBytesReadOffset) == kArchiveHeaderBytes) {
            if (call_guest_masked(c, memory, kCriReadCompletion, file) &&
                memory.read8(file + kStatusOffset) == kReadComplete) {
                ++archive_completions_;
            }
        }
    }

private:
    void arm(bool active) {
        if (active == armed_)
            return;
        sh4::set_deferred_rte(active ? sh4::DeferredRte{kIdleLoopResume, guard, this}
                                    : sh4::DeferredRte{});
        g_active_section_112 = active ? this : nullptr;
        armed_ = active;
    }

    static bool guard(void* patch, const sh4::Ctx& c, Memory& memory, std::uint32_t entry_sp) {
        const auto sp = c.r[15];
        const bool matches =
            c.pc == kRestoreTaskRte && c.spc == kYieldResume && c.pr == kYieldResume &&
            c.gbr == kIdleThreadContext && sp + kYieldStackBytes == entry_sp &&
            memory.read32(sp + 4u) == kYieldCallerResume &&
            memory.read32(sp + 20u) == kIdleLoopResume &&
            waiting_for_section_112(memory);
        if (matches)
            ++static_cast<Section112Patch*>(patch)->deferred_returns_;
        return matches;
    }

    bool enabled_ = false;
    bool trace_ = false;
    bool armed_ = false;
    std::uint64_t deferred_returns_ = 0;
    std::uint64_t archive_completions_ = 0;
};

}  // namespace

void poll_section_112_archive(sh4::Ctx& c, Memory& memory) {
    if (g_active_section_112)
        g_active_section_112->poll_archive(c, memory);
}

std::unique_ptr<Patch> make_section_112_patch() {
    return std::make_unique<Section112Patch>();
}

}  // namespace dream::boot
