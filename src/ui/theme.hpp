#pragma once

#include "ui/theme_loader.hpp"
#include "ui/ui_state.hpp"
#include <array>
#include <imgui.h>
#include <string>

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

    // Extended Explorer-style Content / Chrome / Glass / Spectrogram fields (Phase 12)
    ImU32 bg_content               = IM_COL32(25,  29,  36,  255);
    ImU32 bg_content_alt           = IM_COL32(30,  35,  43,  255);
    ImU32 bg_vis_canvas            = IM_COL32(13,  15,  19,  255);
    ImU32 bg_selection             = IM_COL32(45,  58,  76,  255);
    ImU32 bg_popup                 = IM_COL32(29,  34,  43,  255);
    ImU32 text_chrome              = IM_COL32(232, 238, 245, 255);
    ImU32 text_chrome_secondary    = IM_COL32(152, 164, 180, 255);
    ImU32 text_on_accent           = IM_COL32(10,  12,  16,  255);
    ImU32 bevel_inner_color        = IM_COL32(255, 255, 255, 148);
    ImU32 bevel_outer_color        = IM_COL32(14,  32,  52,  216);
    ImU32 halo_color               = IM_COL32(6,   18,  32,  136);

    bool  light_content            = false;
    bool  translucent_window       = false;
    bool  compositor_blur          = false;
    bool  kawase_blur              = false;
    bool  allow_tint_presets       = false;
    bool  ambient_cover_refraction = false;
    bool  double_bevel             = false;
    bool  glossy_headers           = false;
    bool  diagonal_streaks         = false;
    bool  text_halo                = false;

    float tint_r                   = 0.22f;
    float tint_g                   = 0.56f;
    float tint_b                   = 0.84f;
    float glass_opacity            = 0.62f;
    float window_rounding          = 0.0f;

    SpectrogramRampId    spectrogram_ramp = SpectrogramRampId::Studio;
    std::array<ImU32, 5> spec_stops = {
        IM_COL32(10,  14,  24,  255),
        IM_COL32(24,  48,  112, 255),
        IM_COL32(28,  172, 214, 255),
        IM_COL32(98,  232, 152, 255),
        IM_COL32(255, 220, 110, 255)
    };
};

ThemePalette resolve_theme_palette(const ThemeDefinition& def,
                                   int aero_tint_preset = 0,
                                   float aero_glass_opacity = 0.62f);

ThemePalette get_theme_palette(const std::string& theme_key,
                               ThemeId fallback_id,
                               int aero_tint_preset = 0,
                               float aero_glass_opacity = 0.62f);

ThemePalette get_theme_palette(ThemeId id,
                               int aero_tint_preset = 0,
                               float aero_glass_opacity = 0.62f);

void         apply_imgui_theme(const ThemeDefinition& def,
                               float ui_scale = 1.0f,
                               int aero_tint_preset = 0,
                               float aero_glass_opacity = 0.62f);

void         apply_imgui_theme(const std::string& theme_key,
                               ThemeId fallback_id,
                               float ui_scale = 1.0f,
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
                           bool diagonal_streaks = false,
                           ImU32 inner_col = IM_COL32(255, 255, 255, 148),
                           ImU32 outer_col = IM_COL32(14, 32, 52, 216));

void draw_aero_halo_text(ImDrawList* dl, ImVec2 pos, ImU32 text_col,
                         const char* text, bool enable_halo,
                         ImU32 halo_col = IM_COL32(6, 18, 32, 136));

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
 * Scrolling Waterfall Spectrogram (supporting built-in and custom 5-stop INI ramps).
 */
ImU32 spectrogram_heatmap_color(float norm_val, const ThemePalette& pal) noexcept;
ImU32 spectrogram_heatmap_color(float norm_val, ThemeId theme_id) noexcept;

void draw_album_art_box(ImDrawList* dl, ImVec2 p_min, ImVec2 p_max,
                        const UiTrack* track, const ThemePalette& pal,
                        double anim_time, bool is_playing,
                        ImTextureID cover_tex = ImTextureID_Invalid,
                        int tex_width = 0,
                        int tex_height = 0);

} // namespace xcm
