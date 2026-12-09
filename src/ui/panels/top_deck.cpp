#include "ui/app_window.hpp"
#include "audio/audio_engine.hpp"
#include "ui/widgets/popup_helpers.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <imgui.h>
#include <imgui_internal.h>

namespace xcm {

// =============================================================================
// 2. TOP DECK: MAIN PLAYER & MONITORING SHELL (155px base height, scaled by ui_scale)
//    Grid: 280px | 1fr | 220px | 400px (+100px wider Now Playing per v0.2.1 spec)
// =============================================================================
void AppWindow::render_top_deck(float width, const ThemePalette& pal) {
    const float s           = state_.ui_scale;
    const float kDeckHeight = std::round(155.0f * s);
    const float base_w      = width / std::max(0.5f, s);
    // Adapt fixed columns smoothly on compact screens (1024x768 XGA / 1280x800 WXGA)
    const float compact_t   = std::clamp((base_w - 980.0f) / (1320.0f - 980.0f), 0.0f, 1.0f);
    const float kCol2A      = std::round((256.0f + 24.0f * compact_t) * s);
    const float kCol2C      = std::round((208.0f + 12.0f * compact_t) * s);
    const float kCol2D      = std::round((336.0f + 64.0f * compact_t) * s);
    const float kCol2B      = std::max(std::round(150.0f * s), width - kCol2A - kCol2C - kCol2D);

    // Top Deck outer shell uses pal.bg_panel (translucent Aero glass chrome in Windows 7 Aero!)
    ImGui::PushStyleColor(ImGuiCol_ChildBg, pal.bg_panel);
    ImGui::BeginChild("##TopDeck", ImVec2(width, kDeckHeight), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 deck_min = ImGui::GetWindowPos();
    ImVec2 deck_max(deck_min.x + width, deck_min.y + kDeckHeight);
    if (pal.double_bevel || pal.diagonal_streaks) {
        draw_aero_glass_bevel(dl, deck_min, deck_max, 0.0f,
                              false, pal.diagonal_streaks,
                              pal.bevel_inner_color, pal.bevel_outer_color);
    }

    // 2A. Transport, Volume & Seek (280px base)
    ImGui::SetCursorPos(ImVec2(0.0f, 0.0f));
    render_top_deck_transport(kCol2A, kDeckHeight, pal);

    // 2B. Track Info, Time & Spectrum Analyzer (1fr)
    ImGui::SetCursorPos(ImVec2(kCol2A, 0.0f));
    render_top_deck_center(kCol2B, kDeckHeight, pal);

    // 2C. Streamlined 2-Tab Panel: [EQ] | [Options] (220px base)
    ImGui::SetCursorPos(ImVec2(kCol2A + kCol2B, 0.0f));
    render_top_deck_tabs(kCol2C, kDeckHeight, pal);

    // 2D. Album Art / File Info Display (400px base)
    ImGui::SetCursorPos(ImVec2(kCol2A + kCol2B + kCol2C, 0.0f));
    render_top_deck_now_playing(kCol2D, kDeckHeight, pal);

    // Column dividers (1px solid) & Bottom 2px solid border matching UI_prototype.html
    dl->AddLine(ImVec2(deck_min.x + kCol2A, deck_min.y),
                ImVec2(deck_min.x + kCol2A, deck_max.y), pal.border_strong, 1.0f);
    dl->AddLine(ImVec2(deck_min.x + kCol2A + kCol2B, deck_min.y),
                ImVec2(deck_min.x + kCol2A + kCol2B, deck_max.y), pal.border_strong, 1.0f);
    dl->AddLine(ImVec2(deck_min.x + kCol2A + kCol2B + kCol2C, deck_min.y),
                ImVec2(deck_min.x + kCol2A + kCol2B + kCol2C, deck_max.y), pal.border_strong, 1.0f);
    dl->AddLine(ImVec2(deck_min.x, deck_max.y - 1.0f),
                ImVec2(deck_max.x, deck_max.y - 1.0f), pal.border_strong, 2.0f);

    ImGui::EndChild();
    ImGui::PopStyleColor();
}

void AppWindow::render_top_deck_transport(float width, float height, const ThemePalette& pal) {
    const float s = state_.ui_scale;
    ImGui::PushStyleColor(ImGuiCol_ChildBg, IM_COL32(0, 0, 0, 0));
    ImGui::BeginChild("##TopDeck2A", ImVec2(width, height), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 p0 = ImGui::GetWindowPos();

    // Box 1: Transport Controls ([Prev] [Play/Pause] [Stop] [Next] [Eject])
    ImVec2 b1_min(p0.x + 8.0f * s, p0.y + 8.0f * s);
    ImVec2 b1_max(p0.x + width - 8.0f * s, p0.y + 54.0f * s);
    dl->AddRectFilled(b1_min, b1_max, pal.bg_recessed);
    draw_dashed_rect(dl, b1_min, b1_max, pal.border_dashed);

    ImVec2 ts_hdr = ImGui::CalcTextSize("Transport Controls");
    dl->AddText(ImVec2(b1_min.x + std::floor(((b1_max.x - b1_min.x) - ts_hdr.x) * 0.5f), b1_min.y + 3.0f * s),
                pal.text_secondary, "Transport Controls");

    const float inner_pad = std::round(5.0f * s);
    const float btn_sp    = std::round(3.0f * s);
    const float avail_b1  = std::max(100.0f, (b1_max.x - b1_min.x) - inner_pad * 2.0f - btn_sp * 4.0f);
    const float play_w    = std::round(avail_b1 * 0.24f);
    const float side_w    = std::floor((avail_b1 - play_w) * 0.25f);
    const float tr_btn_h  = std::round(22.0f * s);

    ImGui::SetCursorPos(ImVec2(8.0f * s + inner_pad, 25.0f * s));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(btn_sp, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(std::round(2.0f * s), 0.0f));

    if (ImGui::Button("Prev", ImVec2(side_w, tr_btn_h))) {
        state_.transport_prev();
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Previous Track (P / Ctrl+Left)");

    ImGui::SameLine();
    const bool is_playing = (state_.playback_status == PlaybackStatus::Playing);
    const bool is_paused  = (state_.playback_status == PlaybackStatus::Paused);
    const char* play_pause_btn_label = is_playing ? "Pause##PlayPauseBtn" : "Play##PlayPauseBtn";
    if (is_playing) {
        ImGui::PushStyleColor(ImGuiCol_Button, pal.accent_primary);
        ImGui::PushStyleColor(ImGuiCol_Text, pal.text_on_accent);
    } else if (is_paused) {
        ImGui::PushStyleColor(ImGuiCol_Button, pal.accent_secondary);
        ImGui::PushStyleColor(ImGuiCol_Text, pal.text_on_accent);
    }
    if (ImGui::Button(play_pause_btn_label, ImVec2(play_w, tr_btn_h))) {
        state_.transport_play_pause_toggle();
    }
    if (is_playing || is_paused) {
        ImGui::PopStyleColor(2);
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Play / Pause Toggle (Space)");

    ImGui::SameLine();
    if (ImGui::Button("Stop", ImVec2(side_w, tr_btn_h))) {
        state_.transport_stop();
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Stop Playback (S)");

    ImGui::SameLine();
    if (ImGui::Button("Next", ImVec2(side_w, tr_btn_h))) {
        state_.transport_next();
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", state_.autodj_enabled
                                    ? "Next Track — Skip to AutoDJ Out-Cue (N / Ctrl+Right)"
                                    : "Next Track (N / Ctrl+Right)");
    }

    ImGui::SameLine();
    if (ImGui::Button("Eject", ImVec2(side_w, tr_btn_h))) {
        state_.workspace_tab = WorkspaceTab::BrowserFileInfo;
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Open File Browser (E / Ctrl+O)");

    // Box 2: Volume Slider (flex: 2) & Pan / Bal (flex: 1)
    const float row_w    = width - 16.0f * s;
    const float vol_box_w = std::round((row_w - 6.0f * s) * 0.63f);
    ImVec2 b2_vol_min(p0.x + 8.0f * s, p0.y + 60.0f * s);
    ImVec2 b2_vol_max(b2_vol_min.x + vol_box_w, p0.y + 96.0f * s);
    ImVec2 b2_pan_min(b2_vol_max.x + 6.0f * s, p0.y + 60.0f * s);
    ImVec2 b2_pan_max(p0.x + width - 8.0f * s, p0.y + 96.0f * s);

    dl->AddRectFilled(b2_vol_min, b2_vol_max, pal.bg_recessed);
    draw_dashed_rect(dl, b2_vol_min, b2_vol_max, pal.border_dashed);
    dl->AddRectFilled(b2_pan_min, b2_pan_max, pal.bg_recessed);
    draw_dashed_rect(dl, b2_pan_min, b2_pan_max, pal.border_dashed);

    const float sl_h_pad = std::round(3.0f * s);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(std::round(4.0f * s), sl_h_pad));
    ImGui::SetCursorPos(ImVec2(13.0f * s, 68.0f * s));
    ImGui::SetNextItemWidth(std::max(40.0f, vol_box_w - 10.0f * s));
    ImGui::SliderFloat("##VolSlider", &state_.volume_pct, 0.0f, 100.0f, "Vol: %.0f%%");

    ImGui::SetCursorPos(ImVec2((b2_pan_min.x - p0.x) + 5.0f * s, 68.0f * s));
    ImGui::SetNextItemWidth(std::max(36.0f, (b2_pan_max.x - b2_pan_min.x) - 10.0f * s));
    ImGui::SliderFloat("##PanSlider", &state_.pan_balance, -1.0f, 1.0f, "Pan: %+.1f");
    if (ImGui::IsItemHovered()) {
        if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
            state_.pan_balance = 0.0f;
            ImGui::ClearActiveID();
        }
        ImGui::SetTooltip("Balance: %+.2f (Double-click reset)", state_.pan_balance);
    }

    // Box 3: Seek Bar (Scrubber) & [Shuffle] [Repeat]
    ImVec2 b3_min(p0.x + 8.0f * s, p0.y + 102.0f * s);
    ImVec2 b3_max(p0.x + width - 8.0f * s, p0.y + height - 8.0f * s);
    dl->AddRectFilled(b3_min, b3_max, pal.bg_recessed);
    draw_dashed_rect(dl, b3_min, b3_max, pal.border_dashed);

    const UiTrack* cur = state_.current_track();
    float dur = cur ? static_cast<float>(cur->duration_sec) : 240.0f;
    float seek_val = state_.seek_bar_dragging
                         ? state_.seek_preview_sec
                         : static_cast<float>(state_.elapsed_sec);

    const float shuf_w = std::max(std::round(42.0f * s), ImGui::CalcTextSize("Shuf").x + std::round(8.0f * s));
    const float rep_w  = std::max(std::round(46.0f * s), ImGui::CalcTextSize("Rep:A").x + std::round(8.0f * s));
    const float seek_w = std::max(48.0f * s, (b3_max.x - b3_min.x) - 10.0f * s - shuf_w - rep_w - btn_sp * 2.0f);

    ImGui::SetCursorPos(ImVec2(13.0f * s, 113.0f * s));
    ImGui::SetNextItemWidth(seek_w);
    ImGui::SliderFloat("##SeekBar", &seek_val, 0.0f, std::max(1.0f, dur), "Seek");
    ImGui::PopStyleVar(); // sl_h_pad FramePadding
    if (ImGui::IsItemActive()) {
        state_.seek_bar_dragging = true;
        state_.seek_preview_sec  = std::clamp(seek_val, 0.0f, std::max(1.0f, dur));
    }
    if (ImGui::IsItemDeactivatedAfterEdit() || (state_.seek_bar_dragging && !ImGui::IsItemActive())) {
        state_.transport_seek(static_cast<double>(state_.seek_preview_sec));
        state_.seek_bar_dragging = false;
    }

    ImGui::SameLine();
    ImGui::SetCursorPosY(113.0f * s);
    const bool shuf_active = state_.shuffle_enabled;
    if (shuf_active) {
        ImGui::PushStyleColor(ImGuiCol_Button, pal.accent_primary);
        ImGui::PushStyleColor(ImGuiCol_Text, pal.text_on_accent);
    }
    if (ImGui::Button("Shuf", ImVec2(shuf_w, tr_btn_h))) {
        state_.shuffle_enabled = !state_.shuffle_enabled;
        state_.reset_shuffle_history();
    }
    if (shuf_active) ImGui::PopStyleColor(2);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Shuffle Mode (M)");

    ImGui::SameLine();
    ImGui::SetCursorPosY(113.0f * s);
    const char* rep_label = (state_.repeat_mode == RepeatMode::One) ? "Rep:1" :
                            (state_.repeat_mode == RepeatMode::All) ? "Rep:A" : "Rep:0";
    const bool rep_active = (state_.repeat_mode != RepeatMode::Off);
    if (rep_active) {
        ImGui::PushStyleColor(ImGuiCol_Button, pal.accent_secondary);
        ImGui::PushStyleColor(ImGuiCol_Text, pal.text_on_accent);
    }
    if (ImGui::Button(rep_label, ImVec2(rep_w, tr_btn_h))) {
        state_.repeat_mode = static_cast<RepeatMode>((static_cast<int>(state_.repeat_mode) + 1) % 3);
    }
    if (rep_active) ImGui::PopStyleColor(2);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Cycle Repeat Mode (R)");

    ImGui::PopStyleVar(2);
    ImGui::EndChild();
    ImGui::PopStyleColor();
}

void AppWindow::render_top_deck_center(float width, float height, const ThemePalette& pal) {
    const float s = state_.ui_scale;
    ImGui::PushStyleColor(ImGuiCol_ChildBg, IM_COL32(0, 0, 0, 0));
    ImGui::BeginChild("##TopDeck2B", ImVec2(width, height), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 p0 = ImGui::GetWindowPos();

    const UiTrack* cur = state_.current_track();

    // Top Box: Scrolling Track Title Marquee (Artist - Title - Album)
    ImVec2 mq_min(p0.x + 8.0f * s, p0.y + 8.0f * s);
    ImVec2 mq_max(p0.x + width - 8.0f * s, p0.y + 36.0f * s);
    dl->AddRectFilled(mq_min, mq_max, pal.bg_recessed);
    draw_dashed_rect(dl, mq_min, mq_max, pal.border_dashed);

    std::string marquee_str = cur
        ? (cur->artist + "  —  " + cur->title + "  [" + cur->album + "]  ***  ")
        : "xcMusic Ready  —  Double-click a track in Media Library or Browser to play  ***  ";

    const float clip_min_x = mq_min.x + 6.0f * s;
    const float clip_max_x = mq_max.x - 6.0f * s;
    const float box_w      = std::max(1.0f, clip_max_x - clip_min_x);
    dl->PushClipRect(ImVec2(clip_min_x, mq_min.y + 2.0f * s), ImVec2(clip_max_x, mq_max.y - 2.0f * s), true);

    ImVec2 text_sz = ImGui::CalcTextSize(marquee_str.c_str());
    const float text_w = std::max(1.0f, text_sz.x);
    const float text_y = mq_min.y + (28.0f * s - text_sz.y) * 0.5f;

    if (state_.playback_status == PlaybackStatus::Stopped) {
        dl->AddText(ImVec2(clip_min_x + 2.0f * s, text_y), pal.text_primary, marquee_str.c_str());
    } else {
        const float stride    = std::max(text_w, box_w);
        const float speed_px  = 38.0f * s;
        const float scroll_px = std::fmod(static_cast<float>(state_.marquee_scroll_sec * speed_px), stride);
        for (float x = clip_min_x - scroll_px; x < clip_max_x; x += stride) {
            dl->AddText(ImVec2(x, text_y), pal.text_primary, marquee_str.c_str());
        }
    }
    dl->PopClipRect();

    // Bottom Row: [Digital Clock (120px)] | [Spectrum Analyzer / Oscilloscope (1fr)] | [Stream Specs (110px)]
    const float row_top = p0.y + 42.0f * s;
    const float row_bot = p0.y + height - 8.0f * s;
    const float clk_w   = std::round(120.0f * s);
    const float spc_w   = std::round(110.0f * s);
    const float vis_w   = std::max(48.0f * s, (width - 16.0f * s) - clk_w - spc_w - 12.0f * s);

    // 1. Digital Clock Box
    ImVec2 clk_min(p0.x + 8.0f * s, row_top);
    ImVec2 clk_max(clk_min.x + clk_w, row_bot);
    dl->AddRectFilled(clk_min, clk_max, pal.bg_recessed);
    draw_dashed_rect(dl, clk_min, clk_max, pal.border_dashed);

    dl->AddText(ImVec2(clk_min.x + 14.0f * s, clk_min.y + 10.0f * s), pal.text_secondary, "Digital Clock");
    const double total_dur    = cur ? cur->duration_sec : 0.0;
    const double disp_elapsed = state_.seek_bar_dragging
                                    ? static_cast<double>(state_.seek_preview_sec)
                                    : state_.elapsed_sec;
    std::string elapsed_str = state_.clock_show_remaining
                                  ? UiState::format_time(total_dur - disp_elapsed, true)
                                  : UiState::format_time(disp_elapsed, false);
    std::string total_str = UiState::format_time(total_dur, false);
    std::string clock_readout = elapsed_str + " / " + total_str;
    dl->AddText(ImVec2(clk_min.x + 10.0f * s, clk_min.y + 36.0f * s), pal.accent_primary, clock_readout.c_str());

    const bool is_buffering = (state_.audio_engine && state_.audio_engine->is_remote_buffering());
    const char* status_badge = state_.seek_bar_dragging
                                   ? "[SEEKING]"
                                   : is_buffering
                                         ? "[BUFFERING]"
                                         : (state_.playback_status == PlaybackStatus::Playing) ? "[PLAYING]" :
                                           (state_.playback_status == PlaybackStatus::Paused)  ? "[PAUSED]"  : "[STOPPED]";
    dl->AddText(ImVec2(clk_min.x + 22.0f * s, clk_min.y + 64.0f * s), pal.accent_secondary, status_badge);

    ImGui::SetCursorPos(ImVec2(8.0f * s, 42.0f * s));
    if (ImGui::InvisibleButton("##ClockToggleBtn", ImVec2(clk_w, row_bot - row_top))) {
        state_.clock_show_remaining = !state_.clock_show_remaining;
    }

    // 2. Built-in Spectrum Analyzer / Oscilloscope Area
    ImVec2 vis_min(clk_max.x + 6.0f * s, row_top);
    ImVec2 vis_max(vis_min.x + vis_w, row_bot);
    draw_visualizer_canvas(dl, vis_min, vis_max, state_, pal, state_.mini_vis_mode, 24);

    const char* vis_label = (state_.mini_vis_mode == MiniVisMode::Spectrum) ? "Spectrum (Click)" : "Scope (Click)";
    const ImVec4 vbg = ImGui::ColorConvertU32ToFloat4(pal.bg_vis_canvas);
    const float vis_lum = 0.299f * vbg.x + 0.587f * vbg.y + 0.114f * vbg.z;
    const ImU32 vis_lbl_col = (vis_lum < 0.35f && pal.light_content) ? IM_COL32(184, 212, 238, 220) : pal.text_secondary;
    dl->AddText(ImVec2(vis_min.x + 6.0f * s, vis_min.y + 5.0f * s), vis_lbl_col, vis_label);

    ImGui::SetCursorPos(ImVec2(clk_w + 14.0f * s, 42.0f * s));
    if (ImGui::InvisibleButton("##VisModeCycleBtn", ImVec2(vis_w, row_bot - row_top))) {
        state_.mini_vis_mode = (state_.mini_vis_mode == MiniVisMode::Spectrum)
                                   ? MiniVisMode::Oscilloscope
                                   : MiniVisMode::Spectrum;
    }

    // 3. Stream Specs Box (110px base)
    ImVec2 spc_min(vis_max.x + 6.0f * s, row_top);
    ImVec2 spc_max(spc_min.x + spc_w, row_bot);
    dl->AddRectFilled(spc_min, spc_max, pal.bg_recessed);
    draw_dashed_rect(dl, spc_min, spc_max, pal.border_dashed);

    dl->AddText(ImVec2(spc_min.x + 8.0f * s, spc_min.y + 6.0f * s), pal.text_primary, "Stream Specs");
    char spec_buf[128];
    if (cur) {
        std::snprintf(spec_buf, sizeof(spec_buf), "%d kbps\n%d kHz\n%s\n%.1f BPM (%s)",
                      cur->bitrate_kbps,
                      cur->sample_rate_hz / 1000,
                      (cur->channels == 2) ? "Stereo" : "Mono",
                      cur->bpm,
                      UiState::camelot_key_name(cur->camelot_key));
    } else {
        std::snprintf(spec_buf, sizeof(spec_buf), "--- kbps\n44 kHz\nStereo");
    }
    dl->AddText(ImVec2(spc_min.x + 8.0f * s, spc_min.y + 26.0f * s), pal.text_secondary, spec_buf);

    ImGui::EndChild();
    ImGui::PopStyleColor();
}

void AppWindow::render_top_deck_tabs(float width, float height, const ThemePalette& pal) {
    const float s = state_.ui_scale;
    // Streamlined Column 2C: glossy translucent Aero glass tab strip on top + crisp pal.bg_content body below
    ImGui::PushStyleColor(ImGuiCol_ChildBg, IM_COL32(0, 0, 0, 0));
    ImGui::BeginChild("##TopDeck2C", ImVec2(width, height), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar);
    ImGui::PopStyleColor();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 p0 = ImGui::GetWindowPos();

    // 22px Top Tab Strip: [EQ] | [Options] (Themes moved to View -> Themes in Phase 12)
    const float tab_h = std::round(22.0f * s);
    const float tab_w = std::floor(width * 0.5f);
    dl->AddRectFilled(p0, ImVec2(p0.x + width, p0.y + tab_h), pal.bg_header);
    dl->AddRectFilled(ImVec2(p0.x, p0.y + tab_h), ImVec2(p0.x + width, p0.y + height), pal.bg_content);
    if (pal.glossy_headers || pal.double_bevel) {
        draw_aero_glass_bevel(dl, p0, ImVec2(p0.x + width, p0.y + tab_h), 0.0f,
                              pal.glossy_headers, false,
                              pal.bevel_inner_color, pal.bevel_outer_color);
    }

    ImGui::SetCursorPos(ImVec2(0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(2.0f * s, 0.0f));

    const bool glass_tabs = (pal.translucent_window && pal.light_content);
    auto draw_top_tab = [&](const char* label, TopDeckRightTab tab_id, float w) {
        const bool active = (state_.top_deck_tab == tab_id);
        if (active) {
            ImGui::PushStyleColor(ImGuiCol_Button, pal.bg_active_tab);
            ImGui::PushStyleColor(ImGuiCol_Text, glass_tabs ? pal.text_chrome : pal.text_primary);
        } else if (glass_tabs) {
            ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(255, 255, 255, 24));
            ImGui::PushStyleColor(ImGuiCol_Text, pal.text_chrome);
        }
        if (ImGui::Button(label, ImVec2(w, tab_h))) {
            state_.top_deck_tab = tab_id;
        }
        if (active || glass_tabs) {
            ImGui::PopStyleColor(2);
        }
    };

    draw_top_tab("[EQ]", TopDeckRightTab::Equalizer, tab_w);
    ImGui::SameLine();
    draw_top_tab("[Options]", TopDeckRightTab::Options, width - tab_w);
    ImGui::PopStyleVar(2);

    dl->AddLine(ImVec2(p0.x, p0.y + tab_h), ImVec2(p0.x + width, p0.y + tab_h), pal.border_strong, 1.0f);

    // Tab Body
    ImGui::SetCursorPos(ImVec2(7.0f * s, 26.0f * s));
    if (state_.top_deck_tab == TopDeckRightTab::Equalizer) {
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(4.0f * s, 2.0f * s));
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(4.0f * s, 1.0f * s));

        const bool eq_on = state_.eq_enabled;
        if (eq_on) {
            ImGui::PushStyleColor(ImGuiCol_Button, pal.accent_secondary);
            ImGui::PushStyleColor(ImGuiCol_Text, pal.text_on_accent);
        }
        if (ImGui::SmallButton("On")) {
            state_.set_eq_enabled(!state_.eq_enabled);
        }
        if (eq_on) ImGui::PopStyleColor(2);

        ImGui::SameLine();
        const bool eq_auto = state_.eq_auto;
        if (eq_auto) {
            ImGui::PushStyleColor(ImGuiCol_Button, pal.accent_primary);
            ImGui::PushStyleColor(ImGuiCol_Text, pal.text_on_accent);
        }
        if (ImGui::SmallButton("Auto")) {
            state_.eq_auto = !state_.eq_auto;
            state_.mark_session_dirty();
        }
        if (eq_auto) ImGui::PopStyleColor(2);

        ImGui::SameLine();
        if (ImGui::SmallButton("Presets")) {
            ImGui::OpenPopup("EQPresetsPopup");
        }
        const ImVec2 pre_min = ImGui::GetItemRectMin();
        const ImVec2 pre_max = ImGui::GetItemRectMax();
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.0f * s, 6.0f * s));
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8.0f * s, 5.0f * s));
        if (begin_aligned_dropdown("EQPresetsPopup", pre_min, pre_max, false)) {
            static const char* kPresetNames[] = {"Flat", "Electronic / Club", "Rock", "Bass Boost", "Vocal Presence", "Classical"};
            for (int i = 0; i < 6; ++i) {
                if (ImGui::MenuItem(kPresetNames[i], nullptr, state_.eq_preset_idx == i)) {
                    state_.apply_eq_preset(i);
                }
            }
            ImGui::EndPopup();
        }
        ImGui::PopStyleVar(2);

        // Preamp + 10 Frequency Sliders (synchronized atomically into AudioEngine at DSP block boundaries)
        const float pad_x      = std::round(5.0f * s);
        const float avail_eq_w = std::max(110.0f, width - 2.0f * pad_x);
        const float slider_gap = std::max(2.0f, std::floor(3.5f * s));
        const float slider_w   = std::max(8.0f, std::floor((avail_eq_w - 10.0f * slider_gap) / 11.0f));
        const float slider_h   = std::max(44.0f, height - std::round(69.0f * s));
        const float total_eq_w = 11.0f * slider_w + 10.0f * slider_gap;
        const float start_eq_x = std::floor((width - total_eq_w) * 0.5f);

        ImGui::SetCursorPos(ImVec2(start_eq_x, std::round(48.0f * s)));
        ImGui::PushID("EQSliders");
        {
            static const char* kShortLabels[11] = {
                "Pre", "31", "62", "125", "250", "500", "1k", "2k", "4k", "8k", "16k"
            };
            const float lbl_y = p0.y + height - std::max(13.0f, std::round(17.0f * s));
            ImFont* eq_font   = ImGui::GetFont();
            const float lbl_sz = std::max(8.0f, std::min(ImGui::GetFontSize(), slider_w * 0.92f));

            auto draw_slider_lbl = [&](int col_idx) {
                const float col_cx = p0.x + start_eq_x + static_cast<float>(col_idx) * (slider_w + slider_gap) + slider_w * 0.5f;
                const char* txt = (col_idx == 0 && slider_w < 13.0f) ? "P" : kShortLabels[col_idx];
                const ImVec2 tsz = eq_font->CalcTextSizeA(lbl_sz, 100.0f, 0.0f, txt);
                dl->AddText(eq_font, lbl_sz, ImVec2(std::floor(col_cx - tsz.x * 0.5f), lbl_y), pal.text_secondary, txt);
            };

            float pre = state_.eq_preamp_db;
            if (ImGui::VSliderFloat("##Pre", ImVec2(slider_w, slider_h), &pre, -12.0f, 12.0f, "")) {
                state_.set_eq_preamp_db(pre);
            }
            if (ImGui::IsItemHovered()) {
                if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
                    state_.set_eq_preamp_db(0.0f);
                    ImGui::ClearActiveID();
                }
                ImGui::SetTooltip("Preamp: %+.1f dB (Double-click reset)", state_.eq_preamp_db);
            }
            draw_slider_lbl(0);

            static const char* kBandNames[XCM_EQ_BAND_COUNT] = {
                "31Hz", "62Hz", "125Hz", "250Hz", "500Hz", "1kHz", "2kHz", "4kHz", "8kHz", "16kHz"
            };
            for (size_t b = 0; b < XCM_EQ_BAND_COUNT; ++b) {
                ImGui::SameLine(0.0f, slider_gap);
                ImGui::PushID(static_cast<int>(b));
                float g = state_.eq_bands_db[b];
                if (ImGui::VSliderFloat("##B", ImVec2(slider_w, slider_h), &g, -12.0f, 12.0f, "")) {
                    state_.set_eq_band_gain(b, g);
                }
                if (ImGui::IsItemHovered()) {
                    if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
                        g = 0.0f;
                        state_.set_eq_band_gain(b, 0.0f);
                        ImGui::ClearActiveID();
                    }
                    ImGui::SetTooltip("%s: %+.1f dB (Double-click reset)", kBandNames[b], g);
                }
                ImGui::PopID();
                draw_slider_lbl(static_cast<int>(b) + 1);
            }
        }
        ImGui::PopID();
        ImGui::PopStyleVar(2);

    } else {
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(5.0f * s, std::round(2.0f * s)));
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(4.0f * s, std::round(1.0f * s)));
#ifdef _WIN32
        static const char* kBackends[] = {"Out: WASAPI", "Out: DirectSound", "Out: WinMM"};
#else
        static const char* kBackends[] = {"Out: PipeWire", "Out: PulseAudio", "Out: ALSA Direct"};
#endif
        ImGui::SetCursorPosX(7.0f * s);
        ImGui::SetNextItemWidth(width - 14.0f * s);
        if (ImGui::Combo("##Backend", &state_.audio_backend_idx, kBackends, 3)) {
            state_.apply_audio_output_settings();
        }
        if (ImGui::IsItemHovered()) {
            const std::string active_be = state_.audio_engine ? state_.audio_engine->active_backend_name() : "Offline";
            ImGui::SetTooltip("Select live audio output backend (reconfigures device without losing position).\nActive backend: %s", active_be.c_str());
        }

        ImGui::SetCursorPosX(7.0f * s);
        ImGui::SetNextItemWidth(width - 14.0f * s);
        if (ImGui::SliderInt("##Latency", &state_.buffer_latency_ms, 4, 40, "Buffer: %d ms")) {
            state_.mark_session_dirty();
        }
        if (ImGui::IsItemDeactivatedAfterEdit()) {
            state_.apply_audio_output_settings();
        }
        if (ImGui::IsItemHovered()) {
            const uint32_t period_fr = state_.audio_engine
                                           ? state_.audio_engine->configured_period_frames()
                                           : AudioEngine::compute_period_size_frames(48000.0f, state_.buffer_latency_ms);
            ImGui::SetTooltip("Target audio output buffer latency (applied on release).\nPeriod size: %u frames", period_fr);
        }

        struct ScaleComboItem { int mode; const char* label; };
        static constexpr ScaleComboItem kScaleItems[] = {
            {0, "Scale: Auto (DPI)"},
            {6, "Scale: 75%"},
            {7, "Scale: 85%"},
            {8, "Scale: 90%"},
            {1, "Scale: 100%"},
            {2, "Scale: 125%"},
            {3, "Scale: 150%"},
            {4, "Scale: 175%"},
            {5, "Scale: 200%"}
        };
        const char* cur_scale_lbl = kScaleItems[0].label;
        for (const auto& it : kScaleItems) {
            if (it.mode == state_.ui_scale_mode) {
                cur_scale_lbl = it.label;
                break;
            }
        }
        ImGui::SetCursorPosX(7.0f * s);
        ImGui::SetNextItemWidth(width - 14.0f * s);
        if (ImGui::BeginCombo("##UIScaleMode", cur_scale_lbl)) {
            for (const auto& it : kScaleItems) {
                const bool sel = (state_.ui_scale_mode == it.mode);
                if (ImGui::Selectable(it.label, sel)) {
                    state_.ui_scale_mode = it.mode;
                    state_.mark_session_dirty();
                }
                if (sel) ImGui::SetItemDefaultFocus();
            }
            ImGui::EndCombo();
        }

        // Standard Queue Crossfade (0..12s, active exclusively outside AutoDJ mode)
        ImGui::SetCursorPosX(7.0f * s);
        ImGui::SetNextItemWidth(width - 14.0f * s);
        ImGui::BeginDisabled(state_.autodj_enabled);
        const char* xfade_fmt = (state_.standard_crossfade_sec < 0.05f)
                                    ? "Crossfade: Off"
                                    : "Crossfade: %.1f s";
        if (ImGui::SliderFloat("##StdCrossfade", &state_.standard_crossfade_sec, 0.0f, 12.0f, xfade_fmt)) {
            if (state_.standard_crossfade_sec < 0.05f) {
                state_.standard_crossfade_sec = 0.0f;
            }
            if (state_.audio_engine) {
                state_.audio_engine->set_standard_crossfade_sec(state_.standard_crossfade_sec);
            }
        }
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
            if (state_.autodj_enabled) {
                ImGui::SetTooltip("Queue Crossfade is bypassed while AutoDJ is enabled\n(AutoDJ manages beat-matched T1-T4 transitions).");
            } else {
                ImGui::SetTooltip("Smooth equal-power crossfade duration across standard queue track boundaries\n(0.0 s = Off; uses sample-accurate Gapless Playback when Gapless is enabled).");
            }
        }

        ImGui::SetCursorPosX(7.0f * s);
        if (ImGui::Checkbox("Gapless", &state_.gapless_playback)) {
            if (state_.audio_engine) {
                state_.audio_engine->set_gapless_enabled(state_.gapless_playback);
            }
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Sample-accurate gapless playback across standard queue tracks\n(active outside AutoDJ when Crossfade is Off).");
        }
        ImGui::SameLine(0.0f, 8.0f * s);
        if (ImGui::Checkbox("ReplayGain", &state_.replaygain_enabled)) {
            state_.sync_active_replaygain();
            state_.mark_session_dirty();
        }
        ImGui::SetCursorPosX(7.0f * s);
        if (ImGui::Checkbox("Tray", &state_.close_to_tray)) {
            state_.mark_session_dirty();
        }
        if (ImGui::IsItemHovered()) {
#ifdef _WIN32
            ImGui::SetTooltip("Close [X] to System Tray: pressing [X] hides the window to the Windows tray\nand keeps playback & media keys running (use Ctrl+Q or Tray menu to quit).");
#else
            ImGui::SetTooltip("Close [X] to System Tray: pressing [X] hides the window to the system tray\nand keeps playback & MPRIS2 running (use Ctrl+Q or Tray menu to quit).");
#endif
        }
        ImGui::SameLine(0.0f, 8.0f * s);
        bool mute_spk = state_.mute_local_speakers;
        if (ImGui::Checkbox("Mute Spk", &mute_spk)) {
            state_.set_local_speakers_muted(mute_spk);
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Mute Local Speakers while keeping Live Radio Broadcast & visualizers at full level.");
        }
        ImGui::PopStyleVar(2);
    }

    ImGui::EndChild();
}

void AppWindow::render_top_deck_now_playing(float width, float height, const ThemePalette& pal) {
    const float s = state_.ui_scale;
    ImGui::PushStyleColor(ImGuiCol_ChildBg, IM_COL32(0, 0, 0, 0));
    ImGui::BeginChild("##TopDeck2D", ImVec2(width, height), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 p0 = ImGui::GetWindowPos();

    const UiTrack* cur = state_.current_track();

    // Left: 135x135 (1:1 Square, scaled) Album Art Box (center-cropped preview; click for full-res uncropped viewer)
    const float art_sz = std::min(std::round(135.0f * s), std::max(80.0f * s, height - 16.0f * s));
    ImVec2 art_min(p0.x + 8.0f * s, p0.y + 8.0f * s);
    ImVec2 art_max(art_min.x + art_sz, p0.y + height - 8.0f * s);
    draw_album_art_box(dl, art_min, art_max, cur, pal, state_.anim_time_sec,
                       state_.playback_status == PlaybackStatus::Playing,
                       cover_art_tex_, state_.cover_art_width, state_.cover_art_height);

    const bool has_clickable_art = (cur != nullptr && state_.cover_art_width > 0 && state_.cover_art_height > 0);
    if (has_clickable_art) {
        ImGui::SetCursorScreenPos(art_min);
        if (ImGui::InvisibleButton("##TopDeckAlbumArtBtn",
                                   ImVec2(std::max(1.0f, art_max.x - art_min.x),
                                          std::max(1.0f, art_max.y - art_min.y)))) {
            state_.open_album_art_viewer(*cur, false);
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            dl->AddRect(art_min, art_max, pal.accent_primary, 0.0f, 0, 2.0f);
            // Subtle bottom-right zoom badge on hover
            const float badge_w = 22.0f * s;
            const float badge_h = 16.0f * s;
            ImVec2 b_min(art_max.x - badge_w - 4.0f * s, art_max.y - badge_h - 4.0f * s);
            ImVec2 b_max(art_max.x - 4.0f * s, art_max.y - 4.0f * s);
            dl->AddRectFilled(b_min, b_max, IM_COL32(10, 14, 22, 195), 2.0f * s);
            dl->AddRect(b_min, b_max, pal.accent_primary, 2.0f * s, 0, 1.0f);
            ImVec2 ts = ImGui::CalcTextSize("[+]");
            dl->AddText(ImVec2(b_min.x + (badge_w - ts.x) * 0.5f, b_min.y + (badge_h - ts.y) * 0.5f),
                        IM_COL32(240, 246, 255, 255), "[+]");

            const int ow = (state_.cover_art_orig_width > 0) ? state_.cover_art_orig_width : state_.cover_art_width;
            const int oh = (state_.cover_art_orig_height > 0) ? state_.cover_art_orig_height : state_.cover_art_height;
            const char* src_lbl = state_.cover_art_source_label.empty()
                                      ? "Artwork"
                                      : state_.cover_art_source_label.c_str();
            ImGui::SetTooltip("Click to view full-size album artwork\nOriginal: %d x %d px  (%s)", ow, oh, src_lbl);
        }
    }

    // Right: Now Playing Details Box
    ImVec2 det_min(art_max.x + 8.0f * s, p0.y + 8.0f * s);
    ImVec2 det_max(p0.x + width - 8.0f * s, p0.y + height - 8.0f * s);
    dl->AddRectFilled(det_min, det_max, pal.bg_recessed);
    draw_dashed_rect(dl, det_min, det_max, pal.border_dashed);

    dl->PushClipRect(ImVec2(det_min.x + 4.0f * s, det_min.y + 4.0f * s), ImVec2(det_max.x - 4.0f * s, det_max.y - 4.0f * s), true);
    dl->AddText(ImVec2(det_min.x + 6.0f * s, det_min.y + 6.0f * s), pal.text_primary, "Now Playing Details");

    if (cur) {
        char info_lines[384];
        std::snprintf(info_lines, sizeof(info_lines),
                      "Artist: %s\nAlbum:  %s\nGenre:  %s\nYear:   %d   (Disc %d, Track %d)",
                      cur->artist.c_str(), cur->album.c_str(), cur->genre.c_str(),
                      cur->year, cur->disc_num, cur->track_num);
        dl->AddText(ImVec2(det_min.x + 6.0f * s, det_min.y + 28.0f * s), pal.text_secondary, info_lines);
    } else {
        dl->AddText(ImVec2(det_min.x + 6.0f * s, det_min.y + 28.0f * s), pal.text_secondary,
                    "Artist: ---\nAlbum:  ---\nGenre:  ---\nYear:   ---");
    }

    // Interactive 5-Star Rating persisted to SQLite (tracked library files only)
    ImGui::SetCursorPos(ImVec2((det_min.x - p0.x) + 6.0f * s, height - 38.0f * s));
    ImGui::AlignTextToFramePadding();
    ImGui::Text("Rating:");
    ImGui::SameLine(0.0f, 4.0f * s);
    const bool can_rate   = (cur && cur->in_library && cur->track_id != 0);
    const int  cur_rating = cur ? cur->rating : 0;
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(1.0f * s, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(2.0f * s, 1.0f * s));
    ImGui::BeginDisabled(!can_rate);
    for (int st = 1; st <= 5; ++st) {
        ImGui::PushID(st);
        const bool lit = (st <= cur_rating);
        ImGui::PushStyleColor(ImGuiCol_Text, lit ? pal.accent_primary : pal.text_secondary);
        if (ImGui::SmallButton(lit ? "*" : ".")) {
            int new_r = (cur_rating == st) ? 0 : st;
            state_.set_current_track_rating(new_r);
        }
        ImGui::PopStyleColor();
        if (st < 5) ImGui::SameLine();
        ImGui::PopID();
    }
    ImGui::EndDisabled();
    if (!can_rate && cur && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip("Ratings are stored for tracked library files only");
    }
    ImGui::PopStyleVar(2);
    dl->PopClipRect();

    ImGui::EndChild();
    ImGui::PopStyleColor();
}

} // namespace xcm
