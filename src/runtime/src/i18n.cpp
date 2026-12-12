#include "dream/runtime/i18n.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <sstream>

namespace dream::i18n {
namespace {

std::string_view trim_sv(std::string_view s) noexcept {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
    return s;
}

bool parse_toml_string(std::string_view raw, std::string& out) {
    raw = trim_sv(raw);
    if (raw.size() < 2 || raw.front() != '"')
        return false;
    out.clear();
    for (std::size_t i = 1; i < raw.size(); ++i) {
        const char ch = raw[i];
        if (ch == '"')
            return true;
        if (ch == '\\' && i + 1 < raw.size()) {
            const char esc = raw[++i];
            switch (esc) {
                case 'n':
                    out.push_back('\n');
                    break;
                case 'r':
                    out.push_back('\r');
                    break;
                case 't':
                    out.push_back('\t');
                    break;
                case '\\':
                    out.push_back('\\');
                    break;
                case '"':
                    out.push_back('"');
                    break;
                default:
                    out.push_back(esc);
                    break;
            }
        } else {
            out.push_back(ch);
        }
    }
    return false;
}

std::string normalize_code(std::string_view code) {
    std::string lower;
    lower.reserve(code.size());
    for (char ch : code) {
        if (ch == '-')
            lower.push_back('_');
        else
            lower.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
    }
    if (lower == "zh_cn" || lower == "zh_hans" || lower == "zh")
        return "zh_CN";
    if (lower == "zh_tw" || lower == "zh_hk" || lower == "zh_hant")
        return "zh_TW";
    if (lower == "en" || lower == "en_us" || lower == "en_gb")
        return "en";
    return std::string(code);
}

struct BuiltinRow {
    const char* key;
    const char* en;
    const char* zh_cn;
    const char* zh_tw;
};

constexpr BuiltinRow kBuiltin[] = {
    // Main menu
    {"menu.input", "Input Settings", "按键设置", "按鍵設定"},
    {"menu.sys_input", "System Input", "系统按键设置", "系統按鍵設定"},
    {"menu.game_input", "Game Input", "游戏按键设置", "遊戲按鍵設定"},
    {"menu.combo_input", "Combo Keys", "组合键设置", "組合鍵設定"},
    {"menu.video", "Video Settings", "画面设置", "畫面設定"},
    {"menu.arcade_settings", "Arcade Settings", "街机设置", "街機設定"},
    {"menu.patches", "Patches", "补丁设置", "補丁設定"},
    {"menu.language", "Interface Language", "界面语言", "介面語言"},
    {"menu.resume", "Return to Game", "返回游戏", "返回遊戲"},
    {"menu.restart", "Restart Game", "重启游戏", "重啟遊戲"},
    {"menu.exit", "Exit Game", "退出游戏", "退出遊戲"},
    {"menu.main_hint", "↑/↓ Select   Enter Confirm   Esc Close",
     "↑/↓ 选择   Enter 确认   Esc 关闭菜单", "↑/↓ 選擇   Enter 確認   Esc 關閉選單"},

    // Common UI labels
    {"ui.player", "Player", "玩家", "玩家"},
    {"ui.device", "Device", "设备", "裝置"},
    {"ui.keyboard", "< Keyboard >", "< 键盘 >", "< 鍵盤 >"},
    {"ui.gamepad", "< Gamepad >", "< 手柄 >", "< 手把 >"},
    {"ui.reset_default", "Reset to Default", "恢复默认", "恢復預設"},
    {"ui.back", "Back", "返回上一级", "返回上一層"},
    {"ui.press_key", "Press a key...", "请按键...", "請按鍵..."},
    {"ui.unbound", "Unbound", "未绑定", "未綁定"},
    {"ui.unset", "None", "未选", "未選"},
    {"ui.on", "< ON >", "< 开 >", "< 開 >"},
    {"ui.off", "< OFF >", "< 关 >", "< 關 >"},
    {"ui.capture_hint", "Press a key or gamepad button, Esc to cancel",
     "请按下键盘或手柄按键进行绑定，Esc 取消", "請按下鍵盤或手把按鍵進行綁定，Esc 取消"},
    {"ui.input_hint", "↑/↓ Select   Enter Rebind   Del Clear   Esc Back",
     "↑/↓ 选择   Enter 修改按键   Del 清除   Esc 返回",
     "↑/↓ 選擇   Enter 修改按鍵   Del 清除   Esc 返回"},

    // Combo menu
    {"combo.slot", "Combo {0}", "组合 {0}", "組合 {0}"},
    {"combo.detail_title", "{0} · Combo {1}", "{0} · 组合 {1}", "{0} · 組合 {1}"},
    {"combo.trigger_key", "Trigger Key", "触发按键", "觸發按鍵"},
    {"combo.button", "Button {0}", "按键{0}", "按鍵{0}"},
    {"combo.clear", "Clear Combo", "清除此组合", "清除此組合"},
    {"combo.list_hint", "↑/↓ Select   Enter Edit   Del Clear   Esc Back",
     "↑/↓ 选择   Enter 编辑   Del 清空   Esc 返回", "↑/↓ 選擇   Enter 編輯   Del 清空   Esc 返回"},
    {"combo.detail_hint", "Enter Edit/Toggle   ←/→ Toggle   Del Clear Key   Esc Back",
     "Enter 修改或开关   ←/→ 切换   Del 清除触发键   Esc 返回",
     "Enter 修改或開關   ←/→ 切換   Del 清除觸發鍵   Esc 返回"},

    // Video settings
    {"video.backend", "Renderer", "渲染后端", "算繪後端"},
    {"video.backend_auto", "Automatic", "自动", "自動"},
    {"video.backend_active", "Active renderer", "当前后端", "目前後端"},
    {"video.backend_fallback", "Vulkan unavailable. Using Direct3D 11.",
     "Vulkan 不可用，已使用 Direct3D 11。", "Vulkan 無法使用，已使用 Direct3D 11。"},
    {"video.backend_restart", "Apply renderer and restart game", "应用后端并重启游戏",
     "套用後端並重新啟動遊戲"},
    {"video.filter", "Filter", "滤镜", "濾鏡"},
    {"video.filter_original", "Original", "原始", "原始"},
    {"video.filter_linear_softening", "Linear Softening", "线性柔化", "線性柔化"},
    {"video.filter_scale_nx_plus", "ScaleNxPlus", "ScaleNxPlus", "ScaleNxPlus"},
    {"video.filter_sprite_xbrz", "xBrz", "xBrz", "xBrz"},
    {"video.crop_448p", "Crop to 448p", "裁剪画面为448p", "裁剪畫面為448p"},
    {"video.crop_448p_locked", "Locked to 480p", "锁定为 480p", "鎖定為 480p"},
    {"video.hint", "←/→/Enter Toggle   Esc Back", "←/→/Enter 开关   Esc 返回上一级",
     "←/→/Enter 開關   Esc 返回上一層"},

    // Arcade operator settings
    {"arcade.game", "Game", "游戏", "遊戲"},
    {"arcade.system", "System", "系统", "系統"},
    {"arcade.coin", "Coin", "投币", "投幣"},
    {"arcade.violence", "Blood & Violence", "血腥效果", "血腥效果"},
    {"arcade.hero", "Starting Lives", "初始生命数", "初始生命數"},
    {"arcade.difficulty", "Difficulty", "难度", "難度"},
    {"arcade.show_credits_difficulty", "Show Credits/Difficulty", "显示投币/难度", "顯示投幣/難度"},
    {"arcade.hud_credits", "Show/Hide", "显示/隐藏", "顯示/隱藏"},
    {"arcade.hud_difficulty", "Hide/Show", "隐藏/显示", "隱藏/顯示"},
    {"arcade.hud_both", "Show/Show", "显示/显示", "顯示/顯示"},
    {"arcade.hud_neither", "Hide/Hide", "隐藏/隐藏", "隱藏/隱藏"},
    {"arcade.time", "Play Time", "关卡时间", "關卡時間"},
    {"arcade.seconds", "{0} s", "{0} 秒", "{0} 秒"},
    {"arcade.continue", "Allow Continue", "允许续关", "允許續關"},
    {"arcade.language", "Game Language", "游戏语言", "遊戲語言"},
    {"arcade.attract", "Advertise Sound", "待机演示声音", "待機演示聲音"},
    {"arcade.free_play", "Free Play", "免费游玩（Free Play）", "免費遊玩（Free Play）"},
    {"arcade.off", "OFF", "关闭", "關閉"},
    {"arcade.on", "ON", "开启", "開啟"},
    {"arcade.japanese", "Japanese", "日语", "日語"},
    {"arcade.english", "English", "英语", "英語"},
    {"arcade.now", "Takes effect immediately", "即时生效", "即時生效"},
    {"arcade.next_game", "Applies to the next game", "下一局生效", "下一局生效"},
    {"arcade.next_continue", "Applies at the next continue check", "下次续关判定时生效",
     "下次續關判定時生效"},
    {"arcade.next_demo", "Applies to the next demo", "下次演示生效", "下次演示生效"},
    {"arcade.restart", "Restart the game to apply", "重启游戏后生效", "重啟遊戲後生效"},
    {"arcade.loading", "Waiting for the game to load TEST settings", "等待游戏加载 TEST 设置",
     "等待遊戲載入 TEST 設定"},
    {"arcade.saving", "Saving to NVRAM…", "正在保存到 NVRAM…", "正在儲存到 NVRAM…"},
    {"arcade.save_failed", "Could not save the setting", "设置保存失败", "設定儲存失敗"},
    {"arcade.hint", "↑/↓ Select   ←/→ Adjust   Esc Back", "↑/↓ 选择   ←/→ 调整   Esc 返回",
     "↑/↓ 選擇   ←/→ 調整   Esc 返回"},

    // Patches
    {"patch.maximum_brightness", "Force Maximum Brightness", "强制开启最大亮度",
     "強制開啟最大亮度"},
    {"patch.stage_2_boss_sky", "Stage 2 Boss Sky Fix", "第二关 Boss 天空修复",
     "第二關 Boss 天空修正"},
    {"patch.remove_overscan_bars", "Remove Black Borders", "去除黑边", "去除黑邊"},
    {"patch.debug_menu", "Debug Menu", "调试菜单", "除錯選單"},
    {"patch.loading_optimization", "Loading Optimization", "加载优化", "載入最佳化"},
    {"patch.fast_section_112", "1-1-2 Map Preload", "1-1-2 地图预加载", "1-1-2 地圖預載"},
    {"patch.saved_notice", "Saved — restart game to apply", "已保存，重启游戏后生效",
     "已儲存，重啟遊戲後生效"},
    {"patch.hint", "←/→/Enter Toggle Patch   Esc Back", "←/→/Enter 开关补丁   Esc 返回上一级",
     "←/→/Enter 開關補丁   Esc 返回上一層"},

    // Input action labels
    {"action.up", "Up", "上", "上"},
    {"action.down", "Down", "下", "下"},
    {"action.left", "Left", "左", "左"},
    {"action.right", "Right", "右", "右"},
    {"action.btn1", "Button 1", "按键1", "按鍵1"},
    {"action.btn2", "Button 2", "按键2", "按鍵2"},
    {"action.btn3", "Button 3", "按键3", "按鍵3"},
    {"action.btn4", "Button 4", "按键4", "按鍵4"},
    {"action.btn5", "Button 5", "按键5", "按鍵5"},
    {"action.btn6", "Button 6", "按键6", "按鍵6"},
    {"action.start", "Start", "开始", "開始"},
    {"action.coin", "Coin", "投币", "投幣"},
    {"action.sys_menu", "Menu Key", "菜单键", "選單鍵"},
    {"action.sys_pause", "Pause", "暂停", "暫停"},
    {"action.sys_test", "Test Mode", "调试模式", "測試模式"},
    {"action.sys_service", "Service", "服务键", "服務鍵"},
    {"action.sys_fps", "Show FPS", "帧率显示", "幀率顯示"},
    {"action.sys_screenshot", "Screenshot", "截图", "截圖"},

    // ROM extraction & decryption dialog / errors
    {"rom.dialog_title", "Metal Slug 6 - ROM Required", "Metal Slug 6 - 需要放入 ROM",
     "Metal Slug 6 - 需要放入 ROM"},
    {"rom.dialog_missing", "No valid Metal Slug 6 (mslug6) ROM was found in the data folder.",
     "未在 data 文件夹中找到有效的 Metal Slug 6 (mslug6) ROM。",
     "未在 data 資料夾中找到有效的 Metal Slug 6 (mslug6) ROM。"},
    {"rom.dialog_reason", "Reason: {0}", "原因：{0}", "原因：{0}"},
    {"rom.dialog_instruction",
     "Place mslug6.zip (or the 5 raw ROM chip files) into the folder below, then click Confirm:",
     "请将 mslug6.zip（或 5 个 ROM 芯片文件）放入以下目录后点击“确认”：",
     "請將 mslug6.zip（或 5 個 ROM 晶片檔案）放入以下目錄後點擊「確認」："},
    {"rom.dialog_cleanup",
     "The source archive will be removed automatically after extraction and decryption succeed.",
     "转换完成后将自动清理原压缩包并启动游戏。", "轉換完成後將自動清理原壓縮檔並啟動遊戲。"},
    {"rom.btn_confirm", "Confirm", "确认", "確認"},
    {"rom.btn_exit", "Exit", "退出", "退出"},
    {"rom.err_missing_file", "Missing file: {0}", "缺少文件：{0}", "缺少檔案：{0}"},
    {"rom.err_bad_size", "{0}: unexpected file size ({1} bytes)", "{0} 文件大小异常（{1} 字节）",
     "{0} 檔案大小異常（{1} 位元組）"},
    {"rom.err_bad_crc", "{0}: CRC32 mismatch (got {1}, expected {2})",
     "{0} CRC32 不匹配（实测 {1}，期望 {2}）", "{0} CRC32 不符合（實測 {1}，預期 {2}）"},
    {"rom.err_read_epr", "Cannot read ax3001p01.fmem1", "无法读取 ax3001p01.fmem1",
     "無法讀取 ax3001p01.fmem1"},
    {"rom.err_short_epr", "ax3001p01.fmem1 is truncated", "ax3001p01.fmem1 长度不完整",
     "ax3001p01.fmem1 長度不完整"},
    {"rom.err_bad_header", "Decrypted boot header check failed (not a Metal Slug 6 ROM)",
     "解密后的引导头校验失败（非 Metal Slug 6 ROM）",
     "解密後的引導檔頭校驗失敗（非 Metal Slug 6 ROM）"},
    {"rom.err_bad_prog_size", "Invalid program size in ROM boot header", "ROM 引导头程序尺寸异常",
     "ROM 引導檔頭程式大小異常"},
    {"rom.err_open_payload", "Cannot write mslug6_payload.bin (check folder write permissions)",
     "无法写入 mslug6_payload.bin（请检查目录写权限）",
     "無法寫入 mslug6_payload.bin（請檢查目錄寫入權限）"},
    {"rom.err_write_payload", "Failed to write mslug6_payload.bin", "写入 mslug6_payload.bin 失败",
     "寫入 mslug6_payload.bin 失敗"},
    {"rom.err_open_zip", "Cannot open archive: {0}", "无法打开压缩包：{0}", "無法開啟壓縮檔：{0}"},
    {"rom.err_bad_zip", "Corrupted or unsupported archive: {0}", "压缩包损坏或格式不支持：{0}",
     "壓縮檔損壞或格式不支援：{0}"},
    {"rom.err_zip_missing", "Archive is missing {0}", "压缩包中缺少 {0}", "壓縮檔中缺少 {0}"},
    {"rom.err_create_out", "Cannot create output file: {0}", "无法创建输出文件：{0}",
     "無法建立輸出檔案：{0}"},
    {"rom.err_extract_fail", "Failed to extract: {0}", "解压失败：{0}", "解壓失敗：{0}"},
};

}  // namespace

Catalog::Catalog() {
    register_builtin();
}

void Catalog::register_builtin() {
    Table& en = ensure_locale("en", "English");
    Table& zh_cn = ensure_locale("zh_CN", "简体中文");
    Table& zh_tw = ensure_locale("zh_TW", "繁體中文");
    for (const auto& row : kBuiltin) {
        en[row.key] = row.en;
        zh_cn[row.key] = row.zh_cn;
        zh_tw[row.key] = row.zh_tw;
    }
    current_code_ = "en";
}

Catalog::Table& Catalog::ensure_locale(std::string_view code, std::string_view name) {
    const std::string key(code);
    auto it = std::find_if(locales_.begin(), locales_.end(),
                           [&](const LocaleInfo& info) { return info.code == key; });
    if (it == locales_.end()) {
        locales_.push_back(LocaleInfo{key, name.empty() ? key : std::string(name)});
    } else if (!name.empty()) {
        it->name = std::string(name);
    }
    return tables_[key];
}

void Catalog::load_directory(const std::filesystem::path& dir) {
    std::error_code ec;
    if (!std::filesystem::is_directory(dir, ec))
        return;
    std::vector<std::filesystem::path> files;
    for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
        if (!entry.is_regular_file(ec))
            continue;
        if (entry.path().extension() == ".toml")
            files.push_back(entry.path());
    }
    std::sort(files.begin(), files.end());
    for (const auto& file : files) load_file(file);
}

bool Catalog::load_file(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in)
        return false;

    std::string code = normalize_code(path.stem().string());
    std::string name;
    std::vector<std::pair<std::string, std::string>> entries;
    std::string section;

    std::string line;
    while (std::getline(in, line)) {
        std::string_view sv = trim_sv(line);
        if (sv.empty() || sv.front() == '#')
            continue;
        if (sv.front() == '[' && sv.back() == ']') {
            section = std::string(trim_sv(sv.substr(1, sv.size() - 2)));
            continue;
        }
        const auto eq = sv.find('=');
        if (eq == std::string_view::npos)
            continue;
        std::string_view k = trim_sv(sv.substr(0, eq));
        if (k.size() >= 2 && k.front() == '"' && k.back() == '"')
            k = k.substr(1, k.size() - 2);
        std::string v;
        if (!parse_toml_string(sv.substr(eq + 1), v))
            continue;
        if (section == "meta") {
            if (k == "code" && !v.empty())
                code = normalize_code(v);
            else if (k == "name" && !v.empty())
                name = v;
        } else if (section == "strings" || section.empty()) {
            entries.emplace_back(std::string(k), std::move(v));
        }
    }
    if (code.empty() || entries.empty())
        return false;

    Table& dst = ensure_locale(code, name);
    for (auto& [k, v] : entries) dst[std::move(k)] = std::move(v);
    return true;
}

bool Catalog::set_language(std::string_view code) {
    const std::string norm = normalize_code(code);
    if (tables_.find(norm) == tables_.end())
        return false;
    current_code_ = norm;
    return true;
}

std::string_view Catalog::language_name() const noexcept {
    for (const auto& info : locales_) {
        if (info.code == current_code_)
            return info.name;
    }
    return current_code_;
}

void Catalog::cycle_language(int delta) {
    if (locales_.empty())
        return;
    std::size_t idx = 0;
    for (std::size_t i = 0; i < locales_.size(); ++i) {
        if (locales_[i].code == current_code_) {
            idx = i;
            break;
        }
    }
    const int n = static_cast<int>(locales_.size());
    const int next = ((static_cast<int>(idx) + delta) % n + n) % n;
    current_code_ = locales_[static_cast<std::size_t>(next)].code;
}

const char* Catalog::tr(std::string_view key) const noexcept {
    if (const auto tit = tables_.find(current_code_); tit != tables_.end()) {
        if (const auto sit = tit->second.find(key); sit != tit->second.end())
            return sit->second.c_str();
    }
    if (current_code_ != "en") {
        if (const auto tit = tables_.find("en"); tit != tables_.end()) {
            if (const auto sit = tit->second.find(key); sit != tit->second.end())
                return sit->second.c_str();
        }
    }
    return key.data();
}

std::string Catalog::format(std::string_view key,
                            std::initializer_list<std::string_view> args) const {
    const std::string_view tmpl = tr(key);
    std::string out;
    out.reserve(tmpl.size() + 32);
    for (std::size_t i = 0; i < tmpl.size(); ++i) {
        if (tmpl[i] == '{' && i + 2 < tmpl.size() &&
            std::isdigit(static_cast<unsigned char>(tmpl[i + 1])) && tmpl[i + 2] == '}') {
            const std::size_t idx = static_cast<std::size_t>(tmpl[i + 1] - '0');
            if (idx < args.size()) {
                out.append(*(args.begin() + static_cast<std::ptrdiff_t>(idx)));
                i += 2;
                continue;
            }
        }
        out.push_back(tmpl[i]);
    }
    return out;
}

std::string Catalog::collect_glyph_text() const {
    std::string out = "↑↓←→·~—<>";
    for (const auto& info : locales_) {
        out += info.name;
        if (const auto tit = tables_.find(info.code); tit != tables_.end()) {
            for (const auto& [k, v] : tit->second) {
                (void)k;
                out += v;
            }
        }
    }
    return out;
}

Catalog& global() {
    static Catalog instance;
    return instance;
}

}  // namespace dream::i18n
