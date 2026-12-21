#pragma once

#include "boot/video/panel.h"
#include "boot/video/video_queue.h"
#include "netplay/history.h"

namespace dream::netplay {

// Both peers play their own P1 profile. The session assigns the remote seat.
inline void publish_window_input(const render::Window& window, boot::VideoQueue& queue) {
    if (!window.arcade_active(0)) {
        queue.clear_input();
        return;
    }
    const auto held = boot::read_panel(window, render::ArcadeAction::P1Up);
    queue.publish_input(held.controller(), {}, held.coin, false);
}

// LocalInput owns SOCD and caches the resolved sample for retries of this frame.
inline std::uint32_t read_window_input(const boot::VideoQueue& queue) {
    maple::ControllerState unused;
    bool p1_coin, unused_coin;
    const auto pad = queue.read_input(unused, p1_coin, unused_coin);
    return static_cast<std::uint16_t>(~pad.buttons) | (p1_coin ? coin : 0u);
}

}  // namespace dream::netplay
