#pragma once

#include "dream/log.h"

#include "host/paths.h"

namespace dream::host {

// Process-level options only. The driver still owns the complete game CLI.
enum class Command { Play, Version, Info, Probe, Help };
Command command(int argc, char** argv) noexcept;
void start_logging(const Paths& paths, const char* game, int argc, char** argv, bool netplay_driver,
                   bool integrated_lobby) noexcept;
bool log_enabled(unsigned module, unsigned level) noexcept;
void log_emit(unsigned module, unsigned level, const char* text) noexcept;

}  // namespace dream::host
