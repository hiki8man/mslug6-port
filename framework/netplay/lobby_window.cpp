#include "netplay/lobby_window.h"

#include <charconv>
#include <cstdio>
#include <memory>
#include <stdexcept>
#include <utility>

#include "dream/log.h"
#include "dream/runtime/i18n.h"

#include "boot/boot_video.h"
#include "netplay/lobby_view.h"
#include "netplay/session_profile.h"
#include <SDL3/SDL.h>
#include <imgui_impl_sdl3.h>

namespace dream::netplay {
namespace {

void join_address(RoomOptions& o, const std::string& address) {
    const auto pos = address.find(':');
    o.peer = address.substr(0, pos);
    if (pos == std::string::npos)
        return;
    const auto* end = address.data() + address.size();
    const auto port = std::from_chars(address.data() + pos + 1, end, o.port);
    if (port.ec != std::errc{} || port.ptr != end || o.port < 1024 || o.port > 65535) {
        DREAM_LOG_WARN(Netplay, "Invalid UDP port");
        throw std::invalid_argument("invalid UDP port");
    }
}

std::string explain(std::string_view what) {
    const auto& lang = i18n::global().language();
    const bool tw = lang == "zh_TW";
    if (tw || lang == "zh_CN") {
        if (what == "fault" || what == "unexpected guest exception")
            return tw ? "遊戲執行異常，請查看本機日誌。" : "游戏执行异常，请查看本机日志。";
        if (what == "Gekko peer disconnected" || what == "input confirmation timeout")
            return tw ? "對方連線中斷或輸入逾時。" : "对方连接中断或输入超时。";
        if (what == "confirmed frame mismatch" || what == "Gekko desync detected")
            return tw ? "雙方遊戲狀態不同步。" : "双方游戏状态不同步。";
        if (what == "peer left")
            return tw ? "對方已離開房間。" : "对方已离开房间。";
        if (what.find("timeout") != what.npos)
            return tw ? "連線逾時，請檢查位址和連接埠。" : "连接超时，请检查地址和端口。";
        if (what.find("IPv4") != what.npos || what == "invalid UDP port")
            return tw ? "請輸入 IPv4 位址，連接埠範圍為 1024–65535。"
                      : "请输入 IPv4 地址，端口范围为 1024–65535。";
        if (what == "cannot open UDP port")
            return tw ? "無法開啟 UDP 連接埠。" : "无法打开 UDP 端口。";
        if (what == "netplay protocol mismatch")
            return tw ? "雙方聯機協議版本不同。" : "双方联机协议版本不同。";
        if (what == "simulation core or mode mismatch")
            return tw ? "雙方模擬核心或執行模式不同。" : "双方模拟核心或运行模式不同。";
        if (what == "game revision or cartridge mismatch")
            return tw ? "雙方遊戲版本或卡帶資料不同。" : "双方游戏版本或卡带数据不同。";
        if (what == "netplay rules or patches mismatch")
            return tw ? "雙方聯機規則或補丁不同。" : "双方联机规则或补丁不同。";
        if (what == "netplay translation plan or patches mismatch")
            return tw ? "雙方翻譯設定、函式清單或補丁不同。" : "双方翻译设置、函数清单或补丁不同。";
        if (what == "build or session mismatch")
            return tw ? "雙方版本或設定不一致。" : "双方版本或设置不一致。";
    }
    if (what == "fault" || what == "unexpected guest exception")
        return "Game execution failed. Check the local log.";
    return std::string(what);
}

struct LobbyEvents {
    boot::Live& live;
    render::Window& window;
    LobbyEvents(boot::Live& owner, LobbyView& view) : live(owner), window(owner.window) {
        live.imgui.set_custom_menu([&view](float scale) { view.draw(scale); });
        window.set_escape_quits(false);
        // The lobby has no render thread. Consume text and clipboard events
        // here while SDL's text pointers are valid, before the next poll.
        window.set_event_callback(
            [](const void* ev, void*) {
                ImGui_ImplSDL3_ProcessEvent(static_cast<const SDL_Event*>(ev));
            },
            nullptr);
    }
    ~LobbyEvents() {
        SDL_StopTextInput(window.sdl_window());
        window.set_event_callback(nullptr, nullptr);
        live.imgui.set_custom_menu({});
    }
};

std::unique_ptr<Room> wait_for_room(boot::Live& live, LobbyView& view, const Boot& start,
                                    const RoomOptions& defaults, RoomOptions& options,
                                    Parameters& p, bool& closed) {
    auto& host = live.window;
    DREAM_LOG_INFO(Netplay, "Lobby opened");
    view.definitions = defaults.definitions;
    view.rules = defaults.rules;
    LobbyEvents events(live, view);
    std::unique_ptr<Lobby> lobby;
    auto parent = LobbyPage::Home;
    while (host.poll(true)) {
        try {
            if (lobby) {
                auto match = lobby->poll(12);
                view.room = lobby->state();
                view.delay = view.room.delay;
                view.runahead = view.room.ra;
                view.rules = view.room.rules;
                if (match) {
                    p = {{view.delay, view.delay}, view.runahead};
                    options.rules = view.rules;
                    options.ready = true;
                    view.page = LobbyPage::Starting;
                    live.redraw(true, true);
                    return match;
                }
            }
            live.redraw(true, true);
            auto action = std::exchange(view.action, LobbyAction::None);
            if (host.pressed(render::Control::Back))
                action = LobbyAction::Back;
            switch (action) {
                case LobbyAction::None:
                    break;
                case LobbyAction::Quit:
                    return {};
                case LobbyAction::Back:
                    if (view.page == LobbyPage::Home)
                        return {};
                    lobby.reset();
                    view.room = {};
                    view.page = std::exchange(parent, LobbyPage::Home);
                    if (view.page == LobbyPage::Join)
                        SDL_StartTextInput(host.sdl_window());
                    else
                        SDL_StopTextInput(host.sdl_window());
                    break;
                case LobbyAction::Join:
                    view.page = LobbyPage::Join;
                    SDL_StartTextInput(host.sdl_window());
                    break;
                case LobbyAction::Create:
                case LobbyAction::Connect:
                    SDL_StopTextInput(host.sdl_window());
                    parent = view.page;
                    options = defaults;
                    view.host = action == LobbyAction::Create;
                    options.seat = view.host ? 1u : 2u;
                    if (!view.host)
                        join_address(options, view.address);
                    p = {{view.delay, view.delay}, view.runahead};
                    lobby = std::make_unique<Lobby>(options, p, start.adapter.compatibility);
                    options.port = lobby->state().port;
                    view.page = LobbyPage::Room;
                    break;
                case LobbyAction::Rules:
                    lobby->set_rules(view.rules, view.delay, view.runahead);
                    break;
                case LobbyAction::Ready:
                    lobby->ready(!view.room.local_ready);
                    break;
            }
        } catch (const std::exception& e) {
            lobby.reset();
            view.error = explain(e.what());
            view.page = LobbyPage::Error;
            std::fprintf(stderr, "LAN lobby: %s\n", e.what());
        }
        if (!live.error.empty()) {
            DREAM_LOG_ERROR(Video, "Lobby redraw failed");
            throw std::runtime_error(live.error);
        }
        if (!lobby)
            render::sleep_precise_ns(12'000'000);
    }
    closed = true;
    return {};
}

struct Visit {
    LobbyView view;
    RoomOptions options;
    Parameters params;
    std::unique_ptr<Room> room;

    Visit(bool embedded, Parameters requested) {
        view.embedded = embedded;
        view.delay = requested.delay[0];
        view.runahead = requested.runahead;
    }
};

struct RestoreTitle {
    render::Window& window;
    std::string title;
    explicit RestoreTitle(render::Window& host)
        : window(host), title(SDL_GetWindowTitle(host.sdl_window())) {}
    ~RestoreTitle() {
        if (window.is_open())
            SDL_SetWindowTitle(window.sdl_window(), title.c_str());
    }
};

bool lobby_loop(render::Window& host, Visit& visit, const char* executable,
                const boot::GameProfile& game, const Boot& start, const RoomOptions& defaults,
                const PlayMatch& play) {
    auto& [view, opts, p, room] = visit;
    for (;;) {
        if (host.is_open()) {
            // Consume queued input from the previous menu or match before
            // attaching the new ImGui context, respecting a pending close.
            host.set_event_callback(nullptr, nullptr);
            host.cancel_capture();
            host.set_escape_quits(false);
            if (!host.poll(true))
                return false;
        }
        // Every match uses an isolated, freshly booted board.
        SessionProfile session(executable, game, start.config, start.adapter);
        if (session.cancelled)
            return false;
        auto live = start_window(host, session);
        bool closed = false;
        if (!room) {
            host.set_aspect_ratio(0, 0);
            room = wait_for_room(*live, view, start, defaults, opts, p, closed);
        }
        if (!room)
            return !closed;
        live->update_presentation();
        view.page = LobbyPage::Home;
        view.room = {};
        try {
            play_window(
                *live, session, opts.volume,
                [&](OutputSink& sink) { return play(session, *room, opts, p, &sink); }, closed);
        } catch (const std::exception& e) {
            std::fprintf(stderr, "LAN match: %s\n", e.what());
            if (std::string_view(e.what()) != "local player left") {
                if (std::string_view(e.what()) != "peer left")
                    DREAM_LOG_ERROR(Netplay, "Match failed, returning to lobby");
                view.error = explain(e.what());
                view.page = LobbyPage::Error;
            }
        }
        room.reset();
        if (closed)
            return false;
    }
}
}  // namespace

int run_lobby(const char* executable, const boot::GameProfile& game, const Boot& start,
              const RoomOptions& defaults, Parameters requested, const PlayMatch& play) {
    render::Window host;
    Visit visit(false, requested);
    lobby_loop(host, visit, executable, game, start, defaults, play);
    return 0;
}

boot::LobbyExit visit_lobby(boot::Live& live, boot::StartMatch& match, const Boot& start,
                            const RoomOptions& defaults, Parameters requested,
                            const PlayMatch& play) {
    auto& host = live.window;
    if (!host.is_open())
        return boot::LobbyExit::Closed;
    RestoreTitle restore(host);
    SDL_SetWindowTitle(host.sdl_window(), (restore.title + " - P2P").c_str());
    auto visit = std::make_shared<Visit>(true, requested);
    visit->view.paused_game = true;
    bool closed = false;
    visit->room =
        wait_for_room(live, visit->view, start, defaults, visit->options, visit->params, closed);
    if (!visit->room)
        return closed ? boot::LobbyExit::Closed : boot::LobbyExit::Resume;
    visit->view.paused_game = false;
    // Keep the connected socket across teardown, without holding references
    // to the offline Live, ImGui context, board or guest callback.
    match = [visit, start, defaults, play](render::Window& window, const char* executable,
                                           const boot::GameProfile& game) {
        RestoreTitle title(window);
        return lobby_loop(window, *visit, executable, game, start, defaults, play);
    };
    return boot::LobbyExit::Start;
}
}  // namespace dream::netplay
