#pragma once

namespace dream::input {
// Call after SDL_INIT_GAMEPAD, before the first enumeration.
int supplement_controller_mappings();
}  // namespace dream::input
