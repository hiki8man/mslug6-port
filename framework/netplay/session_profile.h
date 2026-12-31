#pragma once

#include <string>

#include "dream/runtime/sh4/translation_plan.h"

#include "netplay/adapter.h"
#include "session/boot_profile.h"
#include "session/game_profile.h"

namespace dream::netplay {

// The simulation and the presenter share one set of patches. Render jobs can
// retain pointers to those patches until after the guest fiber has stopped.
struct SessionProfile {
    SessionProfile(const char* executable, const boot::GameProfile& game, const std::string& config,
                   Adapter adapter = {});

    sh4::TranslationPin translations;
    const boot::GameProfile& game;
    boot::BootProfile profile;
    boot::Patches patches;
    std::uint32_t sdk_modules = 0;
    bool crop_enabled = false;
    bool cancelled = false;
};

}  // namespace dream::netplay
