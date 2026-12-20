#include <array>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <string_view>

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
constexpr std::uint32_t kStageScripts = 0x8c3093dcu;
constexpr std::uint32_t kStageScriptsEnd = 0x8c30a824u;
constexpr std::uint32_t kMapLoadState = 0x8cb49e60u;
constexpr std::uint32_t kMainThread = 0x8c00f000u;
constexpr std::uint32_t kIdle = 0xffffffffu;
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
constexpr std::string_view kArchiveName = "MS6_MAPANM.afs";
constexpr std::string_view kOtherMap = "MS6_MAPWRI.afs";
constexpr std::uint32_t kIndexName = kPartitionBuffer + 16;
constexpr std::array<std::string_view, 1> kLegacyKeys{"fast_section_112"};
constexpr std::uint16_t kWaitForScroll = 0x19;
constexpr std::uint16_t kMapAnimation = 0x14;
constexpr std::uint16_t kClearAnimation = 0xffff;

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

bool archive_is(Memory& m, std::uint32_t name, std::string_view expected) {
    constexpr std::uint32_t kRamBase = 0x8c000000u;
    if (name < kRamBase || name >= kRamBase + mem::DcMemory::kRamSize - expected.size())
        return false;
    for (std::uint32_t i = 0; i < expected.size(); ++i)
        if (m.read8(name + i) != static_cast<std::uint8_t>(expected[i]))
            return false;
    return m.read8(name + static_cast<std::uint32_t>(expected.size())) == 0;
}

bool valid_index(Memory& m, std::string_view name) {
    // ADXF stores the member count twice and a sector table starting at byte 60.
    const auto count = m.read32(kPartitionBuffer + 8);
    return m.read32(kPartitionTableEntry) == kPartitionBuffer && count != 0 &&
           count <= (kPartitionBytes - 62) / 2 && m.read16(kPartitionBuffer + 12) == count &&
           archive_is(m, kIndexName, name);
}

// The script VM waits at 0x19, then runs 0x14/ffff (clear) and 0x14/id (switch).
// Match the commands, not a particular stage, scroll distance or animation ID.
bool animation_switch(Memory& m, std::uint32_t cursor) {
    return cursor >= kStageScripts && cursor <= kStageScriptsEnd - 4 && !(cursor & 1u) &&
           m.read16(cursor) == kMapAnimation && m.read16(cursor + 2) != kClearAnimation;
}

bool preload_window(Memory& m, std::uint32_t cursor) {
    return cursor >= kStageScripts && cursor <= kStageScriptsEnd - 12 && !(cursor & 1u) &&
           m.read16(cursor) == kWaitForScroll && m.read16(cursor + 4) == kMapAnimation &&
           m.read16(cursor + 6) == kClearAnimation && animation_switch(m, cursor + 8);
}

bool loader_free(Memory& m) {
    return m.read32(kLoaderPartition) == kIdle && !m.read32(kLoaderFile) &&
           !m.read32(kPartitionFileSlot);
}

class MapPreloadPatch;
MapPreloadPatch* active = nullptr;

class MapPreloadPatch final : public boot::Patch {
public:
    MapPreloadPatch()
        : Patch({"map_resource_preload", "patch.map_resource_preload",
                 "Preload the map animation index and reuse it at in-stage switches.",
                 MenuOption::toggle(true), false, kLegacyKeys}) {}
    ~MapPreloadPatch() override {
        if (active == this)
            active = nullptr;
    }

    bool configure(int value, const boot::PatchOptions& options) override {
        enabled_ = value != 0 && options.atomiswave && options.game_id == "mslug6" &&
                   !options.accurate_load;
        trace_ = enabled_ && (std::getenv("DREAM_MSLUG6_MAP_TRACE") ||
                             std::getenv("DREAM_MSLUG6_112_TRACE"));
        active = enabled_ ? this : nullptr;
        return enabled_;
    }

    void on_guest_vblank(System& sys) override { frame_ = sys.spg.frames(); }

    void capture(Checkpoint& slot) override {
        slot.require(slot.value(static_cast<std::uint8_t>(enabled_)) ==
                     static_cast<std::uint8_t>(enabled_));
        // Keep the old checkpoint layout, including any in-flight ADXF request.
        slot.keep(contents_, file_, frame_, attempted_, ready_);
    }

    void tick(sh4::Ctx& c, Memory& m) {
        if (c.gbr != kMainThread)
            return;
        const auto cursor = m.read32(kScriptCursor);
        if (!preload_window(m, cursor)) {
            cancel(c, m);
            attempted_ = false;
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
            remember(m);
            return;
        }

        // ADXF has a single partition reader. Do not compete with a stage load
        // or replace a file the game has open in the shared slot.
        if (attempted_ || m.read32(kMapLoadState) != kIdle || !loader_free(m) ||
            (sh4::read_sr(c) & kSrBl) != 0)
            return;
        const auto name = m.read32(kPartitionName);
        if (!archive_is(m, name, kArchiveName) || !sh4::find_function(kOpenPartition, &m))
            return;

        attempted_ = true;
        if (matches(m)) {
            trace("index resident", m);
            return;
        }
        ready_ = false;
        for (std::uint32_t i = 0; i < kPartitionBytes; i += 4) m.write32(kPartitionBuffer + i, 0);
        const auto status = call_guest(c, m, kOpenPartition, kPartition, name, kPartitionBuffer);
        if (status && *status == 0 && m.read32(kLoaderPartition) == kPartition) {
            file_ = m.read32(kLoaderFile);
            trace("preload started", m);
        }
    }

    void before_open(sh4::Ctx& c, Memory& m) {
        cancel(c, m);
        // Keep the verified animation index while the game uses the same slot
        // for MAPWRI. A fresh animation open must succeed before we cache it.
        if (c.r[4] == kPartition && !archive_is(m, c.r[5], kOtherMap))
            ready_ = false;
    }

    void on_open_complete(const sh4::Ctx& c, Memory& m) {
        // At the successful return of 8c0d7128, the wrapper's stack still holds
        // the partition number and archive ID. Remember native opens too.
        const auto sp = c.r[15];
        if (c.gbr == kMainThread && sp >= 0x8c000000u && sp <= 0x8cfffff8u &&
            m.read32(sp) == kPartition && m.read8(sp + 7) == 1)
            remember(m);
    }

    bool reuse(sh4::Ctx& c, Memory& m) {
        if (c.gbr != kMainThread || c.r[4] != 1 || c.r[5] != kPartition ||
            m.read32(kMapLoadState) != kOpeningMapAnimation ||
            !animation_switch(m, m.read32(kScriptCursor)))
            return false;
        if (file_ || !ready_ || !loader_free(m) ||
            !archive_is(m, m.read32(kPartitionName), kArchiveName)) {
            trace("native open", m);
            return false;
        }
        if (!matches(m)) {
            // Mission 5 can select the animation immediately after MAPWRI.
            // The original wrapper would replace that closed partition now.
            // Do not overwrite an unknown slot or repair a changed MAPANM.
            if (!valid_index(m, kOtherMap)) {
                trace("native open (index changed)", m);
                return false;
            }
            for (std::size_t i = 0; i < contents_.size(); ++i)
                m.write32(kPartitionBuffer + static_cast<std::uint32_t>(i * 4), contents_[i]);
            trace("index restored", m);
        }

        // Only the partition open is redundant. The game still opens the
        // requested member, streams its data and runs the normal draw loop.
        c.r[0] = 255;
        trace("index reused", m);
        return true;
    }

private:
    void remember(Memory& m) {
        ready_ = loader_free(m) && valid_index(m, kArchiveName);
        if (!ready_)
            return;
        for (std::size_t i = 0; i < contents_.size(); ++i)
            contents_[i] = m.read32(kPartitionBuffer + static_cast<std::uint32_t>(i * 4));
        trace("index ready", m);
    }

    bool matches(Memory& m) const {
        if (!ready_ || m.read32(kPartitionTableEntry) != kPartitionBuffer)
            return false;
        for (std::size_t i = 0; i < contents_.size(); ++i)
            if (contents_[i] != m.read32(kPartitionBuffer + static_cast<std::uint32_t>(i * 4)))
                return false;
        return true;
    }

    void cancel(sh4::Ctx& c, Memory& m) {
        if (file_ && (!owns_request(m) || call_guest(c, m, kCancelLoad)))
            file_ = 0;
    }

    bool owns_request(Memory& m) const {
        return m.read32(kLoaderPartition) == kPartition && m.read32(kLoaderFile) == file_ &&
               m.read32(kPartitionTableEntry) == kPartitionBuffer && file_ >= 0x8c000000u &&
               file_ < 0x8d000000u && archive_is(m, file_ + kFileName, kArchiveName);
    }

    void trace(const char* action, Memory& m) const {
        if (trace_)
            std::fprintf(stderr, "mslug6 map: %s at VBlank %llu script=%08x\n", action,
                         static_cast<unsigned long long>(frame_), m.read32(kScriptCursor));
    }

    std::array<std::uint32_t, kPartitionBytes / 4> contents_{};
    std::uint32_t file_ = 0;
    std::uint64_t frame_ = 0;
    bool attempted_ = false;
    bool ready_ = false;
    bool enabled_ = false;
    bool trace_ = false;
};

}  // namespace

void preload_map_resources(sh4::Ctx& c, Memory& m) {
    if (active)
        active->tick(c, m);
}

bool reuse_map_resources(sh4::Ctx& c, Memory& m) {
    return active && active->reuse(c, m);
}

void before_partition_open(sh4::Ctx& c, Memory& m) {
    if (active)
        active->before_open(c, m);
}

void remember_map_partition(const sh4::Ctx& c, Memory& m) {
    if (active)
        active->on_open_complete(c, m);
}

std::unique_ptr<boot::Patch> make_map_preload_patch() {
    return std::make_unique<MapPreloadPatch>();
}

}  // namespace dream::mslug6::patches
