#pragma once

#include <optional>
#include <string>

#include "dream/render/ui/navigation.h"

#include "netplay/lobby.h"

namespace dream::netplay {

enum class LobbyPage { Home, Join, Room, Starting, Error };
enum class LobbyAction { None, Create, Join, Connect, Back, Rules, Ready, Quit };

// Window thread only. The controller consumes action after drawing and owns
// page transitions, SDL text input, back commands and the live room.
struct LobbyView {
    LobbyPage page = LobbyPage::Home;
    unsigned delay = 2, runahead = 1;
    bool host = true, embedded = false;
    RuleList definitions;
    RuleValues rules{};
    bool paused_game = false;
    std::string address, error;
    LobbyState room;
    LobbyAction action = LobbyAction::None;

    void draw(float scale);

private:
    render::ui::MenuNavigation nav_;
    std::optional<LobbyPage> previous_;
    bool connected_ = false;

    void draw_home(float scale);
    void draw_join(float scale, bool opening);
    void draw_room(float scale);
};

}  // namespace dream::netplay
