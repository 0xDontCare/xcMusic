#include "test_helpers.hpp"

#include "audio/audio_engine.hpp"
#include "db/database.hpp"
#include "db/library_scanner.hpp"
#include "ui/app_window.hpp"
#include "ui/theme.hpp"
#include "ui/theme_loader.hpp"
#include "ui/ui_state.hpp"
#include "ui/wayland_blur.hpp"
#include "ui/widgets/popup_helpers.hpp"
#include "ui/widgets/table_helpers.hpp"

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <imgui.h>
#include <imgui_internal.h>

namespace xcm {

struct AppWindowTestAccessor {
    static bool run_headless_ui_pass(AppWindow& win, AudioEngine* audio_ptr, DatabaseManager* db_ptr) {
        ThemeRegistry::instance().ensure_loaded();
        win.state_.init_defaults(audio_ptr, db_ptr);

        IMGUI_CHECKVERSION();
        ImGuiContext* ctx = ImGui::CreateContext();
        if (!ctx) return false;

        ImGuiIO& io = ImGui::GetIO();
        io.DisplaySize = ImVec2(1360.0f, 820.0f);
        io.DeltaTime   = 1.0f / 60.0f;
        io.IniFilename = nullptr;
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;

        if (!configure_multilingual_fonts(13.0f)) {
            ImGui::DestroyContext(ctx);
            return false;
        }

        // Verify sub-100% UI scale modes (75%, 85%, 90%) & Auto compact XGA (1024x768) / WXGA (1280x800) downscaling
        {
            win.state_.ui_scale_mode = 6; // 75%
            if (std::fabs(win.compute_effective_ui_scale(1360.0f, 820.0f) - 0.75f) > 0.01f) {
                ImGui::DestroyContext(ctx);
                return false;
            }
            win.state_.ui_scale_mode = 7; // 85%
            if (std::fabs(win.compute_effective_ui_scale(1360.0f, 820.0f) - 0.85f) > 0.01f) {
                ImGui::DestroyContext(ctx);
                return false;
            }
            win.state_.ui_scale_mode = 8; // 90%
            if (std::fabs(win.compute_effective_ui_scale(1360.0f, 820.0f) - 0.90f) > 0.01f) {
                ImGui::DestroyContext(ctx);
                return false;
            }
            win.state_.ui_scale_mode = 0; // Auto (DPI / Resolution)
            const float xga_scale  = win.compute_effective_ui_scale(1024.0f, 768.0f);
            const float wxga_scale = win.compute_effective_ui_scale(1280.0f, 800.0f);
            if (xga_scale < 0.75f || xga_scale > 0.84f || wxga_scale < 0.86f || wxga_scale > 0.94f) {
                std::fprintf(stderr, "[FAIL] Compact Auto UI scale out of bounds (xga=%.2f wxga=%.2f).\n",
                             xga_scale, wxga_scale);
                ImGui::DestroyContext(ctx);
                return false;
            }
        }

        const WorkspaceTab ws_tabs[] = {
            WorkspaceTab::MediaLibrary,
            WorkspaceTab::AutoDJ,
            WorkspaceTab::Visualizations,
            WorkspaceTab::BrowserFileInfo
        };
        const TopDeckRightTab td_tabs[] = {
            TopDeckRightTab::Equalizer,
            TopDeckRightTab::Options
        };
        const LibraryNavNode nav_nodes[] = {
            LibraryNavNode::LocalMedia,
            LibraryNavNode::Playlists,
            LibraryNavNode::Devices,
            LibraryNavNode::History,
            LibraryNavNode::SharedLibraries
        };
        const auto& loaded_themes = ThemeRegistry::instance().themes();

        for (int i = 0; i < 18; ++i) {
            if (i < 2) {
                win.state_.workspace_tab = WorkspaceTab::MediaLibrary;
                win.state_.library_nav   = LibraryNavNode::LocalMedia;
            } else if (i == 16 || i == 17) {
                win.state_.workspace_tab = WorkspaceTab::MediaLibrary;
                win.state_.library_nav   = LibraryNavNode::SharedLibraries;
                if (i == 17) {
                    win.state_.show_manage_library_modal = true;
                }
            } else if (i >= 4 && i < 10) {
                win.state_.workspace_tab = WorkspaceTab::Visualizations;
                win.state_.full_vis_mode = static_cast<FullVisMode>(i - 4);
                win.state_.mini_vis_mode = static_cast<MiniVisMode>(i % 2);
            } else if (i >= 10) {
                // Phase 16: Exercise [AutoDJ] workspace rendering across all T5-T10 live DSP indicators
                static const TransitionTemplateId kP16Tpls[6] = {
                    TRANS_T5_MS_CENTER_CARVE,
                    TRANS_T6_WASHOUT_REVERB_DROP,
                    TRANS_T7_VINYL_BRAKE_CUT,
                    TRANS_T8_BACKSPIN_CUT,
                    TRANS_T9_MICRO_LOOP_RISER,
                    TRANS_T10_TRANSIENT_CHOP
                };
                win.state_.workspace_tab                 = WorkspaceTab::AutoDJ;
                win.state_.autodj_allow_fx_transitions   = ((i % 2) == 0);
                win.state_.autodj_telemetry.transition_active    = true;
                win.state_.autodj_telemetry.active_template      = kP16Tpls[i - 10];
                win.state_.autodj_telemetry.transition_progress  = 0.42f;
                win.state_.autodj_telemetry.active_hpf_cutoff_hz = 1250.0f;
                win.state_.autodj_telemetry.ms_carve_depth       = 0.85f;
                win.state_.autodj_telemetry.reverb_wash_wet      = 0.78f;
                win.state_.autodj_telemetry.reverb_stereo_width  = 1.68f;
                win.state_.autodj_telemetry.varispeed_rate       = (kP16Tpls[i - 10] == TRANS_T8_BACKSPIN_CUT) ? -2.4f : 0.36f;
                win.state_.autodj_telemetry.micro_loop_subdiv    = 8;
                win.state_.autodj_telemetry.pitch_shift_cents    = 240.0f;
                win.state_.autodj_telemetry.transient_gate_level = 0.82f;
            } else {
                win.state_.workspace_tab = ws_tabs[(i - 1) % 4];
                win.state_.library_nav   = nav_nodes[(i - 1) % 4];
            }
            win.state_.top_deck_tab = td_tabs[i % 2];
            if (!loaded_themes.empty()) {
                win.state_.select_theme_by_key(loaded_themes[static_cast<size_t>(i) % loaded_themes.size()].id);
            } else {
                win.state_.theme_id = static_cast<ThemeId>(i % 5);
            }
            win.state_.aero_tint_preset = i % 5;
            win.state_.repeat_mode = static_cast<RepeatMode>(i % 3);
            win.state_.shuffle_enabled = (i % 2 == 1);
            win.state_.playlist_collapsed = (i == 5);
            io.DisplaySize = (i == 9) ? ImVec2(1024.0f, 768.0f) : ImVec2(1360.0f, 820.0f);
            win.state_.ui_scale_mode = (i == 2) ? 2 : 0;
            win.state_.ui_scale = win.compute_effective_ui_scale(io.DisplaySize.x, io.DisplaySize.y);
            if (i == 0) {
                win.state_.table_column_mask = kAllTrackTableColMask;
                win.state_.tracks_table_layout.visibility_mask = kAllTrackTableColMask;
                win.state_.tracks_layout_apply_pending = true;
            } else if (i == 1) {
                win.state_.show_shortcuts_modal = true;
            } else if (i == 2) {
                win.state_.show_about_modal = true;
            } else if (i == 3 && !win.state_.all_tracks.empty()) {
                win.state_.open_metadata_editor_single(0);
                win.state_.open_album_art_viewer(win.state_.all_tracks[0], true);
                win.state_.wait_for_async_tasks();
            } else if (i == 4 && !win.state_.queue_track_indices.empty()) {
                win.state_.close_album_art_viewer();
                win.state_.open_change_path_modal(0);
            } else if (i == 5) {
                win.state_.show_search_help_modal = true;
            } else if (i == 6) {
                win.state_.show_theme_help_modal = true;
            } else if (i == 7 && !win.state_.all_tracks.empty()) {
                win.state_.open_album_art_viewer(win.state_.all_tracks[0], false);
                win.state_.wait_for_async_tasks();
            } else if (i == 8) {
                win.state_.close_album_art_viewer();
            }
            if (i == 1 || i == 2 || i == 3) {
                win.state_.transport_play_pause_toggle();
            }

            const ThemeDefinition& tdef =
                ThemeRegistry::instance().resolve(win.state_.active_theme_key, win.state_.theme_id);
            apply_imgui_theme(tdef, win.state_.ui_scale, win.state_.aero_tint_preset, win.state_.aero_glass_opacity);
            win.state_.tick(1.0 / 60.0);

            ThemePalette pal = resolve_theme_palette(tdef, win.state_.aero_tint_preset, win.state_.aero_glass_opacity);
            ImGui::NewFrame();
            win.handle_keyboard_shortcuts();

            const ImGuiViewport* vp = ImGui::GetMainViewport();
            ImGui::SetNextWindowPos(vp->Pos);
            ImGui::SetNextWindowSize(vp->Size);

            ImGuiWindowFlags root_flags = ImGuiWindowFlags_NoDecoration |
                                          ImGuiWindowFlags_NoMove |
                                          ImGuiWindowFlags_NoSavedSettings |
                                          ImGuiWindowFlags_NoBringToFrontOnFocus |
                                          ImGuiWindowFlags_NoScrollWithMouse |
                                          ImGuiWindowFlags_NoScrollbar;

            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, 0.0f));
            if (ImGui::Begin("##xcMusicMainRoot", nullptr, root_flags)) {
                const float s = win.state_.ui_scale;
                win.render_title_bar(vp->Size.x, pal);
                if (win.titlebar_drag_min_x_ < 180.0f * s ||
                    win.titlebar_drag_min_x_ >= win.titlebar_drag_max_x_) {
                    std::fprintf(stderr, "[FAIL] Invalid titlebar drag bounds (min=%.1f max=%.1f scale=%.2f).\n",
                                 win.titlebar_drag_min_x_, win.titlebar_drag_max_x_, s);
                    ImGui::End();
                    ImGui::PopStyleVar(2);
                    ImGui::DestroyContext(ctx);
                    return false;
                }
                win.render_top_deck(vp->Size.x, pal);
                win.render_workspace(vp->Size.x, vp->Size.y - std::round(26.0f * s) - std::round(155.0f * s), pal);
                win.render_modals(pal);

                ImGui::SetCursorPos(ImVec2(8.0f, 4.0f));
                ImGui::TextUnformatted("UTF-8 Test: Đorđe Balašević | Čudna šuma | Кино - Группа крови | 久石譲 - 初音ミク | 周杰倫 - 夜曲 | 아이유 - 밤편지");

                if (i == 0) {
                    ImFontBaked* baked = ImGui::GetFontBaked();
                    const ImWchar kTestCodepoints[] = {
                        0x010C, // Č (Latin Extended-A)
                        0x0111, // đ (Latin Extended-A)
                        0x041A, // К (Cyrillic)
                        0x0438, // и (Cyrillic)
                        0x30DF, // ミ (Katakana)
                        0x591C, // 夜 (CJK Unified Ideograph)
                        0xAC00  // 가 (Hangul Syllable)
                    };
                    for (ImWchar cp : kTestCodepoints) {
                        if (!baked || !baked->FindGlyphNoFallback(cp)) {
                            std::fprintf(stderr, "[FAIL] Missing glyph for Unicode U+%04X\n", static_cast<unsigned int>(cp));
                            ImGui::End();
                            ImGui::PopStyleVar(2);
                            ImGui::DestroyContext(ctx);
                            return false;
                        }
                    }
                }
            }
            ImGui::End();
            ImGui::PopStyleVar(2);

            ImGui::Render();
            ImDrawData* draw_data = ImGui::GetDrawData();
            if (draw_data && draw_data->Textures) {
                for (ImTextureData* tex : *draw_data->Textures) {
                    if (tex->Status == ImTextureStatus_WantCreate || tex->Status == ImTextureStatus_WantUpdates) {
                        tex->SetTexID(static_cast<ImTextureID>(1));
                        tex->SetStatus(ImTextureStatus_OK);
                    } else if (tex->Status == ImTextureStatus_WantDestroy) {
                        tex->SetTexID(ImTextureID_Invalid);
                        tex->SetStatus(ImTextureStatus_Destroyed);
                    }
                }
            }
        }

        win.state_.wait_for_async_tasks();
        ImGui::DestroyContext(ctx);
        return true;
    }

    static bool run_full_table_autofit_headless() {
        IMGUI_CHECKVERSION();
        ImGuiContext* ctx = ImGui::CreateContext();
        if (!ctx) return false;

        ImGuiIO& io = ImGui::GetIO();
        io.DisplaySize = ImVec2(1280.0f, 720.0f);
        io.DeltaTime   = 1.0f / 60.0f;
        io.IniFilename = nullptr;
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;

        if (!configure_multilingual_fonts(13.0f)) {
            ImGui::DestroyContext(ctx);
            return false;
        }

        UiState st;
        const std::string long_offscreen_title =
            "Offscreen Symphony No. 9 in D Minor — Extended Full-Table AutoFit Verification Movement";
        for (int i = 0; i < 100; ++i) {
            UiTrack t;
            t.track_id   = static_cast<uint64_t>(i + 1);
            t.in_library = true;
            t.title      = (i == 99) ? long_offscreen_title : "A";
            t.artist     = "Art";
            t.album      = "Alb";
            t.filepath   = "/tmp/t" + std::to_string(i) + ".wav";
            t.filename   = "t" + std::to_string(i) + ".wav";
            st.all_tracks.push_back(std::move(t));
            st.filtered_track_indices.push_back(i);
        }

        float expected_min_w = 0.0f;
        float measured_col_w = 0.0f;

        for (int frame = 0; frame < 3; ++frame) {
            ImGui::NewFrame();
            ImGui::SetNextWindowPos(ImVec2(0, 0));
            ImGui::SetNextWindowSize(ImVec2(800, 220));
            if (ImGui::Begin("##AutoFitVerifyWin")) {
                if (frame == 0) {
                    expected_min_w = ImGui::CalcTextSize(long_offscreen_title.c_str()).x;
                }
                ImGuiTableFlags flags = ImGuiTableFlags_ScrollX | ImGuiTableFlags_ScrollY |
                                        ImGuiTableFlags_Resizable | ImGuiTableFlags_SizingFixedFit;
                if (ImGui::BeginTable("##AutoFitVerifyTbl", COL_COUNT, flags, ImVec2(760, 180))) {
                    ImGui::TableSetupScrollFreeze(0, 1);
                    for (int c = 0; c < COL_COUNT; ++c) {
                        char col_lbl[16];
                        std::snprintf(col_lbl, sizeof(col_lbl), "C%d", c);
                        ImGui::TableSetupColumn(col_lbl, ImGuiTableColumnFlags_WidthFixed, 60.0f, c);
                    }
                    ImGuiTable* tbl = ImGui::GetCurrentTable();
                    apply_full_table_autofit(tbl, [&](int col_idx) {
                        return measure_track_table_column_width(st, col_idx);
                    });
                    ImGui::TableHeadersRow();

                    if (frame == 1) {
                        ImGui::TableSetColumnWidthAutoSingle(tbl, COL_TITLE);
                    }
                    if (frame == 2) {
                        measured_col_w = tbl->Columns[COL_TITLE].WidthGiven;
                    }

                    ImGuiListClipper clipper;
                    clipper.Begin(static_cast<int>(st.filtered_track_indices.size()));
                    while (clipper.Step()) {
                        for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
                            ImGui::TableNextRow();
                            if (ImGui::TableSetColumnIndex(COL_TITLE)) {
                                ImGui::TextUnformatted(st.all_tracks[row].title.c_str());
                            }
                        }
                    }
                    ImGui::EndTable();
                }
            }
            ImGui::End();
            ImGui::Render();
            if (ImDrawData* dd = ImGui::GetDrawData(); dd && dd->Textures) {
                for (ImTextureData* tex : *dd->Textures) {
                    if (tex->Status == ImTextureStatus_WantCreate || tex->Status == ImTextureStatus_WantUpdates) {
                        tex->SetTexID(static_cast<ImTextureID>(1));
                        tex->SetStatus(ImTextureStatus_OK);
                    }
                }
            }
        }

        ImGui::DestroyContext(ctx);
        return (expected_min_w > 200.0f && measured_col_w >= expected_min_w);
    }
};

namespace test {

int run_suite_ui_themes() {
    namespace fs = std::filesystem;
    std::error_code ec;
    TempDirGuard tmp("ui_themes");
    const fs::path& tmp_dir = tmp.path();

    // 1. Patch v0.5.1: 4-Quadrant Submenu Alignment & Full-Table Column Auto-Fit
    {
        const xcm::SubmenuRect outer{8.0f, 8.0f, 1272.0f, 712.0f};
        const float pad_y  = 6.0f;
        const float border = 1.0f;

        xcm::SubmenuPos p_rd = xcm::compute_aligned_submenu_pos(
            {100.0f, 100.0f, 260.0f, 240.0f}, {106.0f, 140.0f, 254.0f, 156.0f},
            180.0f, 100.0f, outer, pad_y, border);
        if (p_rd.opened_left || p_rd.opened_up ||
            std::fabs(p_rd.x - (260.0f - border)) > 0.5f ||
            std::fabs((p_rd.y + pad_y) - 140.0f) > 0.5f) return 1;

        xcm::SubmenuPos p_ld = xcm::compute_aligned_submenu_pos(
            {1120.0f, 100.0f, 1265.0f, 240.0f}, {1126.0f, 140.0f, 1259.0f, 156.0f},
            180.0f, 100.0f, outer, pad_y, border);
        if (!p_ld.opened_left || p_ld.opened_up ||
            std::fabs((p_ld.x + 180.0f) - (1120.0f + border)) > 0.5f ||
            std::fabs((p_ld.y + pad_y) - 140.0f) > 0.5f) return 1;

        xcm::SubmenuPos p_ru = xcm::compute_aligned_submenu_pos(
            {100.0f, 590.0f, 260.0f, 700.0f}, {106.0f, 670.0f, 254.0f, 686.0f},
            180.0f, 120.0f, outer, pad_y, border);
        if (p_ru.opened_left || !p_ru.opened_up ||
            std::fabs(p_ru.x - (260.0f - border)) > 0.5f ||
            std::fabs((p_ru.y + 120.0f - pad_y) - 686.0f) > 0.5f) return 1;

        xcm::SubmenuPos p_lu = xcm::compute_aligned_submenu_pos(
            {1120.0f, 590.0f, 1265.0f, 700.0f}, {1126.0f, 670.0f, 1259.0f, 686.0f},
            180.0f, 120.0f, outer, pad_y, border);
        if (!p_lu.opened_left || !p_lu.opened_up ||
            std::fabs((p_lu.x + 180.0f) - (1120.0f + border)) > 0.5f ||
            std::fabs((p_lu.y + 120.0f - pad_y) - 686.0f) > 0.5f) return 1;

        if (!AppWindowTestAccessor::run_full_table_autofit_headless()) {
            std::fprintf(stderr, "[FAIL] v0.5.1 full-table column auto-fit verification failed.\n");
            return 1;
        }
    }
    std::printf("  [OK] Patch v0.5.1 Submenu Alignment (4 Quadrants) & Full-Table Column Auto-Fit\n");

    // 2. Phase 10: Legacy MiniVisMode::Both Migration, Spectrogram/VU Tick, Aero Translucent Palette & WaylandBackdropBlur
    {
        xcm::DatabaseManager p10_db;
        if (!p10_db.open(":memory:")) return 1;
        xcm::DbSessionState leg_vis{};
        leg_vis.mini_vis_mode      = 2;
        leg_vis.full_vis_mode      = static_cast<int>(xcm::FullVisMode::Vectorscope);
        leg_vis.theme_id           = static_cast<int>(xcm::ThemeId::Windows7Aero);
        leg_vis.aero_tint_preset   = 2;
        leg_vis.aero_glass_opacity = 0.54f;
        p10_db.save_session_state(leg_vis);

        xcm::UiState p10_ui;
        p10_ui.init_defaults(nullptr, &p10_db);
        if (p10_ui.mini_vis_mode != xcm::MiniVisMode::Spectrum ||
            p10_ui.full_vis_mode != xcm::FullVisMode::Vectorscope ||
            p10_ui.theme_id != xcm::ThemeId::Windows7Aero ||
            p10_ui.aero_tint_preset != 2 ||
            std::fabs(p10_ui.aero_glass_opacity - 0.54f) > 1e-3f) return 1;

        p10_ui.playback_status = xcm::PlaybackStatus::Playing;
        const int col_before = p10_ui.spectrogram_write_col;
        for (int f = 0; f < 5; ++f) p10_ui.tick(1.0 / 30.0);
        if (p10_ui.spectrogram_write_col == col_before ||
            p10_ui.vu_rms_left <= 0.0f || p10_ui.vu_peak_hold_left <= 0.0f) return 1;

        const xcm::ThemePalette aero_pal = xcm::get_theme_palette(xcm::ThemeId::Windows7Aero, 0, 0.62f);
        const uint32_t aero_main_a  = (aero_pal.bg_main  >> 24) & 0xFFu;
        const uint32_t aero_panel_a = (aero_pal.bg_panel >> 24) & 0xFFu;
        if (aero_main_a >= 255u || aero_panel_a >= 255u || aero_main_a == 0u) return 1;

        for (int tid = 0; tid < 4; ++tid) {
            const xcm::ThemePalette opq = xcm::get_theme_palette(static_cast<xcm::ThemeId>(tid));
            if (((opq.bg_main >> 24) & 0xFFu) != 255u || ((opq.bg_panel >> 24) & 0xFFu) != 255u) return 1;
        }

        xcm::WaylandBackdropBlur headless_blur;
        if (headless_blur.has_compositor_blur() ||
            std::string(headless_blur.backend_name()) != "In-App Kawase GL") return 1;
    }
    std::printf("  [OK] Phase 10 Visualization Studio Migration, Aero Translucent Palette & WaylandBackdropBlur Fallback\n");

    // 3. Phase 12: 4-Quadrant Dropdown Alignment, External INI Custom .theme Engine, Explorer Aero & Session Migration
    {
        const xcm::SubmenuRect vp{0.0f, 0.0f, 1360.0f, 820.0f};
        const xcm::SubmenuRect top_btn{12.0f, 2.0f, 64.0f, 24.0f};
        const auto dd_normal = xcm::compute_aligned_dropdown_pos(top_btn, 180.0f, 220.0f, vp, 1.0f, false);
        if (dd_normal.opened_up || dd_normal.opened_left ||
            std::fabs(dd_normal.x - top_btn.min_x) > 1.0f ||
            std::fabs(dd_normal.y - top_btn.max_y) > 1.0f) return 1;

        const xcm::SubmenuRect bot_btn{1020.0f, 792.0f, 1074.0f, 814.0f};
        const auto dd_bot = xcm::compute_aligned_dropdown_pos(bot_btn, 175.0f, 160.0f, vp, 1.0f, true);
        if (!dd_bot.opened_up || dd_bot.opened_left ||
            std::fabs(dd_bot.x - bot_btn.min_x) > 1.0f ||
            std::fabs((dd_bot.y + 160.0f) - bot_btn.min_y) > 1.0f) return 1;

        const xcm::SubmenuRect bot_right_btn{1290.0f, 792.0f, 1352.0f, 814.0f};
        const auto dd_br = xcm::compute_aligned_dropdown_pos(bot_right_btn, 190.0f, 140.0f, vp, 1.0f, true);
        if (!dd_br.opened_up || !dd_br.opened_left ||
            std::fabs((dd_br.x + 190.0f) - bot_right_btn.max_x) > 1.0f ||
            std::fabs((dd_br.y + 140.0f) - bot_right_btn.min_y) > 1.0f) return 1;

        const xcm::SubmenuRect top_right_btn{1295.0f, 40.0f, 1352.0f, 62.0f};
        const auto dd_tr = xcm::compute_aligned_dropdown_pos(top_right_btn, 180.0f, 120.0f, vp, 1.0f, false);
        if (dd_tr.opened_up || !dd_tr.opened_left ||
            std::fabs((dd_tr.x + 180.0f) - top_right_btn.max_x) > 1.0f ||
            std::fabs(dd_tr.y - top_right_btn.max_y) > 1.0f) return 1;

        auto& reg = xcm::ThemeRegistry::instance();
        reg.reload();
        if (reg.themes().size() < 5 ||
            !reg.find_by_id("classic_dark") || !reg.find_by_id("winamp_retro") ||
            !reg.find_by_id("amber_crt") || !reg.find_by_id("wireframe_light") ||
            !reg.find_by_id("windows7_aero")) {
            std::fprintf(stderr, "[FAIL] Phase 12 failed to load all 5 built-in .theme definitions.\n");
            return 1;
        }

        fs::path p12_themes_dir = tmp_dir / "p12_themes";
        fs::create_directories(p12_themes_dir, ec);
        fs::path custom_theme_path = p12_themes_dir / "custom_neon_glass.theme";
        {
            std::ofstream tf(custom_theme_path, std::ios::binary | std::ios::trunc);
            tf << "[meta]\n"
               << "id = custom_neon_glass\n"
               << "name = Custom Neon Glass\n"
               << "author = VerifySuite\n"
               << "description = Phase 12 verification custom INI glass theme.\n"
               << "light_content = false\n"
               << "spectrogram_ramp = custom\n\n"
               << "[palette]\n"
               << "bg_main = #10142440\n"
               << "bg_panel = #18203448\n"
               << "bg_content = #141822F8\n"
               << "bg_content_alt = #1A202EF8\n"
               << "bg_recessed = #0E111AFF\n"
               << "bg_vis_canvas = #080A10FF\n"
               << "bg_header = #243052A0\n"
               << "bg_active_tab = #4466B8E0\n"
               << "bg_selection = #2E4880FF\n"
               << "bg_popup = #161C2AFC\n"
               << "text_primary = #F0F4FFFF\n"
               << "text_secondary = #9AA8C8FF\n"
               << "text_chrome = #FFFFFFFF\n"
               << "text_on_accent = #0A1018FF\n"
               << "accent_primary = #50C8FFFF\n"
               << "accent_secondary = #40E8A0FF\n"
               << "spec_stop_0 = #04060CFF\n"
               << "spec_stop_1 = #183080FF\n"
               << "spec_stop_2 = #8020C0FF\n"
               << "spec_stop_3 = #F04090FF\n"
               << "spec_stop_4 = #FFF4D0FF\n\n"
               << "[metrics]\n"
               << "window_rounding = 6.0\n"
               << "frame_rounding = 5.0\n\n"
               << "[glass]\n"
               << "translucent_window = true\n"
               << "compositor_blur = true\n"
               << "kawase_blur = true\n"
               << "allow_tint_presets = false\n"
               << "tint_color = #4488EE\n"
               << "glass_opacity = 0.72\n"
               << "ambient_cover_refraction = true\n\n"
               << "[chrome]\n"
               << "double_bevel = true\n"
               << "glossy_headers = true\n"
               << "diagonal_streaks = true\n"
               << "text_halo = true\n";
        }
        reg.reload(p12_themes_dir.string());
        const xcm::ThemeDefinition* custom_def = reg.find_by_id("custom_neon_glass");
        if (!custom_def || custom_def->is_builtin ||
            custom_def->name != "Custom Neon Glass" ||
            !custom_def->glass.translucent_window || !custom_def->glass.kawase_blur ||
            !custom_def->chrome.double_bevel || !custom_def->chrome.glossy_headers ||
            custom_def->spectrogram_ramp != xcm::SpectrogramRampId::Custom ||
            std::fabs(custom_def->metrics.window_rounding - 6.0f) > 1e-3f) return 1;

        const xcm::ThemePalette custom_pal = xcm::resolve_theme_palette(*custom_def, 0, 0.62f);
        if (xcm::spectrogram_heatmap_color(0.0f, custom_pal) != custom_pal.spec_stops[0] ||
            xcm::spectrogram_heatmap_color(1.0f, custom_pal) != custom_pal.spec_stops[4]) return 1;

        auto calc_luma = [](ImU32 col) -> float {
            const float r = static_cast<float>((col >> 0)  & 0xFFu) / 255.0f;
            const float g = static_cast<float>((col >> 8)  & 0xFFu) / 255.0f;
            const float b = static_cast<float>((col >> 16) & 0xFFu) / 255.0f;
            return 0.2126f * r + 0.7152f * g + 0.0722f * b;
        };
        const xcm::ThemePalette win7_pal = xcm::get_theme_palette("windows7_aero", xcm::ThemeId::Windows7Aero, 0, 0.62f);
        const xcm::ThemePalette wire_pal = xcm::get_theme_palette("wireframe_light", xcm::ThemeId::WireframeLight);
        const uint32_t win7_chrome_a  = (win7_pal.bg_panel   >> 24) & 0xFFu;
        const uint32_t win7_content_a = (win7_pal.bg_content >> 24) & 0xFFu;
        if (!win7_pal.translucent_window || !win7_pal.light_content ||
            win7_chrome_a == 0u || win7_chrome_a >= 255u ||
            win7_content_a < 240u ||
            calc_luma(win7_pal.bg_content) < 0.85f ||
            calc_luma(win7_pal.text_primary) > 0.25f ||
            calc_luma(win7_pal.text_chrome) < 0.85f ||
            calc_luma(win7_pal.bg_vis_canvas) < 0.75f ||
            calc_luma(wire_pal.bg_vis_canvas) < 0.75f ||
            calc_luma(xcm::spectrogram_heatmap_color(0.0f, wire_pal)) < 0.75f ||
            calc_luma(xcm::spectrogram_heatmap_color(0.0f, win7_pal)) < 0.75f) return 1;

        xcm::DatabaseManager p12_db;
        if (!p12_db.open(":memory:")) return 1;
        xcm::DbSessionState p12_sess{};
        p12_sess.top_deck_tab     = 2;
        p12_sess.active_theme_key = "custom_neon_glass";
        if (!p12_db.save_session_state(p12_sess)) return 1;
        xcm::UiState p12_ui;
        p12_ui.init_defaults(nullptr, &p12_db);
        if (p12_ui.active_theme_key != "custom_neon_glass" ||
            p12_ui.top_deck_tab != xcm::TopDeckRightTab::Equalizer) return 1;

        reg.reload();
    }
    std::printf("  [OK] Phase 12 Dropdown Alignment, External INI Theme Engine & Explorer Aero Invariants\n");

    // 4. Phase 14: Non-Blocking Async Cover Art Decoding & Async Next-Track Preload + Full Headless Dear ImGui Pass
    {
        fs::path album_dir = tmp_dir / "async_album";
        fs::create_directories(album_dir, ec);
        std::string w1 = (album_dir / "01_first.wav").string();
        std::string w2 = (album_dir / "02_second.wav").string();
        std::string cov_png = (album_dir / "cover.png").string();
        write_test_wav_file(w1, 44100, 1500, 120.0f, true);
        write_test_wav_file(w2, 44100, 1500, 124.0f, false);
        if (!write_test_png_2x2(cov_png)) return 1;

        xcm::DatabaseManager ui_db;
        if (!ui_db.open(":memory:")) return 1;
        ui_db.add_library_folder(album_dir.string());
        xcm::LibraryScanner sc;
        if (sc.scan_directories_sync(ui_db, {album_dir.string()}) != 2) return 1;

        xcm::AudioEngine ui_audio;
        if (!ui_audio.init_dsp_buffers(44100.0f)) return 1;

        // Test async active cover art, async editor cover art, and async standard next-track preload
        {
            xcm::UiState async_ui;
            async_ui.init_defaults(&ui_audio, &ui_db);
            async_ui.gapless_playback = true;
            async_ui.queue_play_tracks({0, 1});
            async_ui.wait_for_async_tasks();

            if (!async_ui.cover_art_dirty || async_ui.cover_art_width != 2 || async_ui.cover_art_height != 2 ||
                async_ui.cover_art_rgba.size() != 16 || async_ui.cover_art_uri.empty()) {
                std::fprintf(stderr, "[FAIL] Phase 14 async active cover art decode failed (w=%d, h=%d, bytes=%zu).\n",
                             async_ui.cover_art_width, async_ui.cover_art_height, async_ui.cover_art_rgba.size());
                return 1;
            }

            async_ui.open_metadata_editor_single(0);
            async_ui.wait_for_async_tasks();
            if (async_ui.metadata_editor.art_width != 2 || async_ui.metadata_editor.art_height != 2 ||
                async_ui.metadata_editor.art_rgba.size() != 16) {
                std::fprintf(stderr, "[FAIL] Phase 14 async Metadata Editor cover art decode failed.\n");
                return 1;
            }

            // Trigger standard next-track async preload (track duration is 1.5s < 15s preload window)
            async_ui.sync_standard_next_track_preload();
            async_ui.wait_for_async_tasks();
            if (async_ui.preloaded_next_queue_pos != 1 || async_ui.preloaded_next_filepath.empty()) {
                std::fprintf(stderr, "[FAIL] Phase 14 async standard next-track preload failed (qpos=%d).\n",
                             async_ui.preloaded_next_queue_pos);
                return 1;
            }
        }

        // Phase 15: Quality Area-Averaged Downsampling + High-Resolution (1600px) Cover Art Viewer Decode & Modal
        {
            fs::path hires_dir = tmp_dir / "hires_art_album";
            fs::create_directories(hires_dir, ec);
            std::string hw_wav = (hires_dir / "01_hires.wav").string();
            std::string hw_png = (hires_dir / "cover.png").string();
            write_test_wav_file(hw_wav, 44100, 1000, 124.0f, true);
            // 2000x1000 1px alternating black/white checkerboard (2:1 aspect ratio)
            if (!write_test_checkerboard_png(hw_png, 2000, 1000)) {
                std::fprintf(stderr, "[FAIL] Phase 15 failed to generate 2000x1000 test PNG.\n");
                return 1;
            }

            // (a) Verify thumbnail (256px max): 256x128 preserving 2:1 aspect ratio AND area-averaged ~128 gray
            xcm::CoverArtDecoded thumb{};
            if (!xcm::LibraryScanner::extract_cover_art(hw_wav, 256, thumb, true) ||
                !thumb.ok || thumb.width != 256 || thumb.height != 128 ||
                thumb.original_width != 2000 || thumb.original_height != 1000 ||
                thumb.source != xcm::CoverArtSource::Folder ||
                thumb.source_label != "Folder (cover.png)") {
                std::fprintf(stderr, "[FAIL] Phase 15 thumbnail decode/aspect/metadata check failed (%dx%d orig %dx%d src=%s).\n",
                             thumb.width, thumb.height, thumb.original_width, thumb.original_height,
                             thumb.source_label.c_str());
                return 1;
            }
            // Center pixel of area-averaged 1px black/white checkerboard must be ~128 (NOT 0 or 255 from nearest-neighbor!)
            const size_t mid_idx = (static_cast<size_t>(64) * 256u + 128u) * 4u;
            const int mid_r = static_cast<int>(thumb.rgba[mid_idx]);
            if (mid_r < 110 || mid_r > 145) {
                std::fprintf(stderr, "[FAIL] Phase 15 area-averaged downsampling failed (center pixel=%d, expected ~128).\n", mid_r);
                return 1;
            }

            // (b) Verify high-res viewer path (1600px cap): 1600x800 preserving 2:1 aspect ratio + native 2000x1000 metadata
            xcm::CoverArtDecoded hires{};
            if (!xcm::LibraryScanner::extract_cover_art(hw_wav, 1600, hires, false) ||
                !hires.ok || hires.width != 1600 || hires.height != 800 ||
                hires.original_width != 2000 || hires.original_height != 1000 ||
                hires.rgba.size() != static_cast<size_t>(1600u * 800u * 4u)) {
                std::fprintf(stderr, "[FAIL] Phase 15 high-res 1600px viewer decode failed (%dx%d).\n",
                             hires.width, hires.height);
                return 1;
            }

            // (c) Verify async open_album_art_viewer & close_album_art_viewer via UiState
            xcm::UiState vw_ui;
            vw_ui.init_defaults(nullptr, nullptr);
            xcm::UiTrack trk{};
            trk.filepath = hw_wav;
            trk.title    = "HiRes Track";
            trk.artist   = "HiRes Artist";
            trk.album    = "HiRes Album";
            vw_ui.open_album_art_viewer(trk, false);
            vw_ui.wait_for_async_tasks();
            if (!vw_ui.album_art_viewer.is_open || vw_ui.album_art_viewer.loading ||
                vw_ui.album_art_viewer.width != 1600 || vw_ui.album_art_viewer.height != 800 ||
                vw_ui.album_art_viewer.original_width != 2000 || vw_ui.album_art_viewer.original_height != 1000 ||
                vw_ui.album_art_viewer.source != xcm::CoverArtSource::Folder) {
                std::fprintf(stderr, "[FAIL] Phase 15 async Album Art Viewer state verification failed.\n");
                return 1;
            }
            vw_ui.close_album_art_viewer();
            if (vw_ui.album_art_viewer.is_open || !vw_ui.album_art_viewer.rgba.empty()) {
                std::fprintf(stderr, "[FAIL] Phase 15 close_album_art_viewer failed to release pixel buffer.\n");
                return 1;
            }
        }

        // Full 10-frame headless Dear ImGui layout pass (populated + empty DB) including distro-agnostic Fontconfig Unicode glyphs
        xcm::AppWindow test_win;
        if (!AppWindowTestAccessor::run_headless_ui_pass(test_win, &ui_audio, &ui_db)) {
            std::fprintf(stderr, "[FAIL] Populated headless UI layout + Fontconfig Unicode glyph pass failed.\n");
            return 1;
        }
        // Verify 1024x768 XGA layout pass, "Help" titlebar drag exclusion, & center-cropped non-square cover art UVs
        xcm::DatabaseManager empty_db;
        if (!empty_db.open(":memory:") || !AppWindowTestAccessor::run_headless_ui_pass(test_win, &ui_audio, &empty_db)) {
            std::fprintf(stderr, "[FAIL] Empty-library headless UI layout pass failed.\n");
            return 1;
        }
        {
            IMGUI_CHECKVERSION();
            ImGuiContext* crop_ctx = ImGui::CreateContext();
            ImGuiIO& crop_io = ImGui::GetIO();
            crop_io.DisplaySize = ImVec2(1024.0f, 768.0f);
            crop_io.DeltaTime   = 1.0f / 60.0f;
            crop_io.IniFilename = nullptr;
            crop_io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
            if (!xcm::configure_multilingual_fonts(13.0f)) {
                ImGui::DestroyContext(crop_ctx);
                return 1;
            }
            ImGui::NewFrame();
            ImDrawList* dl = ImGui::GetBackgroundDrawList();
            const int vtx_before = dl->VtxBuffer.Size;
            const xcm::ThemePalette def_pal = xcm::get_theme_palette("classic_dark", xcm::ThemeId::ClassicDark);
            // 2:1 landscape texture (400x200) inside a square 100x100 box must center-crop U in [0.25, 0.75]
            xcm::draw_album_art_box(dl, ImVec2(10.0f, 10.0f), ImVec2(110.0f, 110.0f),
                                    nullptr, def_pal, 0.0, false,
                                    static_cast<ImTextureID>(1), 400, 200);
            bool found_cropped_uv = false;
            for (int vi = vtx_before; vi + 3 < dl->VtxBuffer.Size; ++vi) {
                if (std::fabs(dl->VtxBuffer[vi].uv.x - 0.25f) < 0.01f &&
                    std::fabs(dl->VtxBuffer[vi + 2].uv.x - 0.75f) < 0.01f) {
                    found_cropped_uv = true;
                    break;
                }
            }
            ImGui::EndFrame();
            ImGui::DestroyContext(crop_ctx);
            if (!found_cropped_uv) {
                std::fprintf(stderr, "[FAIL] Non-square album art preview failed to center-crop UVs.\n");
                return 1;
            }
        }
    }
    std::printf("  [OK] Phase 14 & 15 UI (Async Cover Art + Preload, Area-Resampled 1600px Album Art Viewer, Fontconfig Headless Pass)\n");
    return 0;
}

} // namespace test
} // namespace xcm
