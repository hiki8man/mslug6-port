#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <string>

#include "netplay/history.h"

namespace dream {
class System;
namespace boot {
struct GameProfile;
}
}  // namespace dream

namespace dream::netplay {

// Positive buttons, plus a separate coin wire per cabinet seat.
using Inputs = std::array<std::uint32_t, 2>;
constexpr std::uint32_t coin = 1u << 16;
struct Output {
    std::uint64_t ta = 0, pcm = 0;
    std::uint32_t draws = 0, samples = 0;
    bool operator==(const Output&) const = default;
};

struct Boot {
    std::string config = "game/game.toml";
    std::string replay;
    std::uint64_t rtc = 1770000000;
    unsigned first = 2400;
};

class Machine {
public:
    explicit Machine(const boot::GameProfile&);
    ~Machine();
    void start(const char* executable, const Boot&);
    System& system();
    Inputs recorded(unsigned vblank) const;
    Output advance(int frame, Inputs);
    Checkpoint::Image capture(Checkpoint::Scope scope = Checkpoint::Scope::Devices);
    void restore(Checkpoint::Image, Checkpoint::Scope scope = Checkpoint::Scope::Devices);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace dream::netplay
