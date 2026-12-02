#include "ui/app_window.hpp"
#include "ui/widgets/popup_helpers.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <unordered_set>
#include <imgui.h>

namespace xcm {

// =============================================================================
// 3. MAIN WORKSPACE: LEFT TABBED WORKSPACE + RIGHT DOCKED PLAYLIST QUEUE
// =============================================================================
void AppWindow::render_workspace(float width, float height, const ThemePalette& pal) {
    const float s = state_.ui_scale;
    const float base_w = width / std::max(0.5f, s);
    const float compact_t = std::clamp((base_w - 980.0f) / (1320.0f - 980.0f), 0.0f, 1.0f);
    const float queue_base_w = 272.0f + 28.0f * compact_t;
    const float right_pane_w = std::round((state_.playlist_collapsed ? 32.0f : queue_base_w) * s);
    const float left_pane_w  = std::max(300.0f * s, width - right_pane_w);
    const float strip_h      = std::round(28.0f * s);

    // Layout containers stay transparent so glossy Aero header strips (##WorkspaceTabStrip, ##QueueHeader)
    // composite cleanly over the Wayland/Kawase glass backdrop while content bodies paint crisp pal.bg_content!
    ImGui::PushStyleColor(ImGuiCol_ChildBg, IM_COL32(0, 0, 0, 0));
    ImGui::BeginChild("##MainWorkspace", ImVec2(width, height), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 ws_min = ImGui::GetWindowPos();

    // 3A. Left Workspace
    ImGui::SetCursorPos(ImVec2(0.0f, 0.0f));
    ImGui::BeginChild("##LeftWorkspace", ImVec2(left_pane_w, height), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar);
    {
        ImGui::PopStyleColor(); // Restore default pal.bg_content ChildBg for child workspace panels
        ImDrawList* ldl = ImGui::GetWindowDrawList();
        ImVec2 lp_min = ImGui::GetWindowPos();

        // Workspace Mode Switcher Tabs (28px base height — Aero glass chrome strip!)
        ImGui::PushStyleColor(ImGuiCol_ChildBg, pal.bg_header);
        ImGui::BeginChild("##WorkspaceTabStrip", ImVec2(left_pane_w, strip_h), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar);
        if (pal.glossy_headers || pal.double_bevel) {
            ImVec2 ts_min = ImGui::GetWindowPos();
            draw_aero_glass_bevel(ImGui::GetWindowDrawList(), ts_min,
                                  ImVec2(ts_min.x + left_pane_w, ts_min.y + strip_h),
                                  0.0f, pal.glossy_headers, false,
                                  pal.bevel_inner_color, pal.bevel_outer_color);
        }
        const float ws_btn_h = std::round(22.0f * s);
        const float ws_btn_y = std::floor((strip_h - ws_btn_h) * 0.5f);
        ImGui::SetCursorPos(ImVec2(std::round(8.0f * s), ws_btn_y));
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(std::round(8.0f * s), 0.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(std::round(4.0f * s), 0.0f));

        const bool glass_tabs = (pal.translucent_window && pal.light_content);
        auto ws_tab_btn = [&](const char* label, WorkspaceTab tab) {
            const bool active = (state_.workspace_tab == tab);
            if (active) {
                ImGui::PushStyleColor(ImGuiCol_Button, pal.accent_primary);
                ImGui::PushStyleColor(ImGuiCol_Text, pal.text_on_accent);
            } else if (glass_tabs) {
                ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(255, 255, 255, 34));
                ImGui::PushStyleColor(ImGuiCol_Text, pal.text_chrome);
            }
            const float bw = ImGui::CalcTextSize(label).x + std::round(14.0f * s);
            if (ImGui::Button(label, ImVec2(bw, ws_btn_h))) {
                state_.workspace_tab = tab;
            }
            if (active || glass_tabs) ImGui::PopStyleColor(2);
        };

        ws_tab_btn("[Media Library]", WorkspaceTab::MediaLibrary);
        ImGui::SameLine();
        ws_tab_btn("[AutoDJ]", WorkspaceTab::AutoDJ);
        ImGui::SameLine();
        ws_tab_btn("[Visualizations]", WorkspaceTab::Visualizations);
        ImGui::SameLine();
        ws_tab_btn("[Browser / File Info]", WorkspaceTab::BrowserFileInfo);

        ImGui::PopStyleVar(2);
        ImGui::EndChild();
        ImGui::PopStyleColor();

        ldl->AddLine(ImVec2(lp_min.x, lp_min.y + strip_h),
                     ImVec2(lp_min.x + left_pane_w, lp_min.y + strip_h), pal.border_strong, 1.0f);

        // Active Workspace Content (crisp pal.bg_content Light Explorer surface in Aero!)
        const float body_h = std::max(60.0f, height - strip_h);
        ImGui::SetCursorPos(ImVec2(0.0f, strip_h));
        switch (state_.workspace_tab) {
            case WorkspaceTab::MediaLibrary:
                render_media_library_tab(left_pane_w, body_h, pal);
                break;
            case WorkspaceTab::AutoDJ:
                render_autodj_tab(left_pane_w, body_h, pal);
                break;
            case WorkspaceTab::Visualizations:
                render_visualizations_tab(left_pane_w, body_h, pal);
                break;
            case WorkspaceTab::BrowserFileInfo:
                render_browser_tab(left_pane_w, body_h, pal);
                break;
        }
    }
    ImGui::EndChild();

    // 3B. Right Docked Pane: Playlist Editor (Current Queue)
    ImGui::SetCursorPos(ImVec2(left_pane_w, 0.0f));
    render_playlist_queue(right_pane_w, height, pal);

    // 2px vertical divider between Left Workspace and Right Docked Playlist
    dl->AddLine(ImVec2(ws_min.x + left_pane_w, ws_min.y),
                ImVec2(ws_min.x + left_pane_w, ws_min.y + height), pal.border_strong, 2.0f);

    ImGui::EndChild();
}

// =============================================================================
// SHARED UNIFIED TRACK RIGHT-CLICK CONTEXT MENU (Local Media, Queue, Playlists, History)
// =============================================================================
void AppWindow::render_track_context_menu(TrackContextSource source,
                                          const std::vector<int>& target_track_indices,
                                          int primary_track_idx,
                                          int queue_pos,
                                          const std::vector<int>& selected_queue_positions) {
    if (primary_track_idx < 0 || primary_track_idx >= static_cast<int>(state_.all_tracks.size())) {
        return;
    }

    std::vector<int> targets = target_track_indices;
    if (targets.empty()) {
        targets.push_back(primary_track_idx);
    }

    // Deduplicated track indices for metadata/library batch actions
    std::vector<int> unique_targets;
    unique_targets.reserve(targets.size());
    std::unordered_set<int> seen_idx;
    bool any_tracked       = false;
    bool any_local_tracked = false;
    bool any_ratable       = false;
    for (int tidx : targets) {
        if (tidx < 0 || tidx >= static_cast<int>(state_.all_tracks.size())) continue;
        if (seen_idx.insert(tidx).second) {
            unique_targets.push_back(tidx);
            const UiTrack& tr = state_.all_tracks[tidx];
            if (tr.in_library && tr.track_id != 0) {
                any_tracked = true;
                if (!tr.is_remote_only()) {
                    any_local_tracked = true;
                }
            }
            if ((tr.in_library || tr.is_offline_remote) && tr.track_id != 0) {
                any_ratable = true;
            }
        }
    }
    if (unique_targets.empty()) return;

    const UiTrack& primary = state_.all_tracks[primary_track_idx];
    const bool primary_tracked = (primary.in_library && primary.track_id != 0);
    const size_t sel_count = (source == TrackContextSource::ActiveQueue && !selected_queue_positions.empty())
                                 ? selected_queue_positions.size()
                                 : targets.size();

    if (sel_count > 1) {
        ImGui::TextDisabled("%zu tracks selected", sel_count);
        ImGui::Separator();
    }

    // --- Group 1: Playback & Multi-Source Selection ---
    if (ImGui::MenuItem("Play", nullptr, false, !primary.is_offline_remote || sel_count > 1)) {
        state_.queue_play_tracks(targets);
    }
    if (unique_targets.size() == 1 &&
        (primary.source_kind == TrackSourceKind::Both || primary.remote_sources.size() > 1)) {
        if (begin_aligned_submenu("Play From Source", true)) {
            if (!primary.local_filepath.empty()) {
                const bool using_local = primary.active_source_peer_uuid.empty();
                char loc_lbl[128];
                std::snprintf(loc_lbl, sizeof(loc_lbl), "Local Disk (Self — Preferred)  [%s %d kbps]",
                              primary.codec_type.c_str(), primary.bitrate_kbps);
                if (ImGui::MenuItem(loc_lbl, nullptr, using_local)) {
                    state_.play_track_from_source(primary_track_idx, "");
                }
            }
            for (const auto& rs : primary.remote_sources) {
                const bool using_this = (primary.active_source_peer_uuid == rs.peer_uuid);
                char peer_lbl[192];
                std::snprintf(peer_lbl, sizeof(peer_lbl), "%s  [%s %d kbps | %.0fms | %.0f%%]",
                              rs.peer_name.c_str(),
                              rs.codec_type.c_str(),
                              rs.bitrate_kbps,
                              rs.ewma_rtt_ms,
                              rs.reliability_score * 100.0f);
                if (ImGui::MenuItem(peer_lbl, nullptr, using_this, rs.online)) {
                    state_.play_track_from_source(primary_track_idx, rs.peer_uuid);
                }
            }
            ImGui::EndMenu();
        }
    }
    if (source == TrackContextSource::ActiveQueue && queue_pos >= 0) {
        if (ImGui::MenuItem("Jump to File", nullptr, false, !primary.is_offline_remote)) {
            state_.queue_jump_to(queue_pos);
        }
    }

    ImGui::Separator();

    // --- Group 2: Queue & Library ---
    if (source != TrackContextSource::ActiveQueue) {
        if (ImGui::MenuItem("Enqueue")) {
            state_.queue_enqueue_tracks(targets);
        }
    }

    const bool can_add_playlist = (any_ratable && !state_.playlists.empty());
    if (begin_aligned_submenu("Add to Playlist", can_add_playlist)) {
        for (int p = 0; p < static_cast<int>(state_.playlists.size()); ++p) {
            if (ImGui::MenuItem(state_.playlists[p].name.c_str())) {
                state_.add_tracks_to_playlist(p, unique_targets);
            }
        }
        ImGui::EndMenu();
    }
    if (!any_ratable && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip("Untracked external files cannot be added to SQLite playlists");
    }

    if (ImGui::MenuItem("Send to AutoDJ Deck B", nullptr, false, primary_tracked)) {
        state_.autodj_deck_b_track = primary_track_idx;
        state_.workspace_tab = WorkspaceTab::AutoDJ;
    }
    if (!primary_tracked && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip("Untracked or offline files are disallowed in AutoDJ");
    }

    if (source == TrackContextSource::LocalMedia) {
        if (ImGui::MenuItem("Remove from Library", nullptr, false, any_local_tracked)) {
            state_.remove_tracks_from_library(unique_targets);
        }
        if (!any_local_tracked && any_tracked && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
            ImGui::SetTooltip("Remote LAN peer tracks are managed on their owning peer");
        }
    }
    if (source == TrackContextSource::ActiveQueue) {
        if (ImGui::MenuItem("Remove Selection")) {
            state_.queue_remove_selected();
        }
        if (ImGui::MenuItem("Crop Selection")) {
            state_.queue_crop_selection();
        }
    }

    ImGui::Separator();

    // --- Group 3: Metadata ---
    if (begin_aligned_submenu("Set Rating", any_ratable)) {
        for (int r = 5; r >= 0; --r) {
            char r_lbl[32];
            if (r == 0) {
                std::snprintf(r_lbl, sizeof(r_lbl), "0 Stars (Clear)");
            } else {
                std::snprintf(r_lbl, sizeof(r_lbl), "%d Star%s", r, (r == 1) ? "" : "s");
            }
            const bool is_cur = (unique_targets.size() == 1 && any_ratable && primary.rating == r);
            if (ImGui::MenuItem(r_lbl, nullptr, is_cur)) {
                for (int tidx : unique_targets) {
                    state_.set_track_rating(tidx, r);
                }
            }
        }
        ImGui::EndMenu();
    }
    if (!any_ratable && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip("Ratings are stored for tracked library & LAN peer tracks only");
    }

    char fi_lbl[80];
    if (unique_targets.size() > 1) {
        std::snprintf(fi_lbl, sizeof(fi_lbl), "File Info... (%zu)", unique_targets.size());
    } else if (primary.is_remote_only()) {
        std::snprintf(fi_lbl, sizeof(fi_lbl), "Inspect Remote File Info... (Read-Only)");
    } else {
        std::snprintf(fi_lbl, sizeof(fi_lbl), "File Info...");
    }
    if (ImGui::MenuItem(fi_lbl)) {
        state_.open_metadata_editor(unique_targets);
    }

    ImGui::Separator();

    // --- Group 4: Discovery & System ---
    if (ImGui::MenuItem("Search Artist", nullptr, false, !primary.artist.empty())) {
        state_.search_library_artist(primary.artist);
    }
    if (ImGui::MenuItem("Search Album", nullptr, false, !primary.album.empty())) {
        state_.search_library_album(primary.album);
    }
    if (ImGui::MenuItem("Explore Item Folder", nullptr, false, !primary.filepath.empty() && !primary.is_remote_only())) {
        explore_item_folder(primary.filepath);
    }
}

// =============================================================================
// 3B. RIGHT DOCKED PANE: PLAYLIST EDITOR / CURRENT QUEUE
// =============================================================================
void AppWindow::render_playlist_queue(float width, float height, const ThemePalette& pal) {
    const float s = state_.ui_scale;
    state_.sync_queue_selection_size();

    ImGui::PushStyleColor(ImGuiCol_ChildBg, IM_COL32(0, 0, 0, 0));
    ImGui::BeginChild("##PlaylistQueuePane", ImVec2(width, height), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar);
    ImGui::PopStyleColor();
    if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows)) {
        queue_pane_focused_    = true;
        library_table_focused_ = false;
    }

    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 p0 = ImGui::GetWindowPos();

    if (state_.playlist_collapsed) {
        dl->AddRectFilled(p0, ImVec2(p0.x + width, p0.y + height), pal.bg_panel);
        ImGui::SetCursorPos(ImVec2(4.0f * s, 4.0f * s));
        const bool glass_col = (pal.translucent_window && pal.light_content);
        if (glass_col) {
            ImGui::PushStyleColor(ImGuiCol_Button,        IM_COL32(255, 255, 255, 36));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, IM_COL32(220, 242, 255, 100));
            ImGui::PushStyleColor(ImGuiCol_Text,          pal.text_chrome);
        }
        if (ImGui::Button(">>", ImVec2(24.0f * s, 22.0f * s))) {
            state_.playlist_collapsed = false;
        }
        if (glass_col) ImGui::PopStyleColor(3);
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Expand Playlist Editor (Current Queue)");
        }
        ImGui::EndChild();
        return;
    }

    const float hdr_h = std::round(28.0f * s);
    const float bar_h = std::round(36.0f * s);

    // Crisp Explorer content fill strictly below the translucent Aero header strip
    dl->AddRectFilled(ImVec2(p0.x, p0.y + hdr_h), ImVec2(p0.x + width, p0.y + height), pal.bg_content);

    // Header (28px scaled): Aero glass header strip matching WorkspaceTabStrip
    ImGui::PushStyleColor(ImGuiCol_ChildBg, pal.bg_header);
    ImGui::BeginChild("##QueueHeader", ImVec2(width, hdr_h), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar);
    if (pal.glossy_headers || pal.double_bevel) {
        ImVec2 qh_min = ImGui::GetWindowPos();
        draw_aero_glass_bevel(ImGui::GetWindowDrawList(), qh_min,
                              ImVec2(qh_min.x + width, qh_min.y + hdr_h),
                              0.0f, pal.glossy_headers, false,
                              pal.bevel_inner_color, pal.bevel_outer_color);
    }
    const bool glass_hdr = (pal.translucent_window && pal.light_content);
    const float col_btn_h = std::round(22.0f * s);
    const float col_btn_y = std::floor((hdr_h - col_btn_h) * 0.5f);
    const float col_btn_w = std::max(std::round(74.0f * s), ImGui::CalcTextSize("[Collapse]").x + std::round(10.0f * s));
    const float col_btn_x = width - col_btn_w - std::round(6.0f * s);

    ImGui::PushClipRect(ImVec2(p0.x + 6.0f * s, p0.y), ImVec2(p0.x + col_btn_x - 4.0f * s, p0.y + hdr_h), true);
    ImGui::SetCursorPos(ImVec2(std::round(8.0f * s), std::floor((hdr_h - ImGui::GetFontSize()) * 0.5f)));
    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.text_chrome), "Playlist Editor (Queue)");
    ImGui::PopClipRect();

    ImGui::SetCursorPos(ImVec2(col_btn_x, col_btn_y));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(2.0f * s, 0.0f));
    if (glass_hdr) {
        ImGui::PushStyleColor(ImGuiCol_Button,        IM_COL32(255, 255, 255, 36));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, IM_COL32(220, 242, 255, 100));
        ImGui::PushStyleColor(ImGuiCol_Text,          pal.text_chrome);
    }
    if (ImGui::Button("[Collapse]", ImVec2(col_btn_w, col_btn_h))) {
        state_.playlist_collapsed = true;
    }
    if (glass_hdr) ImGui::PopStyleColor(3);
    ImGui::PopStyleVar();
    ImGui::EndChild();
    ImGui::PopStyleColor();

    dl->AddLine(ImVec2(p0.x, p0.y + hdr_h), ImVec2(p0.x + width, p0.y + hdr_h), pal.border_strong, 1.0f);

    // Queued Tracks List Area
    const float list_h = std::max(60.0f * s, height - hdr_h - bar_h);
    ImVec2 qbox_min(p0.x + 8.0f * s, p0.y + hdr_h + 8.0f * s);
    ImVec2 qbox_max(p0.x + width - 8.0f * s, p0.y + hdr_h + list_h - 8.0f * s);
    dl->AddRectFilled(qbox_min, qbox_max, pal.bg_recessed);
    draw_dashed_rect(dl, qbox_min, qbox_max, pal.border_dashed);

    ImGui::SetCursorPos(ImVec2(14.0f * s, hdr_h + 12.0f * s));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, IM_COL32(0, 0, 0, 0));
    ImGui::BeginChild("##QueueListScroll", ImVec2(width - 28.0f * s, std::max(24.0f * s, list_h - 24.0f * s)), ImGuiChildFlags_None);
    if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows)) {
        queue_pane_focused_    = true;
        library_table_focused_ = false;
    }

    auto sel_positions_now = state_.get_selected_queue_positions();
    if (sel_positions_now.size() > 1) {
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.text_secondary),
                           "Active Queue (%zu tracks, %zu selected)",
                           state_.queue_track_indices.size(), sel_positions_now.size());
    } else {
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.text_secondary),
                           "Active Queue Tracklist (%zu)", state_.queue_track_indices.size());
    }

    if (state_.has_cached_active_track) {
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.accent_secondary),
                           "[Playing cached: %s - %s]",
                           state_.cached_active_track.artist.c_str(),
                           state_.cached_active_track.title.c_str());
    }
    ImGui::Dummy(ImVec2(1.0f, 3.0f * s));

    double queue_total_sec = 0.0;
    for (int i = 0; i < static_cast<int>(state_.queue_track_indices.size()); ++i) {
        int tidx = state_.queue_track_indices[i];
        if (tidx < 0 || tidx >= static_cast<int>(state_.all_tracks.size())) continue;
        const UiTrack& t = state_.all_tracks[tidx];
        queue_total_sec += t.duration_sec;

        const bool is_playing_row = (!state_.has_cached_active_track &&
                                     i == state_.active_queue_pos &&
                                     state_.playback_status != PlaybackStatus::Stopped);
        const bool is_sel_row     = state_.is_queue_pos_selected(i);

        ImGui::PushID(i);
        char row_text[360];
        bool pushed_row_col = false;
        if (is_playing_row) {
            std::snprintf(row_text, sizeof(row_text), "> %d. %s - %s (%s) <",
                          i + 1, t.artist.c_str(), t.title.c_str(),
                          UiState::format_time(t.duration_sec).c_str());
            ImGui::PushStyleColor(ImGuiCol_Text, pal.accent_primary);
            pushed_row_col = true;
        } else if (t.is_offline_remote) {
            std::snprintf(row_text, sizeof(row_text), "%d. [Offline: %s] %s - %s (%s)",
                          i + 1,
                          t.offline_peer_name.empty() ? "LAN Peer" : t.offline_peer_name.c_str(),
                          t.artist.c_str(), t.title.c_str(),
                          UiState::format_time(t.duration_sec).c_str());
            ImGui::PushStyleColor(ImGuiCol_Text, pal.text_secondary);
            pushed_row_col = true;
        } else {
            std::snprintf(row_text, sizeof(row_text), "%d. %s - %s (%s)",
                          i + 1, t.artist.c_str(), t.title.c_str(),
                          UiState::format_time(t.duration_sec).c_str());
        }

        if (ImGui::Selectable(row_text, is_sel_row, ImGuiSelectableFlags_AllowDoubleClick)) {
            const ImGuiIO& io = ImGui::GetIO();
            state_.select_queue_pos(i, io.KeyCtrl, io.KeyShift);
            queue_pane_focused_    = true;
            library_table_focused_ = false;
            if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && !t.is_offline_remote) {
                state_.queue_jump_to(i);
            }
        }
        if (ImGui::IsItemHovered() && !t.filepath.empty()) {
            if (t.is_offline_remote) {
                ImGui::SetTooltip("Peer '%s' is currently offline or muted.\nKept in queue without interfering with playback; skipped automatically until peer reconnects.",
                                  t.offline_peer_name.empty() ? "LAN Peer" : t.offline_peer_name.c_str());
            } else if (!t.in_library) {
                ImGui::SetTooltip("%s\n[Untracked / Queue-Only — Excluded from Library DB & AutoDJ]",
                                  t.filepath.c_str());
            } else {
                ImGui::SetTooltip("%s  [%s]", t.filepath.c_str(), t.source_label());
            }
        }

        if (ImGui::BeginPopupContextItem("QueueItemCtx")) {
            queue_pane_focused_    = true;
            library_table_focused_ = false;
            if (!state_.is_queue_pos_selected(i)) {
                state_.select_queue_pos(i, false, false);
            }
            auto sel_qpos   = state_.get_selected_queue_positions();
            auto sel_tracks = state_.get_selected_queue_track_indices();
            render_track_context_menu(TrackContextSource::ActiveQueue,
                                      sel_tracks, tidx, i, sel_qpos);
            ImGui::EndPopup();
        }

        if (pushed_row_col) {
            ImGui::PopStyleColor();
        }
        ImGui::PopID();
    }
    ImGui::EndChild();
    ImGui::PopStyleColor();

    // Playlist Bottom Action Bar (36px scaled) — ALL dropdowns flush-aligned above trigger buttons!
    const float bar_y = height - bar_h;
    dl->AddLine(ImVec2(p0.x, p0.y + bar_y), ImVec2(p0.x + width, p0.y + bar_y), pal.border_strong, 1.0f);

    ImGui::SetCursorPos(ImVec2(6.0f * s, bar_y + 7.0f * s));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(3.0f * s, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(3.0f * s, 3.0f * s));

    // +Add Dropdown: Native SDL3 Wayland/Portal File & Directory Dialogs
    if (ImGui::SmallButton("+Add")) {
        ImGui::OpenPopup("QueueAddPopup");
    }
    const ImVec2 add_min = ImGui::GetItemRectMin();
    const ImVec2 add_max = ImGui::GetItemRectMax();
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.0f * s, 6.0f * s));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8.0f * s, 5.0f * s));
    if (begin_aligned_dropdown("QueueAddPopup", add_min, add_max, true)) {
        if (ImGui::MenuItem("Add File(s)...")) {
            open_add_files_dialog();
        }
        if (ImGui::MenuItem("Add Directory...")) {
            open_add_folder_dialog();
        }
        ImGui::EndPopup();
    }
    ImGui::PopStyleVar(2);

    ImGui::SameLine();

    // -Rem Dropdown: Remove Selected, Crop Selection, Clear Playlist, Missing, Duplicates
    if (ImGui::SmallButton("-Rem")) {
        ImGui::OpenPopup("QueueRemPopup");
    }
    const ImVec2 rem_min = ImGui::GetItemRectMin();
    const ImVec2 rem_max = ImGui::GetItemRectMax();
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.0f * s, 6.0f * s));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8.0f * s, 5.0f * s));
    if (begin_aligned_dropdown("QueueRemPopup", rem_min, rem_max, true)) {
        const bool has_q   = !state_.queue_track_indices.empty();
        const bool has_sel = !state_.get_selected_queue_positions().empty();
        if (ImGui::MenuItem("Remove Selected", "Del", false, has_sel)) {
            state_.queue_remove_selected();
        }
        if (ImGui::MenuItem("Crop Selection", nullptr, false, has_sel)) {
            state_.queue_crop_selection();
        }
        if (ImGui::MenuItem("Clear Playlist", nullptr, false, has_q)) {
            state_.queue_clear();
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Remove Missing Items", nullptr, false, has_q)) {
            state_.queue_remove_missing_items();
        }
        if (ImGui::MenuItem("Remove Duplicate Entries", nullptr, false, state_.queue_track_indices.size() > 1)) {
            state_.queue_remove_duplicates();
        }
        ImGui::EndPopup();
    }
    ImGui::PopStyleVar(2);

    ImGui::SameLine();

    // Sel Dropdown: Select All, Select None, Invert Selection
    if (ImGui::SmallButton("Sel")) {
        ImGui::OpenPopup("QueueSelPopup");
    }
    const ImVec2 sel_min = ImGui::GetItemRectMin();
    const ImVec2 sel_max = ImGui::GetItemRectMax();
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.0f * s, 6.0f * s));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8.0f * s, 5.0f * s));
    if (begin_aligned_dropdown("QueueSelPopup", sel_min, sel_max, true)) {
        const bool has_q = !state_.queue_track_indices.empty();
        if (ImGui::MenuItem("Select All", "Ctrl+A", false, has_q)) {
            state_.queue_select_all();
        }
        if (ImGui::MenuItem("Select None", nullptr, false, has_q)) {
            state_.queue_select_none();
        }
        if (ImGui::MenuItem("Invert Selection", "Ctrl+I", false, has_q)) {
            state_.queue_invert_selection();
        }
        ImGui::EndPopup();
    }
    ImGui::PopStyleVar(2);

    ImGui::SameLine();

    // Misc Dropdown: Two Parent-Aligned Hover Submenus (File Info & Path | Sort Queue)
    if (ImGui::SmallButton("Misc")) {
        ImGui::OpenPopup("QueueMiscPopup");
    }
    const ImVec2 misc_min = ImGui::GetItemRectMin();
    const ImVec2 misc_max = ImGui::GetItemRectMax();
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.0f * s, 6.0f * s));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8.0f * s, 5.0f * s));
    if (begin_aligned_dropdown("QueueMiscPopup", misc_min, misc_max, true)) {
        const bool has_q = !state_.queue_track_indices.empty();
        auto sel_qpos    = state_.get_selected_queue_positions();
        int primary_qpos = -1;
        if (!sel_qpos.empty()) {
            primary_qpos = sel_qpos.front();
        } else if (has_q) {
            primary_qpos = std::clamp(state_.selected_queue_pos, 0, static_cast<int>(state_.queue_track_indices.size()) - 1);
        }

        if (begin_aligned_submenu("File Info & Path", has_q)) {
            if (ImGui::MenuItem("File info...", nullptr, false, has_q)) {
                auto sel_t = state_.get_selected_queue_track_indices();
                if (!sel_t.empty()) {
                    state_.open_metadata_editor(sel_t);
                } else if (primary_qpos >= 0) {
                    state_.open_metadata_editor_single(state_.queue_track_indices[primary_qpos]);
                }
            }
            if (ImGui::MenuItem("Change Entry Path...", nullptr, false, primary_qpos >= 0)) {
                state_.open_change_path_modal(primary_qpos);
            }
            ImGui::EndMenu();
        }

        if (begin_aligned_submenu("Sort Queue", state_.queue_track_indices.size() > 1)) {
            if (ImGui::MenuItem("Sort by Title")) {
                state_.queue_sort(QueueSortMode::ByTitle);
            }
            if (ImGui::MenuItem("Sort by Filename")) {
                state_.queue_sort(QueueSortMode::ByFilename);
            }
            if (ImGui::MenuItem("Sort by Path and Filename")) {
                state_.queue_sort(QueueSortMode::ByPathAndFilename);
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Reverse List")) {
                state_.queue_sort(QueueSortMode::Reverse);
            }
            if (ImGui::MenuItem("Randomize List")) {
                state_.queue_sort(QueueSortMode::Randomize);
            }
            ImGui::EndMenu();
        }
        ImGui::EndPopup();
    }
    ImGui::PopStyleVar(2);

    const float lo_w = ImGui::CalcTextSize("List Opts").x + std::round(8.0f * s);
    const float lo_x = width - lo_w - std::round(6.0f * s);

    ImGui::SameLine(0.0f, 4.0f * s);
    const float time_cur_x = ImGui::GetCursorPosX();
    if (lo_x - time_cur_x > 36.0f * s) {
        std::string q_time = UiState::format_time(state_.elapsed_sec) + "/" + UiState::format_time(queue_total_sec);
        ImGui::PushClipRect(ImVec2(p0.x + time_cur_x, p0.y + bar_y),
                            ImVec2(p0.x + lo_x - 3.0f * s, p0.y + height), true);
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.text_secondary), "%s", q_time.c_str());
        ImGui::PopClipRect();
    }

    ImGui::SameLine(lo_x);
    if (ImGui::SmallButton("List Opts")) {
        ImGui::OpenPopup("ListOptsPopup");
    }
    const ImVec2 lo_min = ImGui::GetItemRectMin();
    const ImVec2 lo_max = ImGui::GetItemRectMax();
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.0f * s, 6.0f * s));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8.0f * s, 5.0f * s));
    if (begin_aligned_dropdown("ListOptsPopup", lo_min, lo_max, true)) {
        if (ImGui::MenuItem("Load All Library Tracks")) {
            std::string active_fp;
            const bool was_active =
                (!state_.has_cached_active_track &&
                 (state_.playback_status == PlaybackStatus::Playing ||
                  state_.playback_status == PlaybackStatus::Paused));
            if (was_active) {
                if (const UiTrack* cur = state_.current_track()) {
                    active_fp = cur->filepath;
                }
            }
            std::vector<int> lib_tracks;
            lib_tracks.reserve(state_.all_tracks.size());
            int mapped_active = -1;
            for (int i = 0; i < static_cast<int>(state_.all_tracks.size()); ++i) {
                if (state_.all_tracks[i].in_library) {
                    if (was_active && !active_fp.empty() && state_.all_tracks[i].filepath == active_fp) {
                        mapped_active = static_cast<int>(lib_tracks.size());
                    }
                    lib_tracks.push_back(i);
                }
            }
            if (was_active && mapped_active < 0) {
                state_.cache_active_track_if_playing();
            }
            state_.queue_track_indices = std::move(lib_tracks);
            state_.selected_queue_mask.assign(state_.queue_track_indices.size(), 0);
            state_.sync_queue_selection_size();
            if (!state_.has_cached_active_track) {
                state_.active_queue_pos = (mapped_active >= 0) ? mapped_active : 0;
            }
            state_.reset_shuffle_history();
            state_.rebuild_autodj_planner_pool();
        }
        if (ImGui::MenuItem("Save Queue as SQLite Playlist")) {
            state_.create_new_playlist(state_.playlist_name_input, true);
        }
        if (ImGui::MenuItem("Export Queue as .m3u8")) {
            state_.export_queue_to_m3u8(state_.m3u8_path_input);
        }
        if (ImGui::MenuItem("Import .m3u8 into Queue")) {
            state_.import_m3u8_to_queue(state_.m3u8_path_input, false);
        }
        ImGui::EndPopup();
    }
    ImGui::PopStyleVar(2);

    ImGui::PopStyleVar(2);
    ImGui::EndChild();
}

} // namespace xcm
