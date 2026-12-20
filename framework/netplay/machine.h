#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "netplay/adapter.h"
#include "netplay/history.h"

namespace dream {
struct AudioSources;
class System;
namespace aica {
class Aica;
}
namespace boot {
struct GameProfile;
}
}  // namespace dream

namespace dream::netplay {

struct SessionProfile;

// Presentation lives outside rollback state. All callbacks run on the simulation thread.
struct OutputSink {
    virtual ~OutputSink() = default;
    virtual void draw(std::span<const std::uint32_t>, const std::uint32_t*, System&) = 0;
    virtual void begin(int frame, bool preview, Inputs keys) = 0;
    virtual void vblank(std::uint64_t frame, std::uint64_t cycles) = 0;
    virtual void end(const AudioSources& sources) = 0;
    // Opt in only when an unconfirmed step's output can be kept without replay.
    virtual bool can_reuse(const Output&) const { return false; }
    virtual void reused(int) {}
    virtual void publish(bool preview) = 0;
    virtual void confirm(int frame) = 0;
    virtual void attach(aica::Aica& aica) = 0;
    virtual void sample() = 0;
    virtual std::uint32_t input() = 0;
    virtual void pump() = 0;
    virtual void set_timing(std::string text) = 0;
};

struct Boot {
    std::string config = "game/game.toml";
    std::string replay;
    std::uint64_t rtc = 1770000000;
    unsigned first = 2400;
    unsigned difficulty = 0;
    bool blood = true;
    Adapter adapter{};
    std::vector<std::uint8_t> board;
    OutputSink* sink = nullptr;
};

class Machine {
public:
    explicit Machine(SessionProfile&);
    ~Machine();
    void start(const Boot&);
    System& system();
    Inputs recorded(unsigned vblank) const;
    Output advance(int frame, Inputs, bool preview = false);
    OutputSink* sink() const;
    bool has_recording() const;
    Checkpoint::Image capture(Checkpoint::Scope scope = Checkpoint::Scope::Devices,
                              StepInfo* step = nullptr);
    void restore(Checkpoint::Image, Checkpoint::Scope scope = Checkpoint::Scope::Devices);
    void restore_reused(int frame, Inputs keys, const ReusedStep&);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace dream::netplay
