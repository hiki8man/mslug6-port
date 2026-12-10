#pragma once

#include <string>

#include "dream/translator/config/game_config.h"

namespace dream::mslug6 {

// Prepares Metal Slug 6 ROM assets inside <exe_dir>/data:
//   1. Loads i18n locales and any saved language preference from data/config.toml (default: "en").
//   2. If data/cart/ + data/mslug6_payload.bin already exist and match, returns immediately.
//   3. Otherwise looks for loose ROM chips or a MAME mslug6.zip archive in data/, extracts,
//      verifies CRC32, decrypts the EPR payload, and deletes the source .zip on success.
//   4. If no valid ROM is present, prompts the user to place the ROM and click Confirm (or Exit).
// Returns true when GameConfig is populated and ready to boot, or false if the user cancelled.
bool prepare_mslug6_rom(const char* argv0, dream::translator::GameConfig& cfg,
                        std::string& virtual_config_path);

}  // namespace dream::mslug6
