#pragma once

#include <string>

#include "dream/translator/config/game_config.h"

namespace dream::boot {

// Portable startup for Metal Slug 6 when launched without --config:
//   1. Ensures <exe_dir>/data exists.
//   2. Checks whether data/cart/ (5 chips) and data/mslug6_payload.bin are already prepared.
//   3. Otherwise searches data/ for either the 5 raw chip files or a .zip (e.g. mslug6.zip),
//      extracts/moves them to data/cart/, verifies CRC32, decrypts mslug6_payload.bin, and
//      deletes the source .zip upon success.
//   4. If still missing or invalid, prompts the user with a Confirm/Exit dialog and retries
//      when the user clicks Confirm.
// Returns true and populates `cfg` + `virtual_config_path` when ready to boot; false if the
// user chose to exit.
bool prepare_portable_mslug6(const char* argv0, dream::translator::GameConfig& cfg,
                             std::string& virtual_config_path);

}  // namespace dream::boot
