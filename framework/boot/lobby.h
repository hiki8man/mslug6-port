#pragma once

#include <functional>
#include <string>

namespace dream::render {
class Window;
}

namespace dream::boot {
struct GameProfile;
struct Live;

// The lobby borrows the paused offline renderer. Only a confirmed match
// transfers a continuation to the launcher, after the old board shuts down.
enum class LobbyExit { Resume, Start, Closed };
using StartMatch = std::function<bool(render::Window&, const char*, const GameProfile&)>;
using OpenLobby = std::function<LobbyExit(Live&, const std::string&, StartMatch&)>;
}  // namespace dream::boot
