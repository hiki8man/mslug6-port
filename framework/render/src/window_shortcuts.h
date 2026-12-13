#pragma once

#include <SDL3/SDL.h>

namespace dream::render {

enum class WindowShortcut { None, Fullscreen, Capture, QuickSave, QuickLoad, Consume };

// Decide on key-down, before either ImGui or the rebind dialog sees Return.
// Checking modifiers on every frame can turn a Ctrl+F11 into a second, plain F11.
inline WindowShortcut window_shortcut(const SDL_KeyboardEvent& key, bool capturing) {
    const auto mods = key.mod & (SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_GUI | SDL_KMOD_SHIFT);
    if (key.scancode == SDL_SCANCODE_F7 || key.scancode == SDL_SCANCODE_F8) {
        if (capturing || key.repeat || mods != 0)
            return WindowShortcut::Consume;
        return key.scancode == SDL_SCANCODE_F7 ? WindowShortcut::QuickSave
                                               : WindowShortcut::QuickLoad;
    }
    const bool alt_return =
        (key.scancode == SDL_SCANCODE_RETURN || key.scancode == SDL_SCANCODE_KP_ENTER) &&
        (mods & SDL_KMOD_ALT) && !(mods & ~SDL_KMOD_ALT);
    if (!alt_return && key.scancode != SDL_SCANCODE_F11)
        return WindowShortcut::None;
    if (capturing || key.repeat)
        return WindowShortcut::Consume;
    if (alt_return || mods == 0)
        return WindowShortcut::Fullscreen;
    if ((mods & SDL_KMOD_CTRL) && !(mods & ~SDL_KMOD_CTRL))
        return WindowShortcut::Capture;
    return WindowShortcut::Consume;
}

}  // namespace dream::render
