// Drive the real menu at a fixed frame interval. No native window, GPU or ROM required.
#include <chrono>
#include <filesystem>
#include <fstream>

#include "dream/log_settings.h"
#include "dream/render/ui/overlay.h"
#include "dream/runtime/i18n.h"

#include "doctest.h"
#include "render/ui/menu_font.h"
#include <imgui.h>

namespace dream::render::ui {

namespace {
constexpr std::array choices{
    VideoFilterOption{VideoFilter::Joined, "original", "video.filter_original"},
    VideoFilterOption{VideoFilter::OriginalPlus, "plus", "video.filter_original_plus"},
    VideoFilterOption{VideoFilter::NoSoftening, "point", "video.filter_no_softening"},
    VideoFilterOption{VideoFilter::SpriteXbrz2x, "fixed", "video.filter_sprite_xbrz"},
};
constexpr std::array test_options{
    VideoFilterOption{VideoFilter::Original, "original", "video.filter_original"},
    VideoFilterOption{VideoFilter::LinearSoftening, "linear_softening",
                      "video.filter_linear_softening"},
    VideoFilterOption{VideoFilter::SpriteXbrzAuto, "auto", "video.filter_sprite_xbrz"},
};
constexpr VideoFilterProfile test_filters{test_options};
}  // namespace

TEST_CASE("Video profiles honor game defaults, alias priority and the active device") {
    static constexpr std::array aliases{FilterAlias{"retired", VideoFilter::Joined}};
    static constexpr std::array flags{
        LegacyFilterFlag{"preferred", VideoFilter::SpriteXbrz2x, true},
        LegacyFilterFlag{"legacy", VideoFilter::SpriteXbrz2x}};
    constexpr VideoFilterProfile filters{choices, aliases, flags};
    ImGuiOverlay menu;
    menu.set_video_filters({}, true);
    CHECK(menu.video_filter() == VideoFilter::Original);
    menu.set_video_filters(filters, true);
    CHECK(menu.fallback_video_filter(VideoFilter::OriginalPlus) == VideoFilter::Joined);
    CHECK(menu.fallback_video_filter(VideoFilter::Joined) == VideoFilter::Original);
    CHECK(menu.video_filter() == VideoFilter::Joined);
    const auto name = "filter-test-" +
                      std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) +
                      ".toml";
    const auto load = [&](const char* keys) {
        std::ofstream(name) << "[video]\n" << keys << "\n";
        menu.set_config_path(name);
    };
    menu.set_active_backend(Backend::Direct3D11, false);
    load("filter = \"retired\"\nlegacy = true");
    CHECK(menu.video_filter() == VideoFilter::Joined);
    load("preferred = false\nlegacy = true");
    CHECK(menu.video_filter() == VideoFilter::Joined);
    load("legacy = true");
    CHECK(menu.video_filter() == VideoFilter::SpriteXbrz2x);
    load("filter = \"plus\"");
    CHECK(menu.video_filter() == VideoFilter::OriginalPlus);
    for (auto backend : {Backend::OpenGL, Backend::Direct3D9, Backend::Direct3D9Ex}) {
        menu.set_active_backend(backend, true);
        CHECK(menu.video_filter() == VideoFilter::Joined);
    }
    menu.set_active_backend(Backend::Vulkan, false);
    CHECK(menu.video_filter() == VideoFilter::OriginalPlus);
    menu.set_active_backend(Backend::OpenGL, false);
    load("filter = \"point\"");
    CHECK(menu.video_filter() == VideoFilter::NoSoftening);
    auto disabled = filters;
    disabled.enabled = false;
    menu.set_video_filters(disabled, true);
    CHECK(menu.video_filter() == VideoFilter::Original);
    menu.set_video_filters(filters, false);
    CHECK(menu.video_filter() == VideoFilter::Original);
    std::filesystem::remove(name);
}

struct MenuTest {
    using Page = ImGuiOverlay::Page;
    ImGuiOverlay ui;
    ImGuiOverlay::Actions result;
    unsigned slot_actions = 0;
    unsigned lobby_actions = 0;

    MenuTest() {
        ImGui::CreateContext();
        auto& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DisplaySize = ImVec2(640, 480);
        io.DeltaTime = 1.0f / 60.0f;
        io.Fonts->AddFontDefault();
        io.Fonts->Build();
        ui.set_video_filters(test_filters, true);
        ui.reopen_menu();
        frames();
    }
    ~MenuTest() { ImGui::DestroyContext(); }

    void frames(int count = 4) {
        for (int i = 0; i < count; ++i) {
            ui.process_events(true);
            ImGuiOverlay::Actions act;
            ui.draw_contents({true}, act);
            if (act.select_slot)
                ++slot_actions;
            if (act.open_lobby)
                ++lobby_actions;
            if (act.open_lobby || act.quit || act.resume || act.restart || act.arcade_setting ||
                act.bindings_changed || act.video_filter || act.presentation_changed ||
                act.select_slot || act.live_patch)
                result = act;
        }
    }
    void key(ImGuiKey code, int hold = 1) {
        result = {};
        slot_actions = 0;
        lobby_actions = 0;
        ImGui::GetIO().AddKeyEvent(code, true);
        frames(hold);
        ImGui::GetIO().AddKeyEvent(code, false);
        frames();
    }
    void back() {
        REQUIRE(ui.handle_back());
        frames();
    }
    Page page() const { return ui.page_; }
    bool choosing() const { return ui.choices_.has_value(); }
    int patch_value(std::size_t index) const { return ui.patches_.at(index).value; }
    bool restart_notice() const { return ui.patches_dirty_notice_; }
    int player() const { return ui.player_tab_; }
    void reopen() {
        ui.reopen_menu();
        frames();
    }
    void open_more() {
        REQUIRE(page() == Page::Main);
        key(ImGuiKey_Home);
        for (int i = 0; i < 2; ++i) key(ImGuiKey_DownArrow);
        key(ImGuiKey_Enter);
        REQUIRE(page() == Page::More);
    }
    void open_states() {
        key(ImGuiKey_End);
        key(ImGuiKey_UpArrow);
        key(ImGuiKey_UpArrow);
        key(ImGuiKey_Enter);
        REQUIRE(page() == Page::States);
    }
};

TEST_CASE_FIXTURE(MenuTest, "menu font has a stable fallback when no system font is available") {
    MenuFont font;
    ImFontAtlas atlas;
    constexpr const char* missing[] = {"does-not-exist/aw-test.ttf"};
    font.install(atlas, missing);
    REQUIRE(atlas.Build());
    REQUIRE(atlas.Fonts.Size == 1);
    CHECK(atlas.Fonts[0]->FindGlyphNoFallback('A') != nullptr);
    atlas.ClearTexData();
    font.request("手柄");
    CHECK_FALSE(font.prepare_upload(atlas));
    CHECK(atlas.IsBuilt());
}

TEST_CASE_FIXTURE(MenuTest, "compact menu font extends once and survives texture recreation") {
    MenuFont font;
    ImFontAtlas atlas;
    constexpr const char* paths[] = {"does-not-exist/aw-test.ttf", "C:/Windows/Fonts/msyh.ttc",
                                     "C:/Windows/Fonts/segoeui.ttf",
                                     "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf"};
    font.install(atlas, paths);
    REQUIRE(atlas.Sources.Size == 1);
    if (atlas.Sources[0].GlyphRanges == atlas.GetGlyphRangesDefault())
        return;  // No scalable system font on this test host.
    const auto rasterize = [&] {
        unsigned char* pixels = nullptr;
        int width = 0, height = 0;
        atlas.GetTexDataAsRGBA32(&pixels, &width, &height);
        REQUIRE(pixels != nullptr);
        REQUIRE(width * height < 4096 * 8192);
        atlas.ClearTexData();
        CHECK(atlas.TexPixelsAlpha8 == nullptr);
        CHECK(atlas.TexPixelsRGBA32 == nullptr);
        CHECK(atlas.IsBuilt());
        return atlas.Fonts[0]->Glyphs.Size;
    };
    const int first = rasterize();
    font.request(i18n::global().collect_glyph_text().c_str());
    CHECK_FALSE(font.prepare_upload(atlas));
    font.request("USB Ω");
    REQUIRE(font.prepare_upload(atlas));
    const int extended = rasterize();
    CHECK(extended == first + 1);
    CHECK(atlas.Fonts[0]->FindGlyphNoFallback(0x03a9) != nullptr);
    font.request("Ω");
    CHECK_FALSE(font.prepare_upload(atlas));
    CHECK(rasterize() == extended);
    font.request("雪山");
    REQUIRE(font.prepare_upload(atlas));
    rasterize();
    font.request("雪山");
    CHECK_FALSE(font.prepare_upload(atlas));
    CHECK(atlas.Fonts[0]->FindGlyphNoFallback(0x03a9) != nullptr);
}

TEST_CASE("lobby labels and connection errors are in the menu's shared glyph catalog") {
    i18n::Catalog catalog;
    CHECK(catalog.format("lobby.error.disconnected", {"input confirmation timeout"}) ==
          "input confirmation timeout");
    CHECK(catalog.tr("lobby.error.execution") ==
          std::string("Game execution failed. Check the local log."));
    REQUIRE(catalog.set_language("zh_CN"));
    CHECK(catalog.tr("lobby.runahead") == std::string("延时抵消 (RA)"));
    CHECK(catalog.format("lobby.error.disconnected", {"peer left"}) == "对方连接中断或输入超时。");
    REQUIRE(catalog.set_language("zh_TW"));
    CHECK(catalog.tr("lobby.runahead") == std::string("延時抵消 (RA)"));
    CHECK(catalog.collect_glyph_text().find("對方連線中斷或輸入逾時。") != std::string::npos);
}

TEST_CASE_FIXTURE(MenuTest, "menu wraps, jumps and restores the parent selection") {
    key(ImGuiKey_UpArrow);
    key(ImGuiKey_Enter);
    CHECK(result.quit);
    key(ImGuiKey_DownArrow);
    key(ImGuiKey_Enter);
    REQUIRE(page() == Page::Input);
    key(ImGuiKey_DownArrow);
    key(ImGuiKey_Enter);
    REQUIRE(page() == Page::GameInput);
    back();
    key(ImGuiKey_Enter);
    REQUIRE(page() == Page::GameInput);
    back();
    back();
    key(ImGuiKey_End);
    key(ImGuiKey_Enter);
    CHECK(result.quit);
    key(ImGuiKey_Home);
    key(ImGuiKey_Enter);
    CHECK(page() == Page::Input);
}

TEST_CASE_FIXTURE(MenuTest,
                  "offline More keeps its selection and returns through both back paths") {
    ui.set_lobby_available(true);
    ui.set_arcade_settings(std::array{ArcadeSettingEntry{ArcadeSettingGroup::Game, "test.enabled",
                                                         "arcade.now", MenuOption::toggle(true)}});
    ui.sync_arcade_settings(std::array{ArcadeSettingState{1}});
    ui.set_game_menu(
        "Test", {{"ordinary", "Ordinary", "restart", MenuOption::toggle(false)},
                 {"flag", "Flag", "flag", MenuOption::toggle(false), true, {}, PatchPage::Cheats}});
    open_more();
    for (const auto child : {Page::Arcade, Page::Patches, Page::Cheats}) {
        key(ImGuiKey_Enter);
        REQUIRE(page() == child);
        back();
        REQUIRE(page() == Page::More);
        key(ImGuiKey_Enter);
        REQUIRE(page() == child);
        key(ImGuiKey_End);
        key(ImGuiKey_Enter);
        REQUIRE(page() == Page::More);
        key(ImGuiKey_DownArrow);
    }
    reopen();
    key(ImGuiKey_Enter);
    REQUIRE(choosing());  // Interface language.
    back();
    REQUIRE(page() == Page::More);
    const auto language = ui.take_arcade_input().language;
    key(ImGuiKey_RightArrow);
    CHECK(result.bindings_changed);
    CHECK(ui.take_arcade_input().language != language);
    key(ImGuiKey_LeftArrow);
    CHECK(ui.take_arcade_input().language == language);
    key(ImGuiKey_DownArrow);
    key(ImGuiKey_Enter);
    REQUIRE(page() == Page::Main);
    key(ImGuiKey_Enter);
    REQUIRE(page() == Page::More);
    back();
    REQUIRE(page() == Page::Main);
    CHECK_FALSE(ui.handle_back());
}

TEST_CASE_FIXTURE(MenuTest, "LAN entry is opt-in and sits directly above save states") {
    const auto above_states = [&] {
        key(ImGuiKey_End);
        for (int i = 0; i < 3; ++i) key(ImGuiKey_UpArrow);
    };
    above_states();
    key(ImGuiKey_Enter);
    REQUIRE(page() == Page::More);
    CHECK_FALSE(result.open_lobby);
    back();

    ui.set_lobby_available(true);
    reopen();
    above_states();
    key(ImGuiKey_Enter, 60);
    CHECK(result.open_lobby);
    CHECK(lobby_actions == 1);
    CHECK_FALSE(result.quit);
    CHECK_FALSE(result.restart);
    CHECK_FALSE(result.resume);
    CHECK(slot_actions == 0);
    REQUIRE(page() == Page::Main);
    key(ImGuiKey_KeypadEnter, 60);
    CHECK(lobby_actions == 1);
    key(ImGuiKey_DownArrow);
    key(ImGuiKey_Enter);
    REQUIRE(page() == Page::States);
    back();
    key(ImGuiKey_DownArrow);
    key(ImGuiKey_Enter);
    CHECK(result.restart);
    CHECK_FALSE(result.resume);
    key(ImGuiKey_DownArrow);
    key(ImGuiKey_Enter);
    CHECK(result.quit);

    ui.set_lobby_available(false);
    reopen();
    above_states();
    key(ImGuiKey_Enter);
    CHECK(page() == Page::More);
    CHECK_FALSE(result.open_lobby);
}

TEST_CASE_FIXTURE(MenuTest, "save-state selection wraps without loading or repeating") {
    ui.sync_slots(1, {});
    open_states();
    key(ImGuiKey_LeftArrow, 60);
    CHECK(slot_actions == 1);
    CHECK(result.select_slot == 9);
    CHECK_FALSE(result.save_slot);
    CHECK_FALSE(result.load_slot);
    key(ImGuiKey_RightArrow);
    CHECK(result.select_slot == 1);

    key(ImGuiKey_End);
    key(ImGuiKey_UpArrow);
    key(ImGuiKey_Enter);
    CHECK(result.select_slot == 9);
    CHECK_FALSE(result.save_slot);
    CHECK_FALSE(result.load_slot);
    key(ImGuiKey_Home);
    key(ImGuiKey_DownArrow);
    key(ImGuiKey_Enter, 60);
    CHECK(slot_actions == 1);
    CHECK(result.select_slot == 9);
    CHECK(result.save_slot);
    CHECK_FALSE(result.load_slot);

    ui.sync_slots(4, {});
    reopen();
    key(ImGuiKey_DownArrow);
    key(ImGuiKey_Enter, 60);
    CHECK(slot_actions == 1);
    CHECK(result.select_slot == 4);
    CHECK_FALSE(result.save_slot);
    CHECK(result.load_slot);
    back();
    CHECK(page() == Page::Main);
    key(ImGuiKey_Enter);
    CHECK(page() == Page::States);
}

TEST_CASE_FIXTURE(MenuTest, "video choices follow registration order and skip unsupported modes") {
    ui.set_video_filters(VideoFilterProfile{choices}, true);
    ui.set_active_backend(Backend::Direct3D11, false);
    key(ImGuiKey_DownArrow);
    key(ImGuiKey_Enter);
    REQUIRE(page() == Page::Video);
    if constexpr (kBackends.size() > 1)
        key(ImGuiKey_DownArrow);
    for (auto mode :
         {VideoFilter::OriginalPlus, VideoFilter::NoSoftening, VideoFilter::SpriteXbrz2x}) {
        key(ImGuiKey_RightArrow);
        REQUIRE(result.video_filter.has_value());
        CHECK(*result.video_filter == mode);
    }
    ui.set_active_backend(Backend::Direct3D9Ex, true);
    CHECK(ui.video_filter() == VideoFilter::Joined);
    key(ImGuiKey_RightArrow);
    REQUIRE(result.video_filter.has_value());
    CHECK(*result.video_filter == VideoFilter::NoSoftening);
}

TEST_CASE_FIXTURE(MenuTest, "Tab retains the filter row and discrete options do not repeat") {
    key(ImGuiKey_DownArrow);
    key(ImGuiKey_Enter);
    REQUIRE(page() == Page::Video);
    if constexpr (kBackends.size() > 1)
        key(ImGuiKey_DownArrow);  // Skip the read-only active renderer.
    reopen();
    REQUIRE(page() == Page::Video);
    key(ImGuiKey_RightArrow, 60);
    REQUIRE(result.video_filter.has_value());
    CHECK(*result.video_filter == VideoFilter::LinearSoftening);
    key(ImGuiKey_Enter);
    REQUIRE(choosing());
    key(ImGuiKey_Home);
    back();
    CHECK_FALSE(choosing());
    CHECK(ui.video_filter() == VideoFilter::LinearSoftening);
    key(ImGuiKey_Enter);
    REQUIRE(choosing());
    key(ImGuiKey_Home);
    key(ImGuiKey_Enter);
    CHECK_FALSE(choosing());
    CHECK(ui.video_filter() == VideoFilter::Original);
    back();
    key(ImGuiKey_Enter);
    CHECK(page() == Page::Video);
}

TEST_CASE_FIXTURE(MenuTest, "LAN settings stay local and match menus have no board actions") {
    const auto name = "lan-session-" +
                      std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) +
                      ".toml";
    const std::string original =
        "[video]\ncrop_432p = false\nstretch = true\n[audio]\nvoice = 55\n";
    std::ofstream(name, std::ios::binary) << original;
    ui.set_match_mode(true);
    CHECK_FALSE(ui.presentation().crop.available());
    ui.set_crop({12, 36});
    ui.set_match_mode();
    CHECK_FALSE(ui.presentation().crop.available());
    ui.set_match_mode(true);
    ui.set_audio_menu(AudioMenu::Groups);
    ui.set_lobby_available(true);  // Match mode must suppress even a registered launcher.
    ui.set_video_filters(test_filters, false);
    ui.set_game_menu("LAN", {{"example", "Example", "Example", MenuOption::toggle(true)}});
    ui.set_config_path(name);
    int lobby_frames = 0;
    ui.set_custom_menu([&](float) { ++lobby_frames; });
    frames(2);
    CHECK(lobby_frames == 2);
    ui.set_custom_menu({});
    reopen();
    CHECK(ui.presentation().visible_height() == 432);
    CHECK(ui.presentation().stretch);
    CHECK(ui.audio_levels().voice == 55);
    key(ImGuiKey_Home);
    key(ImGuiKey_DownArrow);
    key(ImGuiKey_Enter);
    REQUIRE(page() == Page::Video);
    key(ImGuiKey_Home);
    key(ImGuiKey_LeftArrow);
    CHECK_FALSE(ui.presentation().crop.available());
    key(ImGuiKey_Delete);
    CHECK(ui.presentation().visible_height() == 432);
    key(ImGuiKey_LeftArrow);
    back();
    key(ImGuiKey_DownArrow);
    key(ImGuiKey_Enter);
    REQUIRE(page() == Page::Audio);
    key(ImGuiKey_Home);
    key(ImGuiKey_LeftArrow);
    CHECK(ui.audio_levels().master < 100);
    back();
    key(ImGuiKey_DownArrow);  // Interface language
    key(ImGuiKey_Enter);
    REQUIRE(choosing());
    back();
    REQUIRE(page() == Page::Main);
    key(ImGuiKey_DownArrow);  // Resume
    key(ImGuiKey_Enter);
    CHECK(result.resume);
    CHECK_FALSE(result.open_lobby);
    key(ImGuiKey_DownArrow);
    key(ImGuiKey_Enter);
    CHECK(result.quit);
    reopen();
    CHECK_FALSE(ui.presentation().crop.available());
    CHECK(ui.audio_levels().master < 100);
    ui.save_config_toml();
    std::ifstream saved(name, std::ios::binary);
    const std::string unchanged((std::istreambuf_iterator<char>(saved)), {});
    CHECK(unchanged == original);
    saved.close();
    std::filesystem::remove(name);
}

TEST_CASE_FIXTURE(MenuTest, "menu saves keep optional per-profile logging preferences") {
    ui.set_audio_menu(AudioMenu::Master);
    const auto name = "menu-logging-" +
                      std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) +
                      ".toml";
    std::ofstream(name) << "[audio]\nmaster = 70\n[logging]\nenabled = false\nlevel = 'warn'\n"
                           "[logging.modules]\nnetplay = 'debug'\n";
    ui.set_config_path(name);
    ui.save_config_toml();
    const auto saved = log::read_settings(name);
    CHECK_FALSE(saved.enabled);
    CHECK_FALSE(saved.crash_dump);
    CHECK(saved.level == log::Level::Warn);
    CHECK(saved.modules[static_cast<std::size_t>(log::Module::Netplay)] == log::Level::Debug);
    ui.set_config_path(name);
    CHECK(ui.audio_levels().master == 70);

    std::ofstream(name) << "[audio]\nmaster = 95\n";
    ui.set_config_path(name);
    ui.save_config_toml();
    CHECK_FALSE(log::read_settings_if_present(name).has_value());
    std::filesystem::remove(name);
}

TEST_CASE_FIXTURE(MenuTest, "the port selects the crop range and owns its preference") {
    const auto name = "menu-crop-" +
                      std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) +
                      ".toml";
    std::ofstream(name) << "[patches]\ncrop_448p = true\n";
    ui.set_config_path(name);
    CHECK_FALSE(ui.presentation().crop.available());
    ui.set_crop({16, 16});
    ui.set_config_path(name);
    CHECK(ui.presentation().visible_height() == 448);
    ui.set_crop({12, 36});
    ui.set_config_path(name);
    CHECK_FALSE(ui.presentation().crop.available());
    key(ImGuiKey_DownArrow);
    key(ImGuiKey_Enter);
    REQUIRE(page() == Page::Video);
    key(ImGuiKey_End);
    key(ImGuiKey_UpArrow);
    key(ImGuiKey_UpArrow);
    key(ImGuiKey_RightArrow);
    CHECK(result.presentation_changed);
    CHECK(ui.presentation().visible_height() == 432);
    ImGuiOverlay restarted;
    restarted.set_crop({12, 36});
    restarted.set_config_path(name);
    CHECK(restarted.presentation().crop.top == 12);
    CHECK(restarted.presentation().crop.bottom == 36);
    restarted.set_crop({480, 1});
    CHECK_FALSE(restarted.presentation().crop.available());
    std::filesystem::remove(name);
}

TEST_CASE_FIXTURE(MenuTest, "stretch changes live, persists and stays independent of crop lock") {
    const auto name = "menu-stretch-" +
                      std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) +
                      ".toml";
    std::ofstream(name) << "[video]\ncrop_448p = true\n[audio]\nvoice = 55\n";
    ui.set_crop({16, 16});
    ui.set_config_path(name);
    REQUIRE_FALSE(ui.presentation().stretch);
    REQUIRE(ui.presentation().crop.available());
    ui.set_crop_locked(true);
    key(ImGuiKey_DownArrow);
    key(ImGuiKey_Enter);
    REQUIRE(page() == Page::Video);
    key(ImGuiKey_End);
    key(ImGuiKey_UpArrow);  // Stretch, even when the crop row is locked.
    key(ImGuiKey_RightArrow, 60);
    CHECK(result.presentation_changed);
    CHECK(ui.presentation().stretch);
    CHECK_FALSE(ui.presentation().crop.available());

    ImGuiOverlay restarted;
    restarted.set_crop({16, 16});
    restarted.set_audio_menu(AudioMenu::Groups);
    restarted.set_config_path(name);
    CHECK(restarted.presentation().stretch);
    CHECK(restarted.presentation().crop.available());
    CHECK(restarted.audio_levels().voice == 55);

    key(ImGuiKey_Enter);
    CHECK(result.presentation_changed);
    CHECK_FALSE(ui.presentation().stretch);
    ui.set_crop_locked(false);
    CHECK(ui.presentation().crop.available());
    restarted.set_config_path(name);
    CHECK_FALSE(restarted.presentation().stretch);
    std::filesystem::remove(name);
}

TEST_CASE_FIXTURE(MenuTest,
                  "audio levels apply independently, clamp, reset and survive a restart") {
    ui.set_audio_menu(AudioMenu::Groups);
    const auto name = "menu-audio-" +
                      std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) +
                      ".toml";
    std::ofstream(name) << "[video]\ncrop_448p = true\n[audio]\neffects = 80\n";
    ui.set_crop({16, 16});
    ui.set_config_path(name);
    CHECK(ui.audio_levels().master == 100);
    CHECK(ui.audio_levels().music == 100);
    CHECK(ui.audio_levels().effects == 80);
    CHECK(ui.audio_levels().voice == 100);
    key(ImGuiKey_DownArrow);
    key(ImGuiKey_DownArrow);
    key(ImGuiKey_Enter);
    REQUIRE(page() == Page::Audio);
    key(ImGuiKey_RightArrow);
    CHECK(ui.audio_levels().master == 100);
    key(ImGuiKey_LeftArrow);
    key(ImGuiKey_DownArrow);
    key(ImGuiKey_LeftArrow, 160);
    CHECK(ui.audio_levels().music == 0);
    key(ImGuiKey_DownArrow);
    key(ImGuiKey_LeftArrow);
    key(ImGuiKey_LeftArrow);
    key(ImGuiKey_DownArrow);
    key(ImGuiKey_LeftArrow);
    back();
    ImGuiOverlay restarted;
    restarted.set_crop({16, 16});
    restarted.set_audio_menu(AudioMenu::Groups);
    restarted.set_config_path(name);
    const auto saved = restarted.audio_levels();
    CHECK(restarted.presentation().crop.available());
    CHECK(saved.master == 95);
    CHECK(saved.music == 0);
    CHECK(saved.effects == 70);
    CHECK(saved.voice == 95);
    key(ImGuiKey_Enter);
    key(ImGuiKey_Delete);
    CHECK(ui.audio_levels().voice == 100);
    CHECK(ui.audio_levels().effects == 70);
    key(ImGuiKey_UpArrow);
    key(ImGuiKey_Delete);
    CHECK(ui.audio_levels().effects == 100);
    CHECK(ui.audio_levels().music == 0);
    std::ofstream(name) << "[audio]\nmaster = 120\nmusic = -8\neffects = 35oops\nvoice = 125\n";
    restarted.set_config_path(name);
    CHECK(restarted.audio_levels().master == 100);
    CHECK(restarted.audio_levels().music == 0);
    CHECK(restarted.audio_levels().effects == 100);
    CHECK(restarted.audio_levels().voice == 100);
    std::filesystem::remove(name);
}

TEST_CASE_FIXTURE(MenuTest, "device chooser, capture cancellation and single-binding reset") {
    input::DeviceInfo device;
    device.name = "Pad";
    device.key = "123456789abcdef0";
    device.instance = 12;
    ui.sync_devices({device});
    key(ImGuiKey_Enter);
    key(ImGuiKey_DownArrow);
    key(ImGuiKey_Enter);
    REQUIRE(page() == Page::GameInput);
    key(ImGuiKey_DownArrow);
    key(ImGuiKey_Enter);
    REQUIRE(choosing());
    key(ImGuiKey_DownArrow);
    ui.sync_devices({});
    frames();
    CHECK_FALSE(choosing());
    CHECK(ui.take_arcade_input().selected_device[0].empty());
    ui.sync_devices({device});
    key(ImGuiKey_Enter);
    REQUIRE(choosing());
    key(ImGuiKey_DownArrow);
    key(ImGuiKey_Enter);
    REQUIRE(ui.take_arcade_input().selected_device[0] == device.key);
    key(ImGuiKey_LeftArrow);
    REQUIRE(ui.take_arcade_input().selected_device[0].empty());
    key(ImGuiKey_DownArrow);
    key(ImGuiKey_Enter);
    REQUIRE(ui.capture_pending());
    ui.finish_capture({}, true);
    frames();
    CHECK_FALSE(ui.capture_pending());
    CHECK(page() == Page::GameInput);
    key(ImGuiKey_Delete, 60);
    CHECK_FALSE(ui.take_arcade_input().get_device_binding(ArcadeAction::P1Up, false).bound());
    key(ImGuiKey_Delete);
    CHECK(ui.take_arcade_input().get_device_binding(ArcadeAction::P1Up, false).code == "W");
}

TEST_CASE_FIXTURE(MenuTest, "only numeric settings repeat and Enter leaves numbers alone") {
    const std::array settings{ArcadeSettingEntry{ArcadeSettingGroup::Game, "test.count",
                                                 "arcade.now", MenuOption::number(1, 99, 1, 3)},
                              ArcadeSettingEntry{ArcadeSettingGroup::Game, "test.enabled",
                                                 "arcade.now", MenuOption::toggle(true)}};
    ui.set_arcade_settings(settings);
    const std::array values{ArcadeSettingState{3}, ArcadeSettingState{0}};
    ui.sync_arcade_settings(values);
    frames();
    open_more();
    key(ImGuiKey_Enter);
    REQUIRE(page() == Page::Arcade);
    key(ImGuiKey_Enter);
    CHECK_FALSE(result.arcade_setting.has_value());
    key(ImGuiKey_RightArrow, 60);
    REQUIRE(result.arcade_setting.has_value());
    CHECK(result.arcade_setting->value > 4);
    const auto revision = result.arcade_setting->revision;
    key(ImGuiKey_DownArrow);
    key(ImGuiKey_RightArrow, 60);
    REQUIRE(result.arcade_setting.has_value());
    CHECK(result.arcade_setting->revision == revision + 1);
    CHECK(result.arcade_setting->value == 1);
}

TEST_CASE_FIXTURE(MenuTest, "player and state slot use the chooser without triggering an action") {
    key(ImGuiKey_Enter);
    key(ImGuiKey_DownArrow);
    key(ImGuiKey_Enter);
    REQUIRE(page() == Page::GameInput);
    key(ImGuiKey_Enter);
    REQUIRE(choosing());
    key(ImGuiKey_DownArrow);
    key(ImGuiKey_Enter);
    CHECK(player() == 1);
    CHECK_FALSE(result.bindings_changed);
    key(ImGuiKey_Delete);
    CHECK(player() == 0);
    back();
    back();
    open_states();
    key(ImGuiKey_Enter);
    REQUIRE(choosing());
    key(ImGuiKey_DownArrow);
    key(ImGuiKey_DownArrow);
    key(ImGuiKey_Enter);
    CHECK(result.select_slot == 3);
    CHECK_FALSE(result.save_slot);
    CHECK_FALSE(result.load_slot);
    key(ImGuiKey_Delete);
    CHECK(result.select_slot == 1);
}

TEST_CASE_FIXTURE(MenuTest, "explicit arcade options preserve the operator request path") {
    static constexpr std::array modes{"test.left", "test.right"};
    const std::array settings{
        ArcadeSettingEntry{ArcadeSettingGroup::Game, "test.size", "arcade.next_game",
                           MenuOption::number(5, 20, 5, 5, "test.units")},
        ArcadeSettingEntry{ArcadeSettingGroup::Game, "test.enabled", "arcade.now",
                           MenuOption::toggle(true)},
        ArcadeSettingEntry{ArcadeSettingGroup::System, "test.mode", "arcade.restart",
                           MenuOption::choice(modes, 1)}};
    ui.set_arcade_settings(settings);
    ui.sync_arcade_settings(
        std::array{ArcadeSettingState{15}, ArcadeSettingState{0}, ArcadeSettingState{1}});
    frames();
    open_more();
    key(ImGuiKey_Enter);
    REQUIRE(page() == Page::Arcade);
    key(ImGuiKey_RightArrow);
    REQUIRE(result.arcade_setting);
    CHECK(result.arcade_setting->value == 20);
    key(ImGuiKey_RightArrow);
    CHECK_FALSE(result.arcade_setting);
    key(ImGuiKey_Delete);
    REQUIRE(result.arcade_setting);
    CHECK(result.arcade_setting->value == 5);
    key(ImGuiKey_DownArrow);
    key(ImGuiKey_Delete);
    REQUIRE(result.arcade_setting);
    CHECK(result.arcade_setting->index == 1);
    CHECK(result.arcade_setting->value == 1);
    key(ImGuiKey_Enter);
    REQUIRE_FALSE(choosing());
    REQUIRE(result.arcade_setting);
    CHECK(result.arcade_setting->value == 0);
    key(ImGuiKey_DownArrow);
    key(ImGuiKey_Enter);
    REQUIRE(choosing());
    key(ImGuiKey_UpArrow);
    key(ImGuiKey_Enter);
    REQUIRE(result.arcade_setting);
    CHECK(result.arcade_setting->index == 2);
    CHECK(result.arcade_setting->value == 0);
    key(ImGuiKey_Delete);
    REQUIRE(result.arcade_setting);
    CHECK(result.arcade_setting->value == 1);
    CHECK_FALSE(result.live_patch);
    CHECK_FALSE(restart_notice());
}

TEST_CASE_FIXTURE(MenuTest, "audio settings are opt-in for offline and match menus") {
    SUBCASE("offline") {
        open_more();
    }
    SUBCASE("match") {
        ui.set_match_mode(false);
        reopen();
        key(ImGuiKey_DownArrow);
        key(ImGuiKey_DownArrow);
        key(ImGuiKey_Enter);
        CHECK(page() == Page::Main);
        CHECK(choosing());
    }
}

TEST_CASE_FIXTURE(MenuTest, "an adapter without groups or sprites retains inactive preferences") {
    const auto name = "menu-capabilities-" +
                      std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) +
                      ".toml";
    std::ofstream(name) << "[video]\nfilter = \"linear_softening\"\n"
                           "[audio]\nmaster = 90\nmusic = 25\neffects = 0\nvoice = 75\n";
    ui.set_video_filters(test_filters, false);
    ui.set_config_path(name);
    CHECK(ui.video_filter() == VideoFilter::Original);
    CHECK(ui.audio_levels() == AudioLevels{});
    ui.set_audio_menu(AudioMenu::Master);
    frames();
    CHECK(ui.audio_levels() == AudioLevels{90});
    key(ImGuiKey_DownArrow);
    key(ImGuiKey_Enter);
    REQUIRE(page() == Page::Video);
    if constexpr (kBackends.size() > 1)
        key(ImGuiKey_DownArrow);
    key(ImGuiKey_RightArrow);
    CHECK_FALSE(ui.presentation().crop.available());
    CHECK(ui.presentation().stretch);
    CHECK_FALSE(result.video_filter);
    back();
    key(ImGuiKey_DownArrow);
    key(ImGuiKey_Enter);
    REQUIRE(page() == Page::Audio);
    key(ImGuiKey_LeftArrow);
    CHECK(ui.audio_levels() == AudioLevels{85});
    key(ImGuiKey_DownArrow);
    key(ImGuiKey_Enter);
    REQUIRE(page() == Page::Main);
    ImGuiOverlay restarted;
    restarted.set_video_filters(test_filters, true);
    restarted.set_audio_menu(AudioMenu::Groups);
    restarted.set_config_path(name);
    CHECK(restarted.video_filter() == VideoFilter::LinearSoftening);
    const AudioLevels saved{85, 25, 0, 75};
    CHECK(restarted.audio_levels() == saved);
    std::filesystem::remove(name);
}

TEST_CASE_FIXTURE(MenuTest, "a cheat alone exposes no empty arcade or patch page") {
    ui.set_game_menu(
        "Test", {{"flag", "Flag", "", MenuOption::toggle(false), true, {}, PatchPage::Cheats}});
    frames();
    open_more();
    key(ImGuiKey_Enter);
    CHECK(page() == Page::Cheats);
}

TEST_CASE_FIXTURE(MenuTest, "cheats have a separate persistent live page with independent rows") {
    static constexpr std::array modes{"original", "scaled", "unlimited"};
    const std::vector<PatchMenuEntry> entries{
        {"ordinary", "Ordinary", "restart", MenuOption::toggle(false)},
        {"flag", "Flag", "flag", MenuOption::toggle(false), true, {}, PatchPage::Cheats},
        {"p1", "P1", "p1", MenuOption::choice(modes), true, {}, PatchPage::Cheats, true},
        {"p2", "P2", "p2", MenuOption::choice(modes), true, {}, PatchPage::Cheats}};
    const auto name = "cheats-" +
                      std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) +
                      ".toml";
    ui.set_game_menu("Test", entries);
    ui.set_config_path(name);
    frames();
    open_more();
    key(ImGuiKey_Enter);
    REQUIRE(page() == Page::Patches);
    key(ImGuiKey_DownArrow);
    key(ImGuiKey_Enter);
    REQUIRE(page() == Page::More);
    key(ImGuiKey_DownArrow);
    key(ImGuiKey_Enter);
    REQUIRE(page() == Page::Cheats);
    key(ImGuiKey_RightArrow);
    REQUIRE(result.live_patch);
    CHECK(result.live_patch->first == "flag");
    key(ImGuiKey_DownArrow);
    key(ImGuiKey_LeftArrow);
    REQUIRE(result.live_patch);
    CHECK(result.live_patch->first == "p1");
    CHECK(result.live_patch->second == 2);
    CHECK(patch_value(2) == 2);
    key(ImGuiKey_DownArrow);
    key(ImGuiKey_RightArrow);
    REQUIRE(result.live_patch);
    CHECK(result.live_patch->first == "p2");
    CHECK(result.live_patch->second == 1);
    CHECK_FALSE(restart_notice());
    back();
    REQUIRE(page() == Page::More);
    ui.set_game_menu("Test", entries);
    ui.set_config_path(name);
    CHECK(patch_value(0) == 0);
    CHECK(patch_value(1) == 1);
    CHECK(patch_value(2) == 2);
    CHECK(patch_value(3) == 1);
    std::filesystem::remove(name);
}

TEST_CASE_FIXTURE(MenuTest,
                  "patch choices keep the full index and respect live vs restart storage") {
    static constexpr std::array modes{"low", "medium", "high"};
    static constexpr std::array<std::string_view, 2> legacy{"old_a", "old_b"};
    const std::vector<PatchMenuEntry> entries{
        {"live", "Live", "live", MenuOption::choice(modes), true},
        {"mode", "Mode", "mode", MenuOption::choice(modes, 1)},
        {"toggle", "Toggle", "toggle", MenuOption::toggle(true), false, legacy}};
    const auto name = "patch-options-" +
                      std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) +
                      ".toml";
    std::ofstream(name) << "[patches]\nold_a = true\nold_b = false\nmode = 0\n";
    ui.set_game_menu("Test", entries);
    ui.set_config_path(name);
    REQUIRE(patch_value(1) == 0);
    REQUIRE(patch_value(2) == 0);
    open_more();
    key(ImGuiKey_Enter);
    REQUIRE(page() == Page::Patches);

    key(ImGuiKey_LeftArrow, 60);
    REQUIRE(result.live_patch);
    CHECK(result.live_patch->first == "live");
    CHECK(result.live_patch->second == 2);
    CHECK_FALSE(restart_notice());
    CHECK(patch_value(0) == 0);
    ui.sync_patch_value("live", 2);
    ui.sync_patch_value("live", 3);
    reopen();
    CHECK(patch_value(0) == 2);
    key(ImGuiKey_Delete);
    REQUIRE(result.live_patch);
    CHECK(result.live_patch->second == 0);
    CHECK_FALSE(restart_notice());
    key(ImGuiKey_DownArrow);
    key(ImGuiKey_Enter);
    REQUIRE(choosing());
    key(ImGuiKey_DownArrow);
    back();
    CHECK(patch_value(1) == 0);
    CHECK_FALSE(restart_notice());
    key(ImGuiKey_Enter);
    REQUIRE(choosing());
    key(ImGuiKey_DownArrow);
    key(ImGuiKey_DownArrow);
    key(ImGuiKey_Enter);
    CHECK_FALSE(result.live_patch);
    CHECK(restart_notice());
    CHECK(patch_value(1) == 2);
    key(ImGuiKey_DownArrow);
    key(ImGuiKey_Delete);
    CHECK(patch_value(2) == 1);
    PatchSettings saved;
    std::string error;
    REQUIRE(read_patch_settings(name, saved, error));
    CHECK_FALSE(saved.contains("live"));
    CHECK(std::get<bool>(saved.at("toggle")));
    CHECK(std::get<std::int64_t>(saved.at("mode")) == 2);
    ui.set_game_menu("Test", entries);
    ui.set_config_path(name);
    REQUIRE(patch_value(1) == 2);
    key(ImGuiKey_UpArrow);
    key(ImGuiKey_Delete);
    CHECK(patch_value(1) == 1);
    reopen();
    CHECK(patch_value(1) == 1);
    std::filesystem::remove(name);
}

TEST_CASE_FIXTURE(MenuTest, "an idle mouse cannot take back the keyboard selection") {
    MenuNavigation list;
    ImVec2 second{};
    int selected = -1;
    const auto frame = [&] {
        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(20, 30));
        ImGui::SetNextWindowSize(ImVec2(220, 160));
        ImGui::Begin("##pointer_test", nullptr,
                     ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoTitleBar);
        list.begin(false, false);
        const auto a = list.row("##a", "First", 1.0f);
        second = ImGui::GetCursorScreenPos();
        const auto b = list.row("##b", "Second", 1.0f);
        const auto c = list.row("##c", "Third", 1.0f);
        list.end();
        ImGui::End();
        ImGui::Render();
        CHECK(int(a.selected) + int(b.selected) + int(c.selected) == 1);
        selected = a.selected ? 0 : b.selected ? 1 : 2;
    };
    auto& io = ImGui::GetIO();
    io.AddMousePosEvent(5, 5);
    frame();
    frame();
    io.AddMousePosEvent(second.x + 5, second.y + 5);
    frame();
    frame();
    REQUIRE(selected == 1);
    io.AddKeyEvent(ImGuiKey_DownArrow, true);
    frame();
    io.AddKeyEvent(ImGuiKey_DownArrow, false);
    frame();
    frame();
    CHECK(selected == 2);
    io.AddKeyEvent(ImGuiKey_PageUp, true);
    frame();
    CHECK(selected == 0);
}

}  // namespace dream::render::ui
