#include "ui/app_window.hpp"
#include "ui/widgets/popup_helpers.hpp"
#include "ui/widgets/table_helpers.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <imgui.h>
#include <imgui_internal.h>

namespace xcm {

void AppWindow::render_media_library_tab(float width, float height, const ThemePalette& pal) {
    const float s             = state_.ui_scale;
    const float base_w        = width / std::max(0.5f, s);
    const float compact_t     = std::clamp((base_w - 680.0f) / (1020.0f - 680.0f), 0.0f, 1.0f);
    const float min_tree_w    = ImGui::CalcTextSize("[Library Actions / Manage]").x + std::round(22.0f * s);
    const float kTreeWidth    = std::max(min_tree_w, std::round((184.0f + 16.0f * compact_t) * s));
    const float kContentWidth = std::max(200.0f * s, width - kTreeWidth);

    ImGui::BeginChild("##MediaLibrarySplit", ImVec2(width, height), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 p0 = ImGui::GetWindowPos();

    // Left Tree Navigation (200px base)
    ImGui::SetCursorPos(ImVec2(0.0f, 0.0f));
    ImGui::BeginChild("##LibTreeNav", ImVec2(kTreeWidth, height), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar);
    {
        ImGui::SetCursorPos(ImVec2(8.0f * s, 8.0f * s));
        ImGui::Text("Library Tree Navigation");
        ImGui::Dummy(ImVec2(1.0f, 4.0f * s));

        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(4.0f * s, 5.0f * s));
        auto nav_item = [&](const char* label, LibraryNavNode node) {
            ImGui::SetCursorPosX(12.0f * s);
            bool selected = (state_.library_nav == node);
            if (ImGui::Selectable(label, selected, 0, ImVec2(kTreeWidth - 20.0f * s, 20.0f * s))) {
                state_.library_nav = node;
                if (node == LibraryNavNode::Devices) {
                    state_.refresh_portable_devices();
                } else if (node == LibraryNavNode::Playlists) {
                    state_.refresh_selected_playlist_tracks();
                } else if (node == LibraryNavNode::History && state_.db_manager) {
                    state_.history_records = state_.db_manager->load_play_history(200);
                }
            }
        };

        size_t local_media_cnt = 0;
        for (const auto& t : state_.all_tracks) {
            if (t.in_library) local_media_cnt++;
        }
        const auto paired_peers = state_.lan_service.list_paired_peers_status();
        size_t online_peers = 0;
        for (const auto& p : paired_peers) {
            if (p.online) ++online_peers;
        }
        char local_lbl[64], lan_lbl[64], radio_lbl[64], pl_lbl[64], hist_lbl[64];
        std::snprintf(local_lbl, sizeof(local_lbl), "• Local Media (%zu)", local_media_cnt);
        if (state_.lan_service.is_enabled()) {
            std::snprintf(lan_lbl, sizeof(lan_lbl), "• Shared Libraries (%zu/%zu)",
                          online_peers, paired_peers.size());
        } else {
            std::snprintf(lan_lbl, sizeof(lan_lbl), "• Shared Libraries (Off)");
        }
        if (state_.radio_service.is_broadcasting()) {
            std::snprintf(radio_lbl, sizeof(radio_lbl), "• Live Radio (LIVE: %d)",
                          state_.radio_service.active_listener_count());
        } else {
            std::snprintf(radio_lbl, sizeof(radio_lbl), "• Live Radio (Off)");
        }
        std::snprintf(pl_lbl,    sizeof(pl_lbl),    "• Playlists (%zu)",   state_.playlists.size());
        std::snprintf(hist_lbl,  sizeof(hist_lbl),  "• History (%zu)",     state_.history_records.size());

        nav_item(local_lbl, LibraryNavNode::LocalMedia);
        nav_item(lan_lbl,   LibraryNavNode::SharedLibraries);
        nav_item(radio_lbl, LibraryNavNode::LiveRadio);
        nav_item(pl_lbl,    LibraryNavNode::Playlists);
        nav_item("• Devices / Portables", LibraryNavNode::Devices);
        nav_item(hist_lbl,  LibraryNavNode::History);
        ImGui::PopStyleVar();

        // Scanner status indicator if background scan is running
        const float status_y = height - std::max(54.0f, std::round(72.0f * s));
        if (state_.scanner.is_scanning()) {
            ImGui::SetCursorPos(ImVec2(10.0f * s, status_y));
            ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.accent_primary),
                               "Scanning: %zu / %zu",
                               state_.scanner.files_processed(),
                               state_.scanner.files_discovered());
        } else if (!state_.library_status_msg.empty()) {
            ImGui::SetCursorPos(ImVec2(10.0f * s, status_y));
            ImGui::PushTextWrapPos(kTreeWidth - 8.0f * s);
            ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.text_secondary),
                               "%s", state_.library_status_msg.c_str());
            ImGui::PopTextWrapPos();
        }

        // Bottom pinned [Library Actions / Manage]
        ImVec2 tree_pos = ImGui::GetWindowPos();
        dl->AddLine(ImVec2(tree_pos.x, tree_pos.y + height - 34.0f * s),
                    ImVec2(tree_pos.x + kTreeWidth, tree_pos.y + height - 34.0f * s), pal.border_strong, 1.0f);
        ImGui::SetCursorPos(ImVec2(6.0f * s, height - 28.0f * s));
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(2.0f * s, 0.0f));
        if (ImGui::Button("[Library Actions / Manage]", ImVec2(kTreeWidth - 12.0f * s, std::round(22.0f * s)))) {
            state_.show_manage_library_modal = true;
        }
        ImGui::PopStyleVar();
    }
    ImGui::EndChild();

    dl->AddLine(ImVec2(p0.x + kTreeWidth, p0.y), ImVec2(p0.x + kTreeWidth, p0.y + height), pal.border_strong, 1.0f);

    // Right Media Library Content Area
    ImGui::SetCursorPos(ImVec2(kTreeWidth, 0.0f));
    ImGui::BeginChild("##LibContentArea", ImVec2(kContentWidth, height), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar);
    {
        ImVec2 cp0 = ImGui::GetWindowPos();

        if (state_.library_nav == LibraryNavNode::LocalMedia) {
            const float search_row_h   = std::round(32.0f * s);
            const bool  has_search_err = state_.active_parsed_query.has_error;
            const bool  search_dirty   = state_.is_search_input_dirty();
            const float err_row_h      = has_search_err ? std::round(24.0f * s) : 0.0f;
            const float search_bar_h   = search_row_h + err_row_h;
            // 1. Deferred Structured Search Bar ([Search] / Enter) + Sort / Rescan Controls
            //    (Column visibility/reordering is accessed via right-click on any column header)
            const float sb_btn_h  = std::round(22.0f * s);
            const float sb_btn_y  = std::floor((search_row_h - sb_btn_h) * 0.5f);
            const float sb_sp     = std::round(5.0f * s);
            const float srch_w    = std::max(std::round(64.0f * s), ImGui::CalcTextSize("[Search]").x + std::round(10.0f * s));
            const float clr_w     = std::max(std::round(56.0f * s), ImGui::CalcTextSize("[Clear]").x + std::round(10.0f * s));
            const float rst_w     = std::max(std::round(88.0f * s), ImGui::CalcTextSize("[Reset Sort]").x + std::round(10.0f * s));
            const float rsc_w     = std::max(std::round(68.0f * s), ImGui::CalcTextSize("[Rescan]").x + std::round(10.0f * s));
            const float srch_lbl_w = ImGui::CalcTextSize("Search:").x;

            ImGui::SetCursorPos(ImVec2(8.0f * s, std::floor((search_row_h - ImGui::GetFontSize()) * 0.5f)));
            ImGui::Text("Search:");
            ImGui::SameLine(0.0f, 8.0f * s);
            ImGui::SetCursorPosY(sb_btn_y);
            const float input_w = std::max(100.0f * s,
                                           kContentWidth - (8.0f * s + srch_lbl_w + 8.0f * s + srch_w + clr_w + rst_w + rsc_w + sb_sp * 4.0f + 8.0f * s));
            ImGui::SetNextItemWidth(input_w);
            const bool show_err_border = has_search_err && !search_dirty;
            if (show_err_border) {
                ImGui::PushStyleColor(ImGuiCol_Border, pal.vis_peak);
                ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.5f);
            }
            if (ImGui::InputTextWithHint("##LibSearch", "Search or ?artist=\"A\"|\"B\"&year>=2010&mir=true  (Enter)",
                                         state_.search_input, sizeof(state_.search_input),
                                         ImGuiInputTextFlags_EnterReturnsTrue)) {
                state_.commit_search_query();
            }
            if (ImGui::IsItemActive() && ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
                state_.revert_search_input();
            }
            if (show_err_border) {
                ImGui::PopStyleVar();
                ImGui::PopStyleColor();
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("Press Enter or click [Search] to apply filter (Esc reverts unsent edits).\n"
                                  "Free text searches Title/Artist/Album/Genre/Filename.\n"
                                  "Prefix with '?' for structured queries: '&' = AND across fields,\n"
                                  "'|' = OR within one field (e.g. ?artist=\"Daft Punk\"|\"Kavinsky\"&mir=true).\n"
                                  "See Help -> Search Query Reference... for full syntax.");
            }

            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(2.0f * s, 0.0f));
            ImGui::SameLine(0.0f, sb_sp);
            ImGui::SetCursorPosY(sb_btn_y);
            if (search_dirty) {
                ImGui::PushStyleColor(ImGuiCol_Button, pal.accent_primary);
                ImGui::PushStyleColor(ImGuiCol_Text,   pal.text_on_accent);
            }
            if (ImGui::Button("[Search]", ImVec2(srch_w, sb_btn_h))) {
                state_.commit_search_query();
            }
            if (search_dirty) {
                ImGui::PopStyleColor(2);
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("%s", search_dirty
                                            ? "Apply edited search query (Enter)"
                                            : "Run search query (Enter)");
            }

            ImGui::SameLine(0.0f, sb_sp);
            ImGui::SetCursorPosY(sb_btn_y);
            if (ImGui::Button("[Clear]", ImVec2(clr_w, sb_btn_h))) {
                state_.clear_search_query();
            }

            ImGui::SameLine(0.0f, sb_sp);
            ImGui::SetCursorPosY(sb_btn_y);
            if (ImGui::Button("[Reset Sort]", ImVec2(rst_w, sb_btn_h))) {
                state_.reset_track_sort();
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("Reset multi-column sort history back to Artist -> Album -> Disc -> Track #\n"
                                  "(Tip: Clicking columns preserves previous sort order, e.g. click Track # then Disc)");
            }

            ImGui::SameLine(0.0f, sb_sp);
            ImGui::SetCursorPosY(sb_btn_y);
            if (ImGui::Button("[Rescan]", ImVec2(rsc_w, sb_btn_h))) {
                state_.trigger_library_rescan();
            }
            ImGui::PopStyleVar();

            if (has_search_err) {
                dl->AddRectFilled(ImVec2(cp0.x, cp0.y + search_row_h),
                                  ImVec2(cp0.x + kContentWidth, cp0.y + search_bar_h),
                                  pal.bg_recessed);
                dl->AddLine(ImVec2(cp0.x, cp0.y + search_row_h),
                            ImVec2(cp0.x + kContentWidth, cp0.y + search_row_h),
                            pal.border_subtle, 1.0f);

                const float help_w = std::max(std::round(82.0f * s), ImGui::CalcTextSize("[? Syntax]").x + std::round(10.0f * s));
                const float help_h = std::round(18.0f * s);
                const float err_text_max_w = std::max(100.0f * s, kContentWidth - help_w - 22.0f * s);
                char err_buf[320];
                std::snprintf(err_buf, sizeof(err_buf), "Query error (col %zu): %s",
                              state_.active_parsed_query.error_pos + 1,
                              state_.active_parsed_query.error_message.c_str());
                ImGui::SetCursorPos(ImVec2(8.0f * s, search_row_h + std::floor((err_row_h - ImGui::GetFontSize()) * 0.5f)));
                ImGui::PushClipRect(ImVec2(cp0.x + 6.0f * s, cp0.y + search_row_h),
                                    ImVec2(cp0.x + 8.0f * s + err_text_max_w, cp0.y + search_bar_h), true);
                ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.vis_peak), "%s", err_buf);
                ImGui::PopClipRect();
                if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip("%s", err_buf);
                }

                ImGui::SetCursorPos(ImVec2(kContentWidth - help_w - 8.0f * s,
                                           search_row_h + std::floor((err_row_h - help_h) * 0.5f)));
                ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(2.0f * s, 0.0f));
                if (ImGui::Button("[? Syntax]", ImVec2(help_w, help_h))) {
                    state_.show_search_help_modal = true;
                }
                ImGui::PopStyleVar();
            }

            dl->AddLine(ImVec2(cp0.x, cp0.y + search_bar_h), ImVec2(cp0.x + kContentWidth, cp0.y + search_bar_h), pal.border_strong, 1.0f);

            // 2. Top Filter Panes (42% height: Artists Table | Albums Table)
            const float filter_h = std::floor((height - search_bar_h) * 0.42f);
            const float half_w = std::floor(kContentWidth * 0.5f);

            // Filter Pane 1: Artists Multi-Column Table (All Artists pinned at top)
            ImGui::SetCursorPos(ImVec2(0.0f, search_bar_h));
            ImGui::BeginChild("##FilterPaneArtists", ImVec2(half_w, filter_h), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar);
            {
                ImVec2 fp1 = ImGui::GetWindowPos();
                ImGui::SetCursorPos(ImVec2(8.0f * s, 5.0f * s));
                ImGui::Text("Artists (%zu)", state_.artist_filters.size() > 0 ? (state_.artist_filters.size() - 1) : 0);
                dl->AddLine(ImVec2(fp1.x + 8.0f * s, fp1.y + 23.0f * s), ImVec2(fp1.x + half_w - 8.0f * s, fp1.y + 23.0f * s), pal.border_strong, 1.0f);

                ImVec2 box_min(fp1.x + 8.0f * s, fp1.y + 27.0f * s);
                ImVec2 box_max(fp1.x + half_w - 8.0f * s, fp1.y + filter_h - 6.0f * s);
                dl->AddRectFilled(box_min, box_max, pal.bg_recessed);
                draw_dashed_rect(dl, box_min, box_max, pal.border_dashed);

                ImGui::SetCursorPos(ImVec2(10.0f * s, 29.0f * s));
                ImGuiTableFlags art_flags = ImGuiTableFlags_ScrollY |
                                            ImGuiTableFlags_RowBg |
                                            ImGuiTableFlags_BordersInnerV |
                                            ImGuiTableFlags_Resizable |
                                            ImGuiTableFlags_Reorderable |
                                            ImGuiTableFlags_Hideable |
                                            ImGuiTableFlags_Sortable |
                                            ImGuiTableFlags_SizingStretchProp;

                if (ImGui::BeginTable("##ArtistsFilterTable", ART_COL_COUNT, art_flags,
                                      ImVec2(half_w - 20.0f * s, std::max(30.0f * s, filter_h - 38.0f * s)))) {
                    const int freeze_rows = state_.artist_filters.empty() ? 1 : 2;
                    ImGui::TableSetupScrollFreeze(0, freeze_rows);
                    ImGui::TableSetupColumn("Artist", ImGuiTableColumnFlags_WidthStretch | ImGuiTableColumnFlags_NoHide | ImGuiTableColumnFlags_DefaultSort, 2.2f, ART_COL_ARTIST);
                    ImGui::TableSetupColumn("Albums", ImGuiTableColumnFlags_WidthFixed, 50.0f * s, ART_COL_ALBUMS);
                    ImGui::TableSetupColumn("Tracks", ImGuiTableColumnFlags_WidthFixed, 50.0f * s, ART_COL_TRACKS);
                    ImGui::TableSetupColumn("Size",   ImGuiTableColumnFlags_WidthFixed, 68.0f * s, ART_COL_SIZE);
                    ImGui::TableSetupColumn("Length", ImGuiTableColumnFlags_WidthFixed, 56.0f * s, ART_COL_LENGTH);
                    apply_full_table_autofit(ImGui::GetCurrentTable(), [&](int col_idx) {
                        return measure_artist_table_column_width(state_, col_idx);
                    });
                    ImGui::TableHeadersRow();

                    sync_imgui_table_layout(state_.artists_table_layout,
                                            state_.artists_layout_apply_pending,
                                            ART_COL_COUNT, s, (1ULL << ART_COL_ARTIST));

                    if (ImGuiTableSortSpecs* sort_specs = ImGui::TableGetSortSpecs()) {
                        if (sort_specs->SpecsDirty && sort_specs->SpecsCount > 0) {
                            const ImGuiTableColumnSortSpecs& spec = sort_specs->Specs[0];
                            state_.apply_artist_column_sort(static_cast<int>(spec.ColumnUserID),
                                                            spec.SortDirection == ImGuiSortDirection_Ascending);
                            sort_specs->SpecsDirty = false;
                        }
                    }

                    for (int i = 0; i < static_cast<int>(state_.artist_filters.size()); ++i) {
                        const ArtistFilterRow& row = state_.artist_filters[i];
                        ImGui::TableNextRow();
                        ImGui::PushID(i);

                        if (ImGui::TableSetColumnIndex(ART_COL_ARTIST)) {
                            const bool is_sel = state_.is_artist_selected(i);
                            if (row.is_all_row) {
                                ImGui::PushStyleColor(ImGuiCol_Text, pal.accent_primary);
                            }
                            if (ImGui::Selectable(row.artist.c_str(), is_sel,
                                                  ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowDoubleClick)) {
                                const ImGuiIO& io = ImGui::GetIO();
                                state_.select_artist_item(i, io.KeyCtrl, io.KeyShift);
                                if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
                                    auto matching = state_.get_tracks_for_artist_selection();
                                    if (!matching.empty()) {
                                        state_.queue_play_tracks(matching);
                                    }
                                }
                            }
                            if (row.is_all_row) {
                                ImGui::PopStyleColor();
                            }

                            if (ImGui::BeginPopupContextItem("ArtistFilterCtx")) {
                                if (!state_.is_artist_selected(i)) {
                                    state_.select_artist_item(i, false, false);
                                }
                                auto matching = state_.get_tracks_for_artist_selection();
                                ImGui::TextDisabled("%zu track(s) in artist selection", matching.size());
                                ImGui::Separator();
                                if (ImGui::MenuItem("Play Now", nullptr, false, !matching.empty())) {
                                    state_.queue_play_tracks(matching);
                                }
                                if (ImGui::MenuItem("Enqueue at End", nullptr, false, !matching.empty())) {
                                    state_.queue_enqueue_tracks(matching);
                                }
                                if (ImGui::MenuItem("Send to AutoDJ Deck B", nullptr, false, !matching.empty())) {
                                    state_.autodj_deck_b_track = matching.front();
                                    state_.workspace_tab = WorkspaceTab::AutoDJ;
                                }
                                if (!state_.playlists.empty() && begin_aligned_submenu("Add to SQLite Playlist", !matching.empty())) {
                                    for (int p = 0; p < static_cast<int>(state_.playlists.size()); ++p) {
                                        if (ImGui::MenuItem(state_.playlists[p].name.c_str()) && state_.db_manager) {
                                            auto tids = state_.db_manager->load_playlist_tracks(state_.playlists[p].playlist_id);
                                            for (int tidx : matching) {
                                                if (tidx >= 0 && tidx < static_cast<int>(state_.all_tracks.size()) &&
                                                    state_.all_tracks[tidx].in_library) {
                                                    tids.push_back(state_.all_tracks[tidx].track_id);
                                                }
                                            }
                                            state_.db_manager->save_playlist_tracks(state_.playlists[p].playlist_id, tids);
                                            state_.playlists = state_.db_manager->list_playlists();
                                        }
                                    }
                                    ImGui::EndMenu();
                                }
                                ImGui::Separator();
                                char edit_lbl[64];
                                std::snprintf(edit_lbl, sizeof(edit_lbl), "File Info / Edit Metadata (%zu)...", matching.size());
                                if (ImGui::MenuItem(edit_lbl, nullptr, false, !matching.empty())) {
                                    state_.open_metadata_editor(matching);
                                }
                                ImGui::EndPopup();
                            }
                        }
                        if (ImGui::TableSetColumnIndex(ART_COL_ALBUMS)) {
                            ImGui::Text("%d", row.album_count);
                        }
                        if (ImGui::TableSetColumnIndex(ART_COL_TRACKS)) {
                            ImGui::Text("%d", row.track_count);
                        }
                        if (ImGui::TableSetColumnIndex(ART_COL_SIZE)) {
                            std::string sz_s = UiState::format_file_size(row.total_size_bytes);
                            ImGui::TextUnformatted(sz_s.c_str());
                        }
                        if (ImGui::TableSetColumnIndex(ART_COL_LENGTH)) {
                            std::string len_s = UiState::format_time_mmss(row.total_duration_sec);
                            ImGui::TextUnformatted(len_s.c_str());
                        }
                        ImGui::PopID();
                    }
                    ImGui::EndTable();
                }
            }
            ImGui::EndChild();

            // Filter Pane 2: Albums Multi-Column Table (All Albums pinned at top)
            ImGui::SetCursorPos(ImVec2(half_w, search_bar_h));
            ImGui::BeginChild("##FilterPaneAlbums", ImVec2(kContentWidth - half_w, filter_h), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar);
            {
                ImVec2 fp2 = ImGui::GetWindowPos();
                float pane2_w = kContentWidth - half_w;
                ImGui::SetCursorPos(ImVec2(8.0f * s, 5.0f * s));
                ImGui::Text("Albums (%zu)", state_.album_filters.size() > 0 ? (state_.album_filters.size() - 1) : 0);
                dl->AddLine(ImVec2(fp2.x + 8.0f * s, fp2.y + 23.0f * s), ImVec2(fp2.x + pane2_w - 8.0f * s, fp2.y + 23.0f * s), pal.border_strong, 1.0f);

                ImVec2 box_min(fp2.x + 8.0f * s, fp2.y + 27.0f * s);
                ImVec2 box_max(fp2.x + pane2_w - 8.0f * s, fp2.y + filter_h - 6.0f * s);
                dl->AddRectFilled(box_min, box_max, pal.bg_recessed);
                draw_dashed_rect(dl, box_min, box_max, pal.border_dashed);

                ImGui::SetCursorPos(ImVec2(10.0f * s, 29.0f * s));
                ImGuiTableFlags alb_flags = ImGuiTableFlags_ScrollY |
                                            ImGuiTableFlags_RowBg |
                                            ImGuiTableFlags_BordersInnerV |
                                            ImGuiTableFlags_Resizable |
                                            ImGuiTableFlags_Reorderable |
                                            ImGuiTableFlags_Hideable |
                                            ImGuiTableFlags_Sortable |
                                            ImGuiTableFlags_SizingStretchProp;

                if (ImGui::BeginTable("##AlbumsFilterTable", ALB_COL_COUNT, alb_flags,
                                      ImVec2(pane2_w - 20.0f * s, std::max(30.0f * s, filter_h - 38.0f * s)))) {
                    const int freeze_rows = state_.album_filters.empty() ? 1 : 2;
                    ImGui::TableSetupScrollFreeze(0, freeze_rows);
                    ImGui::TableSetupColumn("Album",      ImGuiTableColumnFlags_WidthStretch | ImGuiTableColumnFlags_NoHide | ImGuiTableColumnFlags_DefaultSort, 2.2f, ALB_COL_ALBUM);
                    ImGui::TableSetupColumn("Year",       ImGuiTableColumnFlags_WidthFixed, 46.0f * s, ALB_COL_YEAR);
                    ImGui::TableSetupColumn("Tracks",     ImGuiTableColumnFlags_WidthFixed, 50.0f * s, ALB_COL_TRACKS);
                    ImGui::TableSetupColumn("Album Gain", ImGuiTableColumnFlags_WidthFixed, 74.0f * s, ALB_COL_ALBUM_GAIN);
                    ImGui::TableSetupColumn("Size",       ImGuiTableColumnFlags_WidthFixed, 66.0f * s, ALB_COL_SIZE);
                    ImGui::TableSetupColumn("Length",     ImGuiTableColumnFlags_WidthFixed, 56.0f * s, ALB_COL_LENGTH);
                    apply_full_table_autofit(ImGui::GetCurrentTable(), [&](int col_idx) {
                        return measure_album_table_column_width(state_, col_idx);
                    });
                    ImGui::TableHeadersRow();

                    sync_imgui_table_layout(state_.albums_table_layout,
                                            state_.albums_layout_apply_pending,
                                            ALB_COL_COUNT, s, (1ULL << ALB_COL_ALBUM));

                    if (ImGuiTableSortSpecs* sort_specs = ImGui::TableGetSortSpecs()) {
                        if (sort_specs->SpecsDirty && sort_specs->SpecsCount > 0) {
                            const ImGuiTableColumnSortSpecs& spec = sort_specs->Specs[0];
                            state_.apply_album_column_sort(static_cast<int>(spec.ColumnUserID),
                                                           spec.SortDirection == ImGuiSortDirection_Ascending);
                            sort_specs->SpecsDirty = false;
                        }
                    }

                    for (int i = 0; i < static_cast<int>(state_.album_filters.size()); ++i) {
                        const AlbumFilterRow& row = state_.album_filters[i];
                        ImGui::TableNextRow();
                        ImGui::PushID(i);

                        if (ImGui::TableSetColumnIndex(ALB_COL_ALBUM)) {
                            const bool is_sel = state_.is_album_selected(i);
                            if (row.is_all_row) {
                                ImGui::PushStyleColor(ImGuiCol_Text, pal.accent_primary);
                            }
                            if (ImGui::Selectable(row.album.c_str(), is_sel,
                                                  ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowDoubleClick)) {
                                const ImGuiIO& io = ImGui::GetIO();
                                state_.select_album_item(i, io.KeyCtrl, io.KeyShift);
                                if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
                                    auto matching = state_.get_tracks_for_album_selection();
                                    if (!matching.empty()) {
                                        state_.queue_play_tracks(matching);
                                    }
                                }
                            }
                            if (row.is_all_row) {
                                ImGui::PopStyleColor();
                            }

                            if (ImGui::BeginPopupContextItem("AlbumFilterCtx")) {
                                if (!state_.is_album_selected(i)) {
                                    state_.select_album_item(i, false, false);
                                }
                                auto matching = state_.get_tracks_for_album_selection();
                                ImGui::TextDisabled("%zu track(s) in album selection", matching.size());
                                ImGui::Separator();
                                if (ImGui::MenuItem("Play Now", nullptr, false, !matching.empty())) {
                                    state_.queue_play_tracks(matching);
                                }
                                if (ImGui::MenuItem("Enqueue at End", nullptr, false, !matching.empty())) {
                                    state_.queue_enqueue_tracks(matching);
                                }
                                if (ImGui::MenuItem("Send to AutoDJ Deck B", nullptr, false, !matching.empty())) {
                                    state_.autodj_deck_b_track = matching.front();
                                    state_.workspace_tab = WorkspaceTab::AutoDJ;
                                }
                                if (!state_.playlists.empty() && begin_aligned_submenu("Add to SQLite Playlist", !matching.empty())) {
                                    for (int p = 0; p < static_cast<int>(state_.playlists.size()); ++p) {
                                        if (ImGui::MenuItem(state_.playlists[p].name.c_str()) && state_.db_manager) {
                                            auto tids = state_.db_manager->load_playlist_tracks(state_.playlists[p].playlist_id);
                                            for (int tidx : matching) {
                                                if (tidx >= 0 && tidx < static_cast<int>(state_.all_tracks.size()) &&
                                                    state_.all_tracks[tidx].in_library) {
                                                    tids.push_back(state_.all_tracks[tidx].track_id);
                                                }
                                            }
                                            state_.db_manager->save_playlist_tracks(state_.playlists[p].playlist_id, tids);
                                            state_.playlists = state_.db_manager->list_playlists();
                                        }
                                    }
                                    ImGui::EndMenu();
                                }
                                ImGui::Separator();
                                char edit_lbl[64];
                                std::snprintf(edit_lbl, sizeof(edit_lbl), "File Info / Edit Metadata (%zu)...", matching.size());
                                if (ImGui::MenuItem(edit_lbl, nullptr, false, !matching.empty())) {
                                    state_.open_metadata_editor(matching);
                                }
                                ImGui::EndPopup();
                            }
                        }
                        if (ImGui::TableSetColumnIndex(ALB_COL_YEAR)) {
                            if (!row.is_all_row && row.year > 0) ImGui::Text("%d", row.year);
                            else ImGui::TextUnformatted("---");
                        }
                        if (ImGui::TableSetColumnIndex(ALB_COL_TRACKS)) {
                            ImGui::Text("%d", row.track_count);
                        }
                        if (ImGui::TableSetColumnIndex(ALB_COL_ALBUM_GAIN)) {
                            std::string g_s = row.is_all_row ? "---" : UiState::format_gain_db(row.has_album_gain, row.album_gain_db);
                            ImGui::TextUnformatted(g_s.c_str());
                        }
                        if (ImGui::TableSetColumnIndex(ALB_COL_SIZE)) {
                            std::string sz_s = UiState::format_file_size(row.total_size_bytes);
                            ImGui::TextUnformatted(sz_s.c_str());
                        }
                        if (ImGui::TableSetColumnIndex(ALB_COL_LENGTH)) {
                            std::string len_s = UiState::format_time_mmss(row.total_duration_sec);
                            ImGui::TextUnformatted(len_s.c_str());
                        }
                        ImGui::PopID();
                    }
                    ImGui::EndTable();
                }
            }
            ImGui::EndChild();

            dl->AddLine(ImVec2(cp0.x + half_w, cp0.y + search_bar_h),
                        ImVec2(cp0.x + half_w, cp0.y + search_bar_h + filter_h), pal.border_strong, 1.0f);
            dl->AddLine(ImVec2(cp0.x, cp0.y + search_bar_h + filter_h),
                        ImVec2(cp0.x + kContentWidth, cp0.y + search_bar_h + filter_h), pal.border_strong, 1.0f);

            // 3. Bottom Track Table (29 Reorderable/Hideable/Sortable Columns) + Status Bar
            const float bottom_y = search_bar_h + filter_h;
            const float bottom_h = std::max(80.0f * s, height - bottom_y);
            ImGui::SetCursorPos(ImVec2(0.0f, bottom_y));
            ImGui::BeginChild("##BottomTrackSection", ImVec2(kContentWidth, bottom_h), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar);
            {
                ImVec2 bp0 = ImGui::GetWindowPos();
                const float table_h = std::max(40.0f * s, bottom_h - 36.0f * s);

                ImVec2 tbl_min(bp0.x + 8.0f * s, bp0.y + 6.0f * s);
                ImVec2 tbl_max(bp0.x + kContentWidth - 8.0f * s, bp0.y + table_h);
                dl->AddRectFilled(tbl_min, tbl_max, pal.bg_recessed);
                draw_dashed_rect(dl, tbl_min, tbl_max, pal.border_dashed);

                bool has_library_tracks = false;
                for (const auto& trk : state_.all_tracks) {
                    if (trk.in_library) { has_library_tracks = true; break; }
                }

                if (!has_library_tracks) {
                    ImGui::SetCursorPos(ImVec2(24.0f * s, 22.0f * s));
                    if (state_.scanner.is_scanning()) {
                        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.accent_primary),
                                           "Scanning music folders via TagLib (%zu / %zu files processed)...",
                                           state_.scanner.files_processed(),
                                           state_.scanner.files_discovered());
                    } else {
                        ImGui::Text("Your SQLite Media Library is currently empty.");
                        ImGui::SetCursorPos(ImVec2(24.0f * s, 44.0f * s));
                        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.text_secondary),
                                           "Add a music directory via [Library Actions / Manage] or [Browser / File Info] to index your tracks.");
                        ImGui::SetCursorPos(ImVec2(24.0f * s, 68.0f * s));
                        if (ImGui::Button("[Manage Library Folders...]", ImVec2(210.0f * s, 24.0f * s))) {
                            state_.show_manage_library_modal = true;
                        }
                        ImGui::SameLine(0.0f, 10.0f * s);
                        if (ImGui::Button("[Open File Browser]", ImVec2(170.0f * s, 24.0f * s))) {
                            state_.workspace_tab = WorkspaceTab::BrowserFileInfo;
                        }
                    }
                } else {
                    ImGui::SetCursorPos(ImVec2(10.0f * s, 8.0f * s));
                    ImGuiTableFlags tbl_flags = ImGuiTableFlags_ScrollX |
                                                ImGuiTableFlags_ScrollY |
                                                ImGuiTableFlags_RowBg |
                                                ImGuiTableFlags_BordersInnerV |
                                                ImGuiTableFlags_Resizable |
                                                ImGuiTableFlags_Reorderable |
                                                ImGuiTableFlags_Hideable |
                                                ImGuiTableFlags_Sortable |
                                                ImGuiTableFlags_SizingFixedFit;

                    if (ImGui::BeginTable("##LocalMediaTracksTable", COL_COUNT, tbl_flags,
                                          ImVec2(kContentWidth - 20.0f * s, table_h - 10.0f * s))) {
                        ImGui::TableSetupScrollFreeze(0, 1);

                        auto col_flags_for = [](TrackTableColId cid, ImGuiTableColumnFlags extra = ImGuiTableColumnFlags_None) {
                            ImGuiTableColumnFlags f = ImGuiTableColumnFlags_WidthFixed | extra;
                            if ((kDefaultTrackTableColMask & (1ULL << cid)) == 0) {
                                f |= ImGuiTableColumnFlags_DefaultHide;
                            }
                            return f;
                        };

                        ImGui::TableSetupColumn("Track #",      col_flags_for(COL_TRACK_NUM),    54.0f * s,  COL_TRACK_NUM);
                        ImGui::TableSetupColumn("Disc",         col_flags_for(COL_DISC_NUM),     44.0f * s,  COL_DISC_NUM);
                        ImGui::TableSetupColumn("Title",        col_flags_for(COL_TITLE, ImGuiTableColumnFlags_NoHide), 220.0f * s, COL_TITLE);
                        ImGui::TableSetupColumn("Artist",       col_flags_for(COL_ARTIST, ImGuiTableColumnFlags_DefaultSort), 165.0f * s, COL_ARTIST);
                        ImGui::TableSetupColumn("Album",        col_flags_for(COL_ALBUM),        165.0f * s, COL_ALBUM);
                        ImGui::TableSetupColumn("Genre",        col_flags_for(COL_GENRE),        110.0f * s, COL_GENRE);
                        ImGui::TableSetupColumn("Year",         col_flags_for(COL_YEAR),         50.0f * s,  COL_YEAR);
                        ImGui::TableSetupColumn("Rating",       col_flags_for(COL_RATING),       62.0f * s,  COL_RATING);
                        ImGui::TableSetupColumn("BPM",          col_flags_for(COL_BPM),          58.0f * s,  COL_BPM);
                        ImGui::TableSetupColumn("Key",          col_flags_for(COL_KEY),          44.0f * s,  COL_KEY);
                        ImGui::TableSetupColumn("Bitrate",      col_flags_for(COL_BITRATE),      72.0f * s,  COL_BITRATE);
                        ImGui::TableSetupColumn("Play Count",   col_flags_for(COL_PLAY_COUNT),   70.0f * s,  COL_PLAY_COUNT);
                        ImGui::TableSetupColumn("Length",       col_flags_for(COL_LENGTH),       58.0f * s,  COL_LENGTH);
                        ImGui::TableSetupColumn("Played Last",  col_flags_for(COL_PLAYED_LAST),  126.0f * s, COL_PLAYED_LAST);
                        ImGui::TableSetupColumn("Filename",     col_flags_for(COL_FILENAME),     180.0f * s, COL_FILENAME);
                        ImGui::TableSetupColumn("Last Updated", col_flags_for(COL_LAST_UPDATED), 126.0f * s, COL_LAST_UPDATED);
                        ImGui::TableSetupColumn("File Time",    col_flags_for(COL_FILE_TIME),    126.0f * s, COL_FILE_TIME);
                        ImGui::TableSetupColumn("Comment",      col_flags_for(COL_COMMENT),      160.0f * s, COL_COMMENT);
                        ImGui::TableSetupColumn("File Size",    col_flags_for(COL_FILE_SIZE),    76.0f * s,  COL_FILE_SIZE);
                        ImGui::TableSetupColumn("Type",         col_flags_for(COL_TYPE),         110.0f * s, COL_TYPE);
                        ImGui::TableSetupColumn("Album Artist", col_flags_for(COL_ALBUM_ARTIST), 150.0f * s, COL_ALBUM_ARTIST);
                        ImGui::TableSetupColumn("File Path",    col_flags_for(COL_FILE_PATH),    260.0f * s, COL_FILE_PATH);
                        ImGui::TableSetupColumn("Album Gain",   col_flags_for(COL_ALBUM_GAIN),   82.0f * s,  COL_ALBUM_GAIN);
                        ImGui::TableSetupColumn("Track Gain",   col_flags_for(COL_TRACK_GAIN),   82.0f * s,  COL_TRACK_GAIN);
                        ImGui::TableSetupColumn("Publisher",    col_flags_for(COL_PUBLISHER),    135.0f * s, COL_PUBLISHER);
                        ImGui::TableSetupColumn("Composer",     col_flags_for(COL_COMPOSER),     145.0f * s, COL_COMPOSER);
                        ImGui::TableSetupColumn("Extension",    col_flags_for(COL_EXTENSION),    68.0f * s,  COL_EXTENSION);
                        ImGui::TableSetupColumn("Date Added",   col_flags_for(COL_DATE_ADDED),   126.0f * s, COL_DATE_ADDED);
                        ImGui::TableSetupColumn("Source",       col_flags_for(COL_SOURCE),       66.0f * s,  COL_SOURCE);

                        // Measure full-table longest entry (not just clipper-visible rows) when auto-fitting columns
                        apply_full_table_autofit(ImGui::GetCurrentTable(), [&](int col_idx) {
                            return measure_track_table_column_width(state_, col_idx);
                        });
                        ImGui::TableHeadersRow();

                        sync_imgui_table_layout(state_.tracks_table_layout,
                                                state_.tracks_layout_apply_pending,
                                                COL_COUNT, s,
                                                (1ULL << COL_TITLE));
                        state_.table_column_mask = state_.tracks_table_layout.visibility_mask;

                        if (ImGuiTableSortSpecs* sort_specs = ImGui::TableGetSortSpecs()) {
                            if (sort_specs->SpecsDirty && sort_specs->SpecsCount > 0) {
                                const ImGuiTableColumnSortSpecs& spec = sort_specs->Specs[0];
                                state_.apply_column_sort(static_cast<int>(spec.ColumnUserID),
                                                         spec.SortDirection == ImGuiSortDirection_Ascending);
                                sort_specs->SpecsDirty = false;
                            }
                        }

                        if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows)) {
                            library_table_focused_ = true;
                            queue_pane_focused_    = false;
                        }
                        ImGuiListClipper clipper;
                        clipper.Begin(static_cast<int>(state_.filtered_track_indices.size()));
                        while (clipper.Step()) {
                            for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
                                int track_idx = state_.filtered_track_indices[row];
                                const UiTrack& t = state_.all_tracks[track_idx];

                                ImGui::TableNextRow();
                                ImGui::PushID(row);

                                bool row_sel_emitted = false;
                                auto emit_row_selectable = [&]() {
                                    if (row_sel_emitted) return;
                                    row_sel_emitted = true;
                                    const ImVec2 cell_cursor = ImGui::GetCursorPos();
                                    const bool is_sel = state_.is_library_row_selected(row);
                                    if (ImGui::Selectable("##TrackRowSel", is_sel,
                                                          ImGuiSelectableFlags_SpanAllColumns |
                                                          ImGuiSelectableFlags_AllowDoubleClick |
                                                          ImGuiSelectableFlags_AllowOverlap)) {
                                        const ImGuiIO& io = ImGui::GetIO();
                                        state_.select_library_row(row, io.KeyCtrl, io.KeyShift);
                                        library_table_focused_ = true;
                                        queue_pane_focused_    = false;
                                        if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
                                            // Enqueue all currently filtered tracks visible in the table and jump immediately to double-clicked track
                                            state_.play_filtered_tracks_from_row(row);
                                        }
                                    }
                                    // Shared unified track context menu (single or multi-selection)
                                    if (ImGui::BeginPopupContextItem("TrackRowCtx")) {
                                        if (!state_.is_library_row_selected(row)) {
                                            state_.select_library_row(row, false, false);
                                        }
                                        auto sel_tracks = state_.get_selected_library_track_indices();
                                        render_track_context_menu(TrackContextSource::LocalMedia,
                                                                  sel_tracks, track_idx);
                                        ImGui::EndPopup();
                                    }
                                    ImGui::SetCursorPos(cell_cursor);
                                };

                                for (int col_id = 0; col_id < COL_COUNT; ++col_id) {
                                    if (!ImGui::TableSetColumnIndex(col_id)) continue;
                                    emit_row_selectable();
                                    switch (col_id) {
                                        case COL_TRACK_NUM:
                                            if (t.track_num > 0) ImGui::Text("%d", t.track_num);
                                            else ImGui::TextUnformatted("---");
                                            break;
                                        case COL_DISC_NUM:
                                            ImGui::Text("%d", t.disc_num);
                                            break;
                                        case COL_TITLE:
                                            ImGui::TextUnformatted(t.title.c_str());
                                            break;
                                        case COL_ARTIST:
                                            ImGui::TextUnformatted(t.artist.c_str());
                                            break;
                                        case COL_ALBUM:
                                            ImGui::TextUnformatted(t.album.c_str());
                                            break;
                                        case COL_GENRE:
                                            ImGui::TextUnformatted(t.genre.c_str());
                                            break;
                                        case COL_YEAR:
                                            if (t.year > 0) ImGui::Text("%d", t.year);
                                            else ImGui::TextUnformatted("---");
                                            break;
                                        case COL_RATING: {
                                            char stars[8] = ".....";
                                            for (int st = 0; st < 5 && st < t.rating; ++st) stars[st] = '*';
                                            ImGui::TextUnformatted(stars);
                                            break;
                                        }
                                        case COL_BPM:
                                            ImGui::Text("%.1f", (t.tag_bpm > 0.0f) ? t.tag_bpm : t.bpm);
                                            break;
                                        case COL_KEY:
                                            ImGui::TextUnformatted(UiState::camelot_key_name(t.camelot_key));
                                            break;
                                        case COL_BITRATE:
                                            ImGui::Text("%d kbps", t.bitrate_kbps);
                                            break;
                                        case COL_PLAY_COUNT:
                                            ImGui::Text("%d", t.play_count);
                                            break;
                                        case COL_LENGTH: {
                                            std::string len_s = UiState::format_time(t.duration_sec);
                                            ImGui::TextUnformatted(len_s.c_str());
                                            break;
                                        }
                                        case COL_PLAYED_LAST: {
                                            std::string ts = UiState::format_timestamp(t.last_played_at);
                                            ImGui::TextUnformatted(ts.c_str());
                                            break;
                                        }
                                        case COL_FILENAME:
                                            ImGui::TextUnformatted(t.filename.c_str());
                                            break;
                                        case COL_LAST_UPDATED: {
                                            std::string ts = UiState::format_timestamp(t.last_updated_at);
                                            ImGui::TextUnformatted(ts.c_str());
                                            break;
                                        }
                                        case COL_FILE_TIME: {
                                            std::string ts = UiState::format_timestamp(t.mtime);
                                            ImGui::TextUnformatted(ts.c_str());
                                            break;
                                        }
                                        case COL_COMMENT:
                                            ImGui::TextUnformatted(t.comment.c_str());
                                            break;
                                        case COL_FILE_SIZE: {
                                            std::string sz = UiState::format_file_size(t.file_size_bytes);
                                            ImGui::TextUnformatted(sz.c_str());
                                            break;
                                        }
                                        case COL_TYPE:
                                            ImGui::TextUnformatted(t.codec_type.c_str());
                                            break;
                                        case COL_ALBUM_ARTIST:
                                            ImGui::TextUnformatted(t.album_artist.c_str());
                                            break;
                                        case COL_FILE_PATH:
                                            ImGui::TextUnformatted(t.filepath.c_str());
                                            break;
                                        case COL_ALBUM_GAIN: {
                                            std::string gs = UiState::format_gain_db(t.has_album_gain, t.album_gain_db);
                                            ImGui::TextUnformatted(gs.c_str());
                                            break;
                                        }
                                        case COL_TRACK_GAIN: {
                                            std::string gs = UiState::format_gain_db(t.has_track_gain, t.track_gain_db);
                                            ImGui::TextUnformatted(gs.c_str());
                                            break;
                                        }
                                        case COL_PUBLISHER:
                                            ImGui::TextUnformatted(t.publisher.c_str());
                                            break;
                                        case COL_COMPOSER:
                                            ImGui::TextUnformatted(t.composer.c_str());
                                            break;
                                        case COL_EXTENSION:
                                            ImGui::TextUnformatted(t.extension.c_str());
                                            break;
                                        case COL_DATE_ADDED: {
                                            std::string ts = UiState::format_timestamp(t.date_added);
                                            ImGui::TextUnformatted(ts.c_str());
                                            break;
                                        }
                                        case COL_SOURCE: {
                                            const char* slbl = t.source_label();
                                            if (t.source_kind == TrackSourceKind::Both) {
                                                ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.accent_secondary),
                                                                   "%s", slbl);
                                            } else if (t.source_kind == TrackSourceKind::PeersOnly) {
                                                ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.accent_primary),
                                                                   "%s", slbl);
                                            } else {
                                                ImGui::TextUnformatted(slbl);
                                            }
                                            if (ImGui::IsItemHovered() && !t.remote_sources.empty()) {
                                                ImGui::BeginTooltip();
                                                if (t.source_kind == TrackSourceKind::Both) {
                                                    ImGui::Text("Source: Local Disk + %zu LAN Peer(s)", t.remote_sources.size());
                                                    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.text_secondary),
                                                                       "Active Source: %s",
                                                                       t.active_source_peer_uuid.empty()
                                                                           ? "Local Disk (Self — Preferred)"
                                                                           : "LAN Peer Override");
                                                } else {
                                                    ImGui::Text("Source: %zu Online LAN Peer(s)", t.remote_sources.size());
                                                }
                                                ImGui::Separator();
                                                for (const auto& rs : t.remote_sources) {
                                                    ImGui::BulletText("%s  [%s %d kbps | %.0fms | %.0f%%]",
                                                                      rs.peer_name.c_str(),
                                                                      rs.codec_type.c_str(),
                                                                      rs.bitrate_kbps,
                                                                      rs.ewma_rtt_ms,
                                                                      rs.reliability_score * 100.0f);
                                                }
                                                ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.text_secondary),
                                                                   "Right-click row -> Play From Source to override.");
                                                ImGui::EndTooltip();
                                            }
                                            break;
                                        }
                                        default:
                                            break;
                                    }
                                }

                                ImGui::PopID();
                            }
                        }
                        ImGui::EndTable();
                    }
                }

                // Media Library Status Bar (28px scaled)
                const float st_bar_h = std::round(28.0f * s);
                const float st_top_y = bottom_h - st_bar_h;
                dl->AddLine(ImVec2(bp0.x + 8.0f * s, bp0.y + st_top_y),
                            ImVec2(bp0.x + kContentWidth - 8.0f * s, bp0.y + st_top_y), pal.border_strong, 1.0f);
                const float sm_h = ImGui::GetFontSize() + ImGui::GetStyle().FramePadding.y * 2.0f;
                ImGui::SetCursorPos(ImVec2(8.0f * s, st_top_y + std::max(2.0f, std::floor((st_bar_h - sm_h) * 0.5f))));
                ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(std::round(6.0f * s), 0.0f));
                if (ImGui::SmallButton("[Play]")) {
                    auto sel_tracks = state_.get_selected_library_track_indices();
                    if (!sel_tracks.empty()) {
                        state_.queue_play_tracks(sel_tracks);
                    }
                }
                ImGui::SameLine();
                if (ImGui::SmallButton("[Enqueue]")) {
                    auto sel_tracks = state_.get_selected_library_track_indices();
                    if (!sel_tracks.empty()) {
                        state_.queue_enqueue_tracks(sel_tracks);
                    }
                }
                ImGui::SameLine();
                if (ImGui::SmallButton("[Enqueue All]")) {
                    state_.queue_enqueue_tracks(state_.filtered_track_indices);
                }
                ImGui::SameLine();
                if (ImGui::SmallButton("[Send To AutoDJ]")) {
                    if (!state_.filtered_track_indices.empty()) {
                        int r = std::clamp(state_.selected_library_row, 0, static_cast<int>(state_.filtered_track_indices.size()) - 1);
                        int tidx = state_.filtered_track_indices[r];
                        if (tidx >= 0 && tidx < static_cast<int>(state_.all_tracks.size()) &&
                            state_.all_tracks[tidx].in_library && state_.all_tracks[tidx].track_id != 0) {
                            state_.autodj_deck_b_track = tidx;
                            state_.workspace_tab = WorkspaceTab::AutoDJ;
                        }
                    }
                }
                ImGui::PopStyleVar();

                double total_sec = 0.0;
                uint64_t total_bytes = 0;
                for (int idx : state_.filtered_track_indices) {
                    total_sec += state_.all_tracks[idx].duration_sec;
                    total_bytes += state_.all_tracks[idx].file_size_bytes;
                }
                char stats_buf[128];
                std::snprintf(stats_buf, sizeof(stats_buf), "%zu items [%s] [%.1f MB]",
                              state_.filtered_track_indices.size(),
                              UiState::format_time(total_sec).c_str(),
                              static_cast<double>(total_bytes) / (1024.0 * 1024.0));
                ImVec2 st_sz = ImGui::CalcTextSize(stats_buf);
                dl->AddText(ImVec2(bp0.x + kContentWidth - st_sz.x - 10.0f * s,
                                   bp0.y + st_top_y + std::floor((st_bar_h - st_sz.y) * 0.5f)),
                            pal.text_secondary, stats_buf);
            }
            ImGui::EndChild();

        } else if (state_.library_nav == LibraryNavNode::Playlists) {
            // =================================================================
            // PLAYLISTS VIEW (SQLite Playlists + .m3u / .m3u8 Import/Export)
            // =================================================================
            const float top_h = std::floor(height * 0.45f);
            const float half_w = std::floor(kContentWidth * 0.5f);

            // Pane 1: SQLite Playlists List
            ImGui::SetCursorPos(ImVec2(0.0f, 0.0f));
            ImGui::BeginChild("##PlaylistsPane1", ImVec2(half_w, top_h), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar);
            {
                ImVec2 fp1 = ImGui::GetWindowPos();
                ImGui::SetCursorPos(ImVec2(8.0f, 6.0f));
                ImGui::Text("SQLite Playlists (%zu)", state_.playlists.size());
                dl->AddLine(ImVec2(fp1.x + 8.0f, fp1.y + 24.0f), ImVec2(fp1.x + half_w - 8.0f, fp1.y + 24.0f), pal.border_strong, 1.0f);

                ImVec2 box_min(fp1.x + 8.0f, fp1.y + 30.0f);
                ImVec2 box_max(fp1.x + half_w - 8.0f, fp1.y + top_h - 34.0f);
                dl->AddRectFilled(box_min, box_max, pal.bg_recessed);
                draw_dashed_rect(dl, box_min, box_max, pal.border_dashed);

                ImGui::SetCursorPos(ImVec2(12.0f, 34.0f));
                ImGui::BeginChild("##PlaylistScroll", ImVec2(half_w - 24.0f, top_h - 72.0f));
                for (int i = 0; i < static_cast<int>(state_.playlists.size()); ++i) {
                    char line[256];
                    std::snprintf(line, sizeof(line), "%s (%d tracks)",
                                  state_.playlists[i].name.c_str(),
                                  state_.playlists[i].track_count);
                    if (ImGui::Selectable(line, state_.selected_playlist_idx == i, ImGuiSelectableFlags_AllowDoubleClick)) {
                        state_.selected_playlist_idx = i;
                        std::snprintf(state_.playlist_name_input, sizeof(state_.playlist_name_input),
                                      "%s", state_.playlists[i].name.c_str());
                        state_.refresh_selected_playlist_tracks();
                        if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
                            state_.load_selected_playlist_to_queue(true);
                        }
                    }
                }
                ImGui::EndChild();

                ImGui::SetCursorPos(ImVec2(8.0f, top_h - 28.0f));
                ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(6.0f, 0.0f));
                if (ImGui::SmallButton("[+ New Empty]")) {
                    state_.create_new_playlist(state_.playlist_name_input, false);
                }
                ImGui::SameLine();
                if (ImGui::SmallButton("[+ Save Queue as New]")) {
                    state_.create_new_playlist(state_.playlist_name_input, true);
                }
                ImGui::SameLine();
                if (ImGui::SmallButton("[- Delete]")) {
                    state_.delete_selected_playlist();
                }
                ImGui::PopStyleVar();
            }
            ImGui::EndChild();

            // Pane 2: Playlist Actions & .M3U8 Import / Export
            ImGui::SetCursorPos(ImVec2(half_w, 0.0f));
            ImGui::BeginChild("##PlaylistsPane2", ImVec2(kContentWidth - half_w, top_h), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar);
            {
                ImVec2 fp2 = ImGui::GetWindowPos();
                float pane2_w = kContentWidth - half_w;
                ImGui::SetCursorPos(ImVec2(8.0f, 6.0f));
                ImGui::Text("Playlist Name & .M3U / .M3U8 Import / Export");
                dl->AddLine(ImVec2(fp2.x + 8.0f, fp2.y + 24.0f), ImVec2(fp2.x + pane2_w - 8.0f, fp2.y + 24.0f), pal.border_strong, 1.0f);

                ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(6.0f, 6.0f));
                ImGui::SetCursorPos(ImVec2(10.0f, 32.0f));
                ImGui::Text("Playlist Name:");
                ImGui::SetCursorPosX(10.0f);
                ImGui::SetNextItemWidth(pane2_w - 20.0f);
                ImGui::InputText("##PlNameInput", state_.playlist_name_input, sizeof(state_.playlist_name_input));

                ImGui::SetCursorPosX(10.0f);
                if (ImGui::Button("[Rename Selected]", ImVec2(135.0f, 22.0f))) {
                    state_.rename_selected_playlist(state_.playlist_name_input);
                }
                ImGui::SameLine();
                if (ImGui::Button("[Overwrite with Queue]", ImVec2(165.0f, 22.0f))) {
                    state_.save_current_queue_to_selected_playlist();
                }

                ImGui::SetCursorPosX(10.0f);
                ImGui::Text(".m3u / .m3u8 File Path:");
                ImGui::SetCursorPosX(10.0f);
                ImGui::SetNextItemWidth(pane2_w - 20.0f);
                ImGui::InputText("##M3uPathInput", state_.m3u8_path_input, sizeof(state_.m3u8_path_input));

                ImGui::SetCursorPosX(10.0f);
                if (ImGui::Button("[Export Queue .m3u8]", ImVec2(148.0f, 22.0f))) {
                    state_.export_queue_to_m3u8(state_.m3u8_path_input);
                }
                ImGui::SameLine();
                if (ImGui::Button("[Import .m3u8 to Queue]", ImVec2(165.0f, 22.0f))) {
                    state_.import_m3u8_to_queue(state_.m3u8_path_input, false);
                }
                ImGui::PopStyleVar();
            }
            ImGui::EndChild();

            dl->AddLine(ImVec2(cp0.x + half_w, cp0.y), ImVec2(cp0.x + half_w, cp0.y + top_h), pal.border_strong, 1.0f);
            dl->AddLine(ImVec2(cp0.x, cp0.y + top_h), ImVec2(cp0.x + kContentWidth, cp0.y + top_h), pal.border_strong, 1.0f);

            // Bottom Playlist Tracks Table
            const float bot_h = std::max(80.0f, height - top_h);
            ImGui::SetCursorPos(ImVec2(0.0f, top_h));
            ImGui::BeginChild("##PlaylistTracksBottom", ImVec2(kContentWidth, bot_h), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar);
            {
                ImVec2 bp0 = ImGui::GetWindowPos();
                const float table_h = std::max(40.0f, bot_h - 36.0f);

                ImGui::SetCursorPos(ImVec2(10.0f, 8.0f));
                if (ImGui::BeginTable("##PlaylistTracksTable", 5,
                                      ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV,
                                      ImVec2(kContentWidth - 20.0f, table_h - 10.0f))) {
                    ImGui::TableSetupScrollFreeze(0, 1);
                    ImGui::TableSetupColumn("#",      ImGuiTableColumnFlags_WidthFixed, 32.0f);
                    ImGui::TableSetupColumn("Title",  ImGuiTableColumnFlags_WidthStretch, 2.0f);
                    ImGui::TableSetupColumn("Artist", ImGuiTableColumnFlags_WidthStretch, 1.5f);
                    ImGui::TableSetupColumn("Album",  ImGuiTableColumnFlags_WidthStretch, 1.5f);
                    ImGui::TableSetupColumn("Length", ImGuiTableColumnFlags_WidthFixed, 60.0f);
                    ImGui::TableHeadersRow();

                    for (int r = 0; r < static_cast<int>(state_.selected_playlist_track_indices.size()); ++r) {
                        int tidx = state_.selected_playlist_track_indices[r];
                        if (tidx < 0 || tidx >= static_cast<int>(state_.all_tracks.size())) continue;
                        const UiTrack& t = state_.all_tracks[tidx];

                        ImGui::TableNextRow();
                        ImGui::PushID(r);
                        ImGui::TableSetColumnIndex(0);
                        char num_s[16];
                        std::snprintf(num_s, sizeof(num_s), "%d", r + 1);
                        if (ImGui::Selectable(num_s, state_.selected_playlist_row == r,
                                              ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowDoubleClick)) {
                            state_.selected_playlist_row = r;
                            if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
                                state_.load_selected_playlist_to_queue(false);
                                state_.queue_jump_to(r);
                            }
                        }
                        if (ImGui::BeginPopupContextItem("PlaylistTrackCtx")) {
                            state_.selected_playlist_row = r;
                            render_track_context_menu(TrackContextSource::Playlist, {tidx}, tidx);
                            ImGui::EndPopup();
                        }
                        if (t.is_offline_remote) {
                            ImGui::PushStyleColor(ImGuiCol_Text, pal.text_secondary);
                        }
                        ImGui::TableSetColumnIndex(1);
                        if (t.is_offline_remote) {
                            ImGui::Text("[Offline: %s] %s",
                                        t.offline_peer_name.empty() ? "LAN Peer" : t.offline_peer_name.c_str(),
                                        t.title.c_str());
                        } else {
                            ImGui::TextUnformatted(t.title.c_str());
                        }
                        ImGui::TableSetColumnIndex(2);
                        ImGui::TextUnformatted(t.artist.c_str());
                        ImGui::TableSetColumnIndex(3);
                        ImGui::TextUnformatted(t.album.c_str());
                        ImGui::TableSetColumnIndex(4);
                        ImGui::TextUnformatted(UiState::format_time(t.duration_sec).c_str());
                        if (t.is_offline_remote) {
                            ImGui::PopStyleColor();
                        }
                        ImGui::PopID();
                    }
                    ImGui::EndTable();
                }

                dl->AddLine(ImVec2(bp0.x + 8.0f, bp0.y + bot_h - 28.0f),
                            ImVec2(bp0.x + kContentWidth - 8.0f, bp0.y + bot_h - 28.0f), pal.border_strong, 1.0f);
                ImGui::SetCursorPos(ImVec2(8.0f, bot_h - 24.0f));
                ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(6.0f, 0.0f));
                if (ImGui::SmallButton("[Play Playlist]")) {
                    state_.load_selected_playlist_to_queue(true);
                }
                ImGui::SameLine();
                if (ImGui::SmallButton("[Load Playlist to Queue]")) {
                    state_.load_selected_playlist_to_queue(false);
                }
                ImGui::PopStyleVar();
            }
            ImGui::EndChild();

        } else if (state_.library_nav == LibraryNavNode::History) {
            // =================================================================
            // PLAY HISTORY VIEW (SQLite play_history)
            // =================================================================
            ImGui::SetCursorPos(ImVec2(10.0f, 6.0f));
            ImGui::AlignTextToFramePadding();
            ImGui::Text("Recent Playback History (%zu entries)", state_.history_records.size());
            ImGui::SameLine(kContentWidth - 205.0f);
            if (ImGui::Button("[Refresh]", ImVec2(84.0f, 22.0f)) && state_.db_manager) {
                state_.history_records = state_.db_manager->load_play_history(200);
            }
            ImGui::SameLine(0.0f, 6.0f);
            if (ImGui::Button("[Clear History]", ImVec2(108.0f, 22.0f)) && state_.db_manager) {
                state_.db_manager->clear_play_history();
                state_.history_records.clear();
            }
            dl->AddLine(ImVec2(cp0.x, cp0.y + 32.0f), ImVec2(cp0.x + kContentWidth, cp0.y + 32.0f), pal.border_strong, 1.0f);

            ImGui::SetCursorPos(ImVec2(10.0f, 38.0f));
            if (ImGui::BeginTable("##HistoryTable", 5,
                                  ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV,
                                  ImVec2(kContentWidth - 20.0f, height - 48.0f))) {
                ImGui::TableSetupScrollFreeze(0, 1);
                ImGui::TableSetupColumn("#",      ImGuiTableColumnFlags_WidthFixed, 36.0f);
                ImGui::TableSetupColumn("Title",  ImGuiTableColumnFlags_WidthStretch, 2.0f);
                ImGui::TableSetupColumn("Artist", ImGuiTableColumnFlags_WidthStretch, 1.4f);
                ImGui::TableSetupColumn("Mode",   ImGuiTableColumnFlags_WidthFixed, 76.0f);
                ImGui::TableSetupColumn("Length", ImGuiTableColumnFlags_WidthFixed, 56.0f);
                ImGui::TableHeadersRow();

                for (int i = 0; i < static_cast<int>(state_.history_records.size()); ++i) {
                    const auto& h = state_.history_records[i];
                    ImGui::TableNextRow();
                    ImGui::PushID(i);
                    ImGui::TableSetColumnIndex(0);
                    char n_s[16];
                    std::snprintf(n_s, sizeof(n_s), "%d", i + 1);
                    if (ImGui::Selectable(n_s, state_.selected_history_row == i,
                                          ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowDoubleClick)) {
                        state_.selected_history_row = i;
                        if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
                            state_.play_external_file(h.filepath);
                        }
                    }
                    if (ImGui::BeginPopupContextItem("HistoryTrackCtx")) {
                        state_.selected_history_row = i;
                        int tidx = state_.find_track_index_by_id_or_path(h.track_id, h.filepath);
                        if (tidx >= 0) {
                            render_track_context_menu(TrackContextSource::History, {tidx}, tidx);
                        } else {
                            if (ImGui::MenuItem("Play")) {
                                state_.play_external_file(h.filepath);
                            }
                            if (ImGui::MenuItem("Search Artist", nullptr, false, !h.artist.empty())) {
                                state_.search_library_artist(h.artist);
                            }
                            if (ImGui::MenuItem("Explore Item Folder", nullptr, false, !h.filepath.empty())) {
                                explore_item_folder(h.filepath);
                            }
                        }
                        ImGui::EndPopup();
                    }
                    ImGui::TableSetColumnIndex(1);
                    ImGui::TextUnformatted(h.title.c_str());
                    ImGui::TableSetColumnIndex(2);
                    ImGui::TextUnformatted(h.artist.c_str());
                    ImGui::TableSetColumnIndex(3);
                    ImGui::TextUnformatted(h.autodj_session ? "AutoDJ" : "Manual");
                    ImGui::TableSetColumnIndex(4);
                    ImGui::TextUnformatted(UiState::format_time(h.duration_sec).c_str());
                    ImGui::PopID();
                }
                ImGui::EndTable();
            }

        } else if (state_.library_nav == LibraryNavNode::SharedLibraries) {
            // =================================================================
            // SHARED LIBRARIES (LOCAL NETWORK SHARING)
            // =================================================================
            const float hdr_h = std::round(32.0f * s);
            ImGui::SetCursorPos(ImVec2(10.0f * s, std::floor((hdr_h - ImGui::GetFontSize()) * 0.5f)));
            ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.accent_primary),
                               "Shared Libraries (Local Network)");
            dl->AddLine(ImVec2(cp0.x, cp0.y + hdr_h),
                        ImVec2(cp0.x + kContentWidth, cp0.y + hdr_h), pal.border_strong, 1.0f);

            ImGui::SetCursorPos(ImVec2(0.0f, hdr_h));
            ImGui::BeginChild("##SharedLanScroll", ImVec2(kContentWidth, height - hdr_h),
                              ImGuiChildFlags_None, ImGuiWindowFlags_AlwaysVerticalScrollbar);
            ImGui::SetCursorPos(ImVec2(12.0f * s, 10.0f * s));
            ImGui::BeginGroup();

            bool lan_on = state_.lan_service.is_enabled();
            if (ImGui::Checkbox("Enable Local Network Sharing (Encrypted)", &lan_on)) {
                std::string err;
                if (!state_.lan_service.set_enabled(lan_on, &err)) {
                    state_.lan_ui_status_msg = "Could not start network sharing: " + err;
                } else {
                    state_.lan_ui_status_msg = lan_on
                        ? "Local network sharing is on."
                        : "Local network sharing turned off.";
                }
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("Opt-in sharing over your home or studio LAN.\n"
                                  "Connections are encrypted and only folders you explicitly mark as shared are visible.");
            }

            const DbLanNodeConfig node_cfg = state_.lan_service.get_node_config_snapshot();
            size_t shared_folder_cnt = 0;
            for (const auto& f : state_.watched_folder_records) {
                if (f.share_on_lan) ++shared_folder_cnt;
            }
            const size_t shared_track_cnt = state_.lan_service.local_shared_track_count();

            ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.text_secondary),
                               "Sharing %zu of %zu folders (%zu tracks)",
                               shared_folder_cnt, state_.watched_folder_records.size(),
                               shared_track_cnt);
            ImGui::SameLine(0.0f, 12.0f * s);
            if (ImGui::SmallButton("[Choose Shared Folders...]")) {
                state_.show_manage_library_modal = true;
            }

            if (lan_on) {
                std::string ips_joined;
                for (const auto& ip : state_.lan_service.local_ipv4_addresses()) {
                    if (!ips_joined.empty()) ips_joined += ", ";
                    ips_joined += ip + ":" + std::to_string(state_.lan_service.bound_https_port());
                }
                ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.text_secondary),
                                   "This computer's address: %s", ips_joined.c_str());

                const net::LanFirewallStatus fw = state_.lan_service.get_firewall_status();
                if (fw.can_configure && !fw.verified_working) {
                    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + std::max(320.0f * s, kContentWidth - 28.0f * s));
                    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.text_secondary),
                                       "Linux Firewall Setup: Allow xcMusic through your firewall if other computers cannot find this PC.");
                    ImGui::PopTextWrapPos();

                    ImGui::BeginDisabled(fw.busy);
                    if (ImGui::SmallButton("[Allow in Firewall (One-Time)...]")) {
                        state_.lan_service.allow_ports_in_firewall_async();
                    }
                    ImGui::EndDisabled();
                    if (!fw.cli_fix_cmd.empty()) {
                        ImGui::SameLine(0.0f, 8.0f * s);
                        if (ImGui::SmallButton("[Copy Command]")) {
                            ImGui::SetClipboardText(fw.cli_fix_cmd.c_str());
                            state_.lan_ui_status_msg = "Copied firewall command to clipboard.";
                        }
                        if (ImGui::IsItemHovered()) {
                            ImGui::SetTooltip("%s", fw.cli_fix_cmd.c_str());
                        }
                    }
                    ImGui::SameLine(0.0f, 8.0f * s);
                    if (ImGui::SmallButton("[Dismiss]")) {
                        state_.lan_service.dismiss_firewall_tip();
                    }
                }
                if (!fw.last_action_msg.empty()) {
                    ImGui::TextColored((!fw.verified_working && !fw.busy)
                                           ? ImVec4(0.95f, 0.45f, 0.35f, 1.0f)
                                           : ImVec4(0.30f, 0.88f, 0.48f, 1.0f),
                                       "%s", fw.last_action_msg.c_str());
                }
            }

            ImGui::AlignTextToFramePadding();
            ImGui::Text("Device Name:");
            ImGui::SameLine();
            ImGui::SetNextItemWidth(200.0f * s);
            ImGui::InputText("##LanNodeName", state_.lan_node_name_input, sizeof(state_.lan_node_name_input));
            ImGui::SameLine();
            if (ImGui::Button("[Save Name]")) {
                state_.lan_service.set_display_name(state_.lan_node_name_input);
                DbLanNodeConfig snap = state_.lan_service.get_node_config_snapshot();
                std::snprintf(state_.lan_node_name_input, sizeof(state_.lan_node_name_input), "%s", snap.display_name.c_str());
                state_.lan_ui_status_msg = "Updated device name to '" + snap.display_name + "'.";
            }

            if (ImGui::TreeNode("Advanced Network Settings")) {
                ImGui::AlignTextToFramePadding();
                ImGui::Text("Port:");
                ImGui::SameLine();
                ImGui::SetNextItemWidth(85.0f * s);
                ImGui::InputInt("##LanHttpsPort", &state_.lan_https_port_input, 0, 0);
                state_.lan_https_port_input = std::clamp(state_.lan_https_port_input, 1024, 65535);
                ImGui::SameLine();
                if (ImGui::Button("[Apply Port]")) {
                    std::string perr;
                    if (state_.lan_service.set_configured_https_port(
                            static_cast<uint16_t>(state_.lan_https_port_input), &perr)) {
                        state_.lan_ui_status_msg = "Updated sharing port to " + std::to_string(state_.lan_https_port_input) + ".";
                    } else {
                        state_.lan_ui_status_msg = "Could not use that port: " + perr;
                    }
                }
                if (lan_on) {
                    const net::LanFirewallStatus fw_btn = state_.lan_service.get_firewall_status();
                    if (fw_btn.can_configure && fw_btn.verified_working) {
                        ImGui::SameLine(0.0f, 10.0f * s);
                        ImGui::BeginDisabled(fw_btn.busy);
                        if (ImGui::Button("[Firewall Setup...]")) {
                            state_.lan_service.allow_ports_in_firewall_async();
                        }
                        ImGui::EndDisabled();
                        if (ImGui::IsItemHovered()) {
                            ImGui::SetTooltip("Re-apply Linux firewall rule if you switched network profiles.");
                        }
                    }
                }
                std::string short_fp = (node_cfg.cert_fingerprint.size() >= 16)
                                           ? (node_cfg.cert_fingerprint.substr(0, 8) + ".." +
                                              node_cfg.cert_fingerprint.substr(node_cfg.cert_fingerprint.size() - 8))
                                           : "(generating)";
                ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.text_secondary),
                                   "Security ID (TLS SHA-256): %s  |  Discovery Port: %u  |  Sync Rev: %lld",
                                   short_fp.c_str(),
                                   static_cast<unsigned int>(state_.lan_service.bound_discovery_port()),
                                   static_cast<long long>(node_cfg.catalog_revision));
                ImGui::TreePop();
            }

            if (!state_.lan_ui_status_msg.empty()) {
                ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.accent_secondary),
                                   "%s", state_.lan_ui_status_msg.c_str());
            }

            // 1. Incoming 6-Digit PIN Prompt Banner (when another computer requests pairing)
            net::IncomingPairPrompt incoming;
            if (state_.lan_service.get_incoming_pair_prompt(incoming)) {
                ImGui::Spacing();
                ImGui::Separator();
                ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.accent_primary),
                                   "Connection Request from '%s' (%s) — %ds left:",
                                   incoming.client_name.c_str(), incoming.client_ip.c_str(),
                                   incoming.seconds_remaining);
                std::string pretty_pin = (incoming.pin_6digits.size() == 6)
                                             ? (incoming.pin_6digits.substr(0, 3) + " " + incoming.pin_6digits.substr(3, 3))
                                             : incoming.pin_6digits;
                ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.accent_secondary),
                                   "   Enter this 6-Digit PIN on the other computer:  [ %s ]", pretty_pin.c_str());
                ImGui::SameLine(0.0f, 16.0f * s);
                if (ImGui::SmallButton("[Decline]")) {
                    state_.lan_service.cancel_incoming_pair_prompt();
                }
            }

            // 2. Outgoing 6-Digit PIN Entry Card
            net::OutgoingPairSession out_sess = state_.lan_service.get_outgoing_pair_session();
            if (out_sess.busy || out_sess.awaiting_pin || !out_sess.error_msg.empty() || !out_sess.status_msg.empty()) {
                ImGui::Spacing();
                ImGui::Separator();
                if (!out_sess.status_msg.empty()) {
                    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.accent_primary),
                                       "%s", out_sess.status_msg.c_str());
                }
                if (!out_sess.error_msg.empty()) {
                    ImGui::TextColored(ImVec4(0.95f, 0.35f, 0.35f, 1.0f),
                                       "%s", out_sess.error_msg.c_str());
                }
                if (out_sess.awaiting_pin) {
                    ImGui::AlignTextToFramePadding();
                    ImGui::Text("Enter 6-Digit PIN shown on '%s':", out_sess.peer_name.c_str());
                    ImGui::SameLine();
                    ImGui::SetNextItemWidth(110.0f * s);
                    bool enter_pressed = ImGui::InputTextWithHint(
                        "##LanPairPinInput", "000000",
                        state_.lan_pair_pin_input, sizeof(state_.lan_pair_pin_input),
                        ImGuiInputTextFlags_CharsDecimal | ImGuiInputTextFlags_EnterReturnsTrue);
                    ImGui::SameLine();
                    if ((ImGui::Button("[Connect]") || enter_pressed) && !out_sess.busy) {
                        state_.lan_service.complete_outgoing_pairing_async(state_.lan_pair_pin_input);
                        state_.lan_pair_pin_input[0] = '\0';
                    }
                    ImGui::SameLine();
                    if (ImGui::Button("[Cancel]")) {
                        state_.lan_service.cancel_outgoing_pairing();
                        state_.lan_pair_pin_input[0] = '\0';
                    }
                }
            }

            // 3. Paired Computers Table
            ImGui::Spacing();
            ImGui::Separator();
            ImGui::AlignTextToFramePadding();
            ImGui::Text("Connected Computers:");
            ImGui::SameLine(0.0f, 12.0f * s);
            if (ImGui::SmallButton("[Refresh Status]")) {
                state_.lan_service.trigger_immediate_heartbeat();
            }

            const auto paired_list = state_.lan_service.list_paired_peers_status();
            const float tbl_w = std::max(320.0f * s, kContentWidth - 28.0f * s);
            if (paired_list.empty()) {
                ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.text_secondary),
                                   "No connected computers yet. Turn on Local Network Sharing above to pair with another computer.");
            } else if (ImGui::BeginTable("##PairedLanPeersTable", 7,
                                         ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_BordersOuter,
                                         ImVec2(tbl_w, 0.0f))) {
                ImGui::TableSetupColumn("Computer", ImGuiTableColumnFlags_WidthStretch);
                ImGui::TableSetupColumn("Status",   ImGuiTableColumnFlags_WidthFixed, 130.0f * s);
                ImGui::TableSetupColumn("Address",  ImGuiTableColumnFlags_WidthFixed, 140.0f * s);
                ImGui::TableSetupColumn("Tracks",   ImGuiTableColumnFlags_WidthFixed, 72.0f * s);
                ImGui::TableSetupColumn("Hide",     ImGuiTableColumnFlags_WidthFixed, 46.0f * s);
                ImGui::TableSetupColumn("Library",  ImGuiTableColumnFlags_WidthFixed, 76.0f * s);
                ImGui::TableSetupColumn("Action",   ImGuiTableColumnFlags_WidthFixed, 76.0f * s);
                ImGui::TableHeadersRow();

                std::string unpair_uuid;
                for (int pi = 0; pi < static_cast<int>(paired_list.size()); ++pi) {
                    const auto& p = paired_list[pi];
                    ImGui::PushID(pi);
                    ImGui::TableNextRow();

                    ImGui::TableSetColumnIndex(0);
                    const bool is_sel_peer = (state_.selected_shared_peer_uuid == p.peer_uuid);
                    if (is_sel_peer) {
                        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.accent_primary),
                                           "> %s", p.display_name.c_str());
                    } else {
                        ImGui::TextUnformatted(p.display_name.c_str());
                    }
                    if (ImGui::IsItemHovered() && !p.cert_fingerprint.empty()) {
                        ImGui::SetTooltip("Device ID: %s\nSync Revision: %lld / %lld\nConnection Reliability: %.0f%%\nPinned Security Key (SHA-256): %s",
                                          p.peer_uuid.c_str(),
                                          static_cast<long long>(p.last_synced_rev),
                                          static_cast<long long>(p.catalog_revision),
                                          p.reliability_score * 100.0f,
                                          p.cert_fingerprint.c_str());
                    }

                    ImGui::TableSetColumnIndex(1);
                    if (p.muted) {
                        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.text_secondary), "Hidden");
                    } else if (p.online) {
                        ImGui::TextColored(ImVec4(0.30f, 0.88f, 0.48f, 1.0f),
                                           "Online (%.0f ms)", p.ewma_rtt_ms);
                    } else {
                        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.text_secondary), "Offline");
                        if (ImGui::IsItemHovered() && p.shared_tracks > 0) {
                            ImGui::SetTooltip("Track list is kept locally for instant reconnection, and hidden from Search & AutoDJ while offline.");
                        }
                    }

                    ImGui::TableSetColumnIndex(2);
                    ImGui::Text("%s:%u", p.host.c_str(), static_cast<unsigned int>(p.https_port));

                    ImGui::TableSetColumnIndex(3);
                    ImGui::Text("%d", p.shared_tracks);

                    ImGui::TableSetColumnIndex(4);
                    bool muted = p.muted;
                    if (ImGui::Checkbox("##MutePeer", &muted)) {
                        state_.lan_service.set_peer_muted(p.peer_uuid, muted);
                    }
                    if (ImGui::IsItemHovered()) {
                        ImGui::SetTooltip("Temporarily hide this computer's tracks from your library, Search, Shuffle & AutoDJ without disconnecting.");
                    }

                    ImGui::TableSetColumnIndex(5);
                    if (ImGui::SmallButton("[Browse]")) {
                        state_.selected_shared_peer_uuid = p.peer_uuid;
                        state_.selected_shared_peer_track_row = 0;
                        state_.refresh_shared_peer_browser();
                    }

                    ImGui::TableSetColumnIndex(6);
                    if (ImGui::SmallButton("[Remove]")) {
                        unpair_uuid = p.peer_uuid;
                    }
                    ImGui::PopID();
                }
                ImGui::EndTable();
                if (!unpair_uuid.empty()) {
                    state_.lan_service.unpair_peer_async(unpair_uuid);
                }

                // Uncollapsed Per-Peer Library Browser & Cache Management
                const net::PairedPeerStatus* sel_peer = nullptr;
                for (const auto& p : paired_list) {
                    if (p.peer_uuid == state_.selected_shared_peer_uuid) {
                        sel_peer = &p;
                        break;
                    }
                }
                if (!sel_peer && !paired_list.empty()) {
                    state_.selected_shared_peer_uuid = paired_list.front().peer_uuid;
                    state_.refresh_shared_peer_browser();
                    sel_peer = &paired_list.front();
                }

                if (sel_peer) {
                    ImGui::Spacing();
                    ImGui::AlignTextToFramePadding();
                    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.accent_secondary),
                                       "%s's Shared Music (%zu tracks — %s)",
                                       sel_peer->display_name.c_str(),
                                       state_.shared_peer_browser_tracks.size(),
                                       sel_peer->muted ? "Hidden from your library"
                                                       : (sel_peer->online ? "Online & merged into Local Media"
                                                                           : "Offline — hidden until reconnected"));
                    ImGui::SameLine(0.0f, 10.0f * s);
                    if (sel_peer->online && !sel_peer->muted) {
                        if (ImGui::SmallButton("[Resync Library]")) {
                            state_.lan_service.clear_peer_cached_catalog(sel_peer->peer_uuid, true);
                        }
                        if (ImGui::IsItemHovered()) {
                            ImGui::SetTooltip("Refreshes the complete track list and AutoDJ analysis data from this computer.");
                        }
                    } else {
                        ImGui::BeginDisabled(state_.shared_peer_browser_tracks.empty());
                        if (ImGui::SmallButton("[Clear Saved List]")) {
                            state_.lan_service.clear_peer_cached_catalog(sel_peer->peer_uuid, false);
                            state_.refresh_shared_peer_browser();
                        }
                        ImGui::EndDisabled();
                        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
                            ImGui::SetTooltip("Removes the locally saved track list for this offline computer without disconnecting it.");
                        }
                    }

                    if (!state_.shared_peer_browser_tracks.empty() &&
                        ImGui::BeginTable("##SharedPeerCatalogTable", 6,
                                          ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg |
                                          ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_BordersOuter |
                                          ImGuiTableFlags_Resizable,
                                          ImVec2(tbl_w, 175.0f * s))) {
                        ImGui::TableSetupScrollFreeze(0, 1);
                        ImGui::TableSetupColumn("#",              ImGuiTableColumnFlags_WidthFixed, 38.0f * s);
                        ImGui::TableSetupColumn("Title",          ImGuiTableColumnFlags_WidthStretch, 1.8f);
                        ImGui::TableSetupColumn("Artist",         ImGuiTableColumnFlags_WidthStretch, 1.3f);
                        ImGui::TableSetupColumn("Album",          ImGuiTableColumnFlags_WidthStretch, 1.3f);
                        ImGui::TableSetupColumn("Audio / AutoDJ", ImGuiTableColumnFlags_WidthFixed, 165.0f * s);
                        ImGui::TableSetupColumn("Length",         ImGuiTableColumnFlags_WidthFixed, 58.0f * s);
                        ImGui::TableHeadersRow();

                        ImGuiListClipper pclip;
                        pclip.Begin(static_cast<int>(state_.shared_peer_browser_tracks.size()));
                        while (pclip.Step()) {
                            for (int r = pclip.DisplayStart; r < pclip.DisplayEnd; ++r) {
                                const auto& rt = state_.shared_peer_browser_tracks[r];
                                ImGui::TableNextRow();
                                ImGui::PushID(r);
                                if (!sel_peer->online || sel_peer->muted) {
                                    ImGui::PushStyleColor(ImGuiCol_Text, pal.text_secondary);
                                }
                                ImGui::TableSetColumnIndex(0);
                                char rnum[16];
                                std::snprintf(rnum, sizeof(rnum), "%d", r + 1);
                                if (ImGui::Selectable(rnum, state_.selected_shared_peer_track_row == r,
                                                      ImGuiSelectableFlags_SpanAllColumns |
                                                      ImGuiSelectableFlags_AllowDoubleClick)) {
                                    state_.selected_shared_peer_track_row = r;
                                    if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) &&
                                        sel_peer->online && !sel_peer->muted) {
                                        state_.play_shared_peer_browser_row(r, false);
                                    }
                                }
                                if (ImGui::BeginPopupContextItem("PeerCatRowCtx")) {
                                    state_.selected_shared_peer_track_row = r;
                                    if (ImGui::MenuItem("Play From This Computer", nullptr, false,
                                                        sel_peer->online && !sel_peer->muted)) {
                                        state_.play_shared_peer_browser_row(r, false);
                                    }
                                    if (ImGui::MenuItem("Enqueue", nullptr, false,
                                                        sel_peer->online && !sel_peer->muted)) {
                                        state_.play_shared_peer_browser_row(r, true);
                                    }
                                    ImGui::EndPopup();
                                }
                                ImGui::TableSetColumnIndex(1);
                                ImGui::TextUnformatted(rt.title.empty() ? rt.filename.c_str() : rt.title.c_str());
                                ImGui::TableSetColumnIndex(2);
                                ImGui::TextUnformatted(rt.artist.c_str());
                                ImGui::TableSetColumnIndex(3);
                                ImGui::TextUnformatted(rt.album.c_str());
                                ImGui::TableSetColumnIndex(4);
                                ImGui::Text("%s %dk | %s",
                                            rt.codec_type.c_str(),
                                            rt.bitrate_kbps,
                                            rt.mir_status == 1 ? "AutoDJ Ready" : "Standard Only");
                                ImGui::TableSetColumnIndex(5);
                                ImGui::TextUnformatted(UiState::format_time(rt.duration_sec).c_str());
                                if (!sel_peer->online || sel_peer->muted) {
                                    ImGui::PopStyleColor();
                                }
                                ImGui::PopID();
                            }
                        }
                        ImGui::EndTable();
                    }
                }
            }

            // 4. Nearby Computers on Local Network + Manual Address Connect
            ImGui::Spacing();
            ImGui::Separator();
            ImGui::AlignTextToFramePadding();
            ImGui::Text("Nearby Computers on Your Network:");
            ImGui::SameLine(0.0f, 12.0f * s);
            if (ImGui::SmallButton("[Scan Again]")) {
                state_.lan_service.broadcast_discovery_beacon_now();
            }

            const auto disc_list = state_.lan_service.list_discovered_unpaired_peers();
            if (disc_list.empty()) {
                ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.text_secondary),
                                   lan_on ? "Searching for other computers running xcMusic on your network..."
                                          : "Turn on Local Network Sharing above to discover nearby computers automatically.");
            } else if (ImGui::BeginTable("##DiscoveredLanPeersTable", 4,
                                         ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_BordersOuter,
                                         ImVec2(tbl_w, 0.0f))) {
                ImGui::TableSetupColumn("Computer",      ImGuiTableColumnFlags_WidthStretch);
                ImGui::TableSetupColumn("Address",       ImGuiTableColumnFlags_WidthFixed, 155.0f * s);
                ImGui::TableSetupColumn("Shared Tracks", ImGuiTableColumnFlags_WidthFixed, 100.0f * s);
                ImGui::TableSetupColumn("Action",        ImGuiTableColumnFlags_WidthFixed, 90.0f * s);
                ImGui::TableHeadersRow();

                for (int di = 0; di < static_cast<int>(disc_list.size()); ++di) {
                    const auto& d = disc_list[di];
                    ImGui::PushID(1000 + di);
                    ImGui::TableNextRow();
                    ImGui::TableSetColumnIndex(0);
                    ImGui::TextUnformatted(d.display_name.c_str());
                    ImGui::TableSetColumnIndex(1);
                    ImGui::Text("%s:%u", d.host.c_str(), static_cast<unsigned int>(d.https_port));
                    ImGui::TableSetColumnIndex(2);
                    ImGui::Text("%d", d.shared_tracks);
                    ImGui::TableSetColumnIndex(3);
                    if (ImGui::SmallButton("[Connect...]")) {
                        state_.lan_pair_pin_input[0] = '\0';
                        state_.lan_service.begin_outgoing_pairing_async(d.host, d.https_port);
                    }
                    ImGui::PopID();
                }
                ImGui::EndTable();
            }

            ImGui::Spacing();
            ImGui::AlignTextToFramePadding();
            ImGui::Text("Connect by Address (IP or IP:Port):");
            ImGui::SameLine();
            ImGui::SetNextItemWidth(210.0f * s);
            bool manual_enter = ImGui::InputTextWithHint(
                "##LanManualPeer", "192.168.1.50:42871",
                state_.lan_manual_peer_input, sizeof(state_.lan_manual_peer_input),
                ImGuiInputTextFlags_EnterReturnsTrue);
            ImGui::SameLine();
            if (ImGui::Button("[Connect...]") || manual_enter) {
                std::string host;
                uint16_t port = net::kDefaultHttpsPort;
                if (net::parse_host_port(state_.lan_manual_peer_input, net::kDefaultHttpsPort, host, port)) {
                    state_.lan_pair_pin_input[0] = '\0';
                    state_.lan_service.begin_outgoing_pairing_async(host, port);
                } else {
                    state_.lan_ui_status_msg = "Invalid address format (example: 192.168.1.50:42871).";
                }
            }

            ImGui::Dummy(ImVec2(1.0f, 12.0f * s));
            ImGui::EndGroup();
            ImGui::EndChild();

        } else if (state_.library_nav == LibraryNavNode::LiveRadio) {
            render_live_radio_view(kContentWidth, height, pal);

        } else {
            // =================================================================
            // DEVICES / PORTABLES VIEW
            // =================================================================
            ImGui::SetCursorPos(ImVec2(10.0f, 6.0f));
            ImGui::AlignTextToFramePadding();
            ImGui::Text("Mounted Removable & Media Volumes (/run/media, /media, /mnt)");
            ImGui::SameLine(kContentWidth - 135.0f);
            if (ImGui::Button("[Refresh Mounts]", ImVec2(125.0f, 22.0f))) {
                state_.refresh_portable_devices();
            }
            dl->AddLine(ImVec2(cp0.x, cp0.y + 32.0f), ImVec2(cp0.x + kContentWidth, cp0.y + 32.0f), pal.border_strong, 1.0f);

            ImGui::SetCursorPos(ImVec2(14.0f, 42.0f));
            if (state_.portable_mounts.empty()) {
                ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.text_secondary),
                                   "No external drives detected under /run/media or /media.");
            } else {
                for (int i = 0; i < static_cast<int>(state_.portable_mounts.size()); ++i) {
                    ImGui::PushID(i);
                    ImGui::SetCursorPosX(14.0f);
                    ImGui::BulletText("%s", state_.portable_mounts[i].c_str());
                    ImGui::SameLine(0.0f, 12.0f);
                    if (ImGui::SmallButton("[Browse]")) {
                        state_.refresh_browser_dir(state_.portable_mounts[i]);
                        state_.workspace_tab = WorkspaceTab::BrowserFileInfo;
                    }
                    ImGui::SameLine(0.0f, 6.0f);
                    if (ImGui::SmallButton("[+ Add & Scan into Library]")) {
                        state_.add_watched_folder(state_.portable_mounts[i], true);
                        state_.library_nav = LibraryNavNode::LocalMedia;
                    }
                    ImGui::PopID();
                }
            }
        }
    }
    ImGui::EndChild();

    ImGui::EndChild();
}


} // namespace xcm
