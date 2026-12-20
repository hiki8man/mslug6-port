#pragma once
#include "netplay/machine.h"

namespace dream::netplay {
int headless(int argc, char** argv, const boot::GameProfile&,
             const std::function<UploadProbe(System&)>& probe, Adapter adapter);
}  // namespace dream::netplay
