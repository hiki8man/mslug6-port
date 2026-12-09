#include "dream/render/vk/imgui_overlay.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>

#include <SDL3/SDL.h>
#include <backends/imgui_impl_sdl3.h>
#include <backends/imgui_impl_vulkan.h>
#include <imgui.h>

namespace dream::render::vk {
namespace {

void draw_centered_text(const char* text, ImVec4 color) {
    const float avail = ImGui::GetContentRegionAvail().x;
    const float text_w = ImGui::CalcTextSize(text).x;
    if (text_w < avail)
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (avail - text_w) * 0.5f);
    ImGui::TextColored(color, "%s", text);
}

bool mame_row(const char* id, const char* label, float scale, const char* right_value = nullptr,
              bool value_highlight = false, bool* out_focused_or_hovered = nullptr) {
    const float row_h = 24.0f * scale;
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const float width = ImGui::GetContentRegionAvail().x;
    const bool clicked =
        ImGui::Selectable(id, false, ImGuiSelectableFlags_None, ImVec2(width, row_h));
    const bool hovered = ImGui::IsItemHovered() || ImGui::IsItemFocused();
    if (out_focused_or_hovered)
        *out_focused_or_hovered = hovered;

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float pad_x = 10.0f * scale;
    const float text_y = pos.y + (row_h - ImGui::GetTextLineHeight()) * 0.5f;
    const ImU32 left_col = hovered ? IM_COL32(255, 255, 255, 255) : IM_COL32(224, 232, 245, 255);
    dl->AddText(ImVec2(pos.x + pad_x, text_y), left_col, label);

    if (right_value && *right_value) {
        const float vw = ImGui::CalcTextSize(right_value).x;
        const ImU32 val_col = value_highlight ? IM_COL32(255, 230, 96, 255)
                                              : (hovered ? IM_COL32(255, 245, 180, 255)
                                                         : IM_COL32(170, 200, 240, 255));
        dl->AddText(ImVec2(pos.x + width - vw - pad_x, text_y), val_col, right_value);
    }
    return clicked;
}

std::string pretty_key_label(const Binding& b) {
    std::string s = b.label();
    if (s == "`")
        return "~";
    return s;
}

struct UiStrings {
    const char* lang_label;
    const char* lang_value;
    const char* sys_input;
    const char* game_input;
    const char* combo_input;
    const char* patches;
    const char* resume;
    const char* restart;
    const char* exit;
    const char* main_hint;
    const char* player;
    const char* device;
    const char* keyboard;
    const char* gamepad;
    const char* reset_default;
    const char* back;
    const char* press_key;
    const char* unbound;
    const char* unset_mask;
    const char* capture_hint;
    const char* input_hint;
    const char* combo_slot_fmt;
    const char* combo_detail_fmt;
    const char* trigger_key;
    const char* button_fmt;
    const char* on_val;
    const char* off_val;
    const char* clear_combo;
    const char* combo_list_hint;
    const char* combo_detail_hint;
    const char* patches_saved;
    const char* patches_hint;
};

const UiStrings& ui_strings(UiLanguage lang) noexcept {
    static constexpr UiStrings kEn{
        "Language",
        "< English >",
        "System Input",
        "Game Input",
        "Combo Keys",
        "Patches",
        "Return to Game",
        "Restart Game",
        "Exit Game",
        "↑/↓ Select   Enter Confirm   Esc Close",
        "Player",
        "Device",
        "< Keyboard >",
        "< Gamepad >",
        "Reset to Default",
        "Back",
        "Press a key...",
        "Unbound",
        "None",
        "Press a key or gamepad button, Esc to cancel",
        "↑/↓ Select   Enter Rebind   Del Clear   Esc Back",
        "Combo %u",
        "%s · Combo %d",
        "Trigger Key",
        "Button %u",
        "< ON >",
        "< OFF >",
        "Clear Combo",
        "↑/↓ Select   Enter Edit   Del Clear   Esc Back",
        "Enter Edit/Toggle   ←/→ Toggle   Del Clear Key   Esc Back",
        "Saved — restart game to apply",
        "Enter Toggle Patch   Esc Back",
    };
    static constexpr UiStrings kZhHans{
        "语言",
        "< 简体中文 >",
        "系统按键设置",
        "游戏按键设置",
        "组合键设置",
        "补丁设置",
        "返回游戏",
        "重启游戏",
        "退出游戏",
        "↑/↓ 选择   Enter 确认   Esc 关闭菜单",
        "玩家",
        "设备",
        "< 键盘 >",
        "< 手柄 >",
        "恢复默认",
        "返回上一级",
        "请按键...",
        "未绑定",
        "未选",
        "请按下键盘或手柄按键进行绑定，Esc 取消",
        "↑/↓ 选择   Enter 修改按键   Del 清除   Esc 返回",
        "组合 %u",
        "%s · 组合 %d",
        "触发按键",
        "按键%u",
        "< 开 >",
        "< 关 >",
        "清除此组合",
        "↑/↓ 选择   Enter 编辑   Del 清空   Esc 返回",
        "Enter 修改或开关   ←/→ 切换   Del 清除触发键   Esc 返回",
        "已保存，重启游戏后生效",
        "Enter 开关补丁   Esc 返回上一级",
    };
    static constexpr UiStrings kZhHant{
        "語言",
        "< 繁體中文 >",
        "系統按鍵設定",
        "遊戲按鍵設定",
        "組合鍵設定",
        "補丁設定",
        "返回遊戲",
        "重啟遊戲",
        "退出遊戲",
        "↑/↓ 選擇   Enter 確認   Esc 關閉選單",
        "玩家",
        "裝置",
        "< 鍵盤 >",
        "< 手把 >",
        "恢復預設",
        "返回上一層",
        "請按鍵...",
        "未綁定",
        "未選",
        "請按下鍵盤或手把按鍵進行綁定，Esc 取消",
        "↑/↓ 選擇   Enter 修改按鍵   Del 清除   Esc 返回",
        "組合 %u",
        "%s · 組合 %d",
        "觸發按鍵",
        "按鍵%u",
        "< 開 >",
        "< 關 >",
        "清除此組合",
        "↑/↓ 選擇   Enter 編輯   Del 清空   Esc 返回",
        "Enter 修改或開關   ←/→ 切換   Del 清除觸發鍵   Esc 返回",
        "已儲存，重啟遊戲後生效",
        "Enter 開關補丁   Esc 返回上一層",
    };
    switch (lang) {
        case UiLanguage::ZhHans:
            return kZhHans;
        case UiLanguage::ZhHant:
            return kZhHant;
        case UiLanguage::En:
        default:
            return kEn;
    }
}

std::string binding_display(const Binding& b, bool is_capturing, const UiStrings& tr) {
    if (is_capturing)
        return tr.press_key;
    if (!b.bound())
        return tr.unbound;
    return pretty_key_label(b);
}

std::string format_combo_mask(std::uint8_t mask) {
    std::string out;
    for (unsigned b = 0; b < 6; ++b) {
        if (mask & (1u << b)) {
            if (!out.empty())
                out += '+';
            out += static_cast<char>('1' + b);
        }
    }
    return out;
}

std::string trim_copy(std::string_view s) {
    while (!s.empty() &&
           (s.front() == ' ' || s.front() == '\t' || s.front() == '\r' || s.front() == '\n'))
        s.remove_prefix(1);
    while (!s.empty() &&
           (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n'))
        s.remove_suffix(1);
    return std::string(s);
}

}  // namespace

ImGuiOverlay::~ImGuiOverlay() {
    destroy();
}

bool ImGuiOverlay::init(Window& window) {
    if (initialized_)
        return true;
    window_ = &window;
    auto& ctx = window.context();

    patches_ = {
        {"blood_violence", "Blood & Violence", "血腥效果", "血腥效果",
         "Enable red blood and full special death animations (burning, etc.).", true},
        {"maximum_brightness", "Maximum Brightness", "最大亮度", "最大亮度",
         "Enable the game's DIP 3 Maximum Brightness setting.", true},
        {"crop_448p", "Crop to 448p", "裁剪画面为448p", "裁剪畫面為448p",
         "Crop top and bottom 16px overscan bars (640x448, 10:7 aspect ratio).", false},
        {"fast_cart_dma", "Fast Cart Read", "卡带快速读取", "卡匣快速讀取",
         "Shorten cartridge DMA while keeping the asynchronous completion.", true},
        {"idle_skip", "Idle Skip", "空转加速跳过", "空轉加速跳過",
         "Advance to the next event when the idle thread repeatedly yields to itself.", true},
        {"fast_section_112", "1-1-2 Map Load Boost", "1-1-2 地图加载优化", "1-1-2 地圖載入優化",
         "Optimize 1-1-2 idle returns and process the completed map read sooner.", true},
    };

    VkDescriptorPoolSize pool_sizes[] = {
        {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 16},
    };
    VkDescriptorPoolCreateInfo pool_info{};
    pool_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    pool_info.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
    pool_info.maxSets = 16;
    pool_info.poolSizeCount = 1;
    pool_info.pPoolSizes = pool_sizes;
    if (vkCreateDescriptorPool(ctx.device(), &pool_info, nullptr, &pool_) != VK_SUCCESS)
        return false;

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;

    apply_mame_style();
    apply_scaled_style(1.0f);
    load_cjk_font();

    if (!ImGui_ImplSDL3_InitForVulkan(window.sdl_window())) {
        destroy();
        return false;
    }

    ImGui_ImplVulkan_InitInfo init_info{};
    init_info.Instance = ctx.instance();
    init_info.PhysicalDevice = ctx.physical_device();
    init_info.Device = ctx.device();
    init_info.QueueFamily = ctx.queue_family();
    init_info.Queue = ctx.queue();
    init_info.DescriptorPool = pool_;
    init_info.RenderPass = window.render_pass();
    init_info.MinImageCount = std::max(2u, window.image_count());
    init_info.ImageCount = std::max(2u, window.image_count());
    init_info.MSAASamples = VK_SAMPLE_COUNT_1_BIT;

    if (!ImGui_ImplVulkan_Init(&init_info)) {
        destroy();
        return false;
    }
    ImGui_ImplVulkan_CreateFontsTexture();
    initialized_ = true;
    return true;
}

void ImGuiOverlay::destroy() {
    if (!window_)
        return;
    auto& ctx = window_->context();
    if (ctx.device())
        vkDeviceWaitIdle(ctx.device());
    if (initialized_) {
        ImGui_ImplVulkan_Shutdown();
        ImGui_ImplSDL3_Shutdown();
        ImGui::DestroyContext();
        initialized_ = false;
    }
    if (pool_ && ctx.device()) {
        vkDestroyDescriptorPool(ctx.device(), pool_, nullptr);
        pool_ = VK_NULL_HANDLE;
    }
    window_ = nullptr;
}

void ImGuiOverlay::apply_mame_style() {
    ImGui::StyleColorsDark();
    ImVec4* c = ImGui::GetStyle().Colors;
    c[ImGuiCol_WindowBg] = ImVec4(0.05f, 0.08f, 0.16f, 0.86f);
    c[ImGuiCol_ChildBg] = ImVec4(0.04f, 0.06f, 0.12f, 0.55f);
    c[ImGuiCol_Border] = ImVec4(0.86f, 0.90f, 0.98f, 0.85f);
    c[ImGuiCol_Separator] = ImVec4(0.75f, 0.82f, 0.95f, 0.45f);
    c[ImGuiCol_Text] = ImVec4(0.92f, 0.95f, 1.00f, 1.00f);
    c[ImGuiCol_TextDisabled] = ImVec4(0.62f, 0.70f, 0.84f, 1.00f);
    c[ImGuiCol_Header] = ImVec4(0.18f, 0.42f, 0.78f, 0.80f);
    c[ImGuiCol_HeaderHovered] = ImVec4(0.22f, 0.50f, 0.88f, 0.92f);
    c[ImGuiCol_HeaderActive] = ImVec4(0.28f, 0.58f, 0.96f, 1.00f);
    c[ImGuiCol_Button] = ImVec4(0.15f, 0.22f, 0.36f, 0.90f);
    c[ImGuiCol_ButtonHovered] = ImVec4(0.22f, 0.44f, 0.78f, 0.95f);
    c[ImGuiCol_ButtonActive] = ImVec4(0.28f, 0.56f, 0.94f, 1.00f);
    c[ImGuiCol_NavHighlight] = ImVec4(1.00f, 0.88f, 0.35f, 0.90f);
    c[ImGuiCol_ScrollbarBg] = ImVec4(0.04f, 0.06f, 0.12f, 0.40f);
    c[ImGuiCol_ScrollbarGrab] = ImVec4(0.55f, 0.68f, 0.90f, 0.55f);
    c[ImGuiCol_ScrollbarGrabHovered] = ImVec4(0.68f, 0.80f, 1.00f, 0.80f);
}

void ImGuiOverlay::apply_scaled_style(float scale) {
    ImGuiStyle& s = ImGui::GetStyle();
    s.WindowRounding = 0.0f;
    s.ChildRounding = 4.0f * scale;
    s.FrameRounding = 3.0f * scale;
    s.PopupRounding = 0.0f;
    s.ScrollbarRounding = 0.0f;
    s.WindowBorderSize = std::max(1.0f, 1.5f * scale);
    s.ChildBorderSize = std::max(1.0f, 1.0f * scale);
    s.FrameBorderSize = std::max(1.0f, 1.0f * scale);
    s.WindowPadding = ImVec2(14.0f * scale, 10.0f * scale);
    s.FramePadding = ImVec2(8.0f * scale, 4.0f * scale);
    s.ItemSpacing = ImVec2(6.0f * scale, 4.0f * scale);
    s.ScrollbarSize = 8.0f * scale;
    current_scale_ = scale;
}

float ImGuiOverlay::update_ui_scale() {
    ImGuiIO& io = ImGui::GetIO();
    const float sx = io.DisplaySize.x / 640.0f;
    const float sy = io.DisplaySize.y / 480.0f;
    const float scale = std::clamp(std::min(sx, sy), 0.90f, 3.0f);
    io.FontGlobalScale = 0.5f * scale;
    if (std::abs(scale - current_scale_) > 0.01f)
        apply_scaled_style(scale);
    return scale;
}

void ImGuiOverlay::draw_fps_corner(float scale, double fps, double speed) {
    const ImGuiIO& io = ImGui::GetIO();
    const int fps_i = static_cast<int>(std::lround(std::max(0.0, fps)));
    const int pct_i = static_cast<int>(std::lround(std::max(0.0, speed * 100.0)));
    char buf[32];
    std::snprintf(buf, sizeof buf, "%dfps %d%%", fps_i, pct_i);

    const float margin = 8.0f * scale;
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x - margin, margin), ImGuiCond_Always,
                            ImVec2(1.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.0f * scale, 4.0f * scale));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 4.0f * scale);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.04f, 0.06f, 0.12f, 0.65f));

    constexpr ImGuiWindowFlags kHudFlags =
        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav |
        ImGuiWindowFlags_NoMove | ImGuiWindowFlags_AlwaysAutoResize |
        ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing;

    if (ImGui::Begin("##FpsHud", nullptr, kHudFlags))
        ImGui::TextColored(ImVec4(1.00f, 0.95f, 0.62f, 1.00f), "%s", buf);
    ImGui::End();

    ImGui::PopStyleColor();
    ImGui::PopStyleVar(3);
}

void ImGuiOverlay::load_cjk_font() {
    ImGuiIO& io = ImGui::GetIO();
    static ImVector<ImWchar> ranges;
    ranges.clear();
    ImFontGlyphRangesBuilder builder;
    builder.AddRanges(io.Fonts->GetGlyphRangesChineseFull());
    builder.AddText(
        "↑↓←→·~—"
        "帧率显示系统游戏按键补丁设置返回退出调试服务投币触发玩家清除默认确定组合键盘手柄未绑定修改"
        "菜单暂停设备此语言简繁体中文"
        "幀率顯示系統遊戲按鍵補丁設定返回退出測試服務投幣觸發玩家清除預設確認組合鍵盤手把未綁定修改"
        "選單暫停裝置此語言繁體中文關閉開關切換編輯清空重啟儲存畫面為卡匣讀取空轉跳過地圖載入優化"
        "層");
    builder.BuildRanges(&ranges);

    const char* candidates[] = {
        "C:/Windows/Fonts/msyh.ttc",   "C:/Windows/Fonts/msjh.ttc",    "C:/Windows/Fonts/msyh.ttf",
        "C:/Windows/Fonts/simhei.ttf", "C:/Windows/Fonts/segoeui.ttf",
    };
    for (const char* path : candidates) {
        std::error_code ec;
        if (std::filesystem::exists(path, ec)) {
            if (io.Fonts->AddFontFromFileTTF(path, 30.0f, nullptr, ranges.Data))
                return;
        }
    }
    io.Fonts->AddFontDefault();
}

void ImGuiOverlay::set_patches_path(std::string path) {
    std::lock_guard lock(mutex_);
    patches_path_ = std::move(path);
    load_patches_toml();
}

void ImGuiOverlay::load_patches_toml() {
    if (patches_path_.empty())
        return;
    std::ifstream in(patches_path_, std::ios::binary);
    if (!in)
        return;
    std::string line;
    while (std::getline(in, line)) {
        const auto hash = line.find('#');
        if (hash != std::string::npos)
            line.resize(hash);
        const auto eq = line.find('=');
        if (eq == std::string::npos)
            continue;
        const std::string k = trim_copy(std::string_view(line).substr(0, eq));
        const std::string v = trim_copy(std::string_view(line).substr(eq + 1));
        for (auto& item : patches_) {
            if (k == item.key)
                item.enabled = (v == "true");
        }
    }
}

void ImGuiOverlay::save_patches_toml() const {
    if (patches_path_.empty())
        return;
    std::ofstream out(patches_path_, std::ios::binary | std::ios::trunc);
    if (!out)
        return;
    out << "# Runtime options for ax3001. Edits take effect the next time the game starts.\n";
    out << "[patches]\n";
    for (const auto& item : patches_) {
        out << item.key << " = " << (item.enabled ? "true" : "false") << "  # " << item.comment
            << "\n";
    }
}

void ImGuiOverlay::enqueue_sdl_event(const void* sdl_event) {
    if (!initialized_ || !sdl_event)
        return;
    std::lock_guard lock(mutex_);
    const auto* bytes = static_cast<const std::uint8_t*>(sdl_event);
    event_bytes_.insert(event_bytes_.end(), bytes, bytes + sizeof(SDL_Event));
}

void ImGuiOverlay::sync_arcade_input(const ArcadeInputMap& map) {
    std::lock_guard lock(mutex_);
    arcade_map_ = map;
}

void ImGuiOverlay::finish_capture(const Binding& captured, bool cancelled) {
    std::lock_guard lock(mutex_);
    if (!cancelled && captured.bound()) {
        const bool is_pad = captured.source != BindSource::Key;
        if (capturing_.kind == TargetKind::Action && capturing_.action >= 0 &&
            capturing_.action < static_cast<int>(kArcadeActionCount)) {
            const auto act = static_cast<ArcadeAction>(capturing_.action);
            arcade_map_.set_device_binding(act, is_pad, captured);
            if (page_ == 2)
                device_tab_ = is_pad ? 1 : 0;
            dirty_ = true;
        } else if (capturing_.kind == TargetKind::Combo && capturing_.combo_player >= 0 &&
                   capturing_.combo_player < 2 && capturing_.combo_slot >= 0 &&
                   capturing_.combo_slot < static_cast<int>(kComboSlotCount)) {
            auto& slot = arcade_map_.combos[static_cast<std::size_t>(capturing_.combo_player)]
                                           [static_cast<std::size_t>(capturing_.combo_slot)];
            if (is_pad)
                slot.pad = captured;
            else
                slot.kbd = captured;
            if (page_ == 4 || page_ == 5)
                device_tab_ = is_pad ? 1 : 0;
            dirty_ = true;
        }
    }
    capturing_ = {};
}

bool ImGuiOverlay::handle_back() {
    std::lock_guard lock(mutex_);
    if (page_ == 5) {
        page_ = 4;
        selected_ = {};
        capturing_ = {};
        return true;
    }
    if (page_ != 0) {
        page_ = 0;
        selected_ = {};
        capturing_ = {};
        return true;
    }
    return false;
}

void ImGuiOverlay::reset_to_root() {
    std::lock_guard lock(mutex_);
    page_ = 0;
    selected_ = {};
    capturing_ = {};
    patches_dirty_notice_ = false;
    load_patches_toml();
}

ArcadeInputMap ImGuiOverlay::take_arcade_input() const {
    std::lock_guard lock(mutex_);
    return arcade_map_;
}

void ImGuiOverlay::begin_or_toggle_capture(const Target& target, Actions& actions) {
    selected_ = target;
    if (capturing_ == target) {
        capturing_ = {};
        actions.cancel_capture = true;
    } else {
        capturing_ = target;
        actions.request_capture = true;
    }
}

void ImGuiOverlay::draw_system_input_page(Actions& actions, float scale) {
    const ImVec4 kTitleCol(1.00f, 0.88f, 0.35f, 1.00f);
    const ImVec4 kHintCol(0.68f, 0.76f, 0.90f, 0.92f);
    const UiLanguage lang = arcade_map_.language;
    const auto& tr = ui_strings(lang);

    draw_centered_text(tr.sys_input, kTitleCol);
    ImGui::Separator();
    ImGui::Spacing();

    const ArcadeAction sys_actions[] = {
        ArcadeAction::SysMenu,    ArcadeAction::SysPause,     ArcadeAction::SysTest,
        ArcadeAction::SysService, ArcadeAction::SysToggleFps, ArcadeAction::SysScreenshot,
    };

    for (ArcadeAction act : sys_actions) {
        const Target tgt{TargetKind::Action, static_cast<int>(act), 0, 0};
        const bool is_cap = (capturing_ == tgt);

        const Binding kbd = arcade_map_.get_device_binding(act, false);
        const Binding pad = arcade_map_.get_device_binding(act, true);
        std::string val;
        if (is_cap) {
            val = tr.press_key;
        } else if (kbd.bound() && pad.bound()) {
            val = pretty_key_label(kbd) + " / " + pretty_key_label(pad);
        } else if (kbd.bound()) {
            val = pretty_key_label(kbd);
        } else if (pad.bound()) {
            val = pretty_key_label(pad);
        } else {
            val = tr.unbound;
        }

        char id[32];
        std::snprintf(id, sizeof id, "##sys_row_%u", static_cast<unsigned>(act));
        bool focused_or_hovered = false;
        if (mame_row(id, arcade_action_label(act, lang), scale, val.c_str(), is_cap,
                     &focused_or_hovered))
            begin_or_toggle_capture(tgt, actions);

        if (focused_or_hovered && !is_capturing() &&
            (ImGui::IsKeyPressed(ImGuiKey_Delete) || ImGui::IsKeyPressed(ImGuiKey_Backspace))) {
            arcade_map_[act].clear();
            actions.bindings_changed = true;
        }
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    if (mame_row("##sys_reset", tr.reset_default, scale)) {
        arcade_map_.reset_system_defaults();
        capturing_ = {};
        actions.cancel_capture = true;
        actions.bindings_changed = true;
    }
    if (mame_row("##sys_back", tr.back, scale)) {
        if (is_capturing()) {
            capturing_ = {};
            actions.cancel_capture = true;
        }
        selected_ = {};
        page_ = 0;
    }

    ImGui::Spacing();
    ImGui::Separator();
    draw_centered_text(is_capturing() ? tr.capture_hint : tr.input_hint,
                       is_capturing() ? kTitleCol : kHintCol);
}

void ImGuiOverlay::draw_game_input_page(Actions& actions, float scale) {
    const ImVec4 kTitleCol(1.00f, 0.88f, 0.35f, 1.00f);
    const ImVec4 kHintCol(0.68f, 0.76f, 0.90f, 0.92f);
    const UiLanguage lang = arcade_map_.language;
    const auto& tr = ui_strings(lang);

    draw_centered_text(tr.game_input, kTitleCol);
    ImGui::Separator();
    ImGui::Spacing();

    bool foc_p = false;
    const bool click_p = mame_row("##game_player", tr.player, scale,
                                  player_tab_ == 0 ? "< 1P >" : "< 2P >", true, &foc_p);
    if (click_p ||
        (!is_capturing() && foc_p &&
         (ImGui::IsKeyPressed(ImGuiKey_LeftArrow) || ImGui::IsKeyPressed(ImGuiKey_RightArrow)))) {
        player_tab_ = 1 - player_tab_;
        if (is_capturing()) {
            capturing_ = {};
            actions.cancel_capture = true;
        }
    }

    bool foc_d = false;
    const bool click_d = mame_row("##game_device", tr.device, scale,
                                  device_tab_ == 0 ? tr.keyboard : tr.gamepad, true, &foc_d);
    if (click_d ||
        (!is_capturing() && foc_d &&
         (ImGui::IsKeyPressed(ImGuiKey_LeftArrow) || ImGui::IsKeyPressed(ImGuiKey_RightArrow)))) {
        device_tab_ = 1 - device_tab_;
        if (is_capturing()) {
            capturing_ = {};
            actions.cancel_capture = true;
        }
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    const bool is_pad = (device_tab_ == 1);
    const unsigned base =
        static_cast<unsigned>(player_tab_ == 0 ? ArcadeAction::P1Up : ArcadeAction::P2Up);
    constexpr unsigned kOrder[12] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 11, 10};

    const float list_h = std::min(294.0f * scale, ImGui::GetIO().DisplaySize.y * 0.56f);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
    if (ImGui::BeginChild("##game_input_list", ImVec2(-1.0f, list_h), false)) {
        for (unsigned offset : kOrder) {
            const auto act = static_cast<ArcadeAction>(base + offset);
            const Target tgt{TargetKind::Action, static_cast<int>(act), 0, 0};
            const bool is_cap = (capturing_ == tgt);
            const Binding b = arcade_map_.get_device_binding(act, is_pad);
            const std::string val = binding_display(b, is_cap, tr);

            char id[32];
            std::snprintf(id, sizeof id, "##game_row_%u", offset);
            bool focused_or_hovered = false;
            if (mame_row(id, arcade_action_label(act, lang), scale, val.c_str(), is_cap,
                         &focused_or_hovered)) {
                begin_or_toggle_capture(tgt, actions);
            }
            if (focused_or_hovered && !is_capturing() &&
                (ImGui::IsKeyPressed(ImGuiKey_Delete) || ImGui::IsKeyPressed(ImGuiKey_Backspace))) {
                arcade_map_.clear_device_binding(act, is_pad);
                actions.bindings_changed = true;
            }
        }
    }
    ImGui::EndChild();
    ImGui::PopStyleColor();

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    if (mame_row("##game_reset", tr.reset_default, scale)) {
        arcade_map_.reset_player_defaults(player_tab_, is_pad);
        capturing_ = {};
        actions.cancel_capture = true;
        actions.bindings_changed = true;
    }
    if (mame_row("##game_back", tr.back, scale)) {
        if (is_capturing()) {
            capturing_ = {};
            actions.cancel_capture = true;
        }
        selected_ = {};
        page_ = 0;
    }

    ImGui::Spacing();
    ImGui::Separator();
    draw_centered_text(is_capturing() ? tr.capture_hint : tr.input_hint,
                       is_capturing() ? kTitleCol : kHintCol);
}

void ImGuiOverlay::draw_combo_list_page(Actions& actions, float scale) {
    const ImVec4 kTitleCol(1.00f, 0.88f, 0.35f, 1.00f);
    const ImVec4 kHintCol(0.68f, 0.76f, 0.90f, 0.92f);
    const auto& tr = ui_strings(arcade_map_.language);

    draw_centered_text(tr.combo_input, kTitleCol);
    ImGui::Separator();
    ImGui::Spacing();

    bool foc_p = false;
    const bool click_p = mame_row("##combo_player", tr.player, scale,
                                  player_tab_ == 0 ? "< 1P >" : "< 2P >", true, &foc_p);
    if (click_p || (foc_p && (ImGui::IsKeyPressed(ImGuiKey_LeftArrow) ||
                              ImGui::IsKeyPressed(ImGuiKey_RightArrow)))) {
        player_tab_ = 1 - player_tab_;
    }

    bool foc_d = false;
    const bool click_d = mame_row("##combo_device", tr.device, scale,
                                  device_tab_ == 0 ? tr.keyboard : tr.gamepad, true, &foc_d);
    if (click_d || (foc_d && (ImGui::IsKeyPressed(ImGuiKey_LeftArrow) ||
                              ImGui::IsKeyPressed(ImGuiKey_RightArrow)))) {
        device_tab_ = 1 - device_tab_;
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    const bool is_pad = (device_tab_ == 1);
    for (unsigned c = 0; c < kComboSlotCount; ++c) {
        auto& slot = arcade_map_.combos[static_cast<std::size_t>(player_tab_)][c];
        const Binding& cur_b = is_pad ? slot.pad : slot.kbd;
        const std::string mask_str = format_combo_mask(slot.mask);

        std::string summary;
        if (cur_b.bound() && !mask_str.empty())
            summary = pretty_key_label(cur_b) + "  [" + mask_str + "]  >";
        else if (cur_b.bound())
            summary = pretty_key_label(cur_b) + "  [" + tr.unset_mask + "]  >";
        else if (!mask_str.empty())
            summary = std::string(tr.unbound) + "  [" + mask_str + "]  >";
        else
            summary = std::string(tr.unbound) + "  >";

        char id[24], label[32];
        std::snprintf(id, sizeof id, "##combo_slot_%u", c);
        std::snprintf(label, sizeof label, tr.combo_slot_fmt, c + 1);
        bool focused_or_hovered = false;
        if (mame_row(id, label, scale, summary.c_str(), cur_b.bound() && !mask_str.empty(),
                     &focused_or_hovered)) {
            combo_edit_slot_ = static_cast<int>(c);
            selected_ = {};
            page_ = 5;
        }
        if (focused_or_hovered &&
            (ImGui::IsKeyPressed(ImGuiKey_Delete) || ImGui::IsKeyPressed(ImGuiKey_Backspace))) {
            if (is_pad)
                slot.pad = Binding{};
            else
                slot.kbd = Binding{};
            if (!slot.kbd.bound() && !slot.pad.bound())
                slot.mask = 0;
            actions.bindings_changed = true;
        }
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    if (mame_row("##combo_reset", tr.reset_default, scale)) {
        arcade_map_.reset_combo_defaults(player_tab_, is_pad);
        actions.bindings_changed = true;
    }
    if (mame_row("##combo_back", tr.back, scale)) {
        page_ = 0;
    }

    ImGui::Spacing();
    ImGui::Separator();
    draw_centered_text(tr.combo_list_hint, kHintCol);
}

void ImGuiOverlay::draw_combo_detail_page(Actions& actions, float scale) {
    const ImVec4 kTitleCol(1.00f, 0.88f, 0.35f, 1.00f);
    const ImVec4 kHintCol(0.68f, 0.76f, 0.90f, 0.92f);
    const auto& tr = ui_strings(arcade_map_.language);

    char title[48];
    std::snprintf(title, sizeof title, tr.combo_detail_fmt, player_tab_ == 0 ? "1P" : "2P",
                  combo_edit_slot_ + 1);
    draw_centered_text(title, kTitleCol);
    ImGui::Separator();
    ImGui::Spacing();

    const bool is_pad = (device_tab_ == 1);
    auto& slot = arcade_map_.combos[static_cast<std::size_t>(player_tab_)]
                                   [static_cast<std::size_t>(combo_edit_slot_)];
    const Binding& cur_b = is_pad ? slot.pad : slot.kbd;
    const Target tgt{TargetKind::Combo, -1, player_tab_, combo_edit_slot_};
    const bool is_cap = (capturing_ == tgt);

    const std::string key_str = binding_display(cur_b, is_cap, tr);
    bool trig_foc = false;
    if (mame_row("##combo_trig", tr.trigger_key, scale, key_str.c_str(), is_cap || cur_b.bound(),
                 &trig_foc)) {
        begin_or_toggle_capture(tgt, actions);
    }
    if (trig_foc && !is_capturing() &&
        (ImGui::IsKeyPressed(ImGuiKey_Delete) || ImGui::IsKeyPressed(ImGuiKey_Backspace))) {
        if (is_pad)
            slot.pad = Binding{};
        else
            slot.kbd = Binding{};
        actions.bindings_changed = true;
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    for (unsigned b = 0; b < 6; ++b) {
        const bool on = (slot.mask & (1u << b)) != 0;
        char id[24], label[32];
        std::snprintf(id, sizeof id, "##combo_btn_%u", b);
        std::snprintf(label, sizeof label, tr.button_fmt, b + 1);
        bool foc = false;
        const bool clicked = mame_row(id, label, scale, on ? tr.on_val : tr.off_val, on, &foc);
        if (clicked || (!is_capturing() && foc &&
                        (ImGui::IsKeyPressed(ImGuiKey_LeftArrow) ||
                         ImGui::IsKeyPressed(ImGuiKey_RightArrow)))) {
            slot.mask ^= static_cast<std::uint8_t>(1u << b);
            actions.bindings_changed = true;
        }
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    if (mame_row("##combo_clear_this", tr.clear_combo, scale)) {
        if (is_capturing()) {
            capturing_ = {};
            actions.cancel_capture = true;
        }
        if (is_pad)
            slot.pad = Binding{};
        else
            slot.kbd = Binding{};
        slot.mask = 0;
        actions.bindings_changed = true;
    }
    if (mame_row("##combo_detail_back", tr.back, scale)) {
        if (is_capturing()) {
            capturing_ = {};
            actions.cancel_capture = true;
        }
        selected_ = {};
        page_ = 4;
    }

    ImGui::Spacing();
    ImGui::Separator();
    draw_centered_text(is_capturing() ? tr.capture_hint : tr.combo_detail_hint,
                       is_capturing() ? kTitleCol : kHintCol);
}

ImGuiOverlay::Actions ImGuiOverlay::draw_overlay(VkCommandBuffer cmd, const OverlayState& state) {
    Actions actions{};
    if (!initialized_)
        return actions;
    if (!state.show_menu && !state.dim_background && !state.show_fps)
        return actions;

    std::vector<std::uint8_t> raw;
    {
        std::lock_guard lock(mutex_);
        if (state.show_menu)
            raw.swap(event_bytes_);
        else
            event_bytes_.clear();
        if (dirty_) {
            actions.bindings_changed = true;
            dirty_ = false;
        }
    }
    for (std::size_t off = 0; off + sizeof(SDL_Event) <= raw.size(); off += sizeof(SDL_Event)) {
        SDL_Event ev;
        std::memcpy(&ev, raw.data() + off, sizeof(SDL_Event));
        ImGui_ImplSDL3_ProcessEvent(&ev);
    }

    ImGui_ImplVulkan_NewFrame();
    ImGui_ImplSDL3_NewFrame();

    const float scale = update_ui_scale();
    const ImGuiIO& io = ImGui::GetIO();

    ImGui::NewFrame();

    if (state.dim_background) {
        ImGui::GetBackgroundDrawList()->AddRectFilled(ImVec2(0.0f, 0.0f), io.DisplaySize,
                                                      IM_COL32(0, 0, 0, 128));
    }

    if (state.show_fps)
        draw_fps_corner(scale, state.fps, state.speed);

    if (state.show_menu) {
        const float panel_w = std::min(400.0f * scale, io.DisplaySize.x * 0.94f);
        ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f),
                                ImGuiCond_Always, ImVec2(0.5f, 0.5f));
        ImGui::SetNextWindowSize(ImVec2(panel_w, 0.0f), ImGuiCond_Always);

        constexpr ImGuiWindowFlags kFlags =
            ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
            ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_AlwaysAutoResize;

        const ImVec4 kTitleCol(1.00f, 0.88f, 0.35f, 1.00f);
        const ImVec4 kHintCol(0.68f, 0.76f, 0.90f, 0.92f);

        if (ImGui::Begin("##MameMenu", nullptr, kFlags)) {
            std::lock_guard lock(mutex_);
            const UiLanguage lang = arcade_map_.language;
            const auto& tr = ui_strings(lang);
            if (page_ == 0) {
                draw_centered_text("Metal Slug 6", kTitleCol);
                ImGui::Separator();
                ImGui::Spacing();

                if (mame_row("##sys_input", tr.sys_input, scale, ">")) {
                    selected_ = {};
                    page_ = 1;
                }
                if (mame_row("##game_input", tr.game_input, scale, ">")) {
                    selected_ = {};
                    page_ = 2;
                }
                if (mame_row("##combo_input", tr.combo_input, scale, ">")) {
                    selected_ = {};
                    page_ = 4;
                }
                if (mame_row("##patches", tr.patches, scale, ">")) {
                    load_patches_toml();
                    page_ = 3;
                }

                bool foc_lang = false;
                const bool click_lang =
                    mame_row("##language", tr.lang_label, scale, tr.lang_value, true, &foc_lang);
                const bool prev_lang = foc_lang && ImGui::IsKeyPressed(ImGuiKey_LeftArrow);
                const bool next_lang =
                    click_lang || (foc_lang && ImGui::IsKeyPressed(ImGuiKey_RightArrow));
                if (next_lang || prev_lang) {
                    const int cur = static_cast<int>(arcade_map_.language);
                    const int next = (cur + (prev_lang ? 2 : 1)) % 3;
                    arcade_map_.language = static_cast<UiLanguage>(next);
                    actions.bindings_changed = true;
                }

                ImGui::Spacing();
                ImGui::Separator();
                ImGui::Spacing();

                if (mame_row("##resume", tr.resume, scale))
                    actions.resume = true;
                if (mame_row("##restart", tr.restart, scale))
                    actions.restart = true;
                if (mame_row("##exit", tr.exit, scale))
                    actions.quit = true;

                ImGui::Spacing();
                ImGui::Separator();
                draw_centered_text(tr.main_hint, kHintCol);
            } else if (page_ == 1) {
                draw_system_input_page(actions, scale);
            } else if (page_ == 2) {
                draw_game_input_page(actions, scale);
            } else if (page_ == 3) {
                draw_centered_text(tr.patches, kTitleCol);
                ImGui::Separator();
                ImGui::Spacing();

                for (std::size_t i = 0; i < patches_.size(); ++i) {
                    char id[32];
                    std::snprintf(id, sizeof id, "##patch_%zu", i);
                    const char* patch_label =
                        lang == UiLanguage::ZhHans
                            ? patches_[i].label_zh_hans
                            : (lang == UiLanguage::ZhHant ? patches_[i].label_zh_hant
                                                          : patches_[i].label_en);
                    if (mame_row(id, patch_label, scale,
                                 patches_[i].enabled ? tr.on_val : tr.off_val,
                                 patches_[i].enabled)) {
                        patches_[i].enabled = !patches_[i].enabled;
                        save_patches_toml();
                        patches_dirty_notice_ = true;
                    }
                }

                ImGui::Spacing();
                ImGui::Separator();
                ImGui::Spacing();

                if (mame_row("##back3", tr.back, scale))
                    page_ = 0;

                ImGui::Spacing();
                ImGui::Separator();
                draw_centered_text(patches_dirty_notice_ ? tr.patches_saved : tr.patches_hint,
                                   patches_dirty_notice_ ? kTitleCol : kHintCol);
            } else if (page_ == 4) {
                draw_combo_list_page(actions, scale);
            } else if (page_ == 5) {
                draw_combo_detail_page(actions, scale);
            }
        }
        ImGui::End();
    }

    ImGui::Render();
    ImGui_ImplVulkan_RenderDrawData(ImGui::GetDrawData(), cmd);
    return actions;
}

}  // namespace dream::render::vk
