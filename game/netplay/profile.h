#pragma once

#include "netplay/adapter.h"
#include "netplay/history.h"

namespace dream {
class System;
}

namespace game {
dream::netplay::Adapter netplay_adapter();
dream::netplay::UploadProbe uploads(dream::System& sys);
}  // namespace game
