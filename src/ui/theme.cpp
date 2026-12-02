#include "ui/theme.hpp"
#include "ui/aero_glass.hpp"
#include "core/app_paths.hpp"
#include "platform/platform_fs.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <imgui_freetype.h>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#ifdef _WIN32
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif
#ifndef WINVER
#define WINVER 0x0601
#endif
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shlobj.h>
#else
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#ifdef XCMUSIC_HAS_FONTCONFIG
#include <fontconfig/fontconfig.h>
#endif

namespace xcm {

namespace {

constexpr float kPi = 3.14159265358979323846f;

ImU32 rgba_u8(float r, float g, float b, float a) noexcept {
    auto clamp255 = [](float v) -> int {
        return static_cast<int>(std::round(std::clamp(v, 0.0f, 1.0f) * 255.0f));
    };
    return IM_COL32(clamp255(r), clamp255(g), clamp255(b), clamp255(a));
}

ImU32 lerp_col(ImU32 c0, ImU32 c1, float t) noexcept {
    const float k = std::clamp(t, 0.0f, 1.0f);
    ImVec4 a = ImGui::ColorConvertU32ToFloat4(c0);
    ImVec4 b = ImGui::ColorConvertU32ToFloat4(c1);
    return ImGui::ColorConvertFloat4ToU32(ImVec4(
        a.x + (b.x - a.x) * k,
        a.y + (b.y - a.y) * k,
        a.z + (b.z - a.z) * k,
        a.w + (b.w - a.w) * k));
}

ImU32 scale_alpha(ImU32 col, float factor) noexcept {
    ImVec4 c = ImGui::ColorConvertU32ToFloat4(col);
    c.w = std::clamp(c.w * factor, 0.0f, 1.0f);
    return ImGui::ColorConvertFloat4ToU32(c);
}

float linear_to_db(float lin) noexcept {
    return 20.0f * std::log10(std::max(1e-5f, lin));
}

float db_to_meter_norm(float db) noexcept {
    // Maps [-48 dB .. 0 dB] -> [0.0 .. 1.0]
    return std::clamp((db + 48.0f) / 48.0f, 0.0f, 1.0f);
}

} // namespace

ThemePalette resolve_theme_palette(const ThemeDefinition& def, int aero_tint_preset, float aero_glass_opacity) {
    ThemePalette p{};
    p.bg_main                  = def.bg_main;
    p.bg_panel                 = def.bg_panel;
    p.bg_content               = def.bg_content;
    p.bg_content_alt           = def.bg_content_alt;
    p.bg_recessed              = def.bg_recessed;
    p.bg_vis_canvas            = def.bg_vis_canvas;
    p.bg_header                = def.bg_header;
    p.bg_active_tab            = def.bg_active_tab;
    p.bg_selection             = def.bg_selection;
    p.bg_popup                 = def.bg_popup;
    p.border_strong            = def.border_strong;
    p.border_subtle            = def.border_subtle;
    p.border_dashed            = def.border_dashed;
    p.text_primary             = def.text_primary;
    p.text_secondary           = def.text_secondary;
    p.text_chrome              = def.text_chrome;
    p.text_chrome_secondary    = def.text_chrome_secondary;
    p.text_on_accent           = def.text_on_accent;
    p.accent_primary           = def.accent_primary;
    p.accent_secondary         = def.accent_secondary;
    p.vis_bar_low              = def.vis_bar_low;
    p.vis_bar_high             = def.vis_bar_high;
    p.vis_peak                 = def.vis_peak;
    p.bevel_inner_color        = def.chrome.bevel_inner_color;
    p.bevel_outer_color        = def.chrome.bevel_outer_color;
    p.halo_color               = def.chrome.halo_color;
    p.light_content            = def.light_content;
    p.translucent_window       = def.glass.translucent_window;
    p.compositor_blur          = def.glass.compositor_blur;
    p.kawase_blur              = def.glass.kawase_blur;
    p.allow_tint_presets       = def.glass.allow_tint_presets;
    p.ambient_cover_refraction = def.glass.ambient_cover_refraction;
    p.double_bevel             = def.chrome.double_bevel;
    p.glossy_headers           = def.chrome.glossy_headers;
    p.diagonal_streaks         = def.chrome.diagonal_streaks;
    p.text_halo                = def.chrome.text_halo;
    p.tint_r                   = def.glass.tint_r;
    p.tint_g                   = def.glass.tint_g;
    p.tint_b                   = def.glass.tint_b;
    p.glass_opacity            = def.glass.glass_opacity;
    p.window_rounding          = def.metrics.window_rounding;
    p.spectrogram_ramp         = def.spectrogram_ramp;
    p.spec_stops               = def.spec_stops;

    // When a glass theme supports live tint presets & glass opacity (e.g. windows7_aero.theme),
    // dynamically tint strictly the Aero glass chrome (outer frame, titlebar, Top Deck shell,
    // tab strips) while preserving crisp mostly-opaque Light Explorer content panes.
    if (def.glass.translucent_window && def.glass.allow_tint_presets) {
        const AeroTintColor tint = get_aero_tint_preset(aero_tint_preset);
        const float op = std::clamp(aero_glass_opacity, 0.25f, 0.90f);
        p.tint_r        = tint.r;
        p.tint_g        = tint.g;
        p.tint_b        = tint.b;
        p.glass_opacity = op;

        const float a_main   = std::clamp(op * 0.22f, 0.06f, 0.28f);
        const float a_panel  = std::clamp(op * 0.18f, 0.05f, 0.22f);
        const float a_header = std::clamp(op * 0.44f + 0.14f, 0.24f, 0.58f);
        const float a_active = std::clamp(op * 0.56f + 0.24f, 0.40f, 0.78f);

        p.bg_main       = rgba_u8(tint.r * 0.28f + 0.04f, tint.g * 0.34f + 0.06f, tint.b * 0.42f + 0.10f, a_main);
        p.bg_panel      = rgba_u8(tint.r * 0.22f + 0.05f, tint.g * 0.28f + 0.08f, tint.b * 0.36f + 0.12f, a_panel);
        p.bg_header     = rgba_u8(tint.r * 0.36f + 0.10f, tint.g * 0.44f + 0.14f, tint.b * 0.54f + 0.20f, a_header);
        p.bg_active_tab = rgba_u8(tint.r * 0.48f + 0.16f, tint.g * 0.62f + 0.22f, tint.b * 0.76f + 0.24f, a_active);
    }

    return p;
}

ThemePalette get_theme_palette(const std::string& theme_key,
                               ThemeId fallback_id,
                               int aero_tint_preset,
                               float aero_glass_opacity) {
    auto& reg = ThemeRegistry::instance();
    reg.ensure_loaded();
    const ThemeDefinition& def = reg.resolve(theme_key, fallback_id);
    return resolve_theme_palette(def, aero_tint_preset, aero_glass_opacity);
}

ThemePalette get_theme_palette(ThemeId id, int aero_tint_preset, float aero_glass_opacity) {
    return get_theme_palette(ThemeRegistry::legacy_enum_to_key(id), id, aero_tint_preset, aero_glass_opacity);
}

void apply_imgui_theme(const ThemeDefinition& def,
                       float ui_scale,
                       int aero_tint_preset,
                       float aero_glass_opacity) {
    ThemePalette pal = resolve_theme_palette(def, aero_tint_preset, aero_glass_opacity);
    ImGuiStyle& style = ImGui::GetStyle();
    const float s = std::clamp(ui_scale, 0.75f, 3.0f);
    const auto& m = def.metrics;

    style.FontScaleMain     = s;
    style.WindowPadding     = ImVec2(0.0f, 0.0f);
    style.FramePadding      = ImVec2(std::round(m.frame_pad_x * s), std::round(m.frame_pad_y * s));
    style.CellPadding       = ImVec2(std::round(m.cell_pad_x * s),  std::round(m.cell_pad_y * s));
    style.ItemSpacing       = ImVec2(std::round(m.item_spacing_x * s), std::round(m.item_spacing_y * s));
    style.ItemInnerSpacing  = ImVec2(std::round(4.0f * s), std::round(4.0f * s));
    style.WindowRounding    = std::round(m.window_rounding * s);
    style.ChildRounding     = std::round(m.child_rounding * s);
    style.FrameRounding     = std::round(m.frame_rounding * s);
    style.PopupRounding     = std::round(m.popup_rounding * s);
    style.ScrollbarRounding = std::round(m.scrollbar_rounding * s);
    style.GrabRounding      = std::round(m.grab_rounding * s);
    style.TabRounding       = std::round(m.tab_rounding * s);
    style.WindowBorderSize  = m.window_border_size;
    style.ChildBorderSize   = m.child_border_size;
    style.FrameBorderSize   = m.frame_border_size;
    style.ScrollbarSize     = std::round(11.0f * s);
    style.GrabMinSize       = std::round(10.0f * s);

    auto to_vec4 = [](ImU32 c) -> ImVec4 {
        return ImGui::ColorConvertU32ToFloat4(c);
    };

    const bool explorer_light_glass = (pal.translucent_window && pal.light_content);
    ImVec4* colors = style.Colors;
    colors[ImGuiCol_WindowBg]             = pal.translucent_window ? ImVec4(0.0f, 0.0f, 0.0f, 0.0f) : to_vec4(pal.bg_main);
    colors[ImGuiCol_ChildBg]              = to_vec4(pal.bg_content);
    colors[ImGuiCol_PopupBg]              = to_vec4(pal.bg_popup);
    colors[ImGuiCol_Border]               = to_vec4(pal.border_subtle);
    colors[ImGuiCol_Text]                 = to_vec4(pal.text_primary);
    colors[ImGuiCol_TextDisabled]         = to_vec4(pal.text_secondary);
    colors[ImGuiCol_FrameBg]              = to_vec4(pal.bg_recessed);
    colors[ImGuiCol_FrameBgHovered]       = to_vec4(pal.bg_selection);
    colors[ImGuiCol_FrameBgActive]        = to_vec4(pal.bg_selection);
    colors[ImGuiCol_TitleBg]              = explorer_light_glass
                                                ? ImVec4(0.84f, 0.91f, 0.98f, 0.98f)
                                                : to_vec4(pal.bg_header);
    colors[ImGuiCol_TitleBgActive]        = explorer_light_glass
                                                ? ImVec4(0.74f, 0.87f, 0.98f, 1.00f)
                                                : to_vec4(pal.bg_header);
    colors[ImGuiCol_MenuBarBg]            = to_vec4(pal.bg_header);
    colors[ImGuiCol_Tab]                  = explorer_light_glass
                                                ? ImVec4(0.85f, 0.91f, 0.97f, 0.95f)
                                                : to_vec4(pal.bg_header);
    colors[ImGuiCol_TabHovered]           = explorer_light_glass
                                                ? ImVec4(0.74f, 0.88f, 0.99f, 1.00f)
                                                : to_vec4(pal.bg_active_tab);
    colors[ImGuiCol_TabSelected]          = explorer_light_glass
                                                ? ImVec4(0.96f, 0.99f, 1.00f, 1.00f)
                                                : to_vec4(pal.bg_active_tab);
    colors[ImGuiCol_TabDimmed]            = to_vec4(pal.bg_recessed);
    colors[ImGuiCol_TabDimmedSelected]    = to_vec4(pal.bg_active_tab);
    colors[ImGuiCol_Button]               = explorer_light_glass
                                                ? ImVec4(0.86f, 0.92f, 0.98f, 0.92f)
                                                : to_vec4(pal.bg_header);
    colors[ImGuiCol_ButtonHovered]        = explorer_light_glass
                                                ? ImVec4(0.75f, 0.89f, 0.99f, 0.98f)
                                                : to_vec4(pal.bg_active_tab);
    colors[ImGuiCol_ButtonActive]         = to_vec4(pal.accent_primary);
    colors[ImGuiCol_Header]               = to_vec4(pal.bg_selection);
    colors[ImGuiCol_HeaderHovered]        = explorer_light_glass
                                                ? ImVec4(0.82f, 0.93f, 1.00f, 0.95f)
                                                : to_vec4(pal.bg_selection);
    colors[ImGuiCol_HeaderActive]         = to_vec4(pal.accent_primary);
    colors[ImGuiCol_SliderGrab]           = to_vec4(pal.accent_primary);
    colors[ImGuiCol_SliderGrabActive]     = to_vec4(pal.accent_secondary);
    colors[ImGuiCol_CheckMark]            = to_vec4(pal.accent_primary);
    colors[ImGuiCol_Separator]            = to_vec4(pal.border_subtle);
    colors[ImGuiCol_TableHeaderBg]        = explorer_light_glass
                                                ? ImVec4(0.90f, 0.95f, 0.99f, 0.98f)
                                                : to_vec4(pal.bg_header);
    colors[ImGuiCol_TableBorderStrong]    = to_vec4(pal.border_subtle);
    colors[ImGuiCol_TableBorderLight]     = scale_alpha(pal.border_subtle, 0.65f) ? to_vec4(scale_alpha(pal.border_subtle, 0.65f)) : to_vec4(pal.border_subtle);
    colors[ImGuiCol_TableRowBg]           = ImVec4(0, 0, 0, 0);
    colors[ImGuiCol_TableRowBgAlt]        = pal.light_content
                                                ? to_vec4(pal.bg_content_alt)
                                                : ImVec4(1.0f, 1.0f, 1.0f, 0.025f);
    colors[ImGuiCol_ScrollbarBg]          = explorer_light_glass
                                                ? ImVec4(0.92f, 0.95f, 0.98f, 0.90f)
                                                : to_vec4(pal.bg_recessed);
    colors[ImGuiCol_ScrollbarGrab]        = explorer_light_glass
                                                ? ImVec4(0.68f, 0.78f, 0.88f, 0.90f)
                                                : to_vec4(pal.border_strong);
    colors[ImGuiCol_ScrollbarGrabHovered] = to_vec4(pal.accent_primary);
    colors[ImGuiCol_ScrollbarGrabActive]  = to_vec4(pal.accent_secondary);
}

void apply_imgui_theme(const std::string& theme_key,
                       ThemeId fallback_id,
                       float ui_scale,
                       int aero_tint_preset,
                       float aero_glass_opacity) {
    auto& reg = ThemeRegistry::instance();
    reg.ensure_loaded();
    const ThemeDefinition& def = reg.resolve(theme_key, fallback_id);
    apply_imgui_theme(def, ui_scale, aero_tint_preset, aero_glass_opacity);
}

void apply_imgui_theme(ThemeId id, float ui_scale, int aero_tint_preset, float aero_glass_opacity) {
    apply_imgui_theme(ThemeRegistry::legacy_enum_to_key(id), id, ui_scale, aero_tint_preset, aero_glass_opacity);
}

namespace {

struct DiscoveredFontEntry {
    std::string path;
    int         font_index = 0;
};

bool is_supported_font_file(const std::filesystem::path& p) {
    std::error_code ec;
    if (!std::filesystem::exists(p, ec) || !std::filesystem::is_regular_file(p, ec)) {
        return false;
    }
    std::string ext = fs_to_utf8(p.extension());
    std::transform(ext.begin(), ext.end(), ext.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return (ext == ".ttf" || ext == ".otf" || ext == ".ttc");
}

std::string font_dedup_key(const std::string& path, int index) {
    std::error_code ec;
    auto canon = std::filesystem::weakly_canonical(fs_from_utf8(path), ec);
    const std::string base = ec ? path : fs_to_utf8(canon);
    return base + "#" + std::to_string(std::max(0, index));
}

#ifdef XCMUSIC_HAS_FONTCONFIG
bool fc_query_font(FcConfig* cfg,
                   const char* family,
                   uint32_t required_cp,
                   bool prefer_mono,
                   DiscoveredFontEntry& out) {
    if (!cfg) return false;
    FcPattern* pat = FcPatternCreate();
    if (!pat) return false;

    if (family && family[0] != '\0') {
        FcPatternAddString(pat, FC_FAMILY, reinterpret_cast<const FcChar8*>(family));
    }
    if (prefer_mono) {
        FcPatternAddInteger(pat, FC_SPACING, FC_MONO);
    }
    FcPatternAddInteger(pat, FC_WEIGHT, FC_WEIGHT_REGULAR);
    FcPatternAddInteger(pat, FC_SLANT, FC_SLANT_ROMAN);
    FcPatternAddBool(pat, FC_SCALABLE, FcTrue);
    FcPatternAddBool(pat, FC_COLOR, FcFalse);

    if (required_cp != 0) {
        FcCharSet* cs = FcCharSetCreate();
        if (cs) {
            FcCharSetAddChar(cs, static_cast<FcChar32>(required_cp));
            FcPatternAddCharSet(pat, FC_CHARSET, cs);
            FcCharSetDestroy(cs);
        }
    }

    FcConfigSubstitute(cfg, pat, FcMatchPattern);
    FcDefaultSubstitute(pat);

    FcResult res = FcResultNoMatch;
    FcPattern* match = FcFontMatch(cfg, pat, &res);
    bool ok = false;

    if (match && res == FcResultMatch) {
        FcBool scalable = FcFalse;
        FcBool is_color = FcFalse;
        FcPatternGetBool(match, FC_SCALABLE, 0, &scalable);
        FcPatternGetBool(match, FC_COLOR, 0, &is_color);

        bool cp_ok = true;
        if (required_cp != 0) {
            FcCharSet* match_cs = nullptr;
            if (FcPatternGetCharSet(match, FC_CHARSET, 0, &match_cs) == FcResultMatch && match_cs) {
                cp_ok = (FcCharSetHasChar(match_cs, static_cast<FcChar32>(required_cp)) == FcTrue);
            } else {
                cp_ok = false;
            }
        }

        FcChar8* file_str = nullptr;
        int face_idx = 0;
        FcPatternGetInteger(match, FC_INDEX, 0, &face_idx);

        if (scalable == FcTrue && is_color == FcFalse && cp_ok &&
            FcPatternGetString(match, FC_FILE, 0, &file_str) == FcResultMatch && file_str) {
            std::filesystem::path fpath(reinterpret_cast<const char*>(file_str));
            if (is_supported_font_file(fpath)) {
                out.path       = fpath.string();
                out.font_index = std::max(0, face_idx);
                ok = true;
            }
        }
        FcPatternDestroy(match);
    }

    FcPatternDestroy(pat);
    return ok;
}
#endif

struct DiscoveredFontPlan {
    bool                             has_primary = false;
    DiscoveredFontEntry              primary{};
    std::vector<DiscoveredFontEntry> fallbacks;
};

const DiscoveredFontPlan& get_discovered_font_plan() {
    static const DiscoveredFontPlan kPlan = []() {
        DiscoveredFontPlan plan{};
        std::unordered_set<std::string> seen_keys;

        auto try_set_primary = [&](const std::string& p, int idx = 0) -> bool {
            if (plan.has_primary || !is_supported_font_file(fs_from_utf8(p))) return false;
            plan.has_primary        = true;
            plan.primary.path       = p;
            plan.primary.font_index = std::max(0, idx);
            seen_keys.insert(font_dedup_key(p, plan.primary.font_index));
            return true;
        };

        auto try_add_fallback = [&](const std::string& p, int idx = 0) {
            if (!is_supported_font_file(fs_from_utf8(p))) return;
            const std::string key = font_dedup_key(p, idx);
            if (!seen_keys.insert(key).second) return;
            plan.fallbacks.push_back(DiscoveredFontEntry{p, std::max(0, idx)});
        };

        // 1. Check bundled assets/fonts/ in CWD and executable directory first
        const std::filesystem::path exe_dir = fs_from_utf8(executable_directory());
        const std::filesystem::path bundled_primaries[] = {
            fs_from_utf8("assets/fonts/primary.ttf"),
            fs_from_utf8("assets/fonts/primary.otf"),
            exe_dir / "assets/fonts/primary.ttf",
            exe_dir / "assets/fonts/primary.otf"
        };
        for (const auto& bp : bundled_primaries) {
            if (try_set_primary(fs_to_utf8(bp), 0)) break;
        }

        const std::filesystem::path bundled_fallbacks[] = {
            fs_from_utf8("assets/fonts/fallback.ttf"),
            fs_from_utf8("assets/fonts/fallback.ttc"),
            exe_dir / "assets/fonts/fallback.ttf",
            exe_dir / "assets/fonts/fallback.ttc"
        };
        for (const auto& bf : bundled_fallbacks) {
            try_add_fallback(fs_to_utf8(bf), 0);
        }

#ifdef _WIN32
        // 2a. Windows 7+ native system font discovery (%WINDIR%\Fonts)
        std::filesystem::path win_fonts;
        PWSTR known_fonts = nullptr;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Fonts, 0, nullptr, &known_fonts)) && known_fonts) {
            win_fonts = std::filesystem::path(known_fonts);
            CoTaskMemFree(known_fonts);
        } else if (const wchar_t* windir = _wgetenv(L"WINDIR"); windir && windir[0] != L'\0') {
            win_fonts = std::filesystem::path(windir) / L"Fonts";
        } else {
            win_fonts = std::filesystem::path(L"C:\\Windows\\Fonts");
        }

        if (!plan.has_primary) {
            static const char* kWinPrimaryMono[] = {
                "consola.ttf", // Consolas (Latin, Latin-Ext, Cyrillic, Greek)
                "lucon.ttf",   // Lucida Console
                "cour.ttf"     // Courier New
            };
            for (const char* fn : kWinPrimaryMono) {
                if (try_set_primary(fs_to_utf8(win_fonts / fn), 0)) break;
            }
        }

        struct WinFallbackGroup {
            const char* candidates[3];
            int         face_index;
        };
        // Pick strictly the FIRST available font per script group so redundant multi-megabyte
        // CJK collections (e.g. meiryo.ttc + msgothic.ttc, msyh.ttf + simsun.ttc, malgun.ttf + gulim.ttc)
        // are never opened simultaneously.
        static const WinFallbackGroup kWinScriptGroups[] = {
            {{"segoeui.ttf",  "arial.ttf",    nullptr}, 0}, // Latin-Ext, Cyrillic, Greek, Arabic, Hebrew
            {{"seguisym.ttf", nullptr,        nullptr}, 0}, // Musical / UI symbols
            {{"meiryo.ttc",   "msgothic.ttc", nullptr}, 0}, // Japanese (Katakana, Hiragana, Kanji)
            {{"msyh.ttc",     "msyh.ttf",     "simsun.ttc"}, 0}, // Chinese / CJK Unified Ideographs
            {{"malgun.ttf",   "gulim.ttc",    nullptr}, 0}, // Korean Hangul
            {{"tahoma.ttf",   nullptr,        nullptr}, 0}, // Thai / RTL fallback
            {{"mangal.ttf",   nullptr,        nullptr}, 0}  // Devanagari
        };
        for (const auto& grp : kWinScriptGroups) {
            for (const char* fn : grp.candidates) {
                if (!fn) break;
                const std::filesystem::path cand = win_fonts / fn;
                if (is_supported_font_file(cand)) {
                    try_add_fallback(fs_to_utf8(cand), grp.face_index);
                    break;
                }
            }
        }
#endif

#ifdef XCMUSIC_HAS_FONTCONFIG
        // 2. Distro-agnostic system font discovery via Fontconfig
        if (FcConfig* fc_cfg = FcInitLoadConfigAndFonts()) {
            if (!plan.has_primary) {
                static const char* kPreferredMonoFamilies[] = {
                    "JetBrains Mono",
                    "Adwaita Mono",
                    "Source Code Pro",
                    "Fira Code",
                    "Liberation Mono",
                    "Noto Sans Mono",
                    "DejaVu Sans Mono",
                    "Ubuntu Mono",
                    "monospace"
                };
                for (const char* fam : kPreferredMonoFamilies) {
                    DiscoveredFontEntry e{};
                    if (fc_query_font(fc_cfg, fam, 0x0041u /* 'A' */, true, e)) {
                        if (try_set_primary(e.path, e.font_index)) break;
                    }
                }
            }

            // Targeted Unicode script queries (Latin-Ext, Cyrillic, Greek, Japanese, CJK, Korean, RTL, Indic, Symbols)
            static const uint32_t kScriptProbes[] = {
                0x010Cu, // Latin Extended-A: Č
                0x0111u, // Latin Extended-A: đ
                0x041Au, // Cyrillic: К
                0x03A9u, // Greek: Ω
                0x30DFu, // Katakana: ミ
                0x3042u, // Hiragana: あ
                0x591Cu, // CJK Unified Ideograph: 夜
                0xAC00u, // Hangul Syllable: 가
                0x05D0u, // Hebrew: א
                0x0627u, // Arabic: ا
                0x0E01u, // Thai: ก
                0x0915u, // Devanagari: क
                0x0531u, // Armenian: Ա
                0x10D0u, // Georgian: ა
                0x266Bu  // Symbols: ♫
            };
            for (uint32_t cp : kScriptProbes) {
                DiscoveredFontEntry e{};
                if (fc_query_font(fc_cfg, nullptr, cp, false, e)) {
                    try_add_fallback(e.path, e.font_index);
                }
            }

            FcConfigDestroy(fc_cfg);
        }
#endif

        // 3. Multi-distro static safety-net fallback paths (Fedora, Debian/Ubuntu, Arch, openSUSE)
        if (!plan.has_primary) {
            static const char* kStaticPrimaryPaths[] = {
                "/usr/share/fonts/jetbrains-mono-fonts/JetBrainsMono-Regular.otf",
                "/usr/share/fonts/truetype/jetbrains-mono/JetBrainsMono-Regular.ttf",
                "/usr/share/fonts/TTF/JetBrainsMono-Regular.ttf",
                "/usr/share/fonts/adwaita-mono-fonts/AdwaitaMono-Regular.ttf",
                "/usr/share/fonts/adobe-source-code-pro-fonts/SourceCodePro-Regular.otf",
                "/usr/share/fonts/fira-code/FiraCode-Regular.ttf",
                "/usr/share/fonts/liberation-mono-fonts/LiberationMono-Regular.ttf",
                "/usr/share/fonts/truetype/liberation/LiberationMono-Regular.ttf",
                "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf",
                "/usr/share/fonts/TTF/DejaVuSansMono.ttf",
                "/usr/share/fonts/google-noto-vf/NotoSansMono[wght].ttf",
                "/usr/share/fonts/noto/NotoSansMono-Regular.ttf"
            };
            for (const char* p : kStaticPrimaryPaths) {
                if (try_set_primary(p, 0)) break;
            }
        }

        static const char* kStaticFallbackPaths[] = {
            "/usr/share/fonts/dejavu-sans-fonts/DejaVuSans.ttf",
            "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
            "/usr/share/fonts/TTF/DejaVuSans.ttf",
            "/usr/share/fonts/google-noto-sans-cjk-fonts/NotoSansCJK-Regular.ttc",
            "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc",
            "/usr/share/fonts/noto-cjk/NotoSansCJK-Regular.ttc",
            "/usr/share/fonts/google-droid-sans-fonts/DroidSansFallbackFull.ttf",
            "/usr/share/fonts/truetype/droid/DroidSansFallbackFull.ttf",
            "/usr/share/fonts/google-noto-emoji-fonts/NotoEmoji-Regular.ttf"
        };
        for (const char* p : kStaticFallbackPaths) {
            try_add_fallback(p, 0);
        }

        return plan;
    }();
    return kPlan;
}

struct MappedFontView {
    const void* data = nullptr;
    size_t      size = 0;
};

// Maps system TTF/OTF/TTC files into read-only OS file-backed virtual memory instead of
// malloc-copying 40-80 MB of CJK font collections into private heap (FontDataOwnedByAtlas=false).
class MappedFontCache {
public:
    static MappedFontCache& instance() {
        static MappedFontCache cache;
        return cache;
    }

    MappedFontView get_or_map(const std::string& utf8_path) {
        std::lock_guard<std::mutex> lock(mtx_);
        auto it = views_.find(utf8_path);
        if (it != views_.end()) {
            return it->second;
        }

        MappedFontView out{};
#ifdef _WIN32
        const std::wstring wpath = utf8_to_wide(utf8_path);
        if (!wpath.empty()) {
            HANDLE hf = CreateFileW(wpath.c_str(), GENERIC_READ,
                                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                    nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (hf != INVALID_HANDLE_VALUE) {
                LARGE_INTEGER fsz{};
                if (GetFileSizeEx(hf, &fsz) && fsz.QuadPart > 64 && fsz.QuadPart < 256LL * 1024 * 1024) {
                    HANDLE hm = CreateFileMappingW(hf, nullptr, PAGE_READONLY, 0, 0, nullptr);
                    if (hm) {
                        const void* ptr = MapViewOfFile(hm, FILE_MAP_READ, 0, 0, 0);
                        if (ptr) {
                            out.data = ptr;
                            out.size = static_cast<size_t>(fsz.QuadPart);
                        }
                        CloseHandle(hm);
                    }
                }
                CloseHandle(hf);
            }
        }
#else
        int fd = ::open(utf8_path.c_str(), O_RDONLY | O_CLOEXEC);
        if (fd >= 0) {
            struct stat st{};
            if (::fstat(fd, &st) == 0 && st.st_size > 64 && st.st_size < 256LL * 1024 * 1024) {
                void* ptr = ::mmap(nullptr, static_cast<size_t>(st.st_size), PROT_READ, MAP_PRIVATE, fd, 0);
                if (ptr != MAP_FAILED && ptr != nullptr) {
                    out.data = ptr;
                    out.size = static_cast<size_t>(st.st_size);
                }
            }
            ::close(fd);
        }
#endif
        if (out.data && out.size > 0) {
            views_[utf8_path] = out;
        }
        return out;
    }

    ~MappedFontCache() {
        for (const auto& kv : views_) {
            if (!kv.second.data) continue;
#ifdef _WIN32
            UnmapViewOfFile(kv.second.data);
#else
            ::munmap(const_cast<void*>(kv.second.data), kv.second.size);
#endif
        }
    }

private:
    std::mutex                                      mtx_;
    std::unordered_map<std::string, MappedFontView> views_;
};

ImFont* add_mapped_or_file_font(ImFontAtlas* atlas,
                                const std::string& utf8_path,
                                float size_px,
                                ImFontConfig& cfg) {
    MappedFontView mv = MappedFontCache::instance().get_or_map(utf8_path);
    if (mv.data && mv.size > 0 && mv.size <= static_cast<size_t>(INT32_MAX)) {
        cfg.FontDataOwnedByAtlas = false;
        return atlas->AddFontFromMemoryTTF(const_cast<void*>(mv.data),
                                           static_cast<int>(mv.size),
                                           size_px,
                                           &cfg);
    }
    return atlas->AddFontFromFileTTF(utf8_path.c_str(), size_px, &cfg);
}

} // namespace

bool configure_multilingual_fonts(float base_size_px) {
    ImGuiIO& io = ImGui::GetIO();
    io.Fonts->Clear();

    const DiscoveredFontPlan& plan = get_discovered_font_plan();
    ImFont* base_font = nullptr;

    if (plan.has_primary) {
        ImFontConfig cfg;
        cfg.FontNo      = static_cast<ImU32>(plan.primary.font_index);
        cfg.OversampleH = 2;
        cfg.OversampleV = 1;
        base_font = add_mapped_or_file_font(io.Fonts, plan.primary.path, base_size_px, cfg);
    }

    if (!base_font) {
        base_font = io.Fonts->AddFontDefault();
    }

    for (const auto& fb : plan.fallbacks) {
        ImFontConfig merge_cfg;
        merge_cfg.MergeMode   = true;
        merge_cfg.FontNo      = static_cast<ImU32>(fb.font_index);
        merge_cfg.OversampleH = 1;
        merge_cfg.OversampleV = 1;
        add_mapped_or_file_font(io.Fonts, fb.path, base_size_px, merge_cfg);
    }

    return base_font != nullptr;
}

static void draw_dashed_line(ImDrawList* dl, ImVec2 a, ImVec2 b, ImU32 col, float dash_len, float gap_len) {
    float dx = b.x - a.x;
    float dy = b.y - a.y;
    float len = std::sqrt(dx * dx + dy * dy);
    if (len < 1.0f) return;
    float ux = dx / len;
    float uy = dy / len;
    float pos = 0.0f;
    while (pos < len) {
        float seg_end = std::min(pos + dash_len, len);
        ImVec2 p0(a.x + ux * pos, a.y + uy * pos);
        ImVec2 p1(a.x + ux * seg_end, a.y + uy * seg_end);
        dl->AddLine(p0, p1, col, 1.0f);
        pos += dash_len + gap_len;
    }
}

void draw_dashed_rect(ImDrawList* dl, ImVec2 p_min, ImVec2 p_max, ImU32 col, float dash_len, float gap_len) {
    draw_dashed_line(dl, ImVec2(p_min.x, p_min.y), ImVec2(p_max.x, p_min.y), col, dash_len, gap_len);
    draw_dashed_line(dl, ImVec2(p_max.x, p_min.y), ImVec2(p_max.x, p_max.y), col, dash_len, gap_len);
    draw_dashed_line(dl, ImVec2(p_max.x, p_max.y), ImVec2(p_min.x, p_max.y), col, dash_len, gap_len);
    draw_dashed_line(dl, ImVec2(p_min.x, p_max.y), ImVec2(p_min.x, p_min.y), col, dash_len, gap_len);
}

void draw_aero_glass_bevel(ImDrawList* dl, ImVec2 p_min, ImVec2 p_max,
                           float rounding, bool glossy_split, bool diagonal_streaks,
                           ImU32 inner_col, ImU32 outer_col) {
    const float w = p_max.x - p_min.x;
    const float h = p_max.y - p_min.y;
    if (w < 4.0f || h < 4.0f) return;

    dl->PushClipRect(p_min, p_max, true);

    // Classic Vista/Win7 upper-half glossy highlight split
    if (glossy_split) {
        const float mid_y = p_min.y + h * 0.48f;
        dl->AddRectFilledMultiColor(
            ImVec2(p_min.x + 1.0f, p_min.y + 1.0f),
            ImVec2(p_max.x - 1.0f, mid_y),
            IM_COL32(255, 255, 255, 68),
            IM_COL32(255, 255, 255, 68),
            IM_COL32(230, 246, 255, 16),
            IM_COL32(230, 246, 255, 16));
        dl->AddLine(ImVec2(p_min.x + 1.0f, mid_y), ImVec2(p_max.x - 1.0f, mid_y),
                    IM_COL32(255, 255, 255, 24), 1.0f);
    }

    // Subtle diagonal Aero window-pane specular light streaks
    if (diagonal_streaks && w > 24.0f && h > 16.0f) {
        auto add_streak = [&](float x_rel, float width_px, int alpha_val) {
            const float x0 = p_min.x + w * x_rel;
            const float slant = h * 0.65f;
            ImVec2 q[4] = {
                ImVec2(x0,                     p_min.y),
                ImVec2(x0 + width_px,          p_min.y),
                ImVec2(x0 + width_px - slant,  p_max.y),
                ImVec2(x0 - slant,             p_max.y)
            };
            dl->AddConvexPolyFilled(q, 4, IM_COL32(235, 248, 255, alpha_val));
        };
        add_streak(0.24f, std::clamp(w * 0.08f, 14.0f, 54.0f), 16);
        add_streak(0.35f, std::clamp(w * 0.03f,  6.0f, 22.0f), 12);
        add_streak(0.76f, std::clamp(w * 0.07f, 12.0f, 44.0f), 13);
    }

    dl->PopClipRect();

    // Authentic Aero Double-Bevel Glass Rim: 1px bright inner highlight + 1px dark outer rim
    dl->AddRect(ImVec2(p_min.x + 1.0f, p_min.y + 1.0f),
                ImVec2(p_max.x - 1.0f, p_max.y - 1.0f),
                inner_col, std::max(0.0f, rounding - 1.0f), 0, 1.0f);
    dl->AddRect(p_min, p_max, outer_col, rounding, 0, 1.0f);
}

void draw_aero_halo_text(ImDrawList* dl, ImVec2 pos, ImU32 text_col,
                         const char* text, bool enable_halo, ImU32 halo_col) {
    if (!text || text[0] == '\0') return;
    if (enable_halo) {
        // Soft 4-offset dark-crystal legibility halo guarantees contrast over bright OR dark wallpapers
        dl->AddText(ImVec2(pos.x - 1.0f, pos.y),        halo_col, text);
        dl->AddText(ImVec2(pos.x + 1.0f, pos.y),        halo_col, text);
        dl->AddText(ImVec2(pos.x,        pos.y - 1.0f), halo_col, text);
        dl->AddText(ImVec2(pos.x,        pos.y + 1.0f), halo_col, text);
        dl->AddText(ImVec2(pos.x + 1.0f, pos.y + 1.0f), scale_alpha(halo_col, 0.85f), text);
    }
    dl->AddText(pos, text_col, text);
}

ImU32 spectrogram_heatmap_color(float norm_val, const ThemePalette& pal) noexcept {
    const float v = std::clamp(norm_val, 0.0f, 1.0f);

    if (pal.spectrogram_ramp == SpectrogramRampId::Custom) {
        const float scaled = v * 4.0f;
        const int idx = std::clamp(static_cast<int>(std::floor(scaled)), 0, 3);
        const float frac = scaled - static_cast<float>(idx);
        return lerp_col(pal.spec_stops[static_cast<size_t>(idx)],
                        pal.spec_stops[static_cast<size_t>(idx + 1)],
                        frac);
    }
    if (pal.spectrogram_ramp == SpectrogramRampId::Amber) {
        if (v < 0.25f) return lerp_col(IM_COL32(12, 8, 5, 255),   IM_COL32(78, 34, 8, 255),   v / 0.25f);
        if (v < 0.55f) return lerp_col(IM_COL32(78, 34, 8, 255),  IM_COL32(215, 110, 14, 255),(v - 0.25f) / 0.30f);
        if (v < 0.82f) return lerp_col(IM_COL32(215, 110, 14,255),IM_COL32(255, 200, 70, 255),(v - 0.55f) / 0.27f);
        return lerp_col(IM_COL32(255, 200, 70, 255), IM_COL32(255, 248, 210, 255), (v - 0.82f) / 0.18f);
    }
    if (pal.spectrogram_ramp == SpectrogramRampId::Retro) {
        if (v < 0.25f) return lerp_col(IM_COL32(8, 12, 16, 255),  IM_COL32(10, 82, 46, 255),  v / 0.25f);
        if (v < 0.60f) return lerp_col(IM_COL32(10, 82, 46, 255), IM_COL32(20, 220, 96, 255), (v - 0.25f) / 0.35f);
        if (v < 0.85f) return lerp_col(IM_COL32(20, 220, 96, 255),IM_COL32(248, 198, 42, 255),(v - 0.60f) / 0.25f);
        return lerp_col(IM_COL32(248, 198, 42, 255), IM_COL32(255, 86, 60, 255), (v - 0.85f) / 0.15f);
    }

    // Light-canvas studio spectrogram ramp (silence matches light bg_vis_canvas instead of black)
    const ImVec4 bgv = ImGui::ColorConvertU32ToFloat4(pal.bg_vis_canvas);
    const float bg_lum = 0.299f * bgv.x + 0.587f * bgv.y + 0.114f * bgv.z;
    if (bg_lum > 0.55f) {
        const ImU32 floor_col = IM_COL32(
            static_cast<int>(std::round(bgv.x * 255.0f)),
            static_cast<int>(std::round(bgv.y * 255.0f)),
            static_cast<int>(std::round(bgv.z * 255.0f)), 255);
        if (v < 0.22f) return lerp_col(floor_col,                  IM_COL32(168, 212, 242, 255), v / 0.22f);
        if (v < 0.48f) return lerp_col(IM_COL32(168, 212, 242, 255), IM_COL32(38,  132, 212, 255), (v - 0.22f) / 0.26f);
        if (v < 0.74f) return lerp_col(IM_COL32(38,  132, 212, 255), IM_COL32(28,  168, 128, 255), (v - 0.48f) / 0.26f);
        if (v < 0.90f) return lerp_col(IM_COL32(28,  168, 128, 255), IM_COL32(228, 134, 24,  255), (v - 0.74f) / 0.16f);
        return lerp_col(IM_COL32(228, 134, 24, 255), IM_COL32(198, 28, 36, 255), (v - 0.90f) / 0.10f);
    }

    // Dark-canvas perceptual studio spectrogram thermal/cyan-amber ramp
    if (v < 0.20f) return lerp_col(IM_COL32(10, 14, 24, 255),  IM_COL32(24, 48, 112, 255),  v / 0.20f);
    if (v < 0.48f) return lerp_col(IM_COL32(24, 48, 112, 255), IM_COL32(28, 172, 214, 255), (v - 0.20f) / 0.28f);
    if (v < 0.74f) return lerp_col(IM_COL32(28, 172, 214, 255),IM_COL32(98, 232, 152, 255), (v - 0.48f) / 0.26f);
    if (v < 0.90f) return lerp_col(IM_COL32(98, 232, 152, 255),IM_COL32(255, 200, 66, 255), (v - 0.74f) / 0.16f);
    return lerp_col(IM_COL32(255, 200, 66, 255), IM_COL32(255, 250, 230, 255), (v - 0.90f) / 0.10f);
}

ImU32 spectrogram_heatmap_color(float norm_val, ThemeId theme_id) noexcept {
    ThemePalette tmp{};
    if (theme_id == ThemeId::AmberCrt)         tmp.spectrogram_ramp = SpectrogramRampId::Amber;
    else if (theme_id == ThemeId::WinampRetro) tmp.spectrogram_ramp = SpectrogramRampId::Retro;
    else                                       tmp.spectrogram_ramp = SpectrogramRampId::Studio;
    return spectrogram_heatmap_color(norm_val, tmp);
}

// =============================================================================
// Top Deck Mini-Visualizer (Spectrum or Oscilloscope ONLY; decoupled from Studio)
// =============================================================================
void draw_visualizer_canvas(ImDrawList* dl, ImVec2 p_min, ImVec2 p_max,
                            const UiState& state, const ThemePalette& pal,
                            MiniVisMode mode, int num_bars) {
    dl->AddRectFilled(p_min, p_max, pal.bg_vis_canvas);
    draw_dashed_rect(dl, p_min, p_max, pal.border_dashed);

    float w = p_max.x - p_min.x - 8.0f;
    float h = p_max.y - p_min.y - 8.0f;
    if (w <= 8.0f || h <= 8.0f) return;

    ImVec2 inner_min(p_min.x + 4.0f, p_min.y + 4.0f);
    ImVec2 inner_max(p_max.x - 4.0f, p_max.y - 4.0f);

    for (int g = 1; g <= 3; ++g) {
        float y = inner_min.y + (h * g) / 4.0f;
        dl->AddLine(ImVec2(inner_min.x, y), ImVec2(inner_max.x, y),
                    scale_alpha(pal.border_subtle, 0.30f), 1.0f);
    }

    if (mode == MiniVisMode::Spectrum) {
        int bars = std::clamp(num_bars, 8, 64);
        float step = w / static_cast<float>(bars);
        float bar_w = std::max(2.0f, step - 2.0f);

        for (int i = 0; i < bars; ++i) {
            int src_idx = (i * 64) / bars;
            float val  = state.spectrum_bars[src_idx];
            float peak = state.spectrum_peaks[src_idx];

            float x0 = inner_min.x + i * step;
            float x1 = x0 + bar_w;
            float y_top  = inner_max.y - val  * (h - 4.0f);
            float y_peak = inner_max.y - peak * (h - 4.0f);

            dl->AddRectFilledMultiColor(
                ImVec2(x0, y_top),
                ImVec2(x1, inner_max.y),
                pal.vis_bar_high, pal.vis_bar_high,
                pal.vis_bar_low, pal.vis_bar_low);
            dl->AddLine(ImVec2(x0, y_peak), ImVec2(x1, y_peak), pal.vis_peak, 1.5f);
        }
    } else {
        constexpr int kPoints = 128;
        ImVec2 pts[kPoints];
        float mid_y  = (inner_min.y + inner_max.y) * 0.5f;
        float half_h = (inner_max.y - inner_min.y) * 0.45f;

        for (int i = 0; i < kPoints; ++i) {
            float t = static_cast<float>(i) / static_cast<float>(kPoints - 1);
            int src_idx = (i * 255) / (kPoints - 1);
            float sample = std::clamp(state.scope_samples[src_idx], -1.0f, 1.0f);
            pts[i] = ImVec2(inner_min.x + t * w, mid_y - sample * half_h);
        }
        dl->AddPolyline(pts, kPoints, pal.accent_primary, ImDrawFlags_None, 1.6f);
    }
}

// =============================================================================
// Full [Visualizations] Studio Renderer (6 Decoupled Classical DSP Modes)
// =============================================================================
namespace {

void draw_studio_spectrum(ImDrawList* dl, ImVec2 inner_min, ImVec2 inner_max,
                          const UiState& state, const ThemePalette& pal, float s) {
    const float axis_l = std::round(36.0f * s);
    const float axis_b = std::round(18.0f * s);
    ImVec2 plot_min(inner_min.x + axis_l, inner_min.y + 4.0f * s);
    ImVec2 plot_max(inner_max.x - 6.0f * s, inner_max.y - axis_b);
    const float pw = plot_max.x - plot_min.x;
    const float ph = plot_max.y - plot_min.y;
    if (pw < 20.0f || ph < 20.0f) return;

    // Horizontal dB graticule lines
    static constexpr const char* kDbLabels[5] = {"  0", "-12", "-24", "-36", "-48"};
    for (int g = 0; g < 5; ++g) {
        float y = plot_min.y + (ph * static_cast<float>(g)) / 4.0f;
        dl->AddLine(ImVec2(plot_min.x, y), ImVec2(plot_max.x, y),
                    scale_alpha(pal.border_subtle, 0.35f), 1.0f);
        dl->AddText(ImVec2(inner_min.x + 2.0f * s, y - ImGui::GetFontSize() * 0.5f),
                    pal.text_secondary, kDbLabels[g]);
    }

    // 64 logarithmic FFT bars + floating peak caps
    const float step  = pw / 64.0f;
    const float bar_w = std::max(2.0f, step - std::max(1.5f, 2.0f * s));
    for (int i = 0; i < 64; ++i) {
        const float val  = std::clamp(state.spectrum_bars[i],  0.0f, 1.0f);
        const float peak = std::clamp(state.spectrum_peaks[i], 0.0f, 1.0f);
        const float x0   = plot_min.x + static_cast<float>(i) * step;
        const float x1   = x0 + bar_w;
        const float y_top  = plot_max.y - val  * ph;
        const float y_peak = plot_max.y - peak * ph;

        dl->AddRectFilledMultiColor(
            ImVec2(x0, y_top), ImVec2(x1, plot_max.y),
            pal.vis_bar_high, pal.vis_bar_high,
            pal.vis_bar_low,  pal.vis_bar_low);
        dl->AddLine(ImVec2(x0, y_peak), ImVec2(x1, y_peak), pal.vis_peak, std::max(1.5f, 1.8f * s));
    }

    // Frequency scale labels along bottom axis (28 Hz .. 18 kHz log scale)
    static constexpr const char* kFreqLabels[] = {"32", "63", "125", "250", "500", "1k", "2k", "4k", "8k", "16k"};
    static constexpr float kFreqHz[] = {32.f, 63.f, 125.f, 250.f, 500.f, 1000.f, 2000.f, 4000.f, 8000.f, 16000.f};
    const float log_span = std::log(18000.0f / 28.0f);
    for (int f = 0; f < 10; ++f) {
        float u = std::clamp(std::log(kFreqHz[f] / 28.0f) / log_span, 0.0f, 1.0f);
        float fx = plot_min.x + u * pw;
        dl->AddLine(ImVec2(fx, plot_max.y), ImVec2(fx, plot_max.y + 3.0f * s), pal.border_subtle, 1.0f);
        ImVec2 sz = ImGui::CalcTextSize(kFreqLabels[f]);
        dl->AddText(ImVec2(fx - sz.x * 0.5f, plot_max.y + 3.0f * s), pal.text_secondary, kFreqLabels[f]);
    }
}

void draw_studio_oscilloscope(ImDrawList* dl, ImVec2 inner_min, ImVec2 inner_max,
                              const UiState& state, const ThemePalette& pal, float s) {
    const float w = inner_max.x - inner_min.x;
    const float h = inner_max.y - inner_min.y;
    if (w < 20.0f || h < 20.0f) return;

    // Oscilloscope graticule
    for (int g = 1; g < 8; ++g) {
        float x = inner_min.x + (w * g) / 8.0f;
        dl->AddLine(ImVec2(x, inner_min.y), ImVec2(x, inner_max.y), scale_alpha(pal.border_subtle, 0.25f), 1.0f);
    }
    for (int g = 1; g < 4; ++g) {
        float y = inner_min.y + (h * g) / 4.0f;
        dl->AddLine(ImVec2(inner_min.x, y), ImVec2(inner_max.x, y),
                    scale_alpha(pal.border_subtle, (g == 2) ? 0.55f : 0.25f), 1.0f);
    }

    // Zero-crossing upward trigger lock over first 96 samples to stabilize periodic waveforms
    int trig = 0;
    for (int i = 1; i < 96; ++i) {
        if (state.scope_left[i - 1] <= 0.0f && state.scope_left[i] > 0.0f) {
            trig = i;
            break;
        }
    }

    constexpr int kPts = 160;
    ImVec2 pts_l[kPts];
    ImVec2 pts_r[kPts];
    const float mid_y  = (inner_min.y + inner_max.y) * 0.5f;
    const float half_h = h * 0.44f;

    for (int i = 0; i < kPts; ++i) {
        const float u  = static_cast<float>(i) / static_cast<float>(kPts - 1);
        const int   si = std::min(255, trig + i);
        const float x  = inner_min.x + u * w;
        pts_l[i] = ImVec2(x, mid_y - std::clamp(state.scope_left[si],  -1.0f, 1.0f) * half_h);
        pts_r[i] = ImVec2(x, mid_y - std::clamp(state.scope_right[si], -1.0f, 1.0f) * half_h);
    }

    // Soft glow underlays + crisp dual stereo traces
    dl->AddPolyline(pts_r, kPts, scale_alpha(pal.accent_secondary, 0.28f), ImDrawFlags_None, 4.5f * s);
    dl->AddPolyline(pts_l, kPts, scale_alpha(pal.accent_primary,   0.28f), ImDrawFlags_None, 4.5f * s);
    dl->AddPolyline(pts_r, kPts, pal.accent_secondary, ImDrawFlags_None, 1.8f * s);
    dl->AddPolyline(pts_l, kPts, pal.accent_primary,   ImDrawFlags_None, 1.8f * s);

    // Channel legend
    dl->AddText(ImVec2(inner_min.x + 8.0f * s, inner_min.y + 6.0f * s),  pal.accent_primary,   "L Channel");
    dl->AddText(ImVec2(inner_min.x + 88.0f * s, inner_min.y + 6.0f * s), pal.accent_secondary, "R Channel");
}

void draw_studio_circular_beat(ImDrawList* dl, ImVec2 inner_min, ImVec2 inner_max,
                               const UiState& state, const ThemePalette& pal, float s) {
    const float w = inner_max.x - inner_min.x;
    const float h = inner_max.y - inner_min.y;
    const float min_dim = std::min(w, h);
    if (min_dim < 40.0f) return;

    const ImVec2 center((inner_min.x + inner_max.x) * 0.5f, (inner_min.y + inner_max.y) * 0.5f);
    const float pulse      = std::clamp(state.vis_beat_pulse, 0.0f, 1.0f);
    const float bass_e     = std::clamp(state.vis_telemetry.bass_energy, 0.0f, 1.0f);
    const float max_outer  = min_dim * 0.45f;
    const float base_inner = min_dim * 0.165f;
    const float inner_r    = base_inner * (1.0f + 0.17f * pulse + 0.08f * bass_e);
    const float bar_span   = std::max(12.0f, max_outer - inner_r);

    // Subtle concentric polar guide rings + dynamic beat shockwave halo
    dl->AddCircle(center, max_outer, scale_alpha(pal.border_subtle, 0.30f), 64, 1.0f);
    dl->AddCircle(center, inner_r + bar_span * 0.5f, scale_alpha(pal.border_subtle, 0.22f), 64, 1.0f);
    if (pulse > 0.04f) {
        const float wave_r = inner_r + (1.0f - pulse) * bar_span * 0.92f;
        dl->AddCircle(center, wave_r, scale_alpha(pal.accent_primary, pulse * 0.45f), 64, 2.2f * s);
    }

    // 64 radial FFT spokes with smooth angular color interpolation & orbiting peak caps
    const float spoke_w = std::clamp((2.0f * kPi * inner_r) / 64.0f * 0.62f, 2.0f, 8.0f * s);
    for (int i = 0; i < 64; ++i) {
        const float angle = -kPi * 0.5f + (2.0f * kPi * static_cast<float>(i)) / 64.0f;
        const float ca = std::cos(angle);
        const float sa = std::sin(angle);

        const float val  = std::clamp(state.spectrum_bars[i],  0.02f, 1.0f);
        const float peak = std::clamp(state.spectrum_peaks[i], 0.02f, 1.0f);
        const float r0   = inner_r + 2.0f * s;
        const float r1   = r0 + val  * bar_span;
        const float rp   = r0 + peak * bar_span;

        const float band_t = static_cast<float>(i) / 63.0f;
        ImU32 spoke_col = (band_t < 0.5f)
                              ? lerp_col(pal.vis_bar_low, pal.accent_primary, band_t * 2.0f)
                              : lerp_col(pal.accent_primary, pal.vis_bar_high, (band_t - 0.5f) * 2.0f);

        dl->AddLine(ImVec2(center.x + ca * r0, center.y + sa * r0),
                    ImVec2(center.x + ca * r1, center.y + sa * r1),
                    spoke_col, spoke_w);

        dl->AddCircleFilled(ImVec2(center.x + ca * rp, center.y + sa * rp),
                            std::max(1.5f, spoke_w * 0.42f), pal.vis_peak, 8);
    }

    // Pulsing central bass/beat core disc
    dl->AddCircleFilled(center, inner_r, scale_alpha(pal.bg_header, 0.88f), 48);
    dl->AddCircleFilled(center, inner_r * (0.45f + 0.45f * pulse),
                        scale_alpha(pal.accent_primary, 0.14f + 0.22f * pulse), 48);
    dl->AddCircle(center, inner_r, lerp_col(pal.accent_primary, pal.vis_peak, pulse * 0.65f), 48, 2.0f * s);

    // Optional AutoDJ 4/4 beat-phase quadrant arc around inner core
    if (state.autodj_enabled && state.playback_status == PlaybackStatus::Playing) {
        const uint8_t beat_idx = state.autodj_telemetry.beat_in_bar % 4U;
        const float a0 = -kPi * 0.5f + static_cast<float>(beat_idx) * (kPi * 0.5f);
        const float a1 = a0 + (kPi * 0.46f);
        dl->PathArcTo(center, inner_r - 4.0f * s, a0, a1, 16);
        dl->PathStroke((beat_idx == 0) ? pal.vis_peak : pal.accent_secondary, 0, 3.0f * s);
    }

    // Core BPM / Beat Pulse readout
    const UiTrack* cur = state.current_track();
    char line1[32];
    if (cur && cur->bpm > 1.0f) {
        std::snprintf(line1, sizeof(line1), "%.1f BPM", cur->bpm);
    } else {
        std::snprintf(line1, sizeof(line1), "BEAT RING");
    }
    char line2[32];
    std::snprintf(line2, sizeof(line2), "Bass %.0f%%", bass_e * 100.0f);
    ImVec2 sz1 = ImGui::CalcTextSize(line1);
    ImVec2 sz2 = ImGui::CalcTextSize(line2);
    dl->AddText(ImVec2(center.x - sz1.x * 0.5f, center.y - sz1.y - 1.0f * s), pal.text_primary, line1);
    dl->AddText(ImVec2(center.x - sz2.x * 0.5f, center.y + 2.0f * s),          pal.text_secondary, line2);
}

void draw_studio_vectorscope(ImDrawList* dl, ImVec2 inner_min, ImVec2 inner_max,
                             const UiState& state, const ThemePalette& pal, float s) {
    const float w = inner_max.x - inner_min.x;
    const float h = inner_max.y - inner_min.y;
    const float radius = std::min(w, h) * 0.43f;
    if (radius < 20.0f) return;

    const ImVec2 center((inner_min.x + inner_max.x) * 0.5f, (inner_min.y + inner_max.y) * 0.5f);

    // Calibrated Goniometer reticle: 0 dB outer circle, -6 dB inner circle, diamond envelope, M/S & L/R axes
    dl->AddCircle(center, radius, scale_alpha(pal.border_strong, 0.65f), 64, 1.2f);
    dl->AddCircle(center, radius * 0.5f, scale_alpha(pal.border_subtle, 0.38f), 48, 1.0f);

    ImVec2 diamond[4] = {
        ImVec2(center.x,          center.y - radius),
        ImVec2(center.x + radius, center.y),
        ImVec2(center.x,          center.y + radius),
        ImVec2(center.x - radius, center.y)
    };
    dl->AddPolyline(diamond, 4, scale_alpha(pal.border_subtle, 0.45f), ImDrawFlags_Closed, 1.0f);

    // Vertical Mono (M) & Horizontal Side (S) axes
    dl->AddLine(ImVec2(center.x, center.y - radius), ImVec2(center.x, center.y + radius),
                scale_alpha(pal.border_subtle, 0.40f), 1.0f);
    dl->AddLine(ImVec2(center.x - radius, center.y), ImVec2(center.x + radius, center.y),
                scale_alpha(pal.border_subtle, 0.40f), 1.0f);

    // Diagonal +L (-45 deg) and +R (+45 deg) stereo axes
    const float diag = radius * 0.70710678f;
    dl->AddLine(ImVec2(center.x - diag, center.y - diag), ImVec2(center.x + diag, center.y + diag),
                scale_alpha(pal.accent_primary, 0.35f), 1.0f);
    dl->AddLine(ImVec2(center.x + diag, center.y - diag), ImVec2(center.x - diag, center.y + diag),
                scale_alpha(pal.accent_secondary, 0.35f), 1.0f);

    dl->AddText(ImVec2(center.x - diag - 18.0f * s, center.y - diag - 14.0f * s), pal.accent_primary,   "+L");
    dl->AddText(ImVec2(center.x + diag + 4.0f * s,  center.y - diag - 14.0f * s), pal.accent_secondary, "+R");
    dl->AddText(ImVec2(center.x - 4.0f * s,         center.y - radius - 16.0f * s), pal.text_secondary, "M");
    dl->AddText(ImVec2(center.x + radius + 6.0f * s,center.y - 6.0f * s),           pal.text_secondary, "S");

    // Plot real-time stereo Lissajous goniometer: x = (R - L)/sqrt(2), y = (L + R)/sqrt(2)
    constexpr float kInvSqrt2 = 0.70710678f;
    ImVec2 pts[256];
    for (int i = 0; i < 256; ++i) {
        const float l = std::clamp(state.scope_left[i],  -1.0f, 1.0f);
        const float r = std::clamp(state.scope_right[i], -1.0f, 1.0f);
        const float gx = (r - l) * kInvSqrt2;
        const float gy = (l + r) * kInvSqrt2;
        pts[i] = ImVec2(center.x + gx * radius, center.y - gy * radius);
    }

    dl->AddPolyline(pts, 256, scale_alpha(pal.accent_secondary, 0.22f), ImDrawFlags_None, 3.2f * s);
    dl->AddPolyline(pts, 256, scale_alpha(pal.accent_primary,   0.78f), ImDrawFlags_None, 1.4f * s);
    for (int i = 0; i < 256; i += 2) {
        dl->AddCircleFilled(pts[i], std::max(1.2f, 1.6f * s), scale_alpha(pal.vis_bar_high, 0.85f), 6);
    }

    // Bottom corner Stereo Phase & Width telemetry
    char corr_buf[64];
    std::snprintf(corr_buf, sizeof(corr_buf), "Phase: %+.2f", state.vu_phase_corr);
    dl->AddText(ImVec2(inner_min.x + 8.0f * s, inner_max.y - 18.0f * s),
                (state.vu_phase_corr < 0.0f) ? pal.vis_peak : pal.accent_secondary, corr_buf);
}

void draw_studio_spectrogram(ImDrawList* dl, ImVec2 inner_min, ImVec2 inner_max,
                             const UiState& state, const ThemePalette& pal,
                             ImTextureID spectrogram_tex, float s) {
    const float axis_l  = std::round(40.0f * s);
    const float legend_r = std::round(46.0f * s);
    ImVec2 plot_min(inner_min.x + axis_l, inner_min.y + 6.0f * s);
    ImVec2 plot_max(inner_max.x - legend_r, inner_max.y - 10.0f * s);
    const float pw = plot_max.x - plot_min.x;
    const float ph = plot_max.y - plot_min.y;
    if (pw < 20.0f || ph < 20.0f) return;

    if (spectrogram_tex != ImTextureID_Invalid) {
        // Silky single-quad GPU heatmap rendering (UV y=0 top -> 18 kHz, y=1 bottom -> 28 Hz)
        dl->AddImage(spectrogram_tex, plot_min, plot_max);
    } else if (state.spectrogram_history.size() == static_cast<size_t>(UiState::kSpectrogramCols * 64)) {
        // Decimated CPU DrawList fallback for headless verification without GL textures
        constexpr int kDrawCols = 64;
        constexpr int kDrawRows = 32;
        const float cw = pw / static_cast<float>(kDrawCols);
        const float ch = ph / static_cast<float>(kDrawRows);
        for (int c = 0; c < kDrawCols; ++c) {
            int hist_col = (state.spectrogram_write_col +
                            (c * UiState::kSpectrogramCols) / kDrawCols) % UiState::kSpectrogramCols;
            const float* col_ptr = &state.spectrogram_history[static_cast<size_t>(hist_col) * 64];
            for (int r = 0; r < kDrawRows; ++r) {
                int band = 63 - (r * 64) / kDrawRows;
                ImU32 col = spectrogram_heatmap_color(col_ptr[band], pal);
                dl->AddRectFilled(
                    ImVec2(plot_min.x + c * cw, plot_min.y + r * ch),
                    ImVec2(plot_min.x + (c + 1) * cw + 0.5f, plot_min.y + (r + 1) * ch + 0.5f),
                    col);
            }
        }
    }
    dl->AddRect(plot_min, plot_max, pal.border_subtle);

    // Logarithmic frequency axis labels on left
    static constexpr const char* kFreqLabels[] = {"16k", "8k", "4k", "2k", "1k", "500", "250", "125", "63", "32"};
    static constexpr float kFreqHz[] = {16000.f, 8000.f, 4000.f, 2000.f, 1000.f, 500.f, 250.f, 125.f, 63.f, 32.f};
    const float log_span = std::log(18000.0f / 28.0f);
    for (int f = 0; f < 10; ++f) {
        float u = std::clamp(std::log(kFreqHz[f] / 28.0f) / log_span, 0.0f, 1.0f);
        float y = plot_max.y - u * ph;
        dl->AddLine(ImVec2(plot_min.x - 3.0f * s, y), ImVec2(plot_min.x, y), pal.border_subtle, 1.0f);
        dl->AddText(ImVec2(inner_min.x + 3.0f * s, y - ImGui::GetFontSize() * 0.5f),
                    pal.text_secondary, kFreqLabels[f]);
    }

    // Color scale bar legend on right
    const float leg_x0 = plot_max.x + 8.0f * s;
    const float leg_w  = std::round(12.0f * s);
    constexpr int kSteps = 24;
    for (int k = 0; k < kSteps; ++k) {
        float v_hi = 1.0f - static_cast<float>(k) / static_cast<float>(kSteps);
        float v_lo = 1.0f - static_cast<float>(k + 1) / static_cast<float>(kSteps);
        float y0   = plot_min.y + (ph * static_cast<float>(k)) / static_cast<float>(kSteps);
        float y1   = plot_min.y + (ph * static_cast<float>(k + 1)) / static_cast<float>(kSteps);
        ImU32 c_hi = spectrogram_heatmap_color(v_hi, pal);
        ImU32 c_lo = spectrogram_heatmap_color(v_lo, pal);
        dl->AddRectFilledMultiColor(ImVec2(leg_x0, y0), ImVec2(leg_x0 + leg_w, y1), c_hi, c_hi, c_lo, c_lo);
    }
    dl->AddRect(ImVec2(leg_x0, plot_min.y), ImVec2(leg_x0 + leg_w, plot_max.y), pal.border_subtle);
    dl->AddText(ImVec2(leg_x0 + leg_w + 3.0f * s, plot_min.y), pal.text_secondary, "0");
    dl->AddText(ImVec2(leg_x0 + leg_w + 3.0f * s, (plot_min.y + plot_max.y) * 0.5f - 6.0f * s), pal.text_secondary, "-29");
    dl->AddText(ImVec2(leg_x0 + leg_w + 3.0f * s, plot_max.y - ImGui::GetFontSize()), pal.text_secondary, "-58");
}

void draw_studio_vu_peak_phase(ImDrawList* dl, ImVec2 inner_min, ImVec2 inner_max,
                               const UiState& state, const ThemePalette& pal, float s) {
    const float pad = std::round(14.0f * s);
    const float x0  = inner_min.x + pad;
    const float x1  = inner_max.x - pad;
    const float w   = x1 - x0;
    const float h   = inner_max.y - inner_min.y;
    if (w < 60.0f || h < 60.0f) return;

    const float cy = (inner_min.y + inner_max.y) * 0.5f;
    const float block_h = std::min(h - pad * 2.0f, std::round(210.0f * s));
    const float top_y   = cy - block_h * 0.5f;

    const float lbl_w = std::round(42.0f * s);
    const float val_w = std::round(108.0f * s);
    const float bar_x0 = x0 + lbl_w;
    const float bar_x1 = std::max(bar_x0 + 40.0f * s, x1 - val_w);
    const float bar_w  = bar_x1 - bar_x0;
    const float bar_h  = std::round(28.0f * s);

    // dBFS Scale ticks above Left meter
    static constexpr float kDbTicks[] = {-48.f, -36.f, -24.f, -18.f, -12.f, -6.f, -3.f, 0.f};
    static constexpr const char* kDbTickLbl[] = {"-48", "-36", "-24", "-18", "-12", "-6", "-3", "0dB"};
    const float scale_y = top_y;
    for (int t = 0; t < 8; ++t) {
        float u = db_to_meter_norm(kDbTicks[t]);
        float tx = bar_x0 + u * bar_w;
        dl->AddLine(ImVec2(tx, scale_y + 14.0f * s), ImVec2(tx, scale_y + 18.0f * s), pal.border_strong, 1.0f);
        ImVec2 sz = ImGui::CalcTextSize(kDbTickLbl[t]);
        dl->AddText(ImVec2(std::clamp(tx - sz.x * 0.5f, bar_x0, bar_x1 - sz.x), scale_y),
                    (kDbTicks[t] >= -3.0f) ? IM_COL32(255, 92, 78, 255) : pal.text_secondary,
                    kDbTickLbl[t]);
    }

    const ImVec4 vu_bg = ImGui::ColorConvertU32ToFloat4(pal.bg_vis_canvas);
    const float vu_bg_lum = 0.299f * vu_bg.x + 0.587f * vu_bg.y + 0.114f * vu_bg.z;
    const ImU32 meter_trough_col = (vu_bg_lum > 0.55f) ? pal.bg_content_alt : pal.bg_main;

    auto draw_segmented_meter = [&](const char* ch_lbl, float rms_lin, float peak_lin, float hold_lin, float y0) {
        const float rms_db  = linear_to_db(rms_lin);
        const float peak_db = linear_to_db(peak_lin);
        const float hold_db = linear_to_db(hold_lin);
        const float rms_n   = db_to_meter_norm(rms_db);
        const float peak_n  = db_to_meter_norm(peak_db);
        const float hold_n  = db_to_meter_norm(hold_db);

        dl->AddText(ImVec2(x0, y0 + (bar_h - ImGui::GetFontSize()) * 0.5f), pal.text_primary, ch_lbl);
        dl->AddRectFilled(ImVec2(bar_x0, y0), ImVec2(bar_x1, y0 + bar_h), meter_trough_col, 2.0f * s);
        dl->AddRect(ImVec2(bar_x0, y0), ImVec2(bar_x1, y0 + bar_h), pal.border_subtle, 2.0f * s);

        constexpr int kSegs = 48;
        const float seg_step = (bar_w - 6.0f * s) / static_cast<float>(kSegs);
        const float seg_w    = std::max(2.0f, seg_step - 2.0f);
        const int   rms_idx  = static_cast<int>(std::round(rms_n  * kSegs));
        const int   peak_idx = static_cast<int>(std::round(peak_n * kSegs));
        const int   hold_idx = static_cast<int>(std::round(hold_n * kSegs)) - 1;

        for (int k = 0; k < kSegs; ++k) {
            const float u  = (static_cast<float>(k) + 0.5f) / static_cast<float>(kSegs);
            const float db = -48.0f + u * 48.0f;
            ImU32 seg_col = (db >= -3.0f)
                                ? IM_COL32(248, 72, 64, 255)   // Red clip zone
                                : ((db >= -12.0f)
                                       ? IM_COL32(250, 194, 48, 255) // Amber headroom zone
                                       : pal.accent_secondary);       // Nominal green/aqua zone

            const float sx0 = bar_x0 + 3.0f * s + static_cast<float>(k) * seg_step;
            const float sy0 = y0 + 3.0f * s;
            const float sy1 = y0 + bar_h - 3.0f * s;

            if (k < rms_idx) {
                dl->AddRectFilled(ImVec2(sx0, sy0), ImVec2(sx0 + seg_w, sy1), seg_col, 1.0f);
            } else if (k < peak_idx) {
                dl->AddRectFilled(ImVec2(sx0, sy0), ImVec2(sx0 + seg_w, sy1), scale_alpha(seg_col, 0.55f), 1.0f);
            } else if (k == hold_idx && hold_lin > 1e-4f) {
                dl->AddRectFilled(ImVec2(sx0, sy0), ImVec2(sx0 + seg_w, sy1), pal.vis_peak, 1.0f);
            } else {
                dl->AddRectFilled(ImVec2(sx0, sy0), ImVec2(sx0 + seg_w, sy1), scale_alpha(seg_col, 0.11f), 1.0f);
            }
        }

        char db_buf[64];
        if (hold_lin > 1e-4f) {
            std::snprintf(db_buf, sizeof(db_buf), "%+5.1f / %+5.1f", rms_db, hold_db);
        } else {
            std::snprintf(db_buf, sizeof(db_buf), " -inf /  -inf");
        }
        dl->AddText(ImVec2(bar_x1 + 8.0f * s, y0 + (bar_h - ImGui::GetFontSize()) * 0.5f),
                    (hold_db >= -1.0f) ? IM_COL32(255, 92, 78, 255) : pal.text_secondary, db_buf);
    };

    const float left_y  = top_y + std::round(22.0f * s);
    const float right_y = left_y + bar_h + std::round(12.0f * s);
    draw_segmented_meter("LEFT",  state.vu_rms_left,  state.vu_peak_left,  state.vu_peak_hold_left,  left_y);
    draw_segmented_meter("RIGHT", state.vu_rms_right, state.vu_peak_right, state.vu_peak_hold_right, right_y);

    // Phase Correlation Meter (-1.0 <-> 0.0 <-> +1.0)
    const float ph_hdr_y = right_y + bar_h + std::round(24.0f * s);
    const float ph_bar_y = ph_hdr_y + std::round(18.0f * s);
    const float ph_bar_h = std::round(22.0f * s);

    dl->AddText(ImVec2(x0, ph_hdr_y), pal.text_primary, "Stereo Phase Correlation");
    char ph_val[64];
    std::snprintf(ph_val, sizeof(ph_val), "%+.2f (%s)",
                  state.vu_phase_corr,
                  (state.vu_phase_corr >= 0.35f) ? "Mono-Safe"
                  : ((state.vu_phase_corr >= 0.0f) ? "Wide Stereo" : "Out-of-Phase"));
    ImVec2 pv_sz = ImGui::CalcTextSize(ph_val);
    dl->AddText(ImVec2(bar_x1 - pv_sz.x, ph_hdr_y),
                (state.vu_phase_corr < 0.0f) ? IM_COL32(248, 86, 72, 255) : pal.accent_secondary, ph_val);

    dl->AddRectFilled(ImVec2(bar_x0, ph_bar_y), ImVec2(bar_x1, ph_bar_y + ph_bar_h), meter_trough_col, 2.0f * s);
    const float mid_x = (bar_x0 + bar_x1) * 0.5f;
    // Left half (-1..0) subtle red warning tint, Right half (0..+1) subtle emerald tint
    dl->AddRectFilled(ImVec2(bar_x0 + 1.0f, ph_bar_y + 1.0f), ImVec2(mid_x, ph_bar_y + ph_bar_h - 1.0f),
                      IM_COL32(220, 60, 55, 28));
    dl->AddRectFilled(ImVec2(mid_x, ph_bar_y + 1.0f), ImVec2(bar_x1 - 1.0f, ph_bar_y + ph_bar_h - 1.0f),
                      scale_alpha(pal.accent_secondary, 0.12f));

    const float corr = std::clamp(state.vu_phase_corr, -1.0f, 1.0f);
    const float ind_x = mid_x + corr * (bar_w * 0.5f);
    ImU32 ind_col = (corr < 0.0f) ? IM_COL32(248, 76, 68, 255) : pal.accent_secondary;
    dl->AddRectFilled(ImVec2(std::min(mid_x, ind_x), ph_bar_y + 3.0f * s),
                      ImVec2(std::max(mid_x, ind_x), ph_bar_y + ph_bar_h - 3.0f * s),
                      scale_alpha(ind_col, 0.72f), 1.5f * s);
    dl->AddLine(ImVec2(mid_x, ph_bar_y), ImVec2(mid_x, ph_bar_y + ph_bar_h), pal.border_strong, 1.5f);
    dl->AddRectFilled(ImVec2(ind_x - 3.0f * s, ph_bar_y + 1.0f),
                      ImVec2(ind_x + 3.0f * s, ph_bar_y + ph_bar_h - 1.0f),
                      pal.text_primary, 1.5f * s);
    dl->AddRect(ImVec2(bar_x0, ph_bar_y), ImVec2(bar_x1, ph_bar_y + ph_bar_h), pal.border_subtle, 2.0f * s);

    const float lbl_y = ph_bar_y + ph_bar_h + 4.0f * s;
    dl->AddText(ImVec2(bar_x0, lbl_y), IM_COL32(248, 92, 80, 255), "-1.0");
    dl->AddText(ImVec2(mid_x - 10.0f * s, lbl_y), pal.text_secondary, "0.0");
    dl->AddText(ImVec2(bar_x1 - 28.0f * s, lbl_y), pal.accent_secondary, "+1.0");
}

} // namespace

void draw_full_visualizer_studio(ImDrawList* dl, ImVec2 p_min, ImVec2 p_max,
                                 const UiState& state, const ThemePalette& pal,
                                 ImTextureID spectrogram_tex) {
    const float s = state.ui_scale;
    dl->AddRectFilled(p_min, p_max, pal.bg_vis_canvas);
    if (pal.double_bevel) {
        draw_aero_glass_bevel(dl, p_min, p_max, 3.0f * s, false, false,
                              pal.bevel_inner_color, pal.bevel_outer_color);
    } else {
        draw_dashed_rect(dl, p_min, p_max, pal.border_dashed);
    }

    // Ensure scope graticule labels stay legible on dark bg_vis_canvas when light_content is active
    ThemePalette vis_pal = pal;
    const ImVec4 cv = ImGui::ColorConvertU32ToFloat4(pal.bg_vis_canvas);
    const float vis_lum = 0.299f * cv.x + 0.587f * cv.y + 0.114f * cv.z;
    if (vis_lum < 0.35f && pal.light_content) {
        vis_pal.text_primary   = IM_COL32(236, 244, 252, 255);
        vis_pal.text_secondary = IM_COL32(168, 198, 224, 235);
        vis_pal.border_subtle  = IM_COL32(78,  106, 136, 175);
    }

    ImVec2 inner_min(p_min.x + 6.0f * s, p_min.y + 6.0f * s);
    ImVec2 inner_max(p_max.x - 6.0f * s, p_max.y - 6.0f * s);
    if (inner_max.x <= inner_min.x + 12.0f || inner_max.y <= inner_min.y + 12.0f) return;

    dl->PushClipRect(inner_min, inner_max, true);
    switch (state.full_vis_mode) {
        case FullVisMode::Spectrum:
            draw_studio_spectrum(dl, inner_min, inner_max, state, vis_pal, s);
            break;
        case FullVisMode::Oscilloscope:
            draw_studio_oscilloscope(dl, inner_min, inner_max, state, vis_pal, s);
            break;
        case FullVisMode::CircularBeat:
            draw_studio_circular_beat(dl, inner_min, inner_max, state, vis_pal, s);
            break;
        case FullVisMode::Vectorscope:
            draw_studio_vectorscope(dl, inner_min, inner_max, state, vis_pal, s);
            break;
        case FullVisMode::Spectrogram:
            draw_studio_spectrogram(dl, inner_min, inner_max, state, vis_pal, spectrogram_tex, s);
            break;
        case FullVisMode::VuPeakPhase:
            draw_studio_vu_peak_phase(dl, inner_min, inner_max, state, vis_pal, s);
            break;
        default:
            draw_studio_spectrum(dl, inner_min, inner_max, state, vis_pal, s);
            break;
    }
    dl->PopClipRect();
}

void draw_album_art_box(ImDrawList* dl, ImVec2 p_min, ImVec2 p_max,
                        const UiTrack* track, const ThemePalette& pal,
                        double anim_time, bool is_playing,
                        ImTextureID cover_tex,
                        int tex_width,
                        int tex_height) {
    dl->AddRectFilled(p_min, p_max, pal.bg_recessed);
    draw_dashed_rect(dl, p_min, p_max, pal.border_dashed);

    if (cover_tex != ImTextureID_Invalid) {
        const ImVec2 dst_min(p_min.x + 2.0f, p_min.y + 2.0f);
        const ImVec2 dst_max(p_max.x - 2.0f, p_max.y - 2.0f);
        const float box_w = std::max(1.0f, dst_max.x - dst_min.x);
        const float box_h = std::max(1.0f, dst_max.y - dst_min.y);

        // Center-crop excess on non-square artwork so wide (16:9 / 4:3) or tall covers
        // fill the square preview without stretching (clicking still opens full uncropped viewer).
        ImVec2 uv0(0.0f, 0.0f);
        ImVec2 uv1(1.0f, 1.0f);
        if (tex_width > 0 && tex_height > 0) {
            const float img_aspect = static_cast<float>(tex_width) / static_cast<float>(tex_height);
            const float box_aspect = box_w / box_h;
            if (img_aspect > box_aspect * 1.01f) {
                const float keep_u = box_aspect / img_aspect;
                const float margin = 0.5f * (1.0f - keep_u);
                uv0.x = margin;
                uv1.x = 1.0f - margin;
            } else if (box_aspect > img_aspect * 1.01f) {
                const float keep_v = img_aspect / box_aspect;
                const float margin = 0.5f * (1.0f - keep_v);
                uv0.y = margin;
                uv1.y = 1.0f - margin;
            }
        }
        dl->AddImage(cover_tex, dst_min, dst_max, uv0, uv1);
        return;
    }

    ImVec2 center((p_min.x + p_max.x) * 0.5f, (p_min.y + p_max.y) * 0.5f);
    float radius = std::min(p_max.x - p_min.x, p_max.y - p_min.y) * 0.36f;

    dl->AddCircleFilled(center, radius, pal.bg_header, 36);
    dl->AddCircle(center, radius, pal.border_strong, 36, 1.5f);
    dl->AddCircle(center, radius * 0.72f, pal.border_subtle, 32, 1.0f);
    dl->AddCircleFilled(center, radius * 0.32f, pal.accent_primary, 24);
    dl->AddCircleFilled(center, radius * 0.10f, pal.bg_recessed, 16);

    float angle = is_playing ? static_cast<float>(anim_time * 1.8) : 0.6f;
    ImVec2 ray_a(center.x + std::cos(angle) * radius * 0.38f,
                 center.y + std::sin(angle) * radius * 0.38f);
    ImVec2 ray_b(center.x + std::cos(angle) * radius * 0.92f,
                 center.y + std::sin(angle) * radius * 0.92f);
    dl->AddLine(ray_a, ray_b, pal.accent_secondary, 2.0f);

    const char* label = track ? track->album.c_str() : "Album Art";
    ImVec2 ts = ImGui::CalcTextSize(label);
    float tx = std::max(p_min.x + 4.0f, center.x - ts.x * 0.5f);
    dl->AddText(ImVec2(tx, p_max.y - ts.y - 4.0f), pal.text_secondary, label);
}

} // namespace xcm
