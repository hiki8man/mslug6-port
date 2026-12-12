#include "boot/boot_video.h"

#ifdef DREAM_WITH_RENDERER
#include <cstdlib>
#include <cstring>
#include <thread>

namespace dream::boot {
VideoStress::VideoStress() {
    if (const char* mode = std::getenv("DREAM_VIDEO_STRESS")) {
        if (!std::strcmp(mode, "present"))
            point = Point::Present;
        else if (!std::strcmp(mode, "offscreen"))
            point = Point::Offscreen;
        else if (!std::strcmp(mode, "logic"))
            point = Point::Logic;
        else if (!std::strcmp(mode, "baseline"))
            point = Point::Baseline;
    }
    if (const char* value = std::getenv("DREAM_VIDEO_STRESS_FIRST"))
        first = std::strtoull(value, nullptr, 10);
    if (const char* value = std::getenv("DREAM_VIDEO_STRESS_LAST"))
        last = std::strtoull(value, nullptr, 10);
}

void VideoStress::stall(Point stage, std::uint64_t frame) {
    if (stage == Point::Logic && frame != first + 1)
        return;
    if (point == stage && frame >= first && frame < last) {
        ++stalls;
        std::this_thread::sleep_for(delay);
    }
}

}  // namespace dream::boot
#endif
