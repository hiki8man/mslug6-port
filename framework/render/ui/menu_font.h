#pragma once

#include <span>

#include <imgui.h>

namespace dream::render::ui {

// ImGui borrows the ranges for subsequent builds, including device resets.
// Keep one set per context and only extend it between frames.
class MenuFont {
public:
    void install(ImFontAtlas& atlas, std::span<const char* const> candidates);
    void request(const char* text);
    bool prepare_upload(ImFontAtlas& atlas);

private:
    ImFontGlyphRangesBuilder glyphs_;
    ImVector<ImWchar> ranges_;
    unsigned additions_ = 0;
    bool changed_ = false;
};

}  // namespace dream::render::ui
