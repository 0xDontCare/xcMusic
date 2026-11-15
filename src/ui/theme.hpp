#pragma once

#include "ui/ui_state.hpp"
#include <imgui.h>

namespace xcm {

struct ThemePalette {
    ImU32 bg_main;
    ImU32 bg_panel;
    ImU32 bg_recessed;
    ImU32 bg_header;
    ImU32 bg_active_tab;
    ImU32 border_strong;
    ImU32 border_subtle;
    ImU32 border_dashed;
    ImU32 text_primary;
    ImU32 text_secondary;
    ImU32 accent_primary;
    ImU32 accent_secondary;
    ImU32 vis_bar_low;
    ImU32 vis_bar_high;
    ImU32 vis_peak;
};

ThemePalette get_theme_palette(ThemeId id);
void         apply_imgui_theme(ThemeId id, float ui_scale = 1.0f);
bool         configure_multilingual_fonts(float base_size_px = 13.0f);

void draw_dashed_rect(ImDrawList* dl, ImVec2 p_min, ImVec2 p_max, ImU32 col,
                      float dash_len = 4.0f, float gap_len = 3.0f);

void draw_visualizer_canvas(ImDrawList* dl, ImVec2 p_min, ImVec2 p_max,
                            const UiState& state, const ThemePalette& pal,
                            MiniVisMode mode, int num_bars = 28);

void draw_album_art_box(ImDrawList* dl, ImVec2 p_min, ImVec2 p_max,
                        const UiTrack* track, const ThemePalette& pal,
                        double anim_time, bool is_playing,
                        ImTextureID cover_tex = ImTextureID_Invalid);

} // namespace xcm
