#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

#include "boot/arcade_settings.h"
#include "boot/boot_video.h"
#include "boot/boot_window.h"
#include "machine/memory_slot.h"
#include "state/slot_store.h"

namespace dream::boot {
struct BootMachine;
struct BootOptions;
struct BootProfile;
struct BootSession;
struct GameProfile;
struct GuestRun;
class SequenceCapture;

// One renderer lifetime per boot. Only the event loop and the guest worker
// use this state, and both have stopped before it is destroyed.
class WindowRun {
public:
    WindowRun(BootSession& s, BootMachine& m, Patches& p, const GameProfile& g,
              const BootOptions& o, SequenceCapture* capture = nullptr)
        : session(s), machine(m), patches(p), game(g), opt(o), sequence(capture) {}
    ~WindowRun();
    bool open(const BootProfile& profile);
    void run(GuestRun& guest, std::uint32_t entry);
    void report_timing();
    void close();

private:
    void attach();
    void detach();
    void render_stream(const std::vector<std::uint32_t>& stream);
    void vblank();
    void update_audio_levels();
    void service_slot(std::uint32_t& next_pc);
    SlotNotice save_slot(unsigned number, std::uint32_t next_pc);
    SlotNotice load_slot(unsigned number, std::uint32_t& next_pc);
    void sample_input();
    void finish_recording(const char* reason);
    void pace();
    void measure_vblank(std::uint64_t frame);

    BootSession& session;
    BootMachine& machine;
    Patches& patches;
    const GameProfile& game;
    const BootOptions& opt;
    SequenceCapture* sequence;

    std::unique_ptr<ArcadeSettings> arcade;
    std::unique_ptr<Live> live;
    VideoQueue video;
    VideoSnapshots snapshots;
    std::unique_ptr<MemorySlot> slot;
    SlotData slot_frame;
    unsigned cached_slot = 0;
    std::unique_ptr<SlotStore> store;
    WindowRunState window_state;
    bool restart_renderer = false;
    bool attached = false;
    bool audio_monitor = false;
    std::uint64_t last_underflows = 0, last_dropped = 0;
    std::function<void(const std::vector<std::uint32_t>&)> previous_render;
    std::function<void()> previous_vblank;
    std::function<void()> previous_maple_read;

    using HostClock = std::chrono::steady_clock;
    std::optional<HostClock::time_point> save_deadline;
    void pace_until(HostClock::time_point target);
    HostClock::duration paused_for{};
    HostClock::time_point first_measured{}, last_measured{};
    std::uint64_t first_cycles = 0, last_cycles = 0;
    std::vector<double> logic_intervals;
};
}  // namespace dream::boot
