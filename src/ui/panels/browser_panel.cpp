#include "ui/app_window.hpp"
#include "platform/platform_fs.hpp"

#include <algorithm>
#include <cmath>
#include <imgui.h>

namespace xcm {

void AppWindow::render_browser_tab(float width, float height, const ThemePalette& pal) {
    const float half_w = std::floor(width * 0.48f);

    ImGui::BeginChild("##BrowserTab", ImVec2(width, height), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 p0 = ImGui::GetWindowPos();

    // Left: Filesystem Browser
    ImGui::SetCursorPos(ImVec2(8.0f, 8.0f));
    ImGui::BeginChild("##FsPane", ImVec2(half_w - 12.0f, height - 16.0f), ImGuiChildFlags_Borders);
    {
        ImGui::SetCursorPos(ImVec2(8.0f, 6.0f));
        ImGui::Text("Filesystem: %s", state_.browser_current_dir.c_str());

        ImGui::SetCursorPos(ImVec2(8.0f, 26.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(6.0f, 0.0f));
        if (ImGui::SmallButton("[+ Add Current Folder to Library & Scan]")) {
            state_.add_watched_folder(state_.browser_current_dir, true);
        }
        const auto win_drives = list_logical_drives();
        for (const auto& drv : win_drives) {
            ImGui::SameLine();
            std::string btn_lbl = "[" + drv + "]";
            if (ImGui::SmallButton(btn_lbl.c_str())) {
                state_.refresh_browser_dir(drv);
            }
        }
        ImGui::PopStyleVar();
        ImGui::Separator();

        ImGui::SetCursorPosX(8.0f);
        ImGui::BeginChild("##FsList", ImVec2(half_w - 28.0f, height - 74.0f));
        for (int i = 0; i < static_cast<int>(state_.browser_entries.size()); ++i) {
            const auto& entry = state_.browser_entries[i];
            std::string label = (entry.second ? "[DIR]  " : "[FILE] ") + entry.first;
            if (ImGui::Selectable(label.c_str(), state_.browser_selected_idx == i, ImGuiSelectableFlags_AllowDoubleClick)) {
                state_.browser_selected_idx = i;
                if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
                    std::string next_path = fs_to_utf8(fs_from_utf8(state_.browser_current_dir) / fs_from_utf8(entry.first));
                    if (entry.second) {
                        state_.refresh_browser_dir(next_path);
                        break;
                    } else {
                        state_.play_external_file(next_path);
                    }
                }
            }
        }
        ImGui::EndChild();
    }
    ImGui::EndChild();

    // Right: Detailed File Info & AutoDJ Cue Inspector
    ImGui::SetCursorPos(ImVec2(half_w + 4.0f, 8.0f));
    ImGui::BeginChild("##FileInfoPane", ImVec2(width - half_w - 12.0f, height - 16.0f), ImGuiChildFlags_Borders);
    {
        ImGui::SetCursorPos(ImVec2(10.0f, 8.0f));
        ImGui::Text("Detailed Track & MIR Descriptor Inspector");
        ImGui::Separator();

        const UiTrack* cur = state_.current_track();
        if (cur) {
            ImGui::SetCursorPosX(10.0f);
            ImGui::Text("File Path:      %s", cur->filepath.c_str());
            ImGui::SetCursorPosX(10.0f);
            ImGui::Text("Track ID / Lib: 0x%016llx (%s%s)",
                        static_cast<unsigned long long>(cur->track_id),
                        cur->in_library ? "Tracked in xcmusic.db" : "Untracked External",
                        cur->override_mask != 0 ? ", DB Overrides" : "");
            ImGui::SetCursorPosX(10.0f);
            ImGui::Text("Title / Artist: %s — %s", cur->title.c_str(), cur->artist.c_str());
            ImGui::SetCursorPosX(10.0f);
            ImGui::Text("Album / Year:   %s (%d) [%s] | Disc %d, Trk %d",
                        cur->album.c_str(), cur->year, cur->genre.c_str(), cur->disc_num, cur->track_num);
            ImGui::SetCursorPosX(10.0f);
            ImGui::Text("Credits:        Album Artist: %s | Composer: %s | Label: %s",
                        cur->album_artist.empty() ? "---" : cur->album_artist.c_str(),
                        cur->composer.empty() ? "---" : cur->composer.c_str(),
                        cur->publisher.empty() ? "---" : cur->publisher.c_str());
            ImGui::SetCursorPosX(10.0f);
            ImGui::Text("Audio Stream:   %s | %d kbps | %d Hz | %d ch | %s",
                        cur->codec_type.empty() ? "Unknown" : cur->codec_type.c_str(),
                        cur->bitrate_kbps, cur->sample_rate_hz, cur->channels,
                        UiState::format_file_size(cur->file_size_bytes).c_str());
            ImGui::SetCursorPosX(10.0f);
            ImGui::Text("ReplayGain:     Track %s | Album %s | Plays: %d | Rating: %d/5",
                        UiState::format_gain_db(cur->has_track_gain, cur->track_gain_db).c_str(),
                        UiState::format_gain_db(cur->has_album_gain, cur->album_gain_db).c_str(),
                        cur->play_count, cur->rating);
            ImGui::SetCursorPosX(10.0f);
            ImGui::Text("BPM / MIR:      %.1f BPM (%s, MIR=%.1f) | Key: %s | E: %.2f | Voc: %.2f | Beats: %u (%s)",
                        cur->bpm,
                        cur->tag_bpm > 0.0f ? "Tag" : "MIR",
                        cur->mir_bpm,
                        UiState::camelot_key_name(cur->camelot_key),
                        cur->global_energy, cur->vocal_activity, cur->num_beats,
                        cur->mir_status == 1 ? "STFT DONE" : (cur->mir_status == 2 ? "FAILED" : "PENDING"));

            ImGui::SetCursorPosX(10.0f);
            if (ImGui::SmallButton("[Edit Metadata / File Info...]")) {
                if (!state_.has_cached_active_track && !state_.queue_track_indices.empty() &&
                    state_.active_queue_pos >= 0 &&
                    state_.active_queue_pos < static_cast<int>(state_.queue_track_indices.size())) {
                    state_.open_metadata_editor_single(state_.queue_track_indices[state_.active_queue_pos]);
                } else {
                    int tidx = state_.find_track_index_by_id_or_path(cur->track_id, cur->filepath);
                    if (tidx >= 0) {
                        state_.open_metadata_editor_single(tidx);
                    }
                }
            }

            if (const PlannerTrackNode* pnode = state_.autodj_planner.find_node(cur->track_id)) {
                ImGui::Dummy(ImVec2(1.0f, 4.0f));
                ImGui::SetCursorPosX(10.0f);
                ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.accent_primary),
                                   "Extracted Structural Keypoints (%zu Cues):", pnode->cues.size());
                ImGui::SetCursorPosX(10.0f);
                if (ImGui::BeginTable("##InspectorCueTable", 6,
                                      ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_ScrollY,
                                      ImVec2(width - half_w - 32.0f, std::max(60.0f, height - 255.0f)))) {
                    ImGui::TableSetupScrollFreeze(0, 1);
                    ImGui::TableSetupColumn("Role",   ImGuiTableColumnFlags_WidthFixed, 54.0f);
                    ImGui::TableSetupColumn("Time",   ImGuiTableColumnFlags_WidthFixed, 52.0f);
                    ImGui::TableSetupColumn("Beat #", ImGuiTableColumnFlags_WidthFixed, 50.0f);
                    ImGui::TableSetupColumn("Bars",   ImGuiTableColumnFlags_WidthFixed, 38.0f);
                    ImGui::TableSetupColumn("Key",    ImGuiTableColumnFlags_WidthFixed, 38.0f);
                    ImGui::TableSetupColumn("Vocal / RMS", ImGuiTableColumnFlags_WidthStretch);
                    ImGui::TableHeadersRow();

                    for (const auto& c : pnode->cues) {
                        ImGui::TableNextRow();
                        ImGui::TableSetColumnIndex(0);
                        ImGui::TextUnformatted(AutoDjPlanner::section_type_name(c.type));
                        ImGui::TableSetColumnIndex(1);
                        ImGui::TextUnformatted(UiState::format_time(c.timestamp_sec).c_str());
                        ImGui::TableSetColumnIndex(2);
                        ImGui::Text("%u", c.beat_index);
                        ImGui::TableSetColumnIndex(3);
                        ImGui::Text("%uB", static_cast<unsigned>(c.phrase_length_bars));
                        ImGui::TableSetColumnIndex(4);
                        ImGui::TextUnformatted(UiState::camelot_key_name(c.camelot_key));
                        ImGui::TableSetColumnIndex(5);
                        ImGui::Text("Voc:%.2f L:%.2f M:%.2f", c.vocal_activity, c.rms_low, c.rms_mid);
                    }
                    ImGui::EndTable();
                }
            }
        } else {
            ImGui::SetCursorPosX(10.0f);
            ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.text_secondary),
                               "No active track selected.");
        }
    }
    ImGui::EndChild();

    (void)dl;
    (void)p0;
    ImGui::EndChild();
}

} // namespace xcm
