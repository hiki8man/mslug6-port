#pragma once

#include "boot/arcade_settings.h"

namespace dream::mslug6::settings {

std::unique_ptr<boot::ArcadeSettings> make_arcade_settings();

}  // namespace dream::mslug6::settings
