#include "input/input_mapper.h"

#include "input/device_manager.h"
#include <SDL3/SDL.h>

namespace dream::input {
namespace {

using render::ArcadeAction;
using render::Binding;
using render::BindSource;

constexpr unsigned index(ArcadeAction a) {
    return static_cast<unsigned>(a);
}

constexpr unsigned slot_for(unsigned action) {
    return action < index(ArcadeAction::P2Up)      ? 0u
           : action < index(ArcadeAction::SysMenu) ? 1u
                                                   : 2u;
}

// Window sends these controls directly to the menu. A custom system binding
// on the same physical input must not also pause, close or reset the game.
bool navigates_menu(int scan, const Binding& binding) {
    if (scan)
        return scan == SDL_SCANCODE_RETURN || scan == SDL_SCANCODE_KP_ENTER ||
               scan == SDL_SCANCODE_UP || scan == SDL_SCANCODE_DOWN || scan == SDL_SCANCODE_LEFT ||
               scan == SDL_SCANCODE_RIGHT || scan == SDL_SCANCODE_HOME ||
               scan == SDL_SCANCODE_END || scan == SDL_SCANCODE_PAGEUP ||
               scan == SDL_SCANCODE_PAGEDOWN || scan == SDL_SCANCODE_DELETE ||
               scan == SDL_SCANCODE_BACKSPACE;
    const auto& code = binding.code;
    return code == "a" || code == "b" || code == "south" || code == "east" ||
           code.starts_with("dp") || code == "leftx" || code == "lefty" || code == "raw_b0" ||
           code == "raw_b1" || code == "raw_a0" || code == "raw_a1" || code.starts_with("raw_h0_");
}

}  // namespace

void InputMapper::configure(const render::ArcadeInputMap& map) {
    selected_ = map.selected_device;
    rules_.clear();
    rearm_ = true;
    active_.fill(false);
    bool keyboard_menu = false;
    const auto add = [&](unsigned action, const Binding& b, unsigned mask) {
        const unsigned slot = slot_for(action);
        if (!b.bound())
            return;
        if (b.source == BindSource::Key) {
            if (slot != 2 && !selected_[slot].empty())
                return;
            const auto scan = SDL_GetScancodeFromName(b.code.c_str());
            if (scan == SDL_SCANCODE_UNKNOWN || scan == SDL_SCANCODE_F11 ||
                scan == SDL_SCANCODE_F7 || scan == SDL_SCANCODE_F8 || scan == SDL_SCANCODE_ESCAPE)
                return;
            keyboard_menu |= action == index(ArcadeAction::SysMenu);
            rules_.push_back({static_cast<int>(scan), {}, slot, action, mask});
        } else if (!selected_[slot].empty()) {
            rules_.push_back({0, b, slot, action, mask});
        }
    };
    for (unsigned i = 0; i < map.bindings.size(); ++i)
        for (const auto& binding : map.bindings[i]) add(i, binding, 0);
    // An old or invalid pad-only menu binding must never lock the user out.
    if (!keyboard_menu)
        add(index(ArcadeAction::SysMenu), {BindSource::Key, "Tab"}, 0);
    for (unsigned p = 0; p < 2; ++p) {
        const auto first = index(p ? ArcadeAction::P2Btn1 : ArcadeAction::P1Btn1);
        for (const auto& c : map.combos[p])
            if (c.mask)
                add(first, selected_[p].empty() ? c.kbd : c.pad, c.mask);
    }
}

bool InputMapper::menu_key(int scan, bool menu_open) const {
    if (!scan || (menu_open && navigates_menu(scan, {})))
        return false;
    for (const auto& rule : rules_)
        if (rule.scan == scan && rule.action == index(ArcadeAction::SysMenu))
            return true;
    return false;
}

void InputMapper::Rule::apply(Presses& out) const {
    if (!mask)
        out[action] = true;
    else
        for (unsigned b = 0; b < 6; ++b)
            if (mask & (1u << b))
                out[action + b] = true;
}

void InputMapper::key_down(Presses& out, int scan) const {
    if (!scan)
        return;
    for (const auto& rule : rules_)
        if (rule.slot < 2 && rule.scan == scan)
            rule.apply(out);
}

void InputMapper::button_down(Presses& out, std::uint32_t instance, std::string_view button) const {
    if (!instance)
        return;
    for (const auto& rule : rules_)
        if (rule.slot < 2 && instance_[rule.slot] == instance &&
            rule.pad.source == BindSource::Button &&
            DeviceManager::canonical_button(rule.pad.code) == button)
            rule.apply(out);
}

void InputMapper::update(const DeviceManager& devices, const bool* keys, bool blocked,
                         bool menu_open, bool menu_press, const Presses& taps) {
    decltype(instance_) now{};
    for (const auto& device : devices.devices())
        for (unsigned p = 0; p < selected_.size(); ++p)
            if (device.key == selected_[p])
                now[p] = device.instance;
    decltype(held_) active{}, consumed{};
    for (const auto& r : rules_) {
        const bool down = r.scan ? (keys && keys[r.scan]) : devices.down(selected_[r.slot], r.pad);
        if (!down)
            continue;
        if (menu_open && r.slot == 2 && navigates_menu(r.scan, r.pad))
            consumed[r.action] = true;
        r.apply(active);
    }
    for (unsigned p = 0; p < active_.size(); ++p)
        active_[p] = !blocked && !rearm_ && !menu_open && now[p] == instance_[p] &&
                     (selected_[p].empty() || now[p] != 0);
    for (unsigned i = 0; i < active.size(); ++i) {
        const auto p = slot_for(i);
        // Require a fresh press after binding, focus recovery or a new connection.
        // Unplugging the other player's device must never clear a held input.
        const bool tap = taps[i] && player_active(p) && !wait_release_[i];
        if (blocked || rearm_ || now[p] != instance_[p] || (menu_open && p < 2) || consumed[i])
            wait_release_[i] = active[i];
        if (!active[i])
            wait_release_[i] = false;
        const bool down = active[i] && !wait_release_[i];
        pressed_[i] = (down || tap) && !held_[i];
        held_[i] = down;
    }
    // A key may have gone down and back up before SDL's keyboard snapshot.
    // Preserve the press without inventing a held key or another release.
    if (menu_press && !blocked)
        pressed_[index(ArcadeAction::SysMenu)] = true;
    instance_ = now;
    rearm_ = blocked;
}

}  // namespace dream::input
