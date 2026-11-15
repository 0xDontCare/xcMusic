#include "ui/theme.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <imgui_freetype.h>

namespace xcm {

ThemePalette get_theme_palette(ThemeId id) {
    switch (id) {
        case ThemeId::WinampRetro:
            return ThemePalette{
                IM_COL32(18,  20,  28,  255), // bg_main
                IM_COL32(26,  30,  42,  255), // bg_panel
                IM_COL32(10,  14,  18,  255), // bg_recessed
                IM_COL32(36,  42,  58,  255), // bg_header
                IM_COL32(48,  62,  82,  255), // bg_active_tab
                IM_COL32(95,  115, 140, 255), // border_strong
                IM_COL32(60,  74,  94,  255), // border_subtle
                IM_COL32(75,  105, 90,  255), // border_dashed
                IM_COL32(0,   245, 110, 255), // text_primary (phosphor green)
                IM_COL32(165, 200, 175, 255), // text_secondary
                IM_COL32(245, 185, 40,  255), // accent_primary (gold)
                IM_COL32(0,   215, 95,  255), // accent_secondary
                IM_COL32(0,   220, 85,  255), // vis_bar_low
                IM_COL32(250, 195, 35,  255), // vis_bar_high
                IM_COL32(255, 80,  60,  255)  // vis_peak
            };

        case ThemeId::AmberCrt:
            return ThemePalette{
                IM_COL32(20,  16,  12,  255), // bg_main
                IM_COL32(28,  22,  16,  255), // bg_panel
                IM_COL32(12,  9,   6,   255), // bg_recessed
                IM_COL32(42,  32,  22,  255), // bg_header
                IM_COL32(68,  48,  28,  255), // bg_active_tab
                IM_COL32(150, 105, 55,  255), // border_strong
                IM_COL32(90,  65,  35,  255), // border_subtle
                IM_COL32(120, 85,  45,  255), // border_dashed
                IM_COL32(255, 180, 50,  255), // text_primary
                IM_COL32(195, 140, 75,  255), // text_secondary
                IM_COL32(255, 145, 20,  255), // accent_primary
                IM_COL32(220, 110, 15,  255), // accent_secondary
                IM_COL32(235, 135, 20,  255), // vis_bar_low
                IM_COL32(255, 210, 90,  255), // vis_bar_high
                IM_COL32(255, 240, 180, 255)  // vis_peak
            };

        case ThemeId::WireframeLight:
            return ThemePalette{
                IM_COL32(252, 252, 250, 255), // bg_main
                IM_COL32(245, 245, 242, 255), // bg_panel
                IM_COL32(255, 255, 255, 255), // bg_recessed
                IM_COL32(230, 230, 226, 255), // bg_header
                IM_COL32(210, 218, 230, 255), // bg_active_tab
                IM_COL32(15,  15,  15,  255), // border_strong (black wireframe)
                IM_COL32(60,  60,  60,  255), // border_subtle
                IM_COL32(85,  85,  85,  255), // border_dashed
                IM_COL32(15,  15,  15,  255), // text_primary
                IM_COL32(85,  85,  85,  255), // text_secondary
                IM_COL32(25,  95,  185, 255), // accent_primary
                IM_COL32(40,  135, 95,  255), // accent_secondary
                IM_COL32(35,  105, 190, 255), // vis_bar_low
                IM_COL32(20,  55,  120, 255), // vis_bar_high
                IM_COL32(210, 45,  45,  255)  // vis_peak
            };

        case ThemeId::ClassicDark:
        default:
            return ThemePalette{
                IM_COL32(19,  22,  27,  255), // bg_main
                IM_COL32(25,  29,  36,  255), // bg_panel
                IM_COL32(13,  15,  19,  255), // bg_recessed
                IM_COL32(34,  40,  50,  255), // bg_header
                IM_COL32(45,  58,  76,  255), // bg_active_tab
                IM_COL32(88,  100, 118, 255), // border_strong
                IM_COL32(52,  60,  72,  255), // border_subtle
                IM_COL32(72,  84,  102, 255), // border_dashed
                IM_COL32(232, 238, 245, 255), // text_primary
                IM_COL32(152, 164, 180, 255), // text_secondary
                IM_COL32(56,  178, 226, 255), // accent_primary (cyan)
                IM_COL32(64,  205, 145, 255), // accent_secondary (emerald)
                IM_COL32(48,  175, 225, 255), // vis_bar_low
                IM_COL32(80,  230, 165, 255), // vis_bar_high
                IM_COL32(255, 195, 75,  255)  // vis_peak
            };
    }
}

void apply_imgui_theme(ThemeId id, float ui_scale) {
    ThemePalette pal = get_theme_palette(id);
    ImGuiStyle& style = ImGui::GetStyle();
    const float s = std::clamp(ui_scale, 0.75f, 3.0f);

    style.FontScaleMain     = s;
    style.WindowPadding     = ImVec2(0.0f, 0.0f);
    style.FramePadding      = ImVec2(std::round(5.0f * s), std::round(3.0f * s));
    style.CellPadding       = ImVec2(std::round(5.0f * s), std::round(3.0f * s));
    style.ItemSpacing       = ImVec2(std::round(5.0f * s), std::round(4.0f * s));
    style.ItemInnerSpacing  = ImVec2(std::round(4.0f * s), std::round(4.0f * s));
    style.WindowRounding    = 0.0f;
    style.ChildRounding     = 0.0f;
    style.FrameRounding     = 1.0f;
    style.PopupRounding     = 2.0f;
    style.ScrollbarRounding = 2.0f;
    style.GrabRounding      = 1.0f;
    style.TabRounding       = 0.0f;
    style.WindowBorderSize  = 1.0f;
    style.ChildBorderSize   = 1.0f;
    style.FrameBorderSize   = 1.0f;
    style.ScrollbarSize     = std::round(11.0f * s);
    style.GrabMinSize       = std::round(10.0f * s);

    auto to_vec4 = [](ImU32 c) -> ImVec4 {
        return ImGui::ColorConvertU32ToFloat4(c);
    };

    ImVec4* colors = style.Colors;
    colors[ImGuiCol_WindowBg]             = to_vec4(pal.bg_main);
    colors[ImGuiCol_ChildBg]              = to_vec4(pal.bg_panel);
    colors[ImGuiCol_PopupBg]              = to_vec4(pal.bg_panel);
    colors[ImGuiCol_Border]               = to_vec4(pal.border_subtle);
    colors[ImGuiCol_Text]                 = to_vec4(pal.text_primary);
    colors[ImGuiCol_TextDisabled]         = to_vec4(pal.text_secondary);
    colors[ImGuiCol_FrameBg]              = to_vec4(pal.bg_recessed);
    colors[ImGuiCol_FrameBgHovered]       = to_vec4(pal.bg_active_tab);
    colors[ImGuiCol_FrameBgActive]        = to_vec4(pal.bg_active_tab);
    colors[ImGuiCol_TitleBg]              = to_vec4(pal.bg_header);
    colors[ImGuiCol_TitleBgActive]        = to_vec4(pal.bg_header);
    colors[ImGuiCol_MenuBarBg]            = to_vec4(pal.bg_header);
    colors[ImGuiCol_Button]               = to_vec4(pal.bg_header);
    colors[ImGuiCol_ButtonHovered]        = to_vec4(pal.bg_active_tab);
    colors[ImGuiCol_ButtonActive]         = to_vec4(pal.accent_primary);
    colors[ImGuiCol_Header]               = to_vec4(pal.bg_active_tab);
    colors[ImGuiCol_HeaderHovered]        = to_vec4(pal.bg_active_tab);
    colors[ImGuiCol_HeaderActive]         = to_vec4(pal.accent_primary);
    colors[ImGuiCol_SliderGrab]           = to_vec4(pal.accent_primary);
    colors[ImGuiCol_SliderGrabActive]     = to_vec4(pal.accent_secondary);
    colors[ImGuiCol_CheckMark]            = to_vec4(pal.accent_primary);
    colors[ImGuiCol_Separator]            = to_vec4(pal.border_subtle);
    colors[ImGuiCol_TableHeaderBg]        = to_vec4(pal.bg_header);
    colors[ImGuiCol_TableBorderStrong]    = to_vec4(pal.border_subtle);
    colors[ImGuiCol_TableBorderLight]     = to_vec4(pal.border_subtle);
    colors[ImGuiCol_TableRowBg]           = ImVec4(0, 0, 0, 0);
    colors[ImGuiCol_TableRowBgAlt]        = ImVec4(1, 1, 1, (id == ThemeId::WireframeLight) ? 0.03f : 0.02f);
}

bool configure_multilingual_fonts(float base_size_px) {
    namespace fs = std::filesystem;
    ImGuiIO& io = ImGui::GetIO();
    io.Fonts->Clear();

    auto file_ok = [](const char* path) -> bool {
        std::error_code ec;
        return path && fs::exists(path, ec) && fs::is_regular_file(path, ec);
    };

    // 1. Primary Technical Monospace Font (matches UI_prototype.html monospace aesthetic
    //    and covers Basic/Extended Latin, Central/Eastern European, Cyrillic, Greek, and symbols)
    static const char* kPrimaryCandidates[] = {
        "assets/fonts/primary.ttf",
        "assets/fonts/primary.otf",
        "/usr/share/fonts/jetbrains-mono-fonts/JetBrainsMono-Regular.otf",
        "/usr/share/fonts/adwaita-mono-fonts/AdwaitaMono-Regular.ttf",
        "/usr/share/fonts/adobe-source-code-pro-fonts/SourceCodePro-Regular.otf",
        "/usr/share/fonts/fira-code/FiraCode-Regular.ttf",
        "/usr/share/fonts/liberation-mono-fonts/LiberationMono-Regular.ttf",
        "/usr/share/fonts/google-noto-vf/NotoSansMono[wght].ttf"
    };

    ImFont* base_font = nullptr;
    std::string chosen_primary;
    for (const char* cand : kPrimaryCandidates) {
        if (file_ok(cand)) {
            ImFontConfig cfg;
            cfg.OversampleH = 2;
            cfg.OversampleV = 1;
            base_font = io.Fonts->AddFontFromFileTTF(cand, base_size_px, &cfg);
            if (base_font) {
                chosen_primary = cand;
                break;
            }
        }
    }

    if (!base_font) {
        base_font = io.Fonts->AddFontDefault();
    }

    // 2. Merged Fallback Chain (Dynamic on-demand FreeType rasterization for all Unicode planes)
    //    Covers Extended Latin, Cyrillic, Greek, CJK (Chinese/Japanese/Korean), Arabic, Hebrew,
    //    Thai, Devanagari, Armenian, Georgian, and technical/musical symbols.
    static const char* kFallbackCandidates[] = {
        "assets/fonts/fallback.ttf",
        "assets/fonts/fallback.ttc",
        "/usr/share/fonts/google-noto-vf/NotoSansMono[wght].ttf",
        "/usr/share/fonts/dejavu-sans-fonts/DejaVuSans.ttf",
        "/usr/share/fonts/google-noto-sans-cjk-fonts/NotoSansCJK-Regular.ttc",
        "/usr/share/fonts/google-droid-sans-fonts/DroidSansFallbackFull.ttf",
        "/usr/share/fonts/google-droid-sans-fonts/DroidSansJapanese.ttf",
        "/usr/share/fonts/google-droid-sans-fonts/DroidSansHebrew-Regular.ttf",
        "/usr/share/fonts/google-droid-sans-fonts/DroidKufi-Regular.ttf",
        "/usr/share/fonts/google-droid-sans-fonts/DroidSansThai.ttf",
        "/usr/share/fonts/google-droid-sans-fonts/DroidSansDevanagari-Regular.ttf",
        "/usr/share/fonts/google-droid-sans-fonts/DroidSansArmenian.ttf",
        "/usr/share/fonts/google-droid-sans-fonts/DroidSansGeorgian.ttf",
        "/usr/share/fonts/google-noto-emoji-fonts/NotoEmoji-Regular.ttf"
    };

    for (const char* fb_path : kFallbackCandidates) {
        if (!file_ok(fb_path) || chosen_primary == fb_path) {
            continue;
        }
        ImFontConfig merge_cfg;
        merge_cfg.MergeMode   = true;
        merge_cfg.OversampleH = 1;
        merge_cfg.OversampleV = 1;
        io.Fonts->AddFontFromFileTTF(fb_path, base_size_px, &merge_cfg);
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

void draw_visualizer_canvas(ImDrawList* dl, ImVec2 p_min, ImVec2 p_max,
                            const UiState& state, const ThemePalette& pal,
                            MiniVisMode mode, int num_bars) {
    dl->AddRectFilled(p_min, p_max, pal.bg_recessed);
    draw_dashed_rect(dl, p_min, p_max, pal.border_dashed);

    float w = p_max.x - p_min.x - 8.0f;
    float h = p_max.y - p_min.y - 8.0f;
    if (w <= 8.0f || h <= 8.0f) return;

    ImVec2 inner_min(p_min.x + 4.0f, p_min.y + 4.0f);
    ImVec2 inner_max(p_max.x - 4.0f, p_max.y - 4.0f);

    // Subtle horizontal dB grid lines
    for (int g = 1; g <= 3; ++g) {
        float y = inner_min.y + (h * g) / 4.0f;
        dl->AddLine(ImVec2(inner_min.x, y), ImVec2(inner_max.x, y),
                    (pal.border_subtle & 0x00FFFFFF) | 0x44000000, 1.0f);
    }

    if (mode == MiniVisMode::Spectrum || mode == MiniVisMode::Both) {
        int bars = std::clamp(num_bars, 8, 64);
        float step = w / static_cast<float>(bars);
        float bar_w = std::max(2.0f, step - 2.0f);

        for (int i = 0; i < bars; ++i) {
            int src_idx = (i * 64) / bars;
            float val = state.spectrum_bars[src_idx];
            float peak = state.spectrum_peaks[src_idx];

            float x0 = inner_min.x + i * step;
            float x1 = x0 + bar_w;
            float y_top = inner_max.y - val * (h - 4.0f);
            float y_peak = inner_max.y - peak * (h - 4.0f);

            dl->AddRectFilledMultiColor(
                ImVec2(x0, y_top),
                ImVec2(x1, inner_max.y),
                pal.vis_bar_high, pal.vis_bar_high,
                pal.vis_bar_low, pal.vis_bar_low
            );
            dl->AddLine(ImVec2(x0, y_peak), ImVec2(x1, y_peak), pal.vis_peak, 1.5f);
        }
    }

    if (mode == MiniVisMode::Oscilloscope || mode == MiniVisMode::Both) {
        constexpr int kPoints = 128;
        ImVec2 pts[kPoints];
        float mid_y = (inner_min.y + inner_max.y) * 0.5f;
        float half_h = (inner_max.y - inner_min.y) * 0.45f;

        if (state.audio_engine) {
            for (int i = 0; i < kPoints; ++i) {
                float t = static_cast<float>(i) / static_cast<float>(kPoints - 1);
                int src_idx = (i * 255) / (kPoints - 1);
                float sample = std::clamp(state.scope_samples[src_idx], -1.0f, 1.0f);
                pts[i] = ImVec2(inner_min.x + t * w, mid_y - sample * half_h);
            }
        } else {
            float amp = (state.playback_status == PlaybackStatus::Playing) ? (h * 0.36f) : (h * 0.03f);
            for (int i = 0; i < kPoints; ++i) {
                float t = static_cast<float>(i) / static_cast<float>(kPoints - 1);
                float phase = static_cast<float>(state.anim_time_sec * 10.0) + t * 12.566f;
                float wave = 0.65f * std::sin(phase) +
                             0.25f * std::sin(phase * 2.3f - static_cast<float>(state.anim_time_sec * 4.0)) +
                             0.10f * std::cos(phase * 5.1f);
                pts[i] = ImVec2(inner_min.x + t * w, mid_y + wave * amp);
            }
        }
        dl->AddPolyline(pts, kPoints, pal.accent_primary, ImDrawFlags_None, 1.6f);
    }
}

void draw_album_art_box(ImDrawList* dl, ImVec2 p_min, ImVec2 p_max,
                        const UiTrack* track, const ThemePalette& pal,
                        double anim_time, bool is_playing,
                        ImTextureID cover_tex) {
    dl->AddRectFilled(p_min, p_max, pal.bg_recessed);
    draw_dashed_rect(dl, p_min, p_max, pal.border_dashed);

    if (cover_tex != ImTextureID_Invalid) {
        dl->AddImage(cover_tex,
                     ImVec2(p_min.x + 2.0f, p_min.y + 2.0f),
                     ImVec2(p_max.x - 2.0f, p_max.y - 2.0f));
        return;
    }

    ImVec2 center((p_min.x + p_max.x) * 0.5f, (p_min.y + p_max.y) * 0.5f);
    float radius = std::min(p_max.x - p_min.x, p_max.y - p_min.y) * 0.36f;

    // Vinyl / CD disc rings
    dl->AddCircleFilled(center, radius, pal.bg_header, 36);
    dl->AddCircle(center, radius, pal.border_strong, 36, 1.5f);
    dl->AddCircle(center, radius * 0.72f, pal.border_subtle, 32, 1.0f);
    dl->AddCircleFilled(center, radius * 0.32f, pal.accent_primary, 24);
    dl->AddCircleFilled(center, radius * 0.10f, pal.bg_recessed, 16);

    // Animated groove reflection marker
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
