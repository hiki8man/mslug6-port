#include "game/i18n/translations.h"

#include "dream/runtime/i18n.h"

namespace dream::mslug6 {
namespace {

constexpr i18n::BuiltinRow kTranslations[] = {
    // Game settings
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

    // Cheats
    {"cheat_time", "Infinite Time", "无限时间", "無限時間"},
    {"cheat_p1_invincible", "1P Invincibility", "1P 无敌", "1P 無敵"},
    {"cheat_p2_invincible", "2P Invincibility", "2P 无敌", "2P 無敵"},
    {"cheat_p1_rush", "1P Rush Gauge", "1P Rush 能量槽", "1P Rush 能量槽"},
    {"cheat_p2_rush", "2P Rush Gauge", "2P Rush 能量槽", "2P Rush 能量槽"},
    {"cheat_p1_ammo", "1P Special Weapon Ammo", "1P 特殊武器弹药", "1P 特殊武器彈藥"},
    {"cheat_p2_ammo", "2P Special Weapon Ammo", "2P 特殊武器弹药", "2P 特殊武器彈藥"},
    {"cheat_p1_grenades", "1P Grenades", "1P 手雷数量", "1P 手榴彈數量"},
    {"cheat_p2_grenades", "2P Grenades", "2P 手雷数量", "2P 手榴彈數量"},
    {"cheat.original", "Original", "原始", "原始"},
    {"cheat.hold", "No Decay", "不衰减", "不衰減"},
    {"cheat.full", "Always Full", "始终满槽", "始終滿槽"},
    {"cheat.1_5x", "1.5x", "1.5 倍", "1.5 倍"},
    {"cheat.2x", "2x", "2 倍", "2 倍"},
    {"cheat.3x", "3x", "3 倍", "3 倍"},
    {"cheat.unlimited", "Unlimited", "无限", "無限"},

    // Patches
    {"patch.maximum_brightness", "Force Maximum Brightness", "强制开启最大亮度",
     "強制開啟最大亮度"},
    {"patch.stage_2_boss_sky", "Stage 2 Boss Sky Fix", "第二关 Boss 天空修复",
     "第二關 Boss 天空修正"},
    {"patch.remove_overscan_bars", "Remove Black Borders", "去除黑边", "去除黑邊"},
    {"patch.debug_menu", "Debug Menu", "调试菜单", "除錯選單"},
    {"patch.render_timing", "Render Timing Optimization", "绘制时序优化", "繪製時序最佳化"},
    {"patch.loading_optimization", "Loading Optimization", "加载优化", "載入最佳化"},
    {"patch.map_resource_preload", "Map Resource Preload", "地图资源预加载", "地圖資源預載"},
    {"patch.experimental_60fps", "Experimental 60 FPS", "实验性60帧", "實驗性60幀"},
};

}  // namespace

void register_translations() {
    i18n::global().add_defaults(kTranslations);
}

}  // namespace dream::mslug6
