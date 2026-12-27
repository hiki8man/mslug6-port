#pragma once

#include <filesystem>
#include <string>
#include <vector>

#include "rom/chip_data.h"

namespace dream::rom {

struct Cartridge;

// On success, returns verified full chips in manifest order. Members from a
// single solid folder share one read-only allocation. On failure out is unchanged.
bool read_seven_zip(const std::filesystem::path& path, const Cartridge& cart,
                    std::vector<ChipData>& out, std::string& error);

}  // namespace dream::rom
