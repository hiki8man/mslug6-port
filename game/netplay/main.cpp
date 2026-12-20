#include "dream/runtime/system.h"

#include "game/game.h"
#include "netplay/headless.h"

namespace game {
dream::netplay::Adapter netplay_adapter();
}

namespace {
// The MS6 sprite uploader copies from r10 to the r9 store-queue address.
// This hint cannot affect correctness: History rechecks every 64 bytes.
dream::netplay::UploadProbe uploads(dream::System& sys) {
    return [&sys](std::uint32_t dest) -> std::optional<dream::netplay::Upload> {
        const auto& c = sys.ctx;
        if (c.pr != 0x8c03d150u || dest != (c.r[9] & 0x007fffffu) ||
            !dream::Memory::is_fast_ram(c.r[10]) || (c.r[12] != 128 && c.r[12] != 18432))
            return std::nullopt;
        return dream::netplay::Upload{c.r[10] & 0x00ffffffu, c.r[12]};
    };
}
}  // namespace

int main(int argc, char** argv) {
    return dream::netplay::headless(argc, argv, game::profile(), uploads, game::netplay_adapter());
}
