#include "ui/app_window.hpp"
#include "audio/audio_engine.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <imgui.h>
#include <unordered_set>

namespace xcm {

void AppWindow::render_autodj_tab(float width, float height, const ThemePalette& pal) {
    ImGui::BeginChild("##AutoDJWorkspace", ImVec2(width, height), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p0 = ImGui::GetWindowPos();
    const float s   = state_.ui_scale;
    const float pad = std::round(8.0f * s);
    const float strip_h = std::round(38.0f * s);

    auto scale_alpha = [](ImU32 col, float factor) -> ImU32 {
        ImVec4 c = ImGui::ColorConvertU32ToFloat4(col);
        c.w = std::clamp(c.w * factor, 0.0f, 1.0f);
        return ImGui::ColorConvertFloat4ToU32(c);
    };

    const AutoDjPoolStatus& pool = state_.autodj_pool_status;
    const bool adj_online        = state_.autodj_enabled;
    const bool can_toggle_adj    = adj_online || pool.ready;
    const bool mir_busy          = state_.mir_indexer.is_indexing();

    // -------------------------------------------------------------------------
    // Top Control Strip: Enable AutoDJ (Gated), Mix Pool Selector, [Analyze MIR]
    // -------------------------------------------------------------------------
    ImGui::SetCursorPos(ImVec2(pad, std::round(7.0f * s)));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(std::round(8.0f * s), std::round(4.0f * s)));

    ImGui::BeginDisabled(!can_toggle_adj);
    if (adj_online) {
        ImGui::PushStyleColor(ImGuiCol_Button, pal.accent_secondary);
        ImGui::PushStyleColor(ImGuiCol_Text,   pal.text_on_accent);
    }
    if (ImGui::Button(adj_online ? "[AutoDJ: ONLINE]" : "[Enable AutoDJ]",
                      ImVec2(std::round(142.0f * s), std::round(24.0f * s)))) {
        state_.toggle_autodj_enabled();
    }
    if (adj_online) ImGui::PopStyleColor(2);
    ImGui::EndDisabled();
    if (!can_toggle_adj && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) && !pool.block_reason.empty()) {
        ImGui::SetTooltip("%s", pool.block_reason.c_str());
    }

    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Mix Pool:");
    ImGui::SameLine();
    static const char* kSources[] = {"Current Queue", "Entire Library", "Active Filter View"};
    ImGui::SetNextItemWidth(std::round(142.0f * s));
    int src_idx = state_.autodj_source_idx;
    if (ImGui::Combo("##AutoDJPool", &src_idx, kSources, 3)) {
        state_.set_autodj_source(src_idx);
    }

    ImGui::SameLine();
    ImGui::BeginDisabled(mir_busy || pool.tracked_count == 0);
    const bool need_mir = (pool.pending_or_stale_cnt > 0);
    if (need_mir && !mir_busy) {
        ImGui::PushStyleColor(ImGuiCol_Button, pal.accent_primary);
        ImGui::PushStyleColor(ImGuiCol_Text,   pal.text_on_accent);
    }
    if (ImGui::Button(mir_busy ? "[Analyzing...]" : "[Analyze MIR]",
                      ImVec2(std::round(104.0f * s), std::round(24.0f * s)))) {
        const bool force_reanalyze = ImGui::GetIO().KeyShift;
        state_.trigger_mir_indexing_for_pool(force_reanalyze);
    }
    if (need_mir && !mir_busy) {
        ImGui::PopStyleColor(2);
    }
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        if (mir_busy) {
            ImGui::SetTooltip("MIR analysis running for selected Mix Pool...");
        } else if (pool.tracked_count == 0) {
            ImGui::SetTooltip("No tracked library tracks in the selected Mix Pool.");
        } else if (pool.pending_or_stale_cnt > 0) {
            ImGui::SetTooltip("Analyze %zu pending/outdated track(s) in this Mix Pool (Shift+Click to re-analyze all).",
                              pool.pending_or_stale_cnt);
        } else if (pool.analyzed_compat_count > 0) {
            ImGui::SetTooltip("Upgrade %zu MIR v4 track(s) in this Mix Pool to v5 for M/S Carve (T5), Micro-Loop Riser (T9), and Rhythmic Chop (T10).\n(Shift+Click to re-analyze all.)",
                              pool.analyzed_compat_count);
        } else if (pool.peer_mir_fallback_count > 0) {
            ImGui::SetTooltip("All %zu tracked track(s) in this Mix Pool have up-to-date MIR v5 analysis\n"
                              "(%zu local track(s) using Peer MIR Fallback; Shift+Click to re-analyze locally).",
                              pool.tracked_count, pool.peer_mir_fallback_count);
        } else {
            ImGui::SetTooltip("All %zu tracked track(s) in this Mix Pool have up-to-date MIR v5 analysis (Shift+Click to re-analyze).",
                              pool.tracked_count);
        }
    }

    // Persisted "Allow FX Transitions" toggle (Phase 16: gates T7-T10; auto-gated off for calm sets)
    ImGui::SameLine();
    const bool fx_on = state_.autodj_allow_fx_transitions;
    if (fx_on) {
        ImGui::PushStyleColor(ImGuiCol_Button, pal.accent_primary);
        ImGui::PushStyleColor(ImGuiCol_Text,   pal.text_on_accent);
    }
    if (ImGui::Button(fx_on ? "[FX: ON]" : "[FX: OFF]",
                      ImVec2(std::round(74.0f * s), std::round(24.0f * s)))) {
        state_.set_autodj_allow_fx_transitions(!fx_on);
    }
    if (fx_on) {
        ImGui::PopStyleColor(2);
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Allow FX Transitions (Vinyl Brake, Backspin, Micro-Loop Riser, Rhythmic Chop).\nCurrently %s. Automatically suppressed for calm/ambient tracks.",
                          fx_on ? "ENABLED" : "DISABLED");
    }

    // Pool Readiness & MIR Progress Indicator
    ImGui::SameLine();
    if (mir_busy) {
        const size_t done_c = state_.mir_indexer.tracks_completed();
        const size_t tot_c  = std::max<size_t>(1, state_.mir_indexer.tracks_total());
        const float frac    = std::clamp(static_cast<float>(done_c) / static_cast<float>(tot_c), 0.0f, 1.0f);
        char prog_lbl[96];
        std::snprintf(prog_lbl, sizeof(prog_lbl), "Analyzing Pool: %zu / %zu (%.0f%%)",
                      done_c, tot_c, frac * 100.0f);
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.accent_primary), "%s", prog_lbl);
    } else if (pool.ready) {
        char ready_lbl[160];
        if (pool.analyzed_compat_count > 0 && pool.untracked_count > 0) {
            std::snprintf(ready_lbl, sizeof(ready_lbl), "Pool Ready: %zu (%zu v4, %zu ext)",
                          pool.ready_graph_nodes, pool.analyzed_compat_count, pool.untracked_count);
        } else if (pool.analyzed_compat_count > 0) {
            std::snprintf(ready_lbl, sizeof(ready_lbl), "Pool Ready: %zu tracks (%zu v4 -> v5)",
                          pool.ready_graph_nodes, pool.analyzed_compat_count);
        } else if (pool.untracked_count > 0) {
            std::snprintf(ready_lbl, sizeof(ready_lbl), "Pool Ready: %zu tracks (%zu untracked excluded)",
                          pool.ready_graph_nodes, pool.untracked_count);
        } else {
            std::snprintf(ready_lbl, sizeof(ready_lbl), "Pool Ready: %zu tracks", pool.ready_graph_nodes);
        }
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.accent_secondary), "%s", ready_lbl);
        if (pool.analyzed_compat_count > 0 && ImGui::IsItemHovered()) {
            ImGui::SetTooltip("%zu track(s) use MIR v4 (compatible with T1-T4 & T6-T8).\nClick [Analyze MIR] to upgrade to MIR v5 for T5, T9, and T10.",
                              pool.analyzed_compat_count);
        }
    } else {
        char warn_lbl[128];
        if (pool.tracked_count < 2) {
            std::snprintf(warn_lbl, sizeof(warn_lbl), "Pool Locked: %zu tracked (need >=2)", pool.tracked_count);
        } else if (pool.pending_or_stale_cnt > 0) {
            std::snprintf(warn_lbl, sizeof(warn_lbl), "MIR Needed: %zu / %zu pending",
                          pool.pending_or_stale_cnt, pool.tracked_count);
        } else {
            std::snprintf(warn_lbl, sizeof(warn_lbl), "Pool Locked: %zu / %zu valid",
                          pool.ready_graph_nodes, pool.tracked_count);
        }
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.vis_peak), "%s", warn_lbl);
        if (ImGui::IsItemHovered() && !pool.block_reason.empty()) {
            ImGui::SetTooltip("%s", pool.block_reason.c_str());
        }
    }
    ImGui::PopStyleVar();

    dl->AddLine(ImVec2(p0.x, p0.y + strip_h), ImVec2(p0.x + width, p0.y + strip_h), pal.border_strong, 1.0f);

    // -------------------------------------------------------------------------
    // Dual-Deck Section (Deck A vs Deck B) — Unmodifiable Visual Faders + True MIR Waveforms
    // -------------------------------------------------------------------------
    const float body_avail_h = std::max(160.0f * s, height - strip_h - pad * 3.0f);
    const float deck_h       = std::floor(body_avail_h * 0.49f);
    const float half_w       = std::floor((width - pad * 3.0f) * 0.5f);

    const auto& last_plan      = state_.autodj_planner.last_plan();
    const AutoDjTelemetry& tel = state_.autodj_telemetry;

    const UiTrack* ptr_a = state_.current_track();
    if (!ptr_a && state_.autodj_deck_a_track >= 0 &&
        state_.autodj_deck_a_track < static_cast<int>(state_.all_tracks.size())) {
        ptr_a = &state_.all_tracks[state_.autodj_deck_a_track];
    }

    const UiTrack* ptr_b = nullptr;
    if (state_.autodj_deck_b_track >= 0 &&
        state_.autodj_deck_b_track < static_cast<int>(state_.all_tracks.size())) {
        const UiTrack& cand_b = state_.all_tracks[state_.autodj_deck_b_track];
        if (last_plan.valid || cand_b.is_mir_playable()) {
            ptr_b = &cand_b;
        }
    }

    // Helper: unmodifiable bipolar visual fader (-1.0 .. +1.0 centered at 0.0)
    auto draw_bipolar_fader = [&](const char* label, float norm_val, const char* readout,
                                  ImVec2 r_min, ImVec2 r_max, ImU32 fill_col) {
        const float lbl_w = std::round(42.0f * s);
        const float val_w = std::round(48.0f * s);
        const float cy    = (r_min.y + r_max.y) * 0.5f;
        const float text_y = cy - ImGui::GetFontSize() * 0.5f;

        dl->AddText(ImVec2(r_min.x, text_y), pal.text_secondary, label);

        const float trk_x0 = r_min.x + lbl_w;
        const float trk_x1 = std::max(trk_x0 + 16.0f * s, r_max.x - val_w - 4.0f * s);
        const float trk_h  = std::max(5.0f, std::round(6.0f * s));
        const float trk_y0 = cy - trk_h * 0.5f;
        const float trk_y1 = cy + trk_h * 0.5f;
        const float mid_x  = (trk_x0 + trk_x1) * 0.5f;

        dl->AddRectFilled(ImVec2(trk_x0, trk_y0), ImVec2(trk_x1, trk_y1), pal.bg_content, 2.0f * s);
        dl->AddRect(ImVec2(trk_x0, trk_y0), ImVec2(trk_x1, trk_y1), pal.border_subtle, 2.0f * s);

        // Center 0/1.00x detent tick
        dl->AddLine(ImVec2(mid_x, trk_y0 - 2.0f * s), ImVec2(mid_x, trk_y1 + 2.0f * s), pal.border_strong, 1.0f);

        const float clamped = std::clamp(norm_val, -1.0f, 1.0f);
        const float thumb_x = mid_x + clamped * ((trk_x1 - trk_x0) * 0.5f);
        if (std::fabs(thumb_x - mid_x) > 0.5f) {
            dl->AddRectFilled(ImVec2(std::min(mid_x, thumb_x), trk_y0 + 1.0f),
                              ImVec2(std::max(mid_x, thumb_x), trk_y1 - 1.0f),
                              fill_col, 1.5f * s);
        }

        // Studio fader cap (unmodifiable indicator)
        const float cap_hw = std::max(2.5f, std::round(3.0f * s));
        const float cap_hh = std::max(5.0f, std::round(6.0f * s));
        dl->AddRectFilled(ImVec2(thumb_x - cap_hw, cy - cap_hh),
                          ImVec2(thumb_x + cap_hw, cy + cap_hh),
                          pal.text_primary, 1.5f * s);
        dl->AddRect(ImVec2(thumb_x - cap_hw, cy - cap_hh),
                    ImVec2(thumb_x + cap_hw, cy + cap_hh),
                    pal.border_strong, 1.5f * s);

        dl->AddText(ImVec2(trk_x1 + 5.0f * s, text_y), pal.text_primary, readout);
    };

    // Helper: unmodifiable unipolar LR4 gain fader (0.0 .. 1.0)
    auto draw_gain_fader = [&](const char* band_lbl, float gain_val,
                               ImVec2 r_min, ImVec2 r_max, ImU32 fill_col) {
        const float lbl_w  = std::round(32.0f * s);
        const float val_w  = std::round(34.0f * s);
        const float cy     = (r_min.y + r_max.y) * 0.5f;
        const float text_y = cy - ImGui::GetFontSize() * 0.5f;

        dl->AddText(ImVec2(r_min.x, text_y), pal.text_secondary, band_lbl);

        const float trk_x0 = r_min.x + lbl_w;
        const float trk_x1 = std::max(trk_x0 + 16.0f * s, r_max.x - val_w - 4.0f * s);
        const float trk_h  = std::max(5.0f, std::round(5.5f * s));
        const float trk_y0 = cy - trk_h * 0.5f;
        const float trk_y1 = cy + trk_h * 0.5f;

        dl->AddRectFilled(ImVec2(trk_x0, trk_y0), ImVec2(trk_x1, trk_y1), pal.bg_content, 2.0f * s);
        dl->AddRect(ImVec2(trk_x0, trk_y0), ImVec2(trk_x1, trk_y1), pal.border_subtle, 2.0f * s);

        const float mid_x = (trk_x0 + trk_x1) * 0.5f;
        dl->AddLine(ImVec2(mid_x, trk_y0), ImVec2(mid_x, trk_y1), pal.border_subtle, 1.0f);

        const float g       = std::clamp(gain_val, 0.0f, 1.0f);
        const float thumb_x = trk_x0 + g * (trk_x1 - trk_x0);
        if (thumb_x > trk_x0 + 1.0f) {
            dl->AddRectFilled(ImVec2(trk_x0 + 1.0f, trk_y0 + 1.0f),
                              ImVec2(thumb_x, trk_y1 - 1.0f),
                              fill_col, 1.5f * s);
        }

        const float cap_hw = std::max(2.0f, std::round(2.5f * s));
        const float cap_hh = std::max(4.5f, std::round(5.5f * s));
        dl->AddRectFilled(ImVec2(thumb_x - cap_hw, cy - cap_hh),
                          ImVec2(thumb_x + cap_hw, cy + cap_hh),
                          pal.text_primary, 1.5f * s);
        dl->AddRect(ImVec2(thumb_x - cap_hw, cy - cap_hh),
                    ImVec2(thumb_x + cap_hw, cy + cap_hh),
                    pal.border_strong, 1.5f * s);

        char pct_buf[16];
        std::snprintf(pct_buf, sizeof(pct_buf), "%3.0f%%", g * 100.0f);
        dl->AddText(ImVec2(trk_x1 + 4.0f * s, text_y), pal.text_primary, pct_buf);
    };

    auto draw_deck_card = [&](const char* deck_title, const UiTrack* trk, ImVec2 d_min, ImVec2 d_max, bool is_outgoing) {
        dl->AddRectFilled(d_min, d_max, pal.bg_recessed);
        draw_dashed_rect(dl, d_min, d_max, pal.border_dashed);
        dl->PushClipRect(ImVec2(d_min.x + 1.0f, d_min.y + 1.0f),
                         ImVec2(d_max.x - 1.0f, d_max.y - 1.0f), true);

        const float in_pad = std::round(10.0f * s);
        const float left_x = d_min.x + in_pad;
        const float right_x = d_max.x - in_pad;

        // Row 1: Deck Title, Read-Only Active Transition Indicator & 4/4 Beat-Phase LEDs
        dl->AddText(ImVec2(left_x, d_min.y + std::round(6.0f * s)), pal.accent_primary, deck_title);

        const uint8_t active_beat_in_bar = tel.beat_in_bar % 4U;
        const float led_w    = std::round(14.0f * s);
        const float led_h    = std::round(11.0f * s);
        const float led_step = std::round(18.0f * s);
        const float leds_x0  = right_x - (led_step * 3.0f + led_w);
        const float leds_y0  = d_min.y + std::round(7.0f * s);

        for (int b = 0; b < 4; ++b) {
            ImVec2 led_min(leds_x0 + b * led_step, leds_y0);
            ImVec2 led_max(led_min.x + led_w, led_min.y + led_h);
            bool lit = (state_.playback_status == PlaybackStatus::Playing) &&
                       (b == static_cast<int>(active_beat_in_bar));
            ImU32 fill_col = lit ? ((b == 0) ? pal.vis_peak : pal.accent_secondary) : pal.bg_content;
            dl->AddRectFilled(led_min, led_max, fill_col, 2.0f * s);
            dl->AddRect(led_min, led_max, pal.border_subtle, 2.0f * s);
        }

        // Read-only live transition progress pill (Deck A) & live Classical DSP activity badge (Deck B)
        if (tel.transition_active && is_outgoing) {
            char mix_lbl[96];
            std::snprintf(mix_lbl, sizeof(mix_lbl), "MIX: %s %.0f%%",
                          AutoDjPlanner::template_musical_name(tel.active_template),
                          std::clamp(tel.transition_progress, 0.0f, 1.0f) * 100.0f);
            ImVec2 sz = ImGui::CalcTextSize(mix_lbl);
            float pill_x = std::max(left_x + std::round(145.0f * s), leds_x0 - sz.x - std::round(14.0f * s));
            if (pill_x + sz.x < leds_x0 - 4.0f * s) {
                dl->AddText(ImVec2(pill_x, d_min.y + std::round(6.0f * s)), pal.accent_secondary, mix_lbl);
            }
        } else if (tel.transition_active && !is_outgoing) {
            char dsp_lbl[96] = {0};
            ImU32 dsp_col = pal.accent_primary;
            switch (tel.active_template) {
                case TRANS_T2_INTRO_BEAT_LOOP_ROLL:
                    std::snprintf(dsp_lbl, sizeof(dsp_lbl), "LOOP #%u | HPF %.0f Hz",
                                  tel.loop_iteration + 1U, tel.active_hpf_cutoff_hz);
                    break;
                case TRANS_T4_DUB_ECHO_FREEZE_OUT:
                    std::snprintf(dsp_lbl, sizeof(dsp_lbl), "DUB %.0f%% | HPF %.0f Hz",
                                  tel.dub_echo_feedback * 100.0f, tel.active_hpf_cutoff_hz);
                    break;
                case TRANS_T5_MS_CENTER_CARVE:
                    std::snprintf(dsp_lbl, sizeof(dsp_lbl), "M/S CARVE %.0f%% | HPF %.0f Hz",
                                  tel.ms_carve_depth * 100.0f, tel.active_hpf_cutoff_hz);
                    dsp_col = pal.accent_secondary;
                    break;
                case TRANS_T6_WASHOUT_REVERB_DROP:
                    std::snprintf(dsp_lbl, sizeof(dsp_lbl), "WASH %.0f%% | W %.2fx",
                                  tel.reverb_wash_wet * 100.0f, tel.reverb_stereo_width);
                    dsp_col = pal.accent_secondary;
                    break;
                case TRANS_T7_VINYL_BRAKE_CUT:
                    std::snprintf(dsp_lbl, sizeof(dsp_lbl), "BRAKE %.2fx", tel.varispeed_rate);
                    dsp_col = pal.vis_peak;
                    break;
                case TRANS_T8_BACKSPIN_CUT:
                    std::snprintf(dsp_lbl, sizeof(dsp_lbl), "BACKSPIN %.2fx", tel.varispeed_rate);
                    dsp_col = pal.vis_peak;
                    break;
                case TRANS_T9_MICRO_LOOP_RISER:
                    if (tel.micro_loop_subdiv > 0) {
                        std::snprintf(dsp_lbl, sizeof(dsp_lbl), "RISER 1/%u | +%.0f ct",
                                      static_cast<unsigned>(tel.micro_loop_subdiv),
                                      std::max(0.0f, tel.pitch_shift_cents));
                    } else {
                        std::snprintf(dsp_lbl, sizeof(dsp_lbl), "RISER DROP");
                    }
                    dsp_col = pal.vis_peak;
                    break;
                case TRANS_T10_TRANSIENT_CHOP:
                    std::snprintf(dsp_lbl, sizeof(dsp_lbl), "CHOP GATE %.0f%%",
                                  std::clamp(tel.transient_gate_level, 0.0f, 1.0f) * 100.0f);
                    dsp_col = pal.vis_peak;
                    break;
                case TRANS_T3_HARMONIC_PITCH_BRIDGE:
                    std::snprintf(dsp_lbl, sizeof(dsp_lbl), "PITCH %+.0f ct", tel.pitch_shift_cents);
                    break;
                case TRANS_T1_PHRASE_BLEND_BASS_SWAP:
                default:
                    std::snprintf(dsp_lbl, sizeof(dsp_lbl), "BASS SWAP %s",
                                  (tel.gain_b_low >= 0.5f) ? "DECK B" : "DECK A");
                    break;
            }
            if (dsp_lbl[0] != '\0') {
                ImVec2 sz = ImGui::CalcTextSize(dsp_lbl);
                float pill_x = std::max(left_x + std::round(145.0f * s), leds_x0 - sz.x - std::round(14.0f * s));
                if (pill_x + sz.x < leds_x0 - 4.0f * s) {
                    dl->AddText(ImVec2(pill_x, d_min.y + std::round(6.0f * s)), dsp_col, dsp_lbl);
                }
            }
        }

        const PlannerTrackNode* pnode =
            (trk && trk->in_library && trk->track_id != 0)
                ? state_.autodj_planner.find_node(trk->track_id)
                : nullptr;

        // Row 2: Track Identity & BPM/Key
        const float row2_y = d_min.y + std::round(23.0f * s);
        const float row3_y = d_min.y + std::round(39.0f * s);
        if (trk) {
            char track_hdr[256];
            std::snprintf(track_hdr, sizeof(track_hdr), "%s — %s",
                          trk->artist.empty() ? "Unknown Artist" : trk->artist.c_str(),
                          trk->title.empty()  ? trk->filename.c_str() : trk->title.c_str());

            char key_bpm[64];
            std::snprintf(key_bpm, sizeof(key_bpm), "%.1f BPM  |  %s",
                          trk->bpm, UiState::camelot_key_name(trk->camelot_key));
            ImVec2 kb_sz = ImGui::CalcTextSize(key_bpm);

            dl->PushClipRect(ImVec2(left_x, row2_y),
                             ImVec2(std::max(left_x + 20.0f, right_x - kb_sz.x - 8.0f * s), row2_y + 18.0f * s), true);
            dl->AddText(ImVec2(left_x, row2_y), pal.text_primary, track_hdr);
            dl->PopClipRect();
            dl->AddText(ImVec2(right_x - kb_sz.x, row2_y), pal.accent_secondary, key_bpm);

            double deck_pos = is_outgoing
                                  ? (tel.deck_a_pos_sec > 0.0 ? tel.deck_a_pos_sec : state_.elapsed_sec)
                                  : tel.deck_b_pos_sec;
            char sub_meta[192];
            if (pnode) {
                std::snprintf(sub_meta, sizeof(sub_meta), "Pos: %s / %s   |   Bar %u.%u   |   %s",
                              UiState::format_time(deck_pos).c_str(),
                              UiState::format_time(trk->duration_sec).c_str(),
                              tel.current_bar_index + 1U,
                              static_cast<unsigned>(active_beat_in_bar + 1U),
                              AutoDjPlanner::mood_quadrant_label(pnode->valence, pnode->arousal));
            } else {
                std::snprintf(sub_meta, sizeof(sub_meta), "Pos: %s / %s   |   MIR Pending",
                              UiState::format_time(deck_pos).c_str(),
                              UiState::format_time(trk->duration_sec).c_str());
            }
            dl->AddText(ImVec2(left_x, row3_y), pal.text_secondary, sub_meta);
        } else {
            dl->AddText(ImVec2(left_x, row2_y), pal.text_secondary,
                        is_outgoing ? "No Track Loaded — Play a track to begin" : "Awaiting Mix Pool Readiness");
            dl->AddText(ImVec2(left_x, row3_y), pal.text_secondary,
                        is_outgoing ? "Pos: 00:00 / 00:00" : "Deck B stands by automatically");
        }

        // Row 4: Unmodifiable Live DSP Visual Sliders (BPM Multiplier / Pitch Glide + 3-Band LR4 Gains)
        const float fader_y0 = d_min.y + std::round(57.0f * s);
        const float fader_h  = std::round(54.0f * s);
        const float fader_y1 = fader_y0 + fader_h;
        ImVec2 fb_min(left_x, fader_y0);
        ImVec2 fb_max(right_x, fader_y1);
        dl->AddRectFilled(fb_min, fb_max, pal.bg_content_alt, 2.0f * s);
        dl->AddRect(fb_min, fb_max, pal.border_subtle, 2.0f * s);

        const float fb_w       = fb_max.x - fb_min.x;
        const float split_x    = fb_min.x + std::floor(fb_w * 0.52f);
        const float inner_pad  = std::round(6.0f * s);

        dl->AddLine(ImVec2(split_x, fb_min.y + 4.0f * s), ImVec2(split_x, fb_max.y - 4.0f * s),
                    pal.border_subtle, 1.0f);

        const float ref_bpm_a = (ptr_a && ptr_a->bpm > 1.0f) ? ptr_a->bpm : 120.0f;
        const bool deck_a_varispeed = is_outgoing && tel.transition_active &&
                                      (tel.active_template == TRANS_T7_VINYL_BRAKE_CUT ||
                                       tel.active_template == TRANS_T8_BACKSPIN_CUT);
        const bool deck_a_riser     = is_outgoing && tel.transition_active &&
                                      tel.active_template == TRANS_T9_MICRO_LOOP_RISER &&
                                      tel.micro_loop_subdiv > 0;

        const float stretch_ratio = deck_a_varispeed
                                        ? tel.varispeed_rate
                                        : (is_outgoing
                                               ? (tel.post_glide_active ? tel.time_stretch_ratio : 1.000f)
                                               : (tel.transition_active
                                                      ? tel.time_stretch_ratio
                                                      : (trk ? std::clamp(trk->bpm / ref_bpm_a, 0.92f, 1.08f) : 1.000f)));
        const float pitch_ct = deck_a_riser
                                   ? tel.pitch_shift_cents
                                   : (is_outgoing
                                          ? (tel.post_glide_active ? tel.pitch_shift_cents : 0.0f)
                                          : (tel.transition_active
                                                 ? ((tel.active_template == TRANS_T9_MICRO_LOOP_RISER) ? 0.0f : tel.pitch_shift_cents)
                                                 : (last_plan.valid ? static_cast<float>(last_plan.command.semitone_shift) * 100.0f : 0.0f)));

        const float g_low  = is_outgoing ? (tel.transition_active ? tel.gain_a_low  : 1.0f) : (tel.transition_active ? tel.gain_b_low  : 0.0f);
        const float g_mid  = is_outgoing ? (tel.transition_active ? tel.gain_a_mid  : 1.0f) : (tel.transition_active ? tel.gain_b_mid  : 0.0f);
        const float g_high = is_outgoing ? (tel.transition_active ? tel.gain_a_high : 1.0f) : (tel.transition_active ? tel.gain_b_high : 0.0f);

        char tempo_val[24];
        if (deck_a_varispeed) {
            std::snprintf(tempo_val, sizeof(tempo_val), "%.2fx", stretch_ratio);
        } else {
            std::snprintf(tempo_val, sizeof(tempo_val), "%.3fx", stretch_ratio);
        }
        const float tempo_norm = deck_a_varispeed
                                     ? std::clamp(stretch_ratio / 4.0f, -1.0f, 1.0f)
                                     : std::clamp((stretch_ratio - 1.0f) / 0.08f, -1.0f, 1.0f);

        char pitch_val[24];
        std::snprintf(pitch_val, sizeof(pitch_val), "%+.0f ct", pitch_ct);
        const float pitch_scale_max = deck_a_riser ? 400.0f : 100.0f;
        const float pitch_norm = std::clamp(pitch_ct / pitch_scale_max, -1.0f, 1.0f);

        const float left_half_h = (fader_h - inner_pad * 2.0f) * 0.5f;
        draw_bipolar_fader("Tempo", tempo_norm, tempo_val,
                           ImVec2(fb_min.x + inner_pad, fb_min.y + inner_pad),
                           ImVec2(split_x - inner_pad, fb_min.y + inner_pad + left_half_h),
                           pal.accent_primary);
        draw_bipolar_fader("Pitch", pitch_norm, pitch_val,
                           ImVec2(fb_min.x + inner_pad, fb_min.y + inner_pad + left_half_h),
                           ImVec2(split_x - inner_pad, fb_max.y - inner_pad),
                           pal.accent_secondary);

        const float band_h = (fader_h - inner_pad * 1.5f) / 3.0f;
        const float r_x0   = split_x + inner_pad;
        const float r_x1   = fb_max.x - inner_pad;
        const float r_y0   = fb_min.y + inner_pad * 0.75f;
        draw_gain_fader("LOW",  g_low,  ImVec2(r_x0, r_y0),               ImVec2(r_x1, r_y0 + band_h),        pal.vis_bar_low);
        draw_gain_fader("MID",  g_mid,  ImVec2(r_x0, r_y0 + band_h),      ImVec2(r_x1, r_y0 + band_h * 2.0f), pal.accent_secondary);
        draw_gain_fader("HIGH", g_high, ImVec2(r_x0, r_y0 + band_h * 2.0f), ImVec2(r_x1, r_y0 + band_h * 3.0f), pal.vis_bar_high);

        // Row 5: True MIR Multi-Band Audio Energy Waveform Timeline
        ImVec2 wf_min(left_x, fader_y1 + std::round(6.0f * s));
        ImVec2 wf_max(right_x, d_max.y - std::round(8.0f * s));
        if (wf_max.y > wf_min.y + 18.0f * s) {
            dl->AddRectFilled(wf_min, wf_max, pal.bg_vis_canvas);
            dl->AddRect(wf_min, wf_max, pal.border_subtle);
            dl->PushClipRect(ImVec2(wf_min.x + 1.0f, wf_min.y + 1.0f),
                             ImVec2(wf_max.x - 1.0f, wf_max.y - 1.0f), true);

            const float wf_w = wf_max.x - wf_min.x;
            const float wf_h = wf_max.y - wf_min.y;
            const float cy   = (wf_min.y + wf_max.y) * 0.5f;
            const double dur = (trk && trk->duration_sec > 1.0) ? trk->duration_sec : 1.0;
            const double deck_pos = is_outgoing
                                        ? (tel.deck_a_pos_sec > 0.0 ? tel.deck_a_pos_sec : state_.elapsed_sec)
                                        : tel.deck_b_pos_sec;
            const float playhead_rel = trk ? static_cast<float>(std::clamp(deck_pos / dur, 0.0, 1.0)) : 0.0f;
            const float ph_x = wf_min.x + wf_w * playhead_rel;

            // Subtle waveform center axis
            dl->AddLine(ImVec2(wf_min.x, cy), ImVec2(wf_max.x, cy), scale_alpha(pal.border_subtle, 0.45f), 1.0f);

            // Highlight active transition phrase window
            if (trk && pnode && last_plan.valid &&
                ((is_outgoing && last_plan.command.outgoing_track_id == trk->track_id) ||
                 (!is_outgoing && last_plan.command.incoming_track_id == trk->track_id))) {
                const CuePoint& active_cue = is_outgoing ? last_plan.command.out_cue : last_plan.command.in_cue;
                const double beat_sec = 60.0 / std::max(40.0, static_cast<double>(pnode->nominal_bpm));
                const double win_sec  = static_cast<double>(std::max<uint8_t>(4, last_plan.command.overlap_bars)) * 4.0 * beat_sec;
                const float wx0 = wf_min.x + wf_w * static_cast<float>(std::clamp(active_cue.timestamp_sec / dur, 0.0, 1.0));
                const float wx1 = wf_min.x + wf_w * static_cast<float>(std::clamp((active_cue.timestamp_sec + win_sec) / dur, 0.0, 1.0));
                ImU32 win_col = scale_alpha(is_outgoing ? pal.vis_peak : pal.accent_secondary, 0.16f);
                dl->AddRectFilled(ImVec2(wx0, wf_min.y), ImVec2(wx1, wf_max.y), win_col);
            }

            // Highlight active T2 Beat-Looper region on Deck B
            if (!is_outgoing && trk && tel.looper_engaged && tel.loop_end_sec > tel.loop_start_sec) {
                float lx0 = wf_min.x + wf_w * static_cast<float>(std::clamp(tel.loop_start_sec / dur, 0.0, 1.0));
                float lx1 = wf_min.x + wf_w * static_cast<float>(std::clamp(tel.loop_end_sec / dur, 0.0, 1.0));
                dl->AddRectFilled(ImVec2(lx0, wf_min.y), ImVec2(lx1, wf_max.y),
                                  scale_alpha(pal.accent_secondary, 0.28f));
                dl->AddRect(ImVec2(lx0, wf_min.y), ImVec2(lx1, wf_max.y),
                            scale_alpha(pal.accent_secondary, 0.75f), 0.0f, 0, 1.2f);
            }

            // Draw MIR Beat-Grid & Downbeat Bar Ticks
            if (pnode && !pnode->beat_timestamps.empty()) {
                const size_t step = std::max<size_t>(1, pnode->beat_timestamps.size() / 112);
                for (size_t bi = 0; bi < pnode->beat_timestamps.size(); bi += step) {
                    const float rel = static_cast<float>(std::clamp(pnode->beat_timestamps[bi] / dur, 0.0, 1.0));
                    const float bx  = wf_min.x + wf_w * rel;
                    const bool is_db = (bi < pnode->is_downbeat.size() && pnode->is_downbeat[bi] != 0);
                    const float tick_h = is_db ? (wf_h * 0.22f) : (wf_h * 0.10f);
                    ImU32 tick_col = is_db ? scale_alpha(pal.border_strong, 0.75f)
                                           : scale_alpha(pal.border_subtle, 0.50f);
                    dl->AddLine(ImVec2(bx, wf_max.y - tick_h), ImVec2(bx, wf_max.y), tick_col, 1.0f);
                }
            }

            // Draw True MIR-Extracted Multi-Band Audio Waveform (Low / Mid / High)
            if (pnode && pnode->waveform_rgb.size() >= kMirWaveformBins * 3) {
                const ImVec4 c_low  = ImGui::ColorConvertU32ToFloat4(pal.vis_bar_low);
                const ImVec4 c_mid  = ImGui::ColorConvertU32ToFloat4(pal.accent_secondary);
                const ImVec4 c_high = ImGui::ColorConvertU32ToFloat4(pal.vis_bar_high);
                const float max_half_h = wf_h * 0.43f;

                for (size_t b = 0; b < kMirWaveformBins; ++b) {
                    const float low  = static_cast<float>(pnode->waveform_rgb[b * 3 + 0]) / 255.0f;
                    const float mid  = static_cast<float>(pnode->waveform_rgb[b * 3 + 1]) / 255.0f;
                    const float high = static_cast<float>(pnode->waveform_rgb[b * 3 + 2]) / 255.0f;

                    const float x0 = wf_min.x + (wf_w * static_cast<float>(b)) / static_cast<float>(kMirWaveformBins);
                    const float x1 = wf_min.x + (wf_w * static_cast<float>(b + 1)) / static_cast<float>(kMirWaveformBins);
                    const float rx1 = std::max(x0 + 1.0f, x1 - 0.5f);

                    const float env = std::clamp(
                        0.60f * std::max({low, mid, high}) + 0.40f * (0.45f * low + 0.35f * mid + 0.20f * high),
                        0.02f, 1.0f);
                    const float half_h = std::max(1.0f, env * max_half_h);

                    const float w_sum = std::max(1e-4f, low + mid + high);
                    const float wl = low  / w_sum;
                    const float wm = mid  / w_sum;
                    const float wh = high / w_sum;

                    const bool played = is_outgoing && (x0 < ph_x);
                    const float dim   = played ? 0.45f : 0.92f;

                    ImVec4 col_outer(
                        std::clamp(c_low.x * wl + c_mid.x * wm + c_high.x * wh, 0.0f, 1.0f),
                        std::clamp(c_low.y * wl + c_mid.y * wm + c_high.y * wh, 0.0f, 1.0f),
                        std::clamp(c_low.z * wl + c_mid.z * wm + c_high.z * wh, 0.0f, 1.0f),
                        dim);
                    dl->AddRectFilled(ImVec2(x0, cy - half_h), ImVec2(rx1, cy + half_h),
                                      ImGui::ColorConvertFloat4ToU32(col_outer));

                    // Bright inner transient core driven by Mid+High articulation
                    const float inner_env = std::clamp((0.45f * mid + 0.55f * high) * env, 0.0f, 1.0f);
                    const float inner_hh  = inner_env * max_half_h * 0.65f;
                    if (inner_hh > 1.2f) {
                        ImVec4 col_inner(
                            std::clamp(c_mid.x * 0.45f + c_high.x * 0.55f, 0.0f, 1.0f),
                            std::clamp(c_mid.y * 0.45f + c_high.y * 0.55f, 0.0f, 1.0f),
                            std::clamp(c_mid.z * 0.45f + c_high.z * 0.55f, 0.0f, 1.0f),
                            played ? 0.35f : 0.75f);
                        dl->AddRectFilled(ImVec2(x0, cy - inner_hh), ImVec2(rx1, cy + inner_hh),
                                          ImGui::ColorConvertFloat4ToU32(col_inner));
                    }
                }
            } else {
                const char* placeholder = !trk
                                              ? "Idle Deck"
                                              : (!trk->in_library
                                                     ? "Untracked file — excluded from AutoDJ"
                                                     : "MIR waveform pending — click [Analyze MIR]");
                ImVec2 psz = ImGui::CalcTextSize(placeholder);
                const ImVec4 wbg = ImGui::ColorConvertU32ToFloat4(pal.bg_vis_canvas);
                const float wf_lum = 0.299f * wbg.x + 0.587f * wbg.y + 0.114f * wbg.z;
                const ImU32 wf_msg_col = (wf_lum < 0.35f && pal.light_content) ? IM_COL32(198, 222, 245, 220) : pal.text_secondary;
                dl->AddText(ImVec2(wf_min.x + (wf_w - psz.x) * 0.5f, cy - psz.y * 0.5f),
                            wf_msg_col, placeholder);
            }

            // Draw Structural MIR Cue Markers
            if (pnode && !pnode->cues.empty()) {
                for (const auto& cue : pnode->cues) {
                    const float rel = static_cast<float>(std::clamp(cue.timestamp_sec / dur, 0.01, 0.99));
                    const float cx  = wf_min.x + wf_w * rel;
                    ImU32 col = (cue.type == SEC_INTRO || cue.type == SEC_BODY)
                                    ? scale_alpha(pal.accent_secondary, 0.60f)
                                    : scale_alpha(pal.vis_peak, 0.60f);
                    dl->AddLine(ImVec2(cx, wf_min.y), ImVec2(cx, wf_max.y), col, 1.0f);
                }
            }

            // Highlight active scheduled transition CuePoint (OUT-CUE on Deck A, IN-CUE on Deck B)
            if (trk && pnode && last_plan.valid &&
                ((is_outgoing && last_plan.command.outgoing_track_id == trk->track_id) ||
                 (!is_outgoing && last_plan.command.incoming_track_id == trk->track_id))) {
                const CuePoint& active_cue = is_outgoing ? last_plan.command.out_cue : last_plan.command.in_cue;
                const float rel = static_cast<float>(std::clamp(active_cue.timestamp_sec / dur, 0.02, 0.98));
                const float cx  = wf_min.x + wf_w * rel;
                ImU32 col = is_outgoing ? pal.vis_peak : pal.accent_secondary;
                dl->AddLine(ImVec2(cx, wf_min.y), ImVec2(cx, wf_max.y), col, 2.0f * s);
                char cue_lbl[64];
                std::snprintf(cue_lbl, sizeof(cue_lbl), "%s (%s %uB @ %s)",
                              is_outgoing ? "OUT" : "IN",
                              AutoDjPlanner::section_type_name(active_cue.type),
                              static_cast<unsigned>(active_cue.phrase_length_bars),
                              UiState::format_time(active_cue.timestamp_sec).c_str());
                ImVec2 csz = ImGui::CalcTextSize(cue_lbl);
                float lbl_x = (cx + csz.x + 8.0f * s > wf_max.x)
                                  ? std::max(wf_min.x + 4.0f * s, cx - csz.x - 5.0f * s)
                                  : (cx + 4.0f * s);
                dl->AddRectFilled(ImVec2(lbl_x - 2.0f, wf_min.y + 2.0f),
                                  ImVec2(lbl_x + csz.x + 2.0f, wf_min.y + csz.y + 3.0f),
                                  scale_alpha(pal.bg_vis_canvas, 0.84f), 2.0f);
                dl->AddText(ImVec2(lbl_x, wf_min.y + 2.5f), col, cue_lbl);
            }

            // Live Playhead Cursor + Top Pointer
            if (trk) {
                dl->AddLine(ImVec2(ph_x, wf_min.y), ImVec2(ph_x, wf_max.y), pal.accent_primary, 2.0f);
                const float tri = std::round(4.0f * s);
                dl->AddTriangleFilled(ImVec2(ph_x - tri, wf_min.y),
                                      ImVec2(ph_x + tri, wf_min.y),
                                      ImVec2(ph_x, wf_min.y + tri + 1.0f),
                                      pal.accent_primary);
            }

            dl->PopClipRect();
        }

        // Subtle read-only transition progress bar (Deck A) & live DSP activity meter (Deck B)
        if (tel.transition_active && is_outgoing) {
            const float p_clamped = std::clamp(tel.transition_progress, 0.0f, 1.0f);
            const float bar_y0 = d_max.y - std::round(3.0f * s);
            dl->AddRectFilled(ImVec2(d_min.x + 1.0f, bar_y0),
                              ImVec2(d_min.x + 1.0f + (d_max.x - d_min.x - 2.0f) * p_clamped, d_max.y - 1.0f),
                              pal.accent_secondary);
        } else if (tel.transition_active && !is_outgoing) {
            float dsp_lvl = 0.0f;
            ImU32 bar_col = pal.accent_primary;
            switch (tel.active_template) {
                case TRANS_T5_MS_CENTER_CARVE:
                    dsp_lvl = std::clamp(tel.ms_carve_depth, 0.0f, 1.0f);
                    bar_col = pal.accent_secondary;
                    break;
                case TRANS_T6_WASHOUT_REVERB_DROP:
                    dsp_lvl = std::clamp(tel.reverb_wash_wet, 0.0f, 1.0f);
                    bar_col = pal.accent_secondary;
                    break;
                case TRANS_T7_VINYL_BRAKE_CUT:
                    dsp_lvl = std::clamp(tel.varispeed_rate, 0.0f, 1.0f);
                    bar_col = pal.vis_peak;
                    break;
                case TRANS_T8_BACKSPIN_CUT:
                    dsp_lvl = std::clamp(std::fabs(tel.varispeed_rate) / 4.0f, 0.0f, 1.0f);
                    bar_col = pal.vis_peak;
                    break;
                case TRANS_T9_MICRO_LOOP_RISER:
                    dsp_lvl = std::clamp(static_cast<float>(tel.micro_loop_subdiv) / 16.0f, 0.0f, 1.0f);
                    bar_col = pal.vis_peak;
                    break;
                case TRANS_T10_TRANSIENT_CHOP:
                    dsp_lvl = std::clamp(tel.transient_gate_level, 0.0f, 1.0f);
                    bar_col = pal.vis_peak;
                    break;
                default:
                    dsp_lvl = 0.0f;
                    break;
            }
            if (dsp_lvl > 0.005f) {
                const float bar_y0 = d_max.y - std::round(3.0f * s);
                dl->AddRectFilled(ImVec2(d_min.x + 1.0f, bar_y0),
                                  ImVec2(d_min.x + 1.0f + (d_max.x - d_min.x - 2.0f) * dsp_lvl, d_max.y - 1.0f),
                                  bar_col);
            }
        }

        dl->PopClipRect();
    };

    ImVec2 da_min(p0.x + pad, p0.y + strip_h + pad);
    ImVec2 da_max(da_min.x + half_w, da_min.y + deck_h);
    draw_deck_card("DECK A — OUTGOING (MASTER CLOCK)", ptr_a, da_min, da_max, true);

    ImVec2 db_min(da_max.x + pad, p0.y + strip_h + pad);
    ImVec2 db_max(p0.x + width - pad, da_min.y + deck_h);
    draw_deck_card("DECK B — INCOMING (SYNCED)", ptr_b, db_min, db_max, false);

    // -------------------------------------------------------------------------
    // Bottom Section: Left = Music Squares 2D Bias Selector | Right = Upcoming & Candidate Tracks
    // -------------------------------------------------------------------------
    const float bot_top = da_max.y + pad;
    const float bot_end = p0.y + height - pad;
    const float bot_h   = std::max(100.0f * s, bot_end - bot_top);
    const float ms_w    = std::clamp(std::floor(width * 0.40f), std::round(230.0f * s), std::round(370.0f * s));

    // ---- Bottom Left: Interactive Music Squares 2D Absolute Fuzzy Bias ----
    ImVec2 ms_min(p0.x + pad, bot_top);
    ImVec2 ms_max(ms_min.x + ms_w, bot_end);
    dl->AddRectFilled(ms_min, ms_max, pal.bg_recessed);
    draw_dashed_rect(dl, ms_min, ms_max, pal.border_dashed);

    const float ms_in_pad = std::round(10.0f * s);
    dl->AddText(ImVec2(ms_min.x + ms_in_pad, ms_min.y + std::round(7.0f * s)),
                pal.text_primary, "Music Squares — Mood Bias");

    // Explicit [ON]/[OFF] toggle & [Center] buttons in top-right of Music Squares card (Phase 11)
    const float small_btn_h = std::round(19.0f * s);
    const float tog_btn_w   = std::round(44.0f * s);
    const float ctr_btn_w   = std::round(50.0f * s);
    ImGui::SetCursorPos(ImVec2((ms_max.x - p0.x) - ms_in_pad - tog_btn_w - ctr_btn_w - 4.0f * s,
                               (ms_min.y - p0.y) + std::round(5.0f * s)));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(4.0f * s, 1.0f * s));
    if (ImGui::Button("Center##MSCenter", ImVec2(ctr_btn_w, small_btn_h))) {
        state_.set_music_square_bias(true, 0.50f, 0.50f,
                                     std::max(0.35f, state_.music_square_bias.sharpness),
                                     true);
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Center target at Balanced (0.50, 0.50) and enable Music Squares");
    }
    ImGui::SameLine(0.0f, 4.0f * s);
    const bool ms_enabled = state_.music_square_bias.enabled;
    if (ms_enabled) {
        ImGui::PushStyleColor(ImGuiCol_Button, pal.accent_secondary);
        ImGui::PushStyleColor(ImGuiCol_Text, pal.text_on_accent);
    }
    if (ImGui::Button(ms_enabled ? "ON##MSToggle" : "OFF##MSToggle", ImVec2(tog_btn_w, small_btn_h))) {
        const float next_sharp = std::max(0.15f, state_.music_square_bias.sharpness);
        state_.set_music_square_bias(!ms_enabled,
                                     state_.music_square_bias.target_valence,
                                     state_.music_square_bias.target_arousal,
                                     next_sharp,
                                     true);
    }
    if (ms_enabled) {
        ImGui::PopStyleColor(2);
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", ms_enabled
                                    ? "Music Squares ON — progressive mood-guided pathfinding active.\nClick to switch to neutral harmonic/BPM mixing."
                                    : "Music Squares OFF — neutral harmonic/BPM mixing only.\nClick to enable progressive mood-guided selection.");
    }
    ImGui::PopStyleVar();

    // Compute centered square canvas geometry reserving room for axis labels + sharpness slider
    const float hdr_space    = std::round(28.0f * s);
    const float footer_space = std::round(34.0f * s); // Sharpness slider row
    const float axis_top_h   = std::round(16.0f * s);
    const float axis_bot_h   = std::round(16.0f * s);
    const float axis_side_w  = std::round(68.0f * s); // Room for "Passionate" and "Joyful"

    const float avail_sq_w = std::max(64.0f * s, (ms_max.x - ms_min.x) - axis_side_w * 2.0f - ms_in_pad);
    const float avail_sq_h = std::max(64.0f * s, bot_h - hdr_space - footer_space - axis_top_h - axis_bot_h);
    const float sq_size    = std::floor(std::min(avail_sq_w, avail_sq_h));

    const float sq_cx = (ms_min.x + ms_max.x) * 0.5f;
    const float sq_cy = ms_min.y + hdr_space + axis_top_h + avail_sq_h * 0.5f;
    const ImVec2 sq_min(std::floor(sq_cx - sq_size * 0.5f), std::floor(sq_cy - sq_size * 0.5f));
    const ImVec2 sq_max(sq_min.x + sq_size, sq_min.y + sq_size);

    // Axis Labels: Exciting (top), Calm (bottom), Passionate (left), Joyful (right)
    const ImVec2 exc_sz = ImGui::CalcTextSize("Exciting");
    const ImVec2 clm_sz = ImGui::CalcTextSize("Calm");
    const ImVec2 pas_sz = ImGui::CalcTextSize("Passionate");
    const ImVec2 joy_sz = ImGui::CalcTextSize("Joyful");
    dl->AddText(ImVec2(sq_cx - exc_sz.x * 0.5f, sq_min.y - exc_sz.y - 2.0f * s), pal.text_secondary, "Exciting");
    dl->AddText(ImVec2(sq_cx - clm_sz.x * 0.5f, sq_max.y + 2.0f * s),            pal.text_secondary, "Calm");
    dl->AddText(ImVec2(sq_min.x - pas_sz.x - 5.0f * s, sq_cy - pas_sz.y * 0.5f), pal.text_secondary, "Passionate");
    dl->AddText(ImVec2(sq_max.x + 5.0f * s,            sq_cy - joy_sz.y * 0.5f), pal.text_secondary, "Joyful");

    // Draw Square Canvas & Subtle Quadrant Tints
    dl->AddRectFilled(sq_min, sq_max, pal.bg_content);
    dl->PushClipRect(ImVec2(sq_min.x + 1.0f, sq_min.y + 1.0f),
                     ImVec2(sq_max.x - 1.0f, sq_max.y - 1.0f), true);

    const float sq_mid_x = (sq_min.x + sq_max.x) * 0.5f;
    const float sq_mid_y = (sq_min.y + sq_max.y) * 0.5f;

    const float quad_alpha = ms_enabled ? 0.09f : 0.04f;
    dl->AddRectFilled(sq_min, ImVec2(sq_mid_x, sq_mid_y), scale_alpha(pal.vis_peak,         quad_alpha)); // Exciting/Passionate
    dl->AddRectFilled(ImVec2(sq_mid_x, sq_min.y), ImVec2(sq_max.x, sq_mid_y), scale_alpha(pal.accent_primary,   quad_alpha)); // Exciting/Joyful
    dl->AddRectFilled(ImVec2(sq_min.x, sq_mid_y), ImVec2(sq_mid_x, sq_max.y), scale_alpha(pal.vis_bar_low,      quad_alpha)); // Calm/Passionate
    dl->AddRectFilled(ImVec2(sq_mid_x, sq_mid_y), sq_max,                     scale_alpha(pal.accent_secondary, quad_alpha)); // Calm/Joyful

    dl->AddLine(ImVec2(sq_mid_x, sq_min.y), ImVec2(sq_mid_x, sq_max.y), scale_alpha(pal.border_subtle, 0.65f), 1.0f);
    dl->AddLine(ImVec2(sq_min.x, sq_mid_y), ImVec2(sq_max.x, sq_mid_y), scale_alpha(pal.border_subtle, 0.65f), 1.0f);

    const MusicSquareBias& bias = state_.music_square_bias;
    const ImVec2 tgt_pt(sq_min.x + bias.target_valence * sq_size,
                        sq_max.y - bias.target_arousal * sq_size);

    // Visualize Gaussian Kernel Affinity Halo when Music Squares is ON
    if (bias.enabled && bias.sharpness > 0.005f) {
        const float gamma    = 0.5f + 11.5f * bias.sharpness * bias.sharpness;
        const float sigma    = 1.0f / std::sqrt(2.0f * gamma);
        const float r1_px    = sigma * sq_size;
        const float r2_px    = 1.85f * sigma * sq_size;
        dl->AddCircleFilled(tgt_pt, r2_px, scale_alpha(pal.accent_primary, 0.07f + 0.05f * bias.sharpness), 40);
        dl->AddCircleFilled(tgt_pt, r1_px, scale_alpha(pal.accent_primary, 0.14f + 0.08f * bias.sharpness), 40);
        dl->AddCircle(tgt_pt, r1_px, scale_alpha(pal.accent_primary, 0.55f), 40, 1.2f);
        dl->AddCircle(tgt_pt, r2_px, scale_alpha(pal.accent_primary, 0.25f), 40, 1.0f);
    }

    // Draw Progressive Waypoint Journey Guide (Deck A -> Hop-0 Waypoint -> Target Circle)
    const uint64_t deck_a_id = ptr_a ? ptr_a->track_id : 0;
    const uint64_t deck_b_id = (last_plan.valid) ? last_plan.command.incoming_track_id : (ptr_b ? ptr_b->track_id : 0);
    if (bias.enabled && deck_a_id != 0) {
        if (const PlannerTrackNode* node_a_sq = state_.autodj_planner.find_node(deck_a_id)) {
            const ImVec2 pt_a(sq_min.x + std::clamp(node_a_sq->valence, 0.0f, 1.0f) * sq_size,
                              sq_max.y - std::clamp(node_a_sq->arousal, 0.0f, 1.0f) * sq_size);
            float wp0_v = bias.target_valence;
            float wp0_a = bias.target_arousal;
            const int n_steps = AutoDjPlanner::compute_progressive_waypoint(
                node_a_sq->valence, node_a_sq->arousal, bias, 0, wp0_v, wp0_a);
            if (n_steps >= 2) {
                const ImVec2 wp_pt(sq_min.x + wp0_v * sq_size, sq_max.y - wp0_a * sq_size);
                dl->AddLine(pt_a, tgt_pt, scale_alpha(pal.accent_secondary, 0.42f), 1.2f);
                const float dm = 4.2f * s;
                dl->AddQuadFilled(ImVec2(wp_pt.x, wp_pt.y - dm),
                                  ImVec2(wp_pt.x + dm, wp_pt.y),
                                  ImVec2(wp_pt.x, wp_pt.y + dm),
                                  ImVec2(wp_pt.x - dm, wp_pt.y),
                                  scale_alpha(pal.accent_secondary, 0.78f));
            }
        }
    }

    // Plot Analyzed Mix Pool Tracks as Dots inside the Music Square
    const PlannerTrackNode* hovered_node = nullptr;
    float hovered_dist_sq = (8.0f * s) * (8.0f * s);
    const ImVec2 mouse_pos = ImGui::GetMousePos();

    for (const auto& node : state_.autodj_planner.nodes()) {
        const ImVec2 pt(sq_min.x + std::clamp(node.valence, 0.0f, 1.0f) * sq_size,
                        sq_max.y - std::clamp(node.arousal, 0.0f, 1.0f) * sq_size);
        const bool is_a = (deck_a_id != 0 && node.track_id == deck_a_id);
        const bool is_b = (deck_b_id != 0 && node.track_id == deck_b_id);

        if (is_a) {
            dl->AddCircleFilled(pt, 4.2f * s, pal.accent_primary, 16);
            dl->AddCircle(pt, 5.8f * s, pal.text_primary, 16, 1.3f);
        } else if (is_b) {
            dl->AddCircleFilled(pt, 3.8f * s, pal.accent_secondary, 16);
            dl->AddCircle(pt, 5.2f * s, pal.text_primary, 16, 1.2f);
        } else {
            dl->AddCircleFilled(pt, 2.6f * s, scale_alpha(pal.text_secondary, 0.72f), 12);
        }

        const float dx = mouse_pos.x - pt.x;
        const float dy = mouse_pos.y - pt.y;
        const float d2 = dx * dx + dy * dy;
        if (d2 < hovered_dist_sq) {
            hovered_dist_sq = d2;
            hovered_node = &node;
        }
    }

    // Draw Target Crosshair & Handle
    const ImU32 cross_col = (bias.enabled && bias.sharpness > 0.005f)
                                ? pal.accent_primary
                                : scale_alpha(pal.text_secondary, 0.45f);
    const float arm = std::round(8.0f * s);
    dl->AddLine(ImVec2(tgt_pt.x - arm, tgt_pt.y), ImVec2(tgt_pt.x + arm, tgt_pt.y), cross_col, 1.5f);
    dl->AddLine(ImVec2(tgt_pt.x, tgt_pt.y - arm), ImVec2(tgt_pt.x, tgt_pt.y + arm), cross_col, 1.5f);
    dl->AddCircle(tgt_pt, 5.0f * s, cross_col, 20, 1.8f);

    dl->PopClipRect();
    dl->AddRect(sq_min, sq_max, pal.border_strong, 0.0f, 0, 1.0f);

    // Interactive InvisibleButton overlay for smooth zero-CPU drag selection inside the Music Square.
    // Visual target updates immediately at full FPS; Beam Search replan is debounced/deferred to release!
    ImGui::SetCursorPos(ImVec2(sq_min.x - p0.x, sq_min.y - p0.y));
    ImGui::InvisibleButton("##MusicSquarePad", ImVec2(sq_size, sq_size));
    if (ImGui::IsItemActive() && sq_size > 1.0f) {
        const float new_val = std::clamp((mouse_pos.x - sq_min.x) / sq_size, 0.0f, 1.0f);
        const float new_aro = std::clamp((sq_max.y - mouse_pos.y) / sq_size, 0.0f, 1.0f);
        const float new_shp = (bias.sharpness < 0.05f) ? 0.35f : bias.sharpness;
        const bool  changed = (!bias.enabled ||
                               std::fabs(new_val - bias.target_valence) > 1e-4f ||
                               std::fabs(new_aro - bias.target_arousal) > 1e-4f);
        if (changed) {
            state_.set_music_square_bias(true, new_val, new_aro, new_shp, false);
        }
    }
    if (ImGui::IsItemDeactivated()) {
        // Commit Beam Search immediately upon releasing mouse button after click/drag
        if (state_.music_square_replan_pending) {
            state_.set_music_square_bias(state_.music_square_bias.enabled,
                                         state_.music_square_bias.target_valence,
                                         state_.music_square_bias.target_arousal,
                                         state_.music_square_bias.sharpness,
                                         true);
        }
    } else if (!ImGui::IsItemActive() && ImGui::IsItemHovered() && hovered_node) {
        ImGui::SetTooltip("%s — %s\n%.1f BPM | %s | %s",
                          hovered_node->artist.c_str(),
                          hovered_node->title.c_str(),
                          hovered_node->nominal_bpm,
                          UiState::camelot_key_name(hovered_node->global_camelot_key),
                          AutoDjPlanner::mood_quadrant_label(hovered_node->valence, hovered_node->arousal));
    }

    // Bias Sharpness Slider below Music Square (jitter-free float % format + deferred replan on release)
    ImGui::SetCursorPos(ImVec2(ms_in_pad, (ms_max.y - p0.y) - std::round(26.0f * s)));
    float sharp_pct = std::clamp(state_.music_square_bias.sharpness * 100.0f, 5.0f, 100.0f);
    ImGui::SetNextItemWidth((ms_max.x - ms_min.x) - ms_in_pad * 2.0f);
    ImGui::BeginDisabled(!state_.music_square_bias.enabled);
    if (ImGui::SliderFloat("##BiasSharpness", &sharp_pct, 5.0f, 100.0f,
                           state_.music_square_bias.enabled ? "Sharpness: %.0f%%" : "Sharpness: Off (Neutral)")) {
        state_.set_music_square_bias(true,
                                     state_.music_square_bias.target_valence,
                                     state_.music_square_bias.target_arousal,
                                     std::clamp(sharp_pct * 0.01f, 0.05f, 1.0f),
                                     false);
    }
    if (ImGui::IsItemDeactivatedAfterEdit()) {
        state_.set_music_square_bias(true,
                                     state_.music_square_bias.target_valence,
                                     state_.music_square_bias.target_arousal,
                                     std::clamp(sharp_pct * 0.01f, 0.05f, 1.0f),
                                     true);
    }
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        if (!state_.music_square_bias.enabled) {
            ImGui::SetTooltip("Music Squares is OFF (neutral harmonic/BPM mixing).\nClick [OFF] or inside the square to enable mood-guided pathfinding.");
        } else {
            const char* strength = (state_.music_square_bias.sharpness < 0.30f) ? "Wide"
                                   : ((state_.music_square_bias.sharpness < 0.65f) ? "Balanced" : "Focused");
            ImGui::SetTooltip("Kernel Focus: %s (%.0f%%) around %s.\nHigher sharpness tightens selection around progressive waypoints and the target zone.",
                              strength,
                              sharp_pct,
                              AutoDjPlanner::mood_quadrant_label(state_.music_square_bias.target_valence,
                                                                 state_.music_square_bias.target_arousal));
        }
    }

    // ---- Bottom Right: Upcoming & Candidate Tracks Musical Table ----
    ImVec2 up_min(ms_max.x + pad, bot_top);
    ImVec2 up_max(p0.x + width - pad, bot_end);
    dl->AddRectFilled(up_min, up_max, pal.bg_recessed);
    draw_dashed_rect(dl, up_min, up_max, pal.border_dashed);

    const float up_in_pad = std::round(10.0f * s);
    dl->AddText(ImVec2(up_min.x + up_in_pad, up_min.y + std::round(7.0f * s)),
                pal.text_primary, "Upcoming & Candidate Tracks");

    char target_summary[112];
    if (!state_.music_square_bias.enabled || state_.music_square_bias.sharpness <= 0.005f) {
        std::snprintf(target_summary, sizeof(target_summary), "Mood Bias: Off  |  Pool: %zu",
                      pool.ready_graph_nodes);
    } else if (last_plan.valid && last_plan.has_progressive_waypoint && last_plan.waypoint_steps_remaining >= 2) {
        std::snprintf(target_summary, sizeof(target_summary), "Mood: %s (~%d steps)  |  Pool: %zu",
                      AutoDjPlanner::mood_quadrant_label(state_.music_square_bias.target_valence,
                                                         state_.music_square_bias.target_arousal),
                      last_plan.waypoint_steps_remaining,
                      pool.ready_graph_nodes);
    } else {
        std::snprintf(target_summary, sizeof(target_summary), "Mood: %s (Zone)  |  Pool: %zu",
                      AutoDjPlanner::mood_quadrant_label(state_.music_square_bias.target_valence,
                                                         state_.music_square_bias.target_arousal),
                      pool.ready_graph_nodes);
    }
    ImVec2 ts_sz = ImGui::CalcTextSize(target_summary);
    dl->AddText(ImVec2(up_max.x - up_in_pad - ts_sz.x, up_min.y + std::round(7.0f * s)),
                pal.text_secondary, target_summary);

    const float tbl_x = (up_min.x - p0.x) + up_in_pad;
    const float tbl_y = (up_min.y - p0.y) + std::round(28.0f * s);
    const float tbl_w = std::max(80.0f * s, (up_max.x - up_min.x) - up_in_pad * 2.0f);
    const float tbl_h = std::max(40.0f * s, (up_max.y - up_min.y) - std::round(36.0f * s));

    ImGui::SetCursorPos(ImVec2(tbl_x, tbl_y));

    if (!pool.ready) {
        ImGui::BeginChild("##AutoDjBlockedMsg", ImVec2(tbl_w, tbl_h), ImGuiChildFlags_None);
        ImGui::PushTextWrapPos(tbl_w - 8.0f * s);
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.text_secondary), "%s",
                           pool.block_reason.empty()
                               ? "Select a Mix Pool with at least 2 tracked library tracks and run [Analyze MIR]."
                               : pool.block_reason.c_str());
        if (pool.pending_or_stale_cnt > 0 && !mir_busy) {
            ImGui::Spacing();
            if (ImGui::Button("Analyze Mix Pool Now", ImVec2(std::round(160.0f * s), std::round(24.0f * s)))) {
                state_.trigger_mir_indexing_for_pool(false);
            }
        }
        ImGui::PopTextWrapPos();
        ImGui::EndChild();
    } else if (last_plan.valid && !last_plan.selected_beam_path.empty()) {
        struct MusicalCandidateRow {
            std::string role;
            std::string track_label;
            float       bpm         = 120.0f;
            std::string key_match;
            std::string transition;
            std::string mood;
            bool        is_next_up  = false;
        };

        std::vector<MusicalCandidateRow> rows;
        rows.reserve(10);

        const uint64_t ref_a_id = last_plan.command.outgoing_track_id;
        const PlannerTrackNode* node_a = state_.autodj_planner.find_node(ref_a_id);
        const uint8_t key_a = node_a ? node_a->global_camelot_key : (ptr_a ? ptr_a->camelot_key : 7);

        auto format_track_name = [](const PlannerTrackNode& n) -> std::string {
            if (!n.artist.empty() && !n.title.empty()) return n.artist + " — " + n.title;
            if (!n.title.empty()) return n.title;
            return n.filepath;
        };

        // 1. Scheduled Next Up (Deck B)
        if (const PlannerTrackNode* n_next = state_.autodj_planner.find_node(last_plan.command.incoming_track_id)) {
            MusicalCandidateRow r;
            r.role        = "Next Up";
            r.track_label = format_track_name(*n_next);
            r.bpm         = n_next->nominal_bpm;
            r.key_match   = AutoDjPlanner::harmonic_match_label(key_a, n_next->global_camelot_key,
                                                                last_plan.command.semitone_shift);
            char tr_buf[64];
            std::snprintf(tr_buf, sizeof(tr_buf), "%s (%uB)",
                          AutoDjPlanner::template_musical_name(last_plan.command.template_id),
                          static_cast<unsigned>(last_plan.command.overlap_bars));
            r.transition  = tr_buf;
            r.mood        = AutoDjPlanner::mood_quadrant_label(n_next->valence, n_next->arousal);
            r.is_next_up  = true;
            rows.push_back(std::move(r));

            // 2. Following track along planned trajectory (if available)
            if (last_plan.selected_beam_path.size() >= 3) {
                uint64_t follow_id = last_plan.selected_beam_path[2];
                if (const PlannerTrackNode* n_fol = state_.autodj_planner.find_node(follow_id)) {
                    CuePairEvaluation fol_ev = state_.autodj_planner.select_best_cue_pair(
                        *n_next, *n_fol, last_plan.transition_index + 1);
                    MusicalCandidateRow rf;
                    rf.role        = "Following";
                    rf.track_label = format_track_name(*n_fol);
                    rf.bpm         = n_fol->nominal_bpm;
                    rf.key_match   = AutoDjPlanner::harmonic_match_label(n_next->global_camelot_key,
                                                                         n_fol->global_camelot_key,
                                                                         fol_ev.semitone_shift);
                    char ftr[64];
                    std::snprintf(ftr, sizeof(ftr), "%s (%uB)",
                                  AutoDjPlanner::template_musical_name(fol_ev.template_id),
                                  static_cast<unsigned>(fol_ev.overlap_bars));
                    rf.transition  = ftr;
                    rf.mood        = AutoDjPlanner::mood_quadrant_label(n_fol->valence, n_fol->arousal);
                    rows.push_back(std::move(rf));
                }
            }
        }

        // 3. Top alternative candidate matches from current track (deduplicated)
        std::unordered_set<uint64_t> shown_ids;
        shown_ids.insert(last_plan.command.incoming_track_id);
        int alt_rank = 1;
        for (const auto& cand : last_plan.top_beam_paths) {
            uint64_t cid = cand.first_step_cmd.incoming_track_id;
            if (cid == 0 || !shown_ids.insert(cid).second) continue;
            const PlannerTrackNode* nc = state_.autodj_planner.find_node(cid);
            if (!nc) continue;

            MusicalCandidateRow rc;
            rc.role        = "Candidate #" + std::to_string(alt_rank++);
            rc.track_label = format_track_name(*nc);
            rc.bpm         = nc->nominal_bpm;
            rc.key_match   = AutoDjPlanner::harmonic_match_label(key_a, nc->global_camelot_key,
                                                                 cand.first_step_cmd.semitone_shift);
            char ctr[64];
            std::snprintf(ctr, sizeof(ctr), "%s (%uB)",
                          AutoDjPlanner::template_musical_name(cand.first_step_cmd.template_id),
                          static_cast<unsigned>(cand.first_step_cmd.overlap_bars));
            rc.transition  = ctr;
            rc.mood        = AutoDjPlanner::mood_quadrant_label(nc->valence, nc->arousal);
            rows.push_back(std::move(rc));
            if (alt_rank > 6) break;
        }

        const ImGuiTableFlags tflags = ImGuiTableFlags_BordersInnerV |
                                       ImGuiTableFlags_RowBg |
                                       ImGuiTableFlags_ScrollY |
                                       ImGuiTableFlags_Resizable |
                                       ImGuiTableFlags_SizingStretchProp;
        if (ImGui::BeginTable("##AutoDjUpcomingTable", 6, tflags, ImVec2(tbl_w, tbl_h))) {
            ImGui::TableSetupScrollFreeze(0, 1);
            ImGui::TableSetupColumn("Role",       ImGuiTableColumnFlags_WidthFixed,   std::round(78.0f * s));
            ImGui::TableSetupColumn("Track",      ImGuiTableColumnFlags_WidthStretch, 2.3f);
            ImGui::TableSetupColumn("BPM",        ImGuiTableColumnFlags_WidthFixed,   std::round(48.0f * s));
            ImGui::TableSetupColumn("Key Match",  ImGuiTableColumnFlags_WidthStretch, 1.0f);
            ImGui::TableSetupColumn("Transition", ImGuiTableColumnFlags_WidthStretch, 1.3f);
            ImGui::TableSetupColumn("Mood",       ImGuiTableColumnFlags_WidthStretch, 1.2f);
            ImGui::TableHeadersRow();

            for (const auto& r : rows) {
                ImGui::TableNextRow();
                if (r.is_next_up) {
                    ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg1, scale_alpha(pal.accent_secondary, 0.16f));
                }
                ImGui::TableSetColumnIndex(0);
                if (r.is_next_up) {
                    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.accent_secondary), "%s", r.role.c_str());
                } else {
                    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.text_secondary), "%s", r.role.c_str());
                }

                ImGui::TableSetColumnIndex(1);
                ImGui::TextUnformatted(r.track_label.c_str());

                ImGui::TableSetColumnIndex(2);
                ImGui::Text("%.1f", r.bpm);

                ImGui::TableSetColumnIndex(3);
                ImGui::TextUnformatted(r.key_match.c_str());

                ImGui::TableSetColumnIndex(4);
                ImGui::TextUnformatted(r.transition.c_str());

                ImGui::TableSetColumnIndex(5);
                ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.text_secondary), "%s", r.mood.c_str());
            }
            ImGui::EndTable();
        }
    } else {
        ImGui::BeginChild("##AutoDjStandbyMsg", ImVec2(tbl_w, tbl_h), ImGuiChildFlags_None);
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.text_secondary),
                           "Pool is analyzed and ready — enable AutoDJ or start playback to schedule transitions.");
        ImGui::EndChild();
    }

    ImGui::EndChild();
}

} // namespace xcm
