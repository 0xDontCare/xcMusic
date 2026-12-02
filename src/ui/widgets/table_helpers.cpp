#include "ui/widgets/table_helpers.hpp"

#include <cstdio>
#include <string>

namespace xcm {

void sync_imgui_table_layout(DbTableLayout& layout,
                             bool& apply_pending,
                             int col_count,
                             float ui_scale,
                             uint64_t required_visible_mask) {
    ImGuiTable* table = ImGui::GetCurrentTable();
    if (!table || table->ColumnsCount != col_count) {
        return;
    }

    const float inv_scale = (ui_scale > 0.1f) ? (1.0f / ui_scale) : 1.0f;

    if (apply_pending) {
        if (layout.visibility_mask != 0) {
            for (int c = 0; c < col_count; ++c) {
                bool vis = ((layout.visibility_mask & (1ULL << c)) != 0) ||
                           ((required_visible_mask & (1ULL << c)) != 0);
                if (table->Columns[c].Flags & ImGuiTableColumnFlags_NoHide) {
                    vis = true;
                }
                table->Columns[c].IsUserEnabledNextFrame = vis;
            }
        }
        if (static_cast<int>(layout.column_order.size()) == col_count) {
            bool order_valid = true;
            for (int c = 0; c < col_count; ++c) {
                if (layout.column_order[c] < 0 || layout.column_order[c] >= col_count) {
                    order_valid = false;
                    break;
                }
            }
            if (order_valid) {
                for (int c = 0; c < col_count; ++c) {
                    table->Columns[c].DisplayOrder = static_cast<ImGuiTableColumnIdx>(layout.column_order[c]);
                }
                ImGui::TableFixDisplayOrder(table);
            }
        }
        if (static_cast<int>(layout.column_widths.size()) == col_count) {
            for (int c = 0; c < col_count; ++c) {
                float w = layout.column_widths[c];
                if (w <= 0.0f) continue;
                ImGuiTableColumn& col = table->Columns[c];
                if (col.Flags & ImGuiTableColumnFlags_WidthStretch) {
                    col.StretchWeight = w;
                } else {
                    col.WidthRequest = w * ui_scale;
                    col.AutoFitQueue = 0x00;
                }
            }
        }
        apply_pending = false;
        return;
    }

    uint64_t vis_mask = 0;
    layout.column_order.resize(static_cast<size_t>(col_count));
    layout.column_widths.resize(static_cast<size_t>(col_count));
    for (int c = 0; c < col_count; ++c) {
        const ImGuiTableColumn& col = table->Columns[c];
        if (col.IsUserEnabledNextFrame || (col.Flags & ImGuiTableColumnFlags_NoHide)) {
            vis_mask |= (1ULL << c);
        }
        layout.column_order[c] = static_cast<int16_t>(col.DisplayOrder);
        if (col.Flags & ImGuiTableColumnFlags_WidthStretch) {
            layout.column_widths[c] = (col.StretchWeight > 0.0f) ? col.StretchWeight : col.InitStretchWeightOrWidth;
        } else {
            float px = (col.WidthRequest > 0.0f) ? col.WidthRequest : col.WidthGiven;
            layout.column_widths[c] = (px > 0.0f) ? (px * inv_scale) : (col.InitStretchWeightOrWidth * inv_scale);
        }
    }
    layout.visibility_mask = vis_mask | required_visible_mask;
}

float measure_artist_table_column_width(const UiState& state, int col_id) {
    float max_w = 0.0f;
    char buf[64];
    for (const auto& row : state.artist_filters) {
        float w = 0.0f;
        switch (col_id) {
            case ART_COL_ARTIST:
                w = ImGui::CalcTextSize(row.artist.c_str()).x;
                break;
            case ART_COL_ALBUMS:
                std::snprintf(buf, sizeof(buf), "%d", row.album_count);
                w = ImGui::CalcTextSize(buf).x;
                break;
            case ART_COL_TRACKS:
                std::snprintf(buf, sizeof(buf), "%d", row.track_count);
                w = ImGui::CalcTextSize(buf).x;
                break;
            case ART_COL_SIZE: {
                std::string s = UiState::format_file_size(row.total_size_bytes);
                w = ImGui::CalcTextSize(s.c_str()).x;
                break;
            }
            case ART_COL_LENGTH: {
                std::string s = UiState::format_time_mmss(row.total_duration_sec);
                w = ImGui::CalcTextSize(s.c_str()).x;
                break;
            }
            default:
                break;
        }
        if (w > max_w) max_w = w;
    }
    return max_w;
}

float measure_album_table_column_width(const UiState& state, int col_id) {
    float max_w = 0.0f;
    char buf[64];
    for (const auto& row : state.album_filters) {
        float w = 0.0f;
        switch (col_id) {
            case ALB_COL_ALBUM:
                w = ImGui::CalcTextSize(row.album.c_str()).x;
                break;
            case ALB_COL_YEAR:
                if (!row.is_all_row && row.year > 0) {
                    std::snprintf(buf, sizeof(buf), "%d", row.year);
                    w = ImGui::CalcTextSize(buf).x;
                } else {
                    w = ImGui::CalcTextSize("---").x;
                }
                break;
            case ALB_COL_TRACKS:
                std::snprintf(buf, sizeof(buf), "%d", row.track_count);
                w = ImGui::CalcTextSize(buf).x;
                break;
            case ALB_COL_ALBUM_GAIN: {
                if (row.is_all_row) {
                    w = ImGui::CalcTextSize("---").x;
                } else {
                    std::string s = UiState::format_gain_db(row.has_album_gain, row.album_gain_db);
                    w = ImGui::CalcTextSize(s.c_str()).x;
                }
                break;
            }
            case ALB_COL_SIZE: {
                std::string s = UiState::format_file_size(row.total_size_bytes);
                w = ImGui::CalcTextSize(s.c_str()).x;
                break;
            }
            case ALB_COL_LENGTH: {
                std::string s = UiState::format_time_mmss(row.total_duration_sec);
                w = ImGui::CalcTextSize(s.c_str()).x;
                break;
            }
            default:
                break;
        }
        if (w > max_w) max_w = w;
    }
    return max_w;
}

float measure_track_table_column_width(const UiState& state, int col_id) {
    float max_w = 0.0f;
    char buf[64];
    for (int tidx : state.filtered_track_indices) {
        if (tidx < 0 || tidx >= static_cast<int>(state.all_tracks.size())) continue;
        const UiTrack& t = state.all_tracks[tidx];
        float w = 0.0f;
        switch (col_id) {
            case COL_TRACK_NUM:
                if (t.track_num > 0) {
                    std::snprintf(buf, sizeof(buf), "%d", t.track_num);
                    w = ImGui::CalcTextSize(buf).x;
                } else {
                    w = ImGui::CalcTextSize("---").x;
                }
                break;
            case COL_DISC_NUM:
                std::snprintf(buf, sizeof(buf), "%d", t.disc_num);
                w = ImGui::CalcTextSize(buf).x;
                break;
            case COL_TITLE:        w = ImGui::CalcTextSize(t.title.c_str()).x; break;
            case COL_ARTIST:       w = ImGui::CalcTextSize(t.artist.c_str()).x; break;
            case COL_ALBUM:        w = ImGui::CalcTextSize(t.album.c_str()).x; break;
            case COL_GENRE:        w = ImGui::CalcTextSize(t.genre.c_str()).x; break;
            case COL_YEAR:
                if (t.year > 0) {
                    std::snprintf(buf, sizeof(buf), "%d", t.year);
                    w = ImGui::CalcTextSize(buf).x;
                } else {
                    w = ImGui::CalcTextSize("---").x;
                }
                break;
            case COL_RATING:       w = ImGui::CalcTextSize("*****").x; break;
            case COL_BPM:
                std::snprintf(buf, sizeof(buf), "%.1f", (t.tag_bpm > 0.0f) ? t.tag_bpm : t.bpm);
                w = ImGui::CalcTextSize(buf).x;
                break;
            case COL_KEY:          w = ImGui::CalcTextSize(UiState::camelot_key_name(t.camelot_key)).x; break;
            case COL_BITRATE:
                std::snprintf(buf, sizeof(buf), "%d kbps", t.bitrate_kbps);
                w = ImGui::CalcTextSize(buf).x;
                break;
            case COL_PLAY_COUNT:
                std::snprintf(buf, sizeof(buf), "%d", t.play_count);
                w = ImGui::CalcTextSize(buf).x;
                break;
            case COL_LENGTH: {
                std::string s = UiState::format_time(t.duration_sec);
                w = ImGui::CalcTextSize(s.c_str()).x;
                break;
            }
            case COL_PLAYED_LAST: {
                std::string s = UiState::format_timestamp(t.last_played_at);
                w = ImGui::CalcTextSize(s.c_str()).x;
                break;
            }
            case COL_FILENAME:     w = ImGui::CalcTextSize(t.filename.c_str()).x; break;
            case COL_LAST_UPDATED: {
                std::string s = UiState::format_timestamp(t.last_updated_at);
                w = ImGui::CalcTextSize(s.c_str()).x;
                break;
            }
            case COL_FILE_TIME: {
                std::string s = UiState::format_timestamp(t.mtime);
                w = ImGui::CalcTextSize(s.c_str()).x;
                break;
            }
            case COL_COMMENT:      w = ImGui::CalcTextSize(t.comment.c_str()).x; break;
            case COL_FILE_SIZE: {
                std::string s = UiState::format_file_size(t.file_size_bytes);
                w = ImGui::CalcTextSize(s.c_str()).x;
                break;
            }
            case COL_TYPE:         w = ImGui::CalcTextSize(t.codec_type.c_str()).x; break;
            case COL_ALBUM_ARTIST: w = ImGui::CalcTextSize(t.album_artist.c_str()).x; break;
            case COL_FILE_PATH:    w = ImGui::CalcTextSize(t.filepath.c_str()).x; break;
            case COL_ALBUM_GAIN: {
                std::string s = UiState::format_gain_db(t.has_album_gain, t.album_gain_db);
                w = ImGui::CalcTextSize(s.c_str()).x;
                break;
            }
            case COL_TRACK_GAIN: {
                std::string s = UiState::format_gain_db(t.has_track_gain, t.track_gain_db);
                w = ImGui::CalcTextSize(s.c_str()).x;
                break;
            }
            case COL_PUBLISHER:    w = ImGui::CalcTextSize(t.publisher.c_str()).x; break;
            case COL_COMPOSER:     w = ImGui::CalcTextSize(t.composer.c_str()).x; break;
            case COL_EXTENSION:    w = ImGui::CalcTextSize(t.extension.c_str()).x; break;
            case COL_DATE_ADDED: {
                std::string s = UiState::format_timestamp(t.date_added);
                w = ImGui::CalcTextSize(s.c_str()).x;
                break;
            }
            case COL_SOURCE:
                w = ImGui::CalcTextSize(t.source_label()).x;
                break;
            default:
                break;
        }
        if (w > max_w) max_w = w;
    }
    return max_w;
}

} // namespace xcm
