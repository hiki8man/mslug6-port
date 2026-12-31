#pragma once

#include <cstdio>

#include "session/options.h"

namespace dream::boot {

void print_usage(const char* argv0, std::FILE* out);
ParseResult parse_boot_args(int argc, char** argv, BootOptions& opt);

}  // namespace dream::boot
