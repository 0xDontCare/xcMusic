#pragma once

#include "ui/ui_state.hpp"
#include <imgui.h>

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace xcm {

enum class SpectrogramRampId : int {
    Studio = 0,
    Amber  = 1,
    Retro  = 2,
    Custom = 3
};

struct ThemeMetrics {
    float window_rounding    = 0.0f;
    float child_rounding     = 0.0f;
    float frame_rounding     = 1.0f;
    float popup_rounding     = 2.0f;
    float scrollbar_rounding = 2.0f;
    float grab_rounding      = 1.0f;
    float tab_rounding       = 0.0f;
    float window_border_size = 1.0f;
    float child_border_size  = 1.0f;
    float frame_border_size  = 1.0f;
    float frame_pad_x        = 5.0f;
    float frame_pad_y        = 3.0f;
    float cell_pad_x         = 5.0f;
    float cell_pad_y         = 3.0f;
    float item_spacing_x     = 5.0f;
    float item_spacing_y     = 4.0f;
};

struct ThemeGlassConfig {
    bool  translucent_window       = false;
    bool  compositor_blur          = false;
    bool  kawase_blur              = false;
    bool  allow_tint_presets       = false;
    float tint_r                   = 0.22f;
    float tint_g                   = 0.56f;
    float tint_b                   = 0.84f;
    float glass_opacity            = 0.62f;
    bool  ambient_cover_refraction = true;
};

struct ThemeChromeConfig {
    bool  double_bevel      = false;
    bool  glossy_headers    = false;
    bool  diagonal_streaks  = false;
    bool  text_halo         = false;
    ImU32 bevel_inner_color = IM_COL32(255, 255, 255, 148);
    ImU32 bevel_outer_color = IM_COL32(14,  32,  52,  216);
    ImU32 halo_color        = IM_COL32(6,   18,  32,  136);
};

struct ThemeDefinition {
    std::string       id;
    std::string       name;
    std::string       author      = "xcMusic";
    std::string       description;
    std::string       source_path; // Empty if compiled-in default only
    bool              is_builtin  = false;
    bool              light_content = false;
    SpectrogramRampId spectrogram_ramp = SpectrogramRampId::Studio;

    // Palette colors (IM_COL32 RGBA)
    ImU32 bg_main               = IM_COL32(19,  22,  27,  255);
    ImU32 bg_panel              = IM_COL32(25,  29,  36,  255);
    ImU32 bg_content            = IM_COL32(25,  29,  36,  255);
    ImU32 bg_content_alt        = IM_COL32(30,  35,  43,  255);
    ImU32 bg_recessed           = IM_COL32(13,  15,  19,  255);
    ImU32 bg_vis_canvas         = IM_COL32(13,  15,  19,  255);
    ImU32 bg_header             = IM_COL32(34,  40,  50,  255);
    ImU32 bg_active_tab         = IM_COL32(45,  58,  76,  255);
    ImU32 bg_selection          = IM_COL32(45,  58,  76,  255);
    ImU32 bg_popup              = IM_COL32(29,  34,  43,  255);
    ImU32 border_strong         = IM_COL32(88,  100, 118, 255);
    ImU32 border_subtle         = IM_COL32(52,  60,  72,  255);
    ImU32 border_dashed         = IM_COL32(72,  84,  102, 255);
    ImU32 text_primary          = IM_COL32(232, 238, 245, 255);
    ImU32 text_secondary        = IM_COL32(152, 164, 180, 255);
    ImU32 text_chrome           = IM_COL32(232, 238, 245, 255);
    ImU32 text_chrome_secondary = IM_COL32(152, 164, 180, 255);
    ImU32 text_on_accent        = IM_COL32(10,  12,  16,  255);
    ImU32 accent_primary        = IM_COL32(56,  178, 226, 255);
    ImU32 accent_secondary      = IM_COL32(64,  205, 145, 255);
    ImU32 vis_bar_low           = IM_COL32(48,  175, 225, 255);
    ImU32 vis_bar_high          = IM_COL32(80,  230, 165, 255);
    ImU32 vis_peak              = IM_COL32(255, 195, 75,  255);

    std::array<ImU32, 5> spec_stops = {
        IM_COL32(10,  14,  24,  255),
        IM_COL32(24,  48,  112, 255),
        IM_COL32(28,  172, 214, 255),
        IM_COL32(98,  232, 152, 255),
        IM_COL32(255, 220, 110, 255)
    };

    ThemeMetrics      metrics{};
    ThemeGlassConfig  glass{};
    ThemeChromeConfig chrome{};
};

/**
 * External INI-Based Custom Theme Engine & Registry (Phase 12).
 *
 * Loads built-in defaults first, overlays bundled `.theme` files from `themes/`,
 * and dynamically loads user custom `.theme` files from `~/.config/xcMusic/themes/`.
 */
class ThemeRegistry {
public:
    static ThemeRegistry& instance();

    void ensure_loaded();
    void reload(const std::string& extra_dir = "");

    const std::vector<ThemeDefinition>& themes() const noexcept { return themes_; }

    const ThemeDefinition& resolve(const std::string& theme_key, ThemeId fallback_enum) const noexcept;
    const ThemeDefinition* find_by_id(const std::string& id) const noexcept;
    const ThemeDefinition& find_by_legacy_enum(ThemeId id) const noexcept;

    static const char* legacy_enum_to_key(ThemeId id) noexcept;
    static ThemeId     key_to_legacy_enum(const std::string& id) noexcept;

    static std::string user_themes_dir();
    static bool        ensure_user_themes_dir();
    static std::string bundled_themes_dir();

    static bool parse_hex_color(const std::string& hex_str, ImU32& out_col) noexcept;
    static bool parse_theme_ini(const std::string& ini_text,
                                ThemeDefinition& io_def,
                                std::string* out_error = nullptr);
    static bool load_theme_file(const std::string& filepath,
                                ThemeDefinition& out_def,
                                std::string* out_error = nullptr);

    static ThemeDefinition make_builtin_default(ThemeId id);

private:
    ThemeRegistry() = default;
    void scan_directory(const std::string& dir_path, bool mark_builtin);

    bool                         loaded_ = false;
    std::vector<ThemeDefinition> themes_;
};

} // namespace xcm
