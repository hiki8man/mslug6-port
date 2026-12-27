#pragma once

#include <string>

#include "dream/runtime/sh4/translation_plan.h"

#include "boot/boot.h"
#include "boot/boot_profile.h"
#include "netplay/adapter.h"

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
    bool crop_enabled = false;
    bool cancelled = false;
};

}  // namespace dream::netplay
