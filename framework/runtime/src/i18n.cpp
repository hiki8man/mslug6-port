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

constexpr BuiltinRow kBuiltin[] = {
    // Main menu
    {"menu.input", "Input Settings", "按键设置", "按鍵設定"},
    {"menu.sys_input", "System Input", "系统按键设置", "系統按鍵設定"},
    {"menu.game_input", "Game Input", "游戏按键设置", "遊戲按鍵設定"},
    {"menu.combo_input", "Combo Keys", "组合键设置", "組合鍵設定"},
    {"menu.video", "Video Settings", "画面设置", "畫面設定"},
    {"menu.audio", "Sound Settings", "声音设置", "聲音設定"},
    {"menu.more", "More Settings", "更多设置", "更多設定"},
    {"menu.arcade_settings", "Arcade Settings", "街机设置", "街機設定"},
    {"menu.patches", "Patches", "补丁设置", "補丁設定"},
    {"menu.cheats", "Cheats", "作弊选项", "作弊選項"},
    {"menu.language", "Interface Language", "界面语言", "介面語言"},
    {"menu.lan", "P2P Play", "P2P 联机", "P2P 連線"},
    {"menu.states", "Save States", "即时存读档", "即時存讀檔"},
    {"menu.resume", "Return to Game", "返回游戏", "返回遊戲"},
    {"lobby.create", "Create Room", "创建房间", "建立房間"},
    {"lobby.join", "Join Room", "加入房间", "加入房間"},
    {"lobby.home_hint", "↑/↓ Select   Enter Confirm", "↑/↓ 选择   Enter 确认",
     "↑/↓ 選擇   Enter 確認"},
    {"lobby.address", "Host IPv4 address (port optional)", "房主 IPv4 地址（端口可选）",
     "房主 IPv4 位址（連接埠可選）"},
    {"lobby.connect", "Connect", "连接", "連線"},
    {"lobby.join_hint", "Ctrl+V Paste   Enter Connect   Esc Back",
     "Ctrl+V 粘贴   Enter 连接   Esc 返回", "Ctrl+V 貼上   Enter 連線   Esc 返回"},
    {"lobby.port", "Host port", "房主端口", "房主連接埠"},
    {"lobby.rtt", "Round trip (RTT)", "往返延迟 (RTT)", "往返延遲 (RTT)"},
    {"lobby.you", "  (You)", "  (本机)", "  (本機)"},
    {"lobby.waiting", "Waiting for player", "等待连接", "等待連線"},
    {"lobby.ready_status", "Ready", "已准备", "已準備"},
    {"lobby.unready_status", "Not ready", "未准备", "未準備"},
    {"lobby.host", "1P  Host", "1P  房主", "1P  房主"},
    {"lobby.guest", "2P  Guest", "2P  客机", "2P  客機"},
    {"lobby.delay", "Input Delay (D)", "输入延迟 (D)", "輸入延遲 (D)"},
    {"lobby.runahead", "Run-Ahead (RA)", "延时抵消 (RA)", "延時抵消 (RA)"},
    {"lobby.cancel_ready", "Cancel Ready", "取消准备", "取消準備"},
    {"lobby.ready", "Ready", "准备", "準備"},
    {"lobby.disband", "Disband Room", "解散房间", "解散房間"},
    {"lobby.leave", "Leave Room", "离开房间", "離開房間"},
    {"lobby.host_hint", "Both players must be ready to start", "双方准备后自动开始",
     "雙方準備後自動開始"},
    {"lobby.guest_hint", "The host sets the rules", "房间设置由房主调整", "房間設定由房主調整"},
    {"lobby.starting", "Starting Game", "正在开始游戏", "正在開始遊戲"},
    {"lobby.sync", "Synchronizing with the other player...", "正在与对方同步...",
     "正在與對方同步..."},
    {"lobby.error", "Connection Error", "连接错误", "連線錯誤"},
    {"lobby.error.execution", "Game execution failed. Check the local log.",
     "游戏执行异常，请查看本机日志。", "遊戲執行異常，請查看本機日誌。"},
    {"lobby.error.disconnected", "{0}", "对方连接中断或输入超时。", "對方連線中斷或輸入逾時。"},
    {"lobby.error.desync", "{0}", "双方游戏状态不同步。", "雙方遊戲狀態不同步。"},
    {"lobby.error.left", "{0}", "对方已离开房间。", "對方已離開房間。"},
    {"lobby.error.timeout", "{0}", "连接超时，请检查地址和端口。",
     "連線逾時，請檢查位址和連接埠。"},
    {"lobby.error.address", "{0}", "请输入 IPv4 地址，端口范围为 1024–65535。",
     "請輸入 IPv4 位址，連接埠範圍為 1024–65535。"},
    {"lobby.error.port", "{0}", "无法打开 UDP 端口。", "無法開啟 UDP 連接埠。"},
    {"lobby.error.protocol", "{0}", "双方联机协议版本不同。", "雙方聯機協議版本不同。"},
    {"lobby.error.math", "{0}", "双方的 SH-4 浮点运算版本不同。", "雙方的 SH-4 浮點運算版本不同。"},
    {"lobby.error.timing", "{0}", "双方的 SH-4 指令计时版本不同。",
     "雙方的 SH-4 指令計時版本不同。"},
    {"lobby.error.local_aot", "{0}", "本机 core.aot 与框架的 SH-4 运算或计时版本不兼容，无法联机。",
     "本機 core.aot 與框架的 SH-4 運算或計時版本不相容，無法聯機。"},
    {"lobby.error.core", "{0}", "双方模拟核心或运行模式不同。", "雙方模擬核心或執行模式不同。"},
    {"lobby.error.cartridge", "{0}", "双方游戏版本或卡带数据不同。",
     "雙方遊戲版本或卡帶資料不同。"},
    {"lobby.error.rules", "{0}", "双方联机规则或补丁不同。", "雙方聯機規則或補丁不同。"},
    {"lobby.error.translation", "{0}", "双方翻译设置、函数清单或补丁不同。",
     "雙方翻譯設定、函式清單或補丁不同。"},
    {"lobby.error.build", "{0}", "双方版本或设置不一致。", "雙方版本或設定不一致。"},
    {"menu.resume_match", "Resume", "继续", "繼續"},
    {"menu.leave_match", "Leave Match", "离开对局", "離開對局"},
    {"menu.return_offline", "Return to Single Player", "返回单机游戏", "返回單機遊戲"},
    {"menu.restart", "Restart Game", "重启游戏", "重啟遊戲"},
    {"state.current_slot", "Current slot", "当前存档点", "目前存檔點"},
    {"state.save", "Save state", "保存存档", "儲存存檔"},
    {"state.load", "Load state", "读取存档", "讀取存檔"},
    {"state.slot_name", "Slot {0}", "存档点 {0}", "存檔點 {0}"},
    {"state.hint", "←/→ Switch slot   Enter Select   Esc Back",
     "←/→ 切换存档点   Enter 确认   Esc 返回", "←/→ 切換存檔點   Enter 確認   Esc 返回"},
    {"state.blank", "Empty", "空", "空"},
    {"state.writing", "Saving...", "正在保存…", "正在儲存…"},
    {"state.memory", "In memory only", "仅在内存", "僅在記憶體"},
    {"state.unavailable", "Unavailable", "不可用", "無法使用"},
    {"state.selection_failed", "Could not remember the slot", "无法记住当前存档点",
     "無法記住目前存檔點"},
    {"state.saving", "Saving to slot {0}...", "正在保存至存档点 {0}…", "正在儲存至存檔點 {0}…"},
    {"state.saved", "Slot {0} saved to disk", "已保存至存档点 {0}", "已儲存至存檔點 {0}"},
    {"state.upgraded", "Slot {0} upgraded. Original preserved.", "存档点 {0} 已升级，原档已保留",
     "存檔點 {0} 已升級，原檔已保留"},
    {"state.upgrade_failed", "Slot {0} loaded. Upgrade failed.", "存档点 {0} 已读取，升级失败",
     "存檔點 {0} 已讀取，升級失敗"},
    {"state.disk_failed", "Slot {0} write failed. In memory only.",
     "存档点 {0} 写盘失败，仅保存在内存", "存檔點 {0} 寫入磁碟失敗，僅儲存至記憶體"},
    {"state.incompatible", "Slot {0} needs a matching game build",
     "存档点 {0} 的游戏或构筑版本不匹配", "存檔點 {0} 的遊戲或建置版本不符"},
    {"state.format_failed", "Unsupported slot {0} file format", "不支持存档点 {0} 的文件格式",
     "不支援存檔點 {0} 的檔案格式"},
    {"state.integrity_failed", "Slot {0} is incomplete or damaged", "存档点 {0} 文件不完整或已损坏",
     "存檔點 {0} 檔案不完整或已損毀"},
    {"state.layout_failed", "Slot {0} has an incompatible state layout",
     "存档点 {0} 的状态布局不兼容", "存檔點 {0} 的狀態配置不相容"},
    {"state.resume_failed", "Slot {0} has no usable resume address", "存档点 {0} 的恢复入口不可用",
     "存檔點 {0} 的恢復入口無法使用"},
    {"state.preview_failed", "Slot {0} has an invalid preview", "存档点 {0} 的预览画面无效",
     "存檔點 {0} 的預覽畫面無效"},
    {"state.loaded", "Loaded slot {0}", "已读取存档点 {0}", "已讀取存檔點 {0}"},
    {"state.empty", "Slot {0} is empty", "存档点 {0} 为空", "存檔點 {0} 為空"},
    {"state.failed", "Slot {0} operation failed", "存档点 {0} 操作失败", "存檔點 {0} 操作失敗"},
    {"menu.exit", "Exit Game", "退出游戏", "退出遊戲"},
    {"menu.main_hint", "↑/↓ Select   Enter Confirm   Esc Close",
     "↑/↓ 选择   Enter 确认   Esc 关闭菜单", "↑/↓ 選擇   Enter 確認   Esc 關閉選單"},

    // Common UI labels
    {"ui.player", "Player", "玩家", "玩家"},
    {"ui.device", "Input Device", "输入设备", "輸入裝置"},
    {"ui.keyboard", "< Keyboard >", "< 键盘 >", "< 鍵盤 >"},
    {"ui.keyboard_name", "Keyboard", "键盘", "鍵盤"},
    {"ui.current", "Current", "当前", "目前"},
    {"ui.choice_hint", "↑/↓ Select   Enter Apply   Esc Cancel", "↑/↓ 选择   Enter 确认   Esc 取消",
     "↑/↓ 選擇   Enter 確認   Esc 取消"},
    {"ui.gamepad", "< Gamepad >", "< 手柄 >", "< 手把 >"},
    {"ui.reconnect", " (waiting for reconnect)", "（等待重连）", "（等待重新連線）"},
    {"ui.raw", " (raw)", "（原始输入）", "（原始輸入）"},
    {"ui.dpad", "D-pad", "十字键", "十字鍵"},
    {"ui.left_stick", "Left stick", "左摇杆", "左搖桿"},
    {"ui.right_stick", "Right stick", "右摇杆", "右搖桿"},
    {"ui.raw_button", "Button {0}", "按钮 {0}", "按鈕 {0}"},
    {"ui.raw_axis", "Axis {0}", "轴 {0}", "軸 {0}"},
    {"ui.raw_hat", "Hat {0}", "方向帽 {0}", "方向帽 {0}"},
    {"ui.fullscreen", "Toggle Fullscreen", "切换全屏", "切換全螢幕"},
    {"ui.frame_capture", "Frame Capture", "抓帧", "擷取畫格"},
    {"ui.reset_default", "Reset to Default", "恢复默认", "恢復預設"},
    {"ui.back", "Back", "返回上一级", "返回上一層"},
    {"ui.press_key", "Press a key...", "请按键...", "請按鍵..."},
    {"ui.unbound", "Unbound", "未绑定", "未綁定"},
    {"ui.unset", "None", "未选", "未選"},
    {"ui.on", "< ON >", "< 开 >", "< 開 >"},
    {"ui.off", "< OFF >", "< 关 >", "< 關 >"},
    {"ui.capture_hint", "Use the selected device   Esc Cancel", "请操作所选设备进行绑定   Esc 取消",
     "請操作所選裝置進行綁定   Esc 取消"},
    {"ui.input_hint", "←/→ Switch   Enter Set   Del Clear/Reset   Esc Back",
     "←/→ 切换   Enter 设置   Del 清除/还原   Esc 返回",
     "←/→ 切換   Enter 設定   Del 清除/還原   Esc 返回"},

    // Combo menu
    {"combo.slot", "Combo {0}", "组合 {0}", "組合 {0}"},
    {"combo.detail_title", "{0} · Combo {1}", "{0} · 组合 {1}", "{0} · 組合 {1}"},
    {"combo.trigger_key", "Trigger Key", "触发按键", "觸發按鍵"},
    {"combo.button", "Button {0}", "按键{0}", "按鍵{0}"},
    {"combo.clear", "Clear Combo", "清除此组合", "清除此組合"},
    {"combo.list_hint", "←/→ Switch   Enter Edit   Del Clear   Esc Back",
     "←/→ 切换   Enter 编辑   Del 清空   Esc 返回", "←/→ 切換   Enter 編輯   Del 清空   Esc 返回"},
    {"combo.detail_hint", "Enter Edit/Toggle   ←/→ Toggle   Del Clear Key   Esc Back",
     "Enter 修改或开关   ←/→ 切换   Del 清除触发键   Esc 返回",
     "Enter 修改或開關   ←/→ 切換   Del 清除觸發鍵   Esc 返回"},

    // Video settings
    {"video.backend", "Renderer", "渲染后端", "算繪後端"},
    {"video.backend_auto", "Automatic", "自动", "自動"},
    {"video.backend_active", "Active renderer", "当前后端", "目前後端"},
    {"video.backend_fallback", "Renderer unavailable. Switched automatically.",
     "首选后端不可用，已自动切换。", "首選後端無法使用，已自動切換。"},
    {"video.backend_restart", "Apply renderer and restart game", "应用后端并重启游戏",
     "套用後端並重新啟動遊戲"},
    {"video.filter", "Filter", "滤镜", "濾鏡"},
    {"video.filter_original", "Original", "原始", "原始"},
    {"video.filter_linear_softening", "Linear Softening", "线性柔化", "線性柔化"},
    {"video.filter_original_plus", "Original Plus", "原始增强", "原始增強"},
    {"video.filter_no_softening", "Softening Off", "关闭柔和", "關閉柔和"},
    {"video.filter_sprite_xbrz", "xBRZ", "xBRZ", "xBRZ"},
    {"video.crop", "Crop to {0}p", "裁剪画面为{0}p", "裁剪畫面為{0}p"},
    {"video.stretch", "Stretch to Window", "拉伸画面", "拉伸畫面"},
    {"video.crop_locked", "Locked to 480p", "锁定为 480p", "鎖定為 480p"},
    {"video.hint", "←/→ Change   Enter Select   Esc Back", "←/→ 调整   Enter 选择   Esc 返回",
     "←/→ 調整   Enter 選擇   Esc 返回"},

    // Host audio preferences
    {"audio.percent", "{0}%", "{0}%", "{0}%"},
    {"audio.master", "Master Volume", "主音量", "主音量"},
    {"audio.music", "Background Music", "背景音乐", "背景音樂"},
    {"audio.effects", "Sound Effects", "音效", "音效"},
    {"audio.voice", "Voice", "语音", "語音"},
    {"audio.hint", "←/→ Adjust   Del Reset   Esc Back", "←/→ 调整   Del 恢复默认   Esc 返回",
     "←/→ 調整   Del 恢復預設   Esc 返回"},

    // Arcade operator settings
    {"arcade.game", "Game", "游戏", "遊戲"},
    {"arcade.system", "System", "系统", "系統"},
    {"arcade.coin", "Coin", "投币", "投幣"},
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
    {"patch.saved_notice", "Saved — restart game to apply", "已保存，重启游戏后生效",
     "已儲存，重啟遊戲後生效"},
    {"patch.hint", "←/→ Change   Enter Select   Del Reset   Esc Back",
     "←/→ 调整   Enter 选择   Del 恢复默认   Esc 返回",
     "←/→ 調整   Enter 選擇   Del 恢復預設   Esc 返回"},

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
    {"action.sys_slot_previous", "Previous Save Slot", "上一个存档点", "上一個存檔點"},
    {"action.sys_slot_next", "Next Save Slot", "下一个存档点", "下一個存檔點"},

    // ROM extraction & decryption dialog / errors
    {"rom.dialog_title", "Cartridge dump required", "需要卡带转储", "需要卡匣轉存檔"},
    {"rom.dialog_missing", "No matching cartridge dump was found.",
     "未找到与本游戏匹配的卡带转储。", "未找到與本遊戲相符的卡匣轉存檔。"},
    {"rom.dialog_reason", "Reason: {0}", "原因：{0}", "原因：{0}"},
    {"rom.dialog_instruction",
     "Put your ZIP, 7Z or complete set of raw chips next to the game executable or in this folder, "
     "then retry.",
     "请将自己的 ZIP、7Z 或整套芯片文件放在游戏程序旁或下方目录，然后重试。",
     "請將自己的 ZIP、7Z 或整套晶片檔案放在遊戲程式旁或下方目錄，然後重試。"},
    {"rom.dialog_cleanup",
     "Verified dumps beside the executable move to data when possible. Archives remain compressed.",
     "程序会尝试将根目录中验证通过的转储移入 data，保留压缩包。",
     "程式會嘗試將根目錄中驗證通過的轉存檔移入 data，保留壓縮檔。"},
    {"rom.btn_confirm", "Confirm", "确认", "確認"},
    {"rom.btn_exit", "Exit", "退出", "退出"},
    {"rom.err_missing_file", "Missing file: {0}", "缺少文件：{0}", "缺少檔案：{0}"},
    {"rom.err_bad_size", "{0}: unexpected file size ({1} bytes)", "{0} 文件大小异常（{1} 字节）",
     "{0} 檔案大小異常（{1} 位元組）"},
    {"rom.err_bad_crc", "{0}: CRC32 mismatch (got {1}, expected {2})",
     "{0} CRC32 不匹配（实测 {1}，期望 {2}）", "{0} CRC32 不符合（實測 {1}，預期 {2}）"},
    {"rom.err_read_epr", "Cannot read {0}", "无法读取 {0}", "無法讀取 {0}"},
    {"rom.err_short_epr", "{0} is truncated", "{0} 长度不完整", "{0} 長度不完整"},
    {"rom.err_bad_header", "Decrypted boot header check failed", "解密后的引导头校验失败。",
     "解密後的引導檔頭校驗失敗。"},
    {"rom.err_bad_prog_size", "Unexpected program offset or size in the boot header",
     "引导头中的程序偏移或大小与预期不符。", "引導檔頭中的程式偏移或大小與預期不符。"},
    {"rom.err_open_payload", "Cannot write {0} (check folder write permissions)",
     "无法写入 {0}（请检查目录写权限）", "無法寫入 {0}（請檢查目錄寫入權限）"},
    {"rom.err_write_payload", "Failed to write {0}", "写入 {0} 失败", "寫入 {0} 失敗"},
    {"rom.err_open_zip", "Cannot open archive: {0}", "无法打开压缩包：{0}", "無法開啟壓縮檔：{0}"},
    {"rom.err_bad_zip", "Corrupted or unsupported archive: {0}", "压缩包损坏或格式不支持：{0}",
     "壓縮檔損壞或格式不支援：{0}"},
    {"rom.err_zip_missing", "Archive has no matching chip for {0} (name, size and CRC32)",
     "压缩包中未找到名称、大小和 CRC32 都匹配的 {0}。",
     "壓縮檔中未找到名稱、大小和 CRC32 皆相符的 {0}。"},
    {"rom.err_create_out", "Cannot create output file: {0}", "无法创建输出文件：{0}",
     "無法建立輸出檔案：{0}"},
    {"rom.err_extract_fail", "Failed to extract: {0}", "解压失败：{0}", "解壓失敗：{0}"},
};

}  // namespace

Catalog::Catalog() {
    ensure_locale("en", "English");
    ensure_locale("zh_CN", "简体中文");
    ensure_locale("zh_TW", "繁體中文");
    add_defaults(kBuiltin);
}

void Catalog::add_defaults(std::span<const BuiltinRow> rows) {
    Table& en = tables_.at("en");
    Table& zh_cn = tables_.at("zh_CN");
    Table& zh_tw = tables_.at("zh_TW");
    for (const auto& row : rows) {
        en.try_emplace(row.key, row.en);
        zh_cn.try_emplace(row.key, row.zh_cn);
        zh_tw.try_emplace(row.key, row.zh_tw);
    }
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
