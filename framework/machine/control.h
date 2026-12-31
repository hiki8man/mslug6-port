#pragma once

namespace dream::boot {

// Guest dispatch exits raised by the board or by a host watchdog.
struct StopRun {
    const char* why;
};

struct SoftReset {};

}  // namespace dream::boot
