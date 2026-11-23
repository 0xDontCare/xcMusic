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

ThemePalette get_theme_palette(ThemeId id,
                               int aero_tint_preset = 0,
                               float aero_glass_opacity = 0.62f);

void         apply_imgui_theme(ThemeId id,
                               float ui_scale = 1.0f,
                               int aero_tint_preset = 0,
                               float aero_glass_opacity = 0.62f);

bool         configure_multilingual_fonts(float base_size_px = 13.0f);

void draw_dashed_rect(ImDrawList* dl, ImVec2 p_min, ImVec2 p_max, ImU32 col,
                      float dash_len = 4.0f, float gap_len = 3.0f);

/**
 * Windows 7 Aero Glass chrome helpers:
 *  - Double-bevel glass rim (1px bright inner highlight + 1px dark outer rim)
 *  - Glossy upper-half reflection split + subtle diagonal specular light streaks
 *  - Soft dark-crystal text halo ensuring legibility over both bright and dark wallpapers
 */
void draw_aero_glass_bevel(ImDrawList* dl, ImVec2 p_min, ImVec2 p_max,
                           float rounding = 3.0f,
                           bool glossy_split = false,
                           bool diagonal_streaks = false);

void draw_aero_halo_text(ImDrawList* dl, ImVec2 pos, ImU32 text_col,
                         const char* text, bool enable_halo);

/**
 * Top Deck compact mini-visualizer (Spectrum or Oscilloscope only; decoupled from studio modes).
 */
void draw_visualizer_canvas(ImDrawList* dl, ImVec2 p_min, ImVec2 p_max,
                            const UiState& state, const ThemePalette& pal,
                            MiniVisMode mode, int num_bars = 28);

/**
 * Full [Visualizations] studio renderer covering all 6 decoupled classical DSP modes:
 * Spectrum, Dual-Trace Stereo Oscilloscope, Circular Beat Visualizer, Stereo Vectorscope
 * (Goniometer), Scrolling Waterfall Spectrogram, and Dual Stereo VU / Peak + Phase Correlation.
 */
void draw_full_visualizer_studio(ImDrawList* dl, ImVec2 p_min, ImVec2 p_max,
                                 const UiState& state, const ThemePalette& pal,
                                 ImTextureID spectrogram_tex = ImTextureID_Invalid);

/**
 * Maps a normalized FFT band amplitude [0..1] to an RGBA heatmap color for the
 * Scrolling Waterfall Spectrogram.
 */
ImU32 spectrogram_heatmap_color(float norm_val, ThemeId theme_id) noexcept;

void draw_album_art_box(ImDrawList* dl, ImVec2 p_min, ImVec2 p_max,
                        const UiTrack* track, const ThemePalette& pal,
                        double anim_time, bool is_playing,
                        ImTextureID cover_tex = ImTextureID_Invalid);

} // namespace xcm
