#include "ui/app_window.hpp"
#include "ui/widgets/popup_helpers.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <imgui.h>

namespace xcm {

// =============================================================================
// 1. WINDOW TITLE & MENU BAR (26px base height, scaled by ui_scale)
// =============================================================================
void AppWindow::render_title_bar(float width, const ThemePalette& pal) {
    const float s    = state_.ui_scale;
    const float tb_h = std::round(26.0f * s);

    ImGui::PushStyleColor(ImGuiCol_ChildBg, pal.bg_header);
    ImGui::BeginChild("##TitleBar", ImVec2(width, tb_h), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar);

    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 p_min = ImGui::GetWindowPos();
    ImVec2 p_max(p_min.x + width, p_min.y + tb_h);
    if (pal.double_bevel || pal.glossy_headers || pal.diagonal_streaks) {
        draw_aero_glass_bevel(dl, p_min, p_max, 0.0f,
                              pal.glossy_headers, pal.diagonal_streaks,
                              pal.bevel_inner_color, pal.bevel_outer_color);
    }

    const float btn_h = std::round(20.0f * s);
    const float btn_y = std::floor((tb_h - btn_h) * 0.5f);
    const float txt_y = std::floor((tb_h - ImGui::GetFontSize()) * 0.5f);

    ImGui::SetCursorPos(ImVec2(std::round(8.0f * s), btn_y));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(std::round(5.0f * s), 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(std::round(2.0f * s), 0.0f));

    // App Icon badge + Menus: [xc] File | Play | Options | View | Help
    ImGui::PushStyleColor(ImGuiCol_Button, pal.accent_primary);
    ImGui::PushStyleColor(ImGuiCol_Text, pal.text_on_accent);
    const float xc_w = std::max(std::round(24.0f * s), ImGui::CalcTextSize("xc").x + std::round(10.0f * s));
    ImGui::Button("xc", ImVec2(xc_w, btn_h));
    ImGui::PopStyleColor(2);

    static constexpr const char* kMenuLabels[5] = {"File", "Play", "Options", "View", "Help"};
    static constexpr const char* kMenuPopups[5] = {"Menu_File", "Menu_Play", "Menu_Options", "Menu_View", "Menu_Help"};

    int open_menu_idx = -1;
    for (int m = 0; m < 5; ++m) {
        if (ImGui::IsPopupOpen(kMenuPopups[m])) {
            open_menu_idx = m;
            break;
        }
    }

    const bool glass_chrome_btns = (pal.translucent_window && pal.light_content);
    if (glass_chrome_btns) {
        ImGui::PushStyleColor(ImGuiCol_Button,        IM_COL32(255, 255, 255, 34));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, IM_COL32(220, 242, 255, 96));
        ImGui::PushStyleColor(ImGuiCol_Text,          pal.text_chrome);
    }

    ImVec2 btn_min[5];
    ImVec2 btn_max[5];
    for (int m = 0; m < 5; ++m) {
        ImGui::SameLine();
        ImGui::SetCursorPosY(btn_y);
        const bool is_open = (open_menu_idx == m);
        if (is_open) {
            ImGui::PushStyleColor(ImGuiCol_Button, pal.bg_active_tab);
        }
        const float lbl_w = ImGui::CalcTextSize(kMenuLabels[m]).x + std::round(12.0f * s);
        if (ImGui::Button(kMenuLabels[m], ImVec2(lbl_w, btn_h))) {
            ImGui::OpenPopup(kMenuPopups[m]);
            open_menu_idx = m;
        }
        if (is_open) {
            ImGui::PopStyleColor();
        }
        btn_min[m] = ImGui::GetItemRectMin();
        btn_max[m] = ImGui::GetItemRectMax();

        // While any top-bar dropdown is open, hovering over another top-bar menu button
        // automatically switches the active dropdown without requiring a click outside.
        if (open_menu_idx != -1 && open_menu_idx != m &&
            ImGui::IsMouseHoveringRect(btn_min[m], btn_max[m], false)) {
            ImGui::OpenPopup(kMenuPopups[m]);
            open_menu_idx = m;
        }

        if (m + 1 < 5) {
            ImGui::SameLine();
            ImGui::SetCursorPosY(txt_y);
            ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.text_chrome_secondary), "|");
        }
    }

    if (glass_chrome_btns) {
        ImGui::PopStyleColor(3);
    }

    // Menu Popups — flush-aligned below the titlebar with automatic viewport edge flipping
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.0f * s, 6.0f * s));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8.0f * s, 5.0f * s));

    auto anchor_top = [&](int idx) -> std::pair<ImVec2, ImVec2> {
        return {ImVec2(btn_min[idx].x, p_min.y), ImVec2(btn_max[idx].x, p_min.y + tb_h)};
    };

    {
        auto [a_min, a_max] = anchor_top(0);
        if (begin_aligned_dropdown("Menu_File", a_min, a_max, false)) {
            if (ImGui::MenuItem("Open Audio File... (Eject)", "E / Ctrl+O")) {
                state_.workspace_tab = WorkspaceTab::BrowserFileInfo;
            }
            if (ImGui::MenuItem("Manage Library Folders...", "Ctrl+L")) {
                state_.show_manage_library_modal = true;
            }
            if (ImGui::MenuItem("Shared Libraries (Local Network)...",
                                state_.lan_service.is_enabled() ? "On" : "Off")) {
                state_.workspace_tab = WorkspaceTab::MediaLibrary;
                state_.library_nav   = LibraryNavNode::SharedLibraries;
                state_.mark_session_dirty();
            }
            if (ImGui::MenuItem("Rescan Library Folders Now", "F5")) {
                state_.trigger_library_rescan();
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Export Queue to playlist.m3u8")) {
                state_.export_queue_to_m3u8(state_.m3u8_path_input);
            }
            if (ImGui::MenuItem("Import playlist.m3u8 to Queue")) {
                state_.import_m3u8_to_queue(state_.m3u8_path_input, false);
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Quit xcMusic", "Ctrl+Q")) {
                running_ = false;
            }
            ImGui::EndPopup();
        }
    }

    {
        auto [a_min, a_max] = anchor_top(1);
        if (begin_aligned_dropdown("Menu_Play", a_min, a_max, false)) {
            const char* play_pause_lbl = (state_.playback_status == PlaybackStatus::Playing)
                                             ? "Pause (Playing)"
                                             : (state_.playback_status == PlaybackStatus::Paused)
                                                   ? "Resume (Paused)"
                                                   : "Play";
            if (ImGui::MenuItem(play_pause_lbl, "Space", state_.playback_status == PlaybackStatus::Playing)) {
                state_.transport_play_pause_toggle();
            }
            if (ImGui::MenuItem("Stop", "S", state_.playback_status == PlaybackStatus::Stopped)) {
                state_.transport_stop();
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Previous Track", "P / Ctrl+Left")) {
                state_.transport_prev();
            }
            if (ImGui::MenuItem(state_.autodj_enabled ? "Next Track (Skip to Out-Cue)" : "Next Track", "N / Ctrl+Right")) {
                state_.transport_next();
            }
            if (ImGui::MenuItem("Seek Backward (-5s)", "Left")) {
                state_.transport_seek(state_.elapsed_sec - 5.0);
            }
            if (ImGui::MenuItem("Seek Forward (+5s)", "Right")) {
                state_.transport_seek(state_.elapsed_sec + 5.0);
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Shuffle", "M", &state_.shuffle_enabled)) {
                state_.reset_shuffle_history();
            }
            if (ImGui::MenuItem("Cycle Repeat Mode", "R")) {
                state_.repeat_mode = static_cast<RepeatMode>((static_cast<int>(state_.repeat_mode) + 1) % 3);
            }
            ImGui::EndPopup();
        }
    }

    {
        auto [a_min, a_max] = anchor_top(2);
        if (begin_aligned_dropdown("Menu_Options", a_min, a_max, false)) {
            if (ImGui::MenuItem("Equalizer Panel", nullptr, state_.top_deck_tab == TopDeckRightTab::Equalizer)) {
                state_.top_deck_tab = TopDeckRightTab::Equalizer;
            }
            if (ImGui::MenuItem("Audio Options Panel", nullptr, state_.top_deck_tab == TopDeckRightTab::Options)) {
                state_.top_deck_tab = TopDeckRightTab::Options;
            }
            ImGui::Separator();
            ImGui::MenuItem("Close [X] to System Tray", nullptr, &state_.close_to_tray);
            if (ImGui::MenuItem("Shared Libraries (Local Network)...",
                                state_.lan_service.is_enabled() ? "On" : "Off",
                                state_.workspace_tab == WorkspaceTab::MediaLibrary &&
                                state_.library_nav == LibraryNavNode::SharedLibraries)) {
                state_.workspace_tab = WorkspaceTab::MediaLibrary;
                state_.library_nav   = LibraryNavNode::SharedLibraries;
                state_.mark_session_dirty();
            }
            if (ImGui::MenuItem("Live Radio Broadcast...",
                                state_.radio_service.is_broadcasting() ? "LIVE" : "Off",
                                state_.workspace_tab == WorkspaceTab::MediaLibrary &&
                                state_.library_nav == LibraryNavNode::LiveRadio)) {
                state_.workspace_tab = WorkspaceTab::MediaLibrary;
                state_.library_nav   = LibraryNavNode::LiveRadio;
                state_.mark_session_dirty();
            }
            {
                const bool can_toggle_autodj = state_.autodj_enabled || state_.autodj_pool_status.ready;
                if (ImGui::MenuItem("Enable AutoDJ Engine", nullptr, state_.autodj_enabled, can_toggle_autodj)) {
                    if (state_.toggle_autodj_enabled()) {
                        state_.workspace_tab = WorkspaceTab::AutoDJ;
                    }
                }
                if (!can_toggle_autodj && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
                    ImGui::SetTooltip("%s", state_.autodj_pool_status.block_reason.c_str());
                }
            }
            ImGui::EndPopup();
        }
    }

    {
        auto [a_min, a_max] = anchor_top(3);
        if (begin_aligned_dropdown("Menu_View", a_min, a_max, false)) {
            if (ImGui::MenuItem("Media Library", "F1", state_.workspace_tab == WorkspaceTab::MediaLibrary))
                state_.workspace_tab = WorkspaceTab::MediaLibrary;
            if (ImGui::MenuItem("AutoDJ Mixing Deck", "F2", state_.workspace_tab == WorkspaceTab::AutoDJ))
                state_.workspace_tab = WorkspaceTab::AutoDJ;
            if (ImGui::MenuItem("Visualizations", "F3", state_.workspace_tab == WorkspaceTab::Visualizations))
                state_.workspace_tab = WorkspaceTab::Visualizations;
            if (ImGui::MenuItem("Browser / File Info", "F4", state_.workspace_tab == WorkspaceTab::BrowserFileInfo))
                state_.workspace_tab = WorkspaceTab::BrowserFileInfo;
            ImGui::Separator();

            // View -> Themes aligned submenu (Phase 12 external INI theme engine + Aero glass tuning)
            if (begin_aligned_submenu("Themes")) {
                auto& reg = ThemeRegistry::instance();
                reg.ensure_loaded();
                const auto& all_themes = reg.themes();
                const ThemeDefinition& active_def = reg.resolve(state_.active_theme_key, state_.theme_id);

                bool printed_custom_sep = false;
                for (size_t ti = 0; ti < all_themes.size(); ++ti) {
                    const ThemeDefinition& td = all_themes[ti];
                    if (!td.is_builtin && !printed_custom_sep) {
                        ImGui::Separator();
                        ImGui::TextDisabled("Custom Themes");
                        printed_custom_sep = true;
                    }
                    const bool is_cur = (active_def.id == td.id);
                    ImGui::PushID(static_cast<int>(ti));
                    if (ImGui::MenuItem(td.name.c_str(), td.is_builtin ? nullptr : ".theme", is_cur)) {
                        state_.select_theme_by_key(td.id);
                    }
                    if (ImGui::IsItemHovered() && !td.description.empty()) {
                        ImGui::SetTooltip("%s%s%s",
                                          td.description.c_str(),
                                          td.source_path.empty() ? "" : "\nFile: ",
                                          td.source_path.c_str());
                    }
                    ImGui::PopID();
                }

                // Inline Aero Glass Tint Presets & Opacity tuning when active theme allows live glass tinting
                if (active_def.glass.translucent_window && active_def.glass.allow_tint_presets) {
                    ImGui::Separator();
                    ImGui::TextDisabled("Aero Glass Tint & Opacity");
                    const float sw = std::round(18.0f * s);
                    const float sh = std::round(16.0f * s);
                    for (int tp = 0; tp < 5; ++tp) {
                        const AeroTintColor tc = get_aero_tint_preset(tp);
                        ImGui::PushID(1000 + tp);
                        ImGui::PushStyleColor(ImGuiCol_Button,        ImVec4(tc.r, tc.g, tc.b, 0.94f));
                        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(std::min(1.0f, tc.r + 0.14f),
                                                                             std::min(1.0f, tc.g + 0.14f),
                                                                             std::min(1.0f, tc.b + 0.14f), 1.0f));
                        ImGui::PushStyleColor(ImGuiCol_Border, (state_.aero_tint_preset == tp)
                                                                   ? ImVec4(1.0f, 1.0f, 1.0f, 1.0f)
                                                                   : ImVec4(0.1f, 0.2f, 0.3f, 0.8f));
                        if (ImGui::Button("##MenuAeroTint", ImVec2(sw, sh))) {
                            state_.aero_tint_preset = tp;
                        }
                        ImGui::PopStyleColor(3);
                        if (ImGui::IsItemHovered()) {
                            ImGui::SetTooltip("Aero Glass Tint: %s\nBackdrop Blur: %s",
                                              tc.name, wayland_blur_.backend_name());
                        }
                        ImGui::PopID();
                        if (tp < 4) ImGui::SameLine(0.0f, 4.0f * s);
                    }
                    float op_pct = state_.aero_glass_opacity * 100.0f;
                    ImGui::SetNextItemWidth(std::round(168.0f * s));
                    if (ImGui::SliderFloat("##MenuAeroOpacity", &op_pct, 25.0f, 90.0f, "Glass: %.0f%%")) {
                        state_.aero_glass_opacity = std::clamp(op_pct * 0.01f, 0.25f, 0.90f);
                    }
                    if (ImGui::IsItemHovered()) {
                        ImGui::SetTooltip("Aero Chrome Glass Opacity (Blur: %s)", wayland_blur_.backend_name());
                    }
                }

                ImGui::Separator();
                if (ImGui::MenuItem("Reload Themes")) {
                    reg.reload();
                    state_.spectrogram_dirty = true;
                    char msg[128];
                    std::snprintf(msg, sizeof(msg), "Reloaded %zu theme(s) from themes folders.", reg.themes().size());
                    state_.library_status_msg = msg;
                }
                if (ImGui::MenuItem("Open Themes Folder")) {
                    open_user_themes_folder();
                }
                ImGui::EndMenu();
            }

            if (begin_aligned_submenu("UI Scale")) {
                struct ScaleOption { int mode; const char* label; };
                static constexpr ScaleOption kScaleOpts[] = {
                    {0, "Auto (DPI / Resolution)"},
                    {6, "75% (0.75x)"},
                    {7, "85% (0.85x)"},
                    {8, "90% (0.90x)"},
                    {1, "100% (1.00x)"},
                    {2, "125% (1.25x)"},
                    {3, "150% (1.50x)"},
                    {4, "175% (1.75x)"},
                    {5, "200% (2.00x)"}
                };
                for (const auto& opt : kScaleOpts) {
                    if (ImGui::MenuItem(opt.label, nullptr, state_.ui_scale_mode == opt.mode)) {
                        state_.ui_scale_mode = opt.mode;
                        state_.mark_session_dirty();
                    }
                }
                ImGui::EndMenu();
            }
            ImGui::MenuItem("Collapse Playlist Queue", "Tab", &state_.playlist_collapsed);
            ImGui::EndPopup();
        }
    }

    {
        auto [a_min, a_max] = anchor_top(4);
        if (begin_aligned_dropdown("Menu_Help", a_min, a_max, false)) {
            if (ImGui::MenuItem("User Manual (HTML)...", "Shift+F1")) {
                open_user_manual();
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Keyboard Shortcuts...", "?")) {
                state_.show_shortcuts_modal = true;
            }
            if (ImGui::MenuItem("Search Query Reference...")) {
                state_.show_search_help_modal = true;
            }
            if (ImGui::MenuItem("Custom Theme Guide...")) {
                state_.show_theme_help_modal = true;
            }
            ImGui::Separator();
            if (ImGui::MenuItem("About xcMusic...")) {
                state_.show_about_modal = true;
            }
            ImGui::EndPopup();
        }
    }
    ImGui::PopStyleVar(2);

    // Right Window Controls: [LIVE] (when broadcasting) + [_] [#] [X]
    const float wbtn_w    = std::max(std::round(28.0f * s), ImGui::CalcTextSize("[#]").x + std::round(8.0f * s));
    const float wbtn_sp   = std::round(4.0f * s);
    const float right_pad = std::round(6.0f * s);
    const float win_ctrl_x = width - (wbtn_w * 3.0f + wbtn_sp * 2.0f + right_pad);

    float drag_right_bound = win_ctrl_x - std::round(6.0f * s);
    if (state_.radio_service.is_broadcasting()) {
        char live_badge[32];
        std::snprintf(live_badge, sizeof(live_badge), "LIVE (%d)", state_.radio_service.active_listener_count());
        const float live_w = ImGui::CalcTextSize(live_badge).x + std::round(12.0f * s);
        const float live_x = win_ctrl_x - live_w - std::round(8.0f * s);
        if (live_x > (btn_max[4].x - p_min.x) + std::round(24.0f * s)) {
            drag_right_bound = live_x - std::round(6.0f * s);
            ImGui::SetCursorPos(ImVec2(live_x, btn_y));
            ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(195, 48, 52, 235));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, IM_COL32(220, 66, 70, 255));
            ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(255, 255, 255, 255));
            if (ImGui::Button(live_badge, ImVec2(live_w, btn_h))) {
                state_.workspace_tab = WorkspaceTab::MediaLibrary;
                state_.library_nav   = LibraryNavNode::LiveRadio;
                state_.mark_session_dirty();
            }
            ImGui::PopStyleColor(3);
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("Live Radio ON AIR (%s)\nClick to manage broadcast & users.",
                                  state_.radio_service.effective_stream_url().c_str());
            }
        }
    }

    // Record exact draggable titlebar span strictly between "Help" right edge and left-most right control
    titlebar_drag_min_x_ = (btn_max[4].x - p_min.x) + std::round(6.0f * s);
    titlebar_drag_max_x_ = drag_right_bound;

    // Centered Title: xcMusic (clipped strictly inside the free span so it never overlaps menus)
    const char* title_str = state_.autodj_enabled ? "xcMusic [AutoDJ Active]" : "xcMusic";
    ImVec2 title_sz = ImGui::CalcTextSize(title_str);
    const float free_span = titlebar_drag_max_x_ - titlebar_drag_min_x_;
    if (free_span > title_sz.x + 8.0f) {
        const float ideal_x = (width - title_sz.x) * 0.5f;
        const float clamped_x = std::clamp(ideal_x, titlebar_drag_min_x_ + 4.0f, titlebar_drag_max_x_ - title_sz.x - 4.0f);
        draw_aero_halo_text(dl,
                            ImVec2(p_min.x + clamped_x, p_min.y + std::floor((tb_h - title_sz.y) * 0.5f)),
                            pal.text_chrome, title_str, pal.text_halo, pal.halo_color);
    }

    if (glass_chrome_btns) {
        ImGui::PushStyleColor(ImGuiCol_Button,        IM_COL32(255, 255, 255, 38));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, IM_COL32(220, 242, 255, 110));
        ImGui::PushStyleColor(ImGuiCol_Text,          pal.text_chrome);
    }
    ImGui::SetCursorPos(ImVec2(win_ctrl_x, btn_y));
    if (ImGui::Button("[_]", ImVec2(wbtn_w, btn_h))) {
        minimize_window();
    }
    ImGui::SameLine(0.0f, wbtn_sp);
    if (ImGui::Button("[#]", ImVec2(wbtn_w, btn_h))) {
        toggle_maximize_window();
    }
    ImGui::SameLine(0.0f, wbtn_sp);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, IM_COL32(210, 50, 50, 255));
    if (ImGui::Button("[X]", ImVec2(wbtn_w, btn_h))) {
        request_window_close_or_tray();
    }
    ImGui::PopStyleColor();
    if (glass_chrome_btns) {
        ImGui::PopStyleColor(3);
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", state_.close_to_tray
                                    ? "Minimize to System Tray (Ctrl+Q to Quit)"
                                    : "Close xcMusic (Ctrl+Q)");
    }

    ImGui::PopStyleVar(2);

    // Bottom 1px border of titlebar
    dl->AddLine(ImVec2(p_min.x, p_max.y - 1.0f), ImVec2(p_max.x, p_max.y - 1.0f), pal.border_strong, 1.0f);

    ImGui::EndChild();
    ImGui::PopStyleColor();
}

} // namespace xcm
