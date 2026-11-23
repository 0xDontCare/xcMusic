#include "ui/app_window.hpp"
#include "audio/audio_engine.hpp"
#include "core/version.hpp"

#include <SDL3/SDL_opengl.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <unordered_set>
#include <imgui.h>
#include <imgui_internal.h>
#include <imgui_impl_opengl3.h>
#include <imgui_impl_sdl3.h>

namespace xcm {

namespace {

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

std::string build_percent_encoded_file_uri(const std::string& path) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out = (!path.empty() && path[0] == '/') ? "file://" : "file:///";
    out.reserve(path.size() + 16);
    for (unsigned char c : path) {
        const bool unreserved =
            (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
            c == '/' || c == '-' || c == '.' || c == '_' || c == '~';
        if (unreserved) {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(kHex[(c >> 4) & 0x0F]);
            out.push_back(kHex[c & 0x0F]);
        }
    }
    return out;
}

template <typename MeasureFn>
void apply_full_table_autofit(ImGuiTable* table, MeasureFn&& measure_col_width) {
    if (!table || table->IsInitializing) {
        return;
    }

    const float header_sort_pad = ImGui::GetFontSize() + ImGui::GetStyle().ItemInnerSpacing.x * 2.0f;

    auto fit_col = [&](int c) {
        if (c < 0 || c >= table->ColumnsCount) return;
        ImGuiTableColumn& col = table->Columns[c];
        if (!col.IsEnabled || (col.Flags & ImGuiTableColumnFlags_NoResize)) return;

        float content_w = measure_col_width(c);
        const char* hdr = ImGui::TableGetColumnName(table, c);
        if (hdr && hdr[0] != '\0') {
            float hdr_w = ImGui::CalcTextSize(hdr).x + header_sort_pad;
            if (hdr_w > content_w) content_w = hdr_w;
        }
        col.WidthAuto = ImMax(content_w + 4.0f, table->MinColumnWidth);
        col.IsPreserveWidthAuto = true;
    };

    if (table->AutoFitSingleColumn >= 0 && table->AutoFitSingleColumn < table->ColumnsCount) {
        fit_col(table->AutoFitSingleColumn);
    }

    for (int c = 0; c < table->ColumnsCount; ++c) {
        if (table->Columns[c].AutoFitQueue != 0x00) {
            fit_col(c);
        }
    }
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
            default:
                break;
        }
        if (w > max_w) max_w = w;
    }
    return max_w;
}

bool is_root_of_open_menu_set() {
    ImGuiContext& g = *GImGui;
    ImGuiWindow* window = g.CurrentWindow;
    if ((g.OpenPopupStack.Size <= g.BeginPopupStack.Size) || (window->Flags & ImGuiWindowFlags_ChildMenu)) {
        return false;
    }
    const ImGuiPopupData* upper_popup = &g.OpenPopupStack[g.BeginPopupStack.Size];
    if (window->DC.NavLayerCurrent != upper_popup->ParentNavLayer) {
        return false;
    }
    return upper_popup->Window &&
           (upper_popup->Window->Flags & ImGuiWindowFlags_ChildMenu) &&
           ImGui::IsWindowChildOf(upper_popup->Window, window, true, false);
}

// Vertical submenu helper that aligns flush to the parent menu item:
// - Opens right by default, flips left when horizontal space is insufficient.
// - Aligns first entry with parent entry by default, flips upward aligning last entry
//   with parent entry when vertical space below is insufficient.
bool begin_aligned_submenu(const char* label, bool enabled = true) {
    ImGuiWindow* window = ImGui::GetCurrentWindow();
    if (!window || window->SkipItems) {
        return false;
    }
    if (window->DC.LayoutType != ImGuiLayoutType_Vertical) {
        return ImGui::BeginMenu(label, enabled);
    }

    ImGuiContext& g = *GImGui;
    ImGuiStyle& style = g.Style;
    const ImGuiID id = window->GetID(label);
    bool menu_is_open = ImGui::IsPopupOpen(id, ImGuiPopupFlags_None);

    ImGuiWindowFlags window_flags = ImGuiWindowFlags_ChildMenu |
                                    ImGuiWindowFlags_AlwaysAutoResize |
                                    ImGuiWindowFlags_NoMove |
                                    ImGuiWindowFlags_NoTitleBar |
                                    ImGuiWindowFlags_NoSavedSettings |
                                    ImGuiWindowFlags_NoNavFocus;
    if (window->Flags & ImGuiWindowFlags_ChildMenu) {
        window_flags |= ImGuiWindowFlags_ChildWindow;
    }

    if (g.MenusIdSubmittedThisFrame.contains(id)) {
        if (menu_is_open) {
            menu_is_open = ImGui::BeginPopupMenuEx(id, label, window_flags);
        } else {
            g.NextWindowData.ClearFlags();
        }
        return menu_is_open;
    }
    g.MenusIdSubmittedThisFrame.push_back(id);

    const char* label_end = ImGui::FindRenderedTextEnd(label);
    ImVec2 label_size = ImGui::CalcTextSize(label, label_end, false);

    if (is_root_of_open_menu_set()) {
        g.NextItemData.ItemFlagsSet |= ImGuiItemFlags_NoWindowHoverableCheck;
    }

    ImVec2 pos = window->DC.CursorPos;
    ImGui::PushID(label);
    if (!enabled) {
        ImGui::BeginDisabled();
    }

    const float backup_rounding = style.SelectableRounding;
    style.SelectableRounding = style.MenuItemRounding;
    const ImGuiSelectableFlags selectable_flags =
        ImGuiSelectableFlags_NoAutoClosePopups |
        static_cast<ImGuiSelectableFlags>(ImGuiSelectableFlags_SelectOnClick) |
        ImGuiSelectableFlags_SpanAvailWidth;

    ImGuiMenuColumns* offsets = &window->DC.MenuColumns;
    const float checkmark_w = IM_TRUNC(g.FontSize * 1.20f);
    const float min_w = offsets->DeclColumns(0.0f, label_size.x, 0.0f, checkmark_w);
    const float extra_w = ImMax(0.0f, ImGui::GetContentRegionAvail().x - min_w);
    ImVec2 text_pos(window->DC.CursorPos.x, pos.y + window->DC.CurrLineTextBaseOffset);
    const bool pressed = ImGui::Selectable("", menu_is_open, selectable_flags, ImVec2(min_w, label_size.y));
    ImGui::RenderText(ImVec2(text_pos.x + offsets->OffsetLabel, text_pos.y), label, label_end, false);
    ImGui::RenderArrow(window->DrawList,
                       ImVec2(text_pos.x + offsets->OffsetMark + extra_w + g.FontSize * 0.30f, text_pos.y),
                       ImGui::GetColorU32(ImGuiCol_Text),
                       ImGuiDir_Right);

    style.SelectableRounding = backup_rounding;
    if (!enabled) {
        ImGui::EndDisabled();
    }

    if (g.ActiveId == id && g.HoveredId != id &&
        g.ActiveIdSource == ImGuiInputSource_Mouse && ImGui::IsMouseDragging(0)) {
        ImGui::ClearActiveID();
        ImGui::SetKeyOwner(ImGuiKey_MouseLeft, ImGuiKeyOwner_NoOwner);
    }

    const ImGuiLastItemData last_item_in_parent = g.LastItemData;
    const ImRect item_rect = last_item_in_parent.Rect;
    const bool hovered = (g.HoveredId == id) && enabled && !g.NavHighlightItemUnderNav;

    // Hover forgiveness triangle when moving diagonally toward an open submenu
    bool moving_toward_child_menu = false;
    ImGuiPopupData* child_popup = (g.BeginPopupStack.Size < g.OpenPopupStack.Size)
                                      ? &g.OpenPopupStack[g.BeginPopupStack.Size]
                                      : nullptr;
    ImGuiWindow* child_menu_window =
        (child_popup && child_popup->Window && child_popup->Window->ParentWindow == window)
            ? child_popup->Window
            : nullptr;
    if (g.HoveredWindow == window && child_menu_window != nullptr) {
        const float ref_unit = g.FontSize;
        const float child_dir = (window->Pos.x < child_menu_window->Pos.x) ? 1.0f : -1.0f;
        const ImRect next_window_rect = child_menu_window->Rect();
        ImVec2 ta(g.IO.MousePos.x - g.IO.MouseDelta.x, g.IO.MousePos.y - g.IO.MouseDelta.y);
        ImVec2 tb = (child_dir > 0.0f) ? next_window_rect.GetTL() : next_window_rect.GetTR();
        ImVec2 tc = (child_dir > 0.0f) ? next_window_rect.GetBL() : next_window_rect.GetBR();
        const float pad_farmost_h = ImClamp(ImFabs(ta.x - tb.x) * 0.30f, ref_unit * 0.5f, ref_unit * 2.5f);
        ta.x += child_dir * -0.5f;
        tb.x += child_dir * ref_unit;
        tc.x += child_dir * ref_unit;
        tb.y = ta.y + ImMax((tb.y - pad_farmost_h) - ta.y, -ref_unit * 8.0f);
        tc.y = ta.y + ImMin((tc.y + pad_farmost_h) - ta.y, +ref_unit * 8.0f);
        moving_toward_child_menu = ImTriangleContainsPoint(ta, tb, tc, g.IO.MousePos);
    }

    bool want_open = false;
    bool want_open_nav_init = false;
    bool want_close = false;

    if (menu_is_open && !hovered && g.HoveredWindow == window &&
        !moving_toward_child_menu && !g.NavHighlightItemUnderNav && g.ActiveId == 0) {
        want_close = true;
    }

    if (!menu_is_open && pressed) {
        want_open = true;
    } else if (!menu_is_open && hovered && !moving_toward_child_menu) {
        want_open = true;
    } else if (!menu_is_open && hovered && g.HoveredIdTimer >= 0.30f && g.MouseStationaryTimer >= 0.30f) {
        want_open = true;
    }
    if (g.NavId == id && g.NavMoveDir == ImGuiDir_Right) {
        want_open = want_open_nav_init = true;
        ImGui::NavMoveRequestCancel();
        ImGui::SetNavCursorVisibleAfterMove();
    }

    if (!enabled) {
        want_close = true;
    }
    if (want_close && ImGui::IsPopupOpen(id, ImGuiPopupFlags_None)) {
        ImGui::ClosePopupToLevel(g.BeginPopupStack.Size, true);
        menu_is_open = false;
    }

    ImGui::PopID();

    if (g.ActiveId == id && want_open) {
        g.ActiveIdNoClearOnFocusLoss = true;
    }

    if (want_open && !menu_is_open && g.OpenPopupStack.Size > g.BeginPopupStack.Size) {
        ImGui::OpenPopup(label);
    } else if (want_open) {
        menu_is_open = true;
        ImGui::OpenPopup(label, ImGuiPopupFlags_NoReopen);
    }

    if (menu_is_open) {
        // Look up the submenu window on the open popup stack so we know its measured auto-fit size
        ImGuiWindow* existing_child = nullptr;
        for (int i = g.BeginPopupStack.Size; i < g.OpenPopupStack.Size; ++i) {
            if (g.OpenPopupStack[i].PopupId == id) {
                existing_child = g.OpenPopupStack[i].Window;
                break;
            }
        }

        const ImRect r_outer_im = ImGui::GetPopupAllowedExtentRect(existing_child ? existing_child : window);
        const SubmenuRect parent_win_rect{
            window->Pos.x,
            window->Pos.y,
            window->Pos.x + window->Size.x - window->ScrollbarSizes.x,
            window->Pos.y + window->Size.y
        };
        const SubmenuRect parent_item_rect{
            item_rect.Min.x,
            item_rect.Min.y,
            item_rect.Max.x,
            item_rect.Max.y
        };
        const SubmenuRect outer_rect{
            r_outer_im.Min.x,
            r_outer_im.Min.y,
            r_outer_im.Max.x,
            r_outer_im.Max.y
        };

        if (existing_child != nullptr) {
            const ImVec2 sz = ImGui::CalcWindowNextAutoFitSize(existing_child);
            const SubmenuPos aligned = compute_aligned_submenu_pos(
                parent_win_rect, parent_item_rect, sz.x, sz.y, outer_rect,
                style.WindowPadding.y, style.WindowBorderSize);
            // Center pivot (0.5, 0.5) bypasses ImGui's ChildMenu FindBestWindowPosForPopup override
            // while anchoring the exact final auto-fitted size at (aligned.x, aligned.y).
            ImGui::SetNextWindowPos(ImVec2(aligned.x + sz.x * 0.5f, aligned.y + sz.y * 0.5f),
                                    ImGuiCond_Always, ImVec2(0.5f, 0.5f));
        } else {
            // Hidden frame-1 measurement pass
            ImGui::SetNextWindowPos(
                ImVec2(parent_win_rect.max_x - style.WindowBorderSize,
                       parent_item_rect.min_y - style.WindowPadding.y),
                ImGuiCond_Always);
        }

        ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, style.PopupRounding);
        menu_is_open = ImGui::BeginPopupMenuEx(id, label, window_flags);
        ImGui::PopStyleVar();

        if (menu_is_open) {
            if (want_open && want_open_nav_init && !g.NavInitRequest) {
                ImGui::FocusWindow(g.CurrentWindow, ImGuiFocusRequestFlags_UnlessBelowModal);
                ImGui::NavInitWindow(g.CurrentWindow, false);
            }
            g.LastItemData = last_item_in_parent;
            if (g.HoveredWindow == window) {
                g.LastItemData.StatusFlags |= ImGuiItemStatusFlags_HoveredWindow;
            }
        }
    } else {
        g.NextWindowData.ClearFlags();
    }

    return menu_is_open;
}

} // namespace

SubmenuPos compute_aligned_submenu_pos(SubmenuRect parent_win,
                                       SubmenuRect parent_item,
                                       float submenu_w,
                                       float submenu_h,
                                       SubmenuRect outer_bounds,
                                       float window_pad_y,
                                       float border_size) noexcept {
    SubmenuPos out{};
    const float w = std::max(1.0f, submenu_w);
    const float h = std::max(1.0f, submenu_h);

    // Horizontal: open right flush to parent by default; flip left if no horizontal space on right
    const float right_x = parent_win.max_x - border_size;
    const float left_x  = parent_win.min_x - w + border_size;
    const bool fits_right = (right_x + w <= outer_bounds.max_x);
    const bool fits_left  = (left_x >= outer_bounds.min_x);

    if (fits_right) {
        out.x = right_x;
        out.opened_left = false;
    } else if (fits_left) {
        out.x = left_x;
        out.opened_left = true;
    } else {
        const float space_right = outer_bounds.max_x - parent_win.max_x;
        const float space_left  = parent_win.min_x - outer_bounds.min_x;
        if (space_right >= space_left) {
            out.x = right_x;
            out.opened_left = false;
        } else {
            out.x = left_x;
            out.opened_left = true;
        }
    }
    out.x = std::clamp(out.x, outer_bounds.min_x, std::max(outer_bounds.min_x, outer_bounds.max_x - w));

    // Vertical: align first entry with parent entry by default; if no vertical space below,
    // open upwards aligning last entry with parent entry
    const float down_y = parent_item.min_y - window_pad_y;
    const float up_y   = parent_item.max_y + window_pad_y - h;
    const bool fits_down = (down_y + h <= outer_bounds.max_y);
    const bool fits_up   = (up_y >= outer_bounds.min_y);

    if (fits_down) {
        out.y = down_y;
        out.opened_up = false;
    } else if (fits_up) {
        out.y = up_y;
        out.opened_up = true;
    } else {
        out.y = std::clamp(down_y, outer_bounds.min_y, std::max(outer_bounds.min_y, outer_bounds.max_y - h));
        out.opened_up = (out.y < down_y);
    }

    out.x = std::floor(out.x);
    out.y = std::floor(out.y);
    return out;
}

AppWindow::~AppWindow() {
    shutdown();
}

void SDLCALL AppWindow::on_add_files_dialog(void* userdata, const char* const* filelist, int /*filter*/) {
    auto* self = static_cast<AppWindow*>(userdata);
    if (!self || !filelist) return;
    std::lock_guard<std::mutex> lock(self->pending_dialog_mutex_);
    for (size_t i = 0; filelist[i] != nullptr; ++i) {
        if (filelist[i][0] != '\0') {
            self->pending_add_files_.emplace_back(filelist[i]);
        }
    }
}

void SDLCALL AppWindow::on_add_folder_dialog(void* userdata, const char* const* filelist, int /*filter*/) {
    auto* self = static_cast<AppWindow*>(userdata);
    if (!self || !filelist) return;
    std::lock_guard<std::mutex> lock(self->pending_dialog_mutex_);
    for (size_t i = 0; filelist[i] != nullptr; ++i) {
        if (filelist[i][0] != '\0') {
            self->pending_add_dirs_.emplace_back(filelist[i]);
        }
    }
}

void SDLCALL AppWindow::on_change_path_dialog(void* userdata, const char* const* filelist, int /*filter*/) {
    auto* self = static_cast<AppWindow*>(userdata);
    if (!self || !filelist || !filelist[0] || filelist[0][0] == '\0') return;
    std::lock_guard<std::mutex> lock(self->pending_dialog_mutex_);
    self->pending_change_path_file_ = filelist[0];
}

void AppWindow::open_add_files_dialog() {
    static const SDL_DialogFileFilter kFilters[] = {
        {"Audio Files", "flac;mp3;ogg;opus;wav;m4a;aac;wv;aiff;aif;mp4;oga"},
        {"All Files",   "*"}
    };
    const char* default_loc = !state_.browser_current_dir.empty()
                                  ? state_.browser_current_dir.c_str()
                                  : nullptr;
    SDL_ShowOpenFileDialog(on_add_files_dialog, this, window_, kFilters, 2, default_loc, true);
}

void AppWindow::open_add_folder_dialog() {
    const char* default_loc = !state_.browser_current_dir.empty()
                                  ? state_.browser_current_dir.c_str()
                                  : nullptr;
    SDL_ShowOpenFolderDialog(on_add_folder_dialog, this, window_, default_loc, true);
}

void AppWindow::open_change_path_browse_dialog() {
    static const SDL_DialogFileFilter kFilters[] = {
        {"Audio Files", "flac;mp3;ogg;opus;wav;m4a;aac;wv;aiff;aif;mp4;oga"},
        {"All Files",   "*"}
    };
    std::string init_dir = state_.browser_current_dir;
    if (state_.change_path_modal.new_path[0] != '\0') {
        std::error_code ec;
        std::filesystem::path p(state_.change_path_modal.new_path);
        if (p.has_parent_path() && std::filesystem::is_directory(p.parent_path(), ec)) {
            init_dir = p.parent_path().string();
        }
    }
    const char* default_loc = !init_dir.empty() ? init_dir.c_str() : nullptr;
    SDL_ShowOpenFileDialog(on_change_path_dialog, this, window_, kFilters, 2, default_loc, false);
}

void AppWindow::drain_pending_dialogs() {
    std::vector<std::string> files;
    std::vector<std::string> dirs;
    std::string change_file;
    {
        std::lock_guard<std::mutex> lock(pending_dialog_mutex_);
        if (!pending_add_files_.empty()) {
            files.swap(pending_add_files_);
        }
        if (!pending_add_dirs_.empty()) {
            dirs.swap(pending_add_dirs_);
        }
        if (!pending_change_path_file_.empty()) {
            change_file.swap(pending_change_path_file_);
        }
    }

    if (!files.empty()) {
        state_.add_files_to_queue(files);
    }
    for (const auto& d : dirs) {
        state_.add_directory_to_queue(d);
    }
    if (!change_file.empty()) {
        std::snprintf(state_.change_path_modal.new_path, sizeof(state_.change_path_modal.new_path),
                      "%s", change_file.c_str());
        state_.change_path_modal.error_msg.clear();
    }
}

void AppWindow::explore_item_folder(const std::string& filepath) {
    if (filepath.empty()) return;
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::path p(filepath);
    std::string abs_path = fs::weakly_canonical(p, ec).string();
    if (ec || abs_path.empty()) abs_path = filepath;

    // 1. Prefer Freedesktop FileManager1 D-Bus ShowItems (selects/highlights exact file)
    if (xcm_mpris_show_item_in_file_manager(mpris_, abs_path.c_str())) {
        return;
    }

    // 2. Fallback: open parent directory via SDL_OpenURL(file://...)
    fs::path dir_path = fs::path(abs_path);
    if (!fs::is_directory(dir_path, ec) && dir_path.has_parent_path()) {
        dir_path = dir_path.parent_path();
    }
    std::string uri = build_percent_encoded_file_uri(dir_path.string());
    SDL_OpenURL(uri.c_str());
}

SDL_HitTestResult SDLCALL AppWindow::hit_test_callback(SDL_Window* win, const SDL_Point* area, void* data) {
    int w = 0, h = 0;
    SDL_GetWindowSize(win, &w, &h);

    const AppWindow* self = static_cast<const AppWindow*>(data);
    const float s = self ? std::clamp(self->state_.ui_scale, 1.0f, 2.5f) : 1.0f;

    const SDL_WindowFlags flags = SDL_GetWindowFlags(win);
    const bool is_maximized = (flags & SDL_WINDOW_MAXIMIZED) != 0;

    if (!is_maximized) {
        constexpr int kBorder = 5;
        const bool left   = area->x < kBorder;
        const bool right  = area->x >= (w - kBorder);
        const bool top    = area->y < kBorder;
        const bool bottom = area->y >= (h - kBorder);

        if (top && left)     return SDL_HITTEST_RESIZE_TOPLEFT;
        if (top && right)    return SDL_HITTEST_RESIZE_TOPRIGHT;
        if (bottom && left)  return SDL_HITTEST_RESIZE_BOTTOMLEFT;
        if (bottom && right) return SDL_HITTEST_RESIZE_BOTTOMRIGHT;
        if (top)             return SDL_HITTEST_RESIZE_TOP;
        if (bottom)          return SDL_HITTEST_RESIZE_BOTTOM;
        if (left)            return SDL_HITTEST_RESIZE_LEFT;
        if (right)           return SDL_HITTEST_RESIZE_RIGHT;
    }

    // Top title bar: allow dragging in the center region between menu items and window controls
    const int tb_h = static_cast<int>(std::round(26.0f * s));
    if (area->y >= 0 && area->y < tb_h) {
        if (area->x > static_cast<int>(290.0f * s) && area->x < (w - static_cast<int>(110.0f * s))) {
            return SDL_HITTEST_DRAGGABLE;
        }
    }

    return SDL_HITTEST_NORMAL;
}

float AppWindow::compute_effective_ui_scale(float vp_w, float vp_h) const {
    switch (state_.ui_scale_mode) {
        case 1: return 1.00f;
        case 2: return 1.25f;
        case 3: return 1.50f;
        case 4: return 1.75f;
        case 5: return 2.00f;
        case 0:
        default: {
            float dpi_scale = window_ ? SDL_GetWindowDisplayScale(window_) : 1.0f;
            if (dpi_scale <= 0.1f) dpi_scale = 1.0f;
            // Also adapt when window is maximized or resized onto a high-res (1440p/4K) viewport
            float res_scale = 1.0f;
            if (vp_h >= 1150.0f || vp_w >= 2000.0f) {
                res_scale = std::min(vp_w / 1480.0f, vp_h / 900.0f);
                res_scale = std::round(res_scale * 20.0f) / 20.0f; // 5% steps
            }
            return std::clamp(std::max(dpi_scale, res_scale), 1.0f, 2.25f);
        }
    }
}

bool AppWindow::init(const char* title, int width, int height,
                     xcm_eq10_t* eq_ptr, AudioEngine* audio_ptr,
                     DatabaseManager* db_ptr, xcm_mpris_service_t* mpris_ptr) {
    mpris_ = mpris_ptr;
    state_.init_defaults(eq_ptr, audio_ptr, db_ptr);
    state_.mpris_service = mpris_ptr;

    SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "wayland,x11");
    SDL_SetHint(SDL_HINT_QUIT_ON_LAST_WINDOW_CLOSE, "0");

    if (!SDL_Init(SDL_INIT_VIDEO)) {
        std::fprintf(stderr, "[AppWindow] SDL_Init failed: %s\n", SDL_GetError());
        return false;
    }

    SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS, 0);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
    SDL_GL_SetAttribute(SDL_GL_RED_SIZE, 8);
    SDL_GL_SetAttribute(SDL_GL_GREEN_SIZE, 8);
    SDL_GL_SetAttribute(SDL_GL_BLUE_SIZE, 8);
    SDL_GL_SetAttribute(SDL_GL_ALPHA_SIZE, 8);
    SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 24);
    SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 8);

    SDL_WindowFlags win_flags = SDL_WINDOW_OPENGL |
                                SDL_WINDOW_RESIZABLE |
                                SDL_WINDOW_HIGH_PIXEL_DENSITY |
                                SDL_WINDOW_BORDERLESS;

    // Request translucent framebuffer for Windows 7 Aero Glass; fall back gracefully if unsupported
    window_ = SDL_CreateWindow(title, width, height, win_flags | SDL_WINDOW_TRANSPARENT);
    if (window_) {
        window_transparent_ = true;
    } else {
        window_transparent_ = false;
        window_ = SDL_CreateWindow(title, width, height, win_flags);
    }
    if (!window_) {
        std::fprintf(stderr, "[AppWindow] SDL_CreateWindow failed: %s\n", SDL_GetError());
        return false;
    }

    SDL_SetWindowMinimumSize(window_, 980, 600);
    SDL_SetWindowHitTest(window_, &AppWindow::hit_test_callback, this);

    gl_context_ = SDL_GL_CreateContext(window_);
    if (!gl_context_) {
        std::fprintf(stderr, "[AppWindow] SDL_GL_CreateContext failed: %s\n", SDL_GetError());
        return false;
    }

    SDL_GL_MakeCurrent(window_, gl_context_);
    SDL_GL_SetSwapInterval(1);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr; // Keep deterministic fixed layout matching prototype

    configure_multilingual_fonts(13.0f);
    apply_imgui_theme(state_.theme_id, 1.0f, state_.aero_tint_preset, state_.aero_glass_opacity);

    ImGui_ImplSDL3_InitForOpenGL(window_, gl_context_);
    ImGui_ImplOpenGL3_Init("#version 330 core");

    wayland_blur_.init(window_);
    aero_glass_.init();

    last_ticks_ = SDL_GetTicksNS();
    running_ = true;
    return true;
}

void AppWindow::update_cover_art_texture() {
    if (!gl_context_ || !state_.cover_art_dirty) {
        return;
    }
    state_.cover_art_dirty = false;

    if (state_.cover_art_rgba.empty() || state_.cover_art_width <= 0 || state_.cover_art_height <= 0) {
        if (cover_art_gl_tex_ != 0) {
            GLuint tex = cover_art_gl_tex_;
            glDeleteTextures(1, &tex);
            cover_art_gl_tex_ = 0;
        }
        return;
    }

    if (cover_art_gl_tex_ == 0) {
        GLuint tex = 0;
        glGenTextures(1, &tex);
        cover_art_gl_tex_ = tex;
    }

    glBindTexture(GL_TEXTURE_2D, cover_art_gl_tex_);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA,
                 state_.cover_art_width, state_.cover_art_height,
                 0, GL_RGBA, GL_UNSIGNED_BYTE, state_.cover_art_rgba.data());
    glBindTexture(GL_TEXTURE_2D, 0);
}

void AppWindow::update_editor_art_texture() {
    auto& ed = state_.metadata_editor;
    if (!gl_context_ || !ed.art_dirty) {
        return;
    }
    ed.art_dirty = false;

    if (ed.art_rgba.empty() || ed.art_width <= 0 || ed.art_height <= 0) {
        if (editor_art_gl_tex_ != 0) {
            GLuint tex = editor_art_gl_tex_;
            glDeleteTextures(1, &tex);
            editor_art_gl_tex_ = 0;
        }
        return;
    }

    if (editor_art_gl_tex_ == 0) {
        GLuint tex = 0;
        glGenTextures(1, &tex);
        editor_art_gl_tex_ = tex;
    }

    glBindTexture(GL_TEXTURE_2D, editor_art_gl_tex_);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA,
                 ed.art_width, ed.art_height,
                 0, GL_RGBA, GL_UNSIGNED_BYTE, ed.art_rgba.data());
    glBindTexture(GL_TEXTURE_2D, 0);
}

void AppWindow::update_spectrogram_texture() {
    if (!gl_context_) return;
    if (state_.workspace_tab != WorkspaceTab::Visualizations ||
        state_.full_vis_mode != FullVisMode::Spectrogram) {
        return;
    }
    if (!state_.spectrogram_dirty && spectrogram_last_theme_ == state_.theme_id && spectrogram_gl_tex_ != 0) {
        return;
    }
    if (state_.spectrogram_history.size() != static_cast<size_t>(UiState::kSpectrogramCols * 64)) {
        return;
    }

    state_.spectrogram_dirty = false;
    spectrogram_last_theme_  = state_.theme_id;

    constexpr int kW = UiState::kSpectrogramCols;
    constexpr int kH = 64;
    static std::vector<uint32_t> rgba_buf(static_cast<size_t>(kW * kH), 0u);

    for (int x = 0; x < kW; ++x) {
        const int hist_col = (state_.spectrogram_write_col + x) % kW;
        const float* col_ptr = &state_.spectrogram_history[static_cast<size_t>(hist_col) * kH];
        for (int y = 0; y < kH; ++y) {
            const int band = (kH - 1) - y; // Row 0 = highest frequency (top), row 63 = lowest (bottom)
            rgba_buf[static_cast<size_t>(y * kW + x)] =
                spectrogram_heatmap_color(col_ptr[band], state_.theme_id);
        }
    }

    if (spectrogram_gl_tex_ == 0) {
        GLuint tex = 0;
        glGenTextures(1, &tex);
        spectrogram_gl_tex_ = tex;
        glBindTexture(GL_TEXTURE_2D, spectrogram_gl_tex_);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, kW, kH, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba_buf.data());
    } else {
        glBindTexture(GL_TEXTURE_2D, spectrogram_gl_tex_);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, kW, kH, GL_RGBA, GL_UNSIGNED_BYTE, rgba_buf.data());
    }
    glBindTexture(GL_TEXTURE_2D, 0);
}

void AppWindow::request_window_close_or_tray() {
    if (state_.close_to_tray) {
        window_hidden_to_tray_ = true;
        if (window_) {
            SDL_HideWindow(window_);
        }
        state_.save_session_to_db();
    } else {
        running_ = false;
    }
}

void AppWindow::restore_from_tray() {
    window_hidden_to_tray_ = false;
    if (window_) {
        SDL_ShowWindow(window_);
        SDL_RaiseWindow(window_);
    }
}

void AppWindow::process_mpris_and_tray() {
    if (!mpris_) return;

    xcm_mpris_poll(mpris_);

    xcm_mpris_command_t cmd{};
    while (xcm_mpris_pop_command(mpris_, &cmd)) {
        switch (cmd.type) {
            case XCM_MPRIS_CMD_PLAY:
                state_.transport_play();
                break;
            case XCM_MPRIS_CMD_PAUSE:
                if (state_.playback_status == PlaybackStatus::Playing) {
                    state_.transport_pause_toggle();
                }
                break;
            case XCM_MPRIS_CMD_PLAY_PAUSE:
                state_.transport_play_pause_toggle();
                break;
            case XCM_MPRIS_CMD_STOP:
                state_.transport_stop();
                break;
            case XCM_MPRIS_CMD_NEXT:
                state_.transport_next();
                break;
            case XCM_MPRIS_CMD_PREV:
                state_.transport_prev();
                break;
            case XCM_MPRIS_CMD_SEEK_REL_US:
                state_.transport_seek(state_.elapsed_sec + static_cast<double>(cmd.arg_i64) / 1e6);
                break;
            case XCM_MPRIS_CMD_SET_POS_US:
                state_.transport_seek(static_cast<double>(cmd.arg_i64) / 1e6);
                break;
            case XCM_MPRIS_CMD_SET_VOLUME:
                state_.volume_pct = std::clamp(static_cast<float>(cmd.arg_f64 * 100.0), 0.0f, 100.0f);
                break;
            case XCM_MPRIS_CMD_VOLUME_DELTA:
                state_.volume_pct = std::clamp(state_.volume_pct + static_cast<float>(cmd.arg_f64 * 100.0), 0.0f, 100.0f);
                break;
            case XCM_MPRIS_CMD_SET_LOOP_STATUS:
                state_.repeat_mode = static_cast<RepeatMode>(std::clamp(cmd.arg_i32, 0, 2));
                break;
            case XCM_MPRIS_CMD_SET_SHUFFLE:
                state_.shuffle_enabled = (cmd.arg_i32 != 0);
                state_.reset_shuffle_history();
                break;
            case XCM_MPRIS_CMD_TOGGLE_AUTODJ:
                state_.toggle_autodj_enabled();
                break;
            case XCM_MPRIS_CMD_RAISE_WINDOW:
            case XCM_MPRIS_CMD_TOGGLE_WINDOW:
                restore_from_tray();
                break;
            case XCM_MPRIS_CMD_OPEN_URI:
                if (cmd.str_arg[0] != '\0') {
                    state_.play_external_file(cmd.str_arg);
                }
                break;
            case XCM_MPRIS_CMD_QUIT:
                running_ = false;
                break;
            case XCM_MPRIS_CMD_NONE:
            default:
                break;
        }
    }

    xcm_mpris_state_t mstate{};
    mstate.playback_status = static_cast<int>(state_.playback_status);
    mstate.loop_status     = static_cast<int>(state_.repeat_mode);
    mstate.shuffle         = state_.shuffle_enabled;
    mstate.autodj_enabled  = state_.autodj_enabled;
    mstate.window_visible  = !window_hidden_to_tray_;
    mstate.volume          = std::clamp(static_cast<double>(state_.volume_pct) / 100.0, 0.0, 1.0);
    mstate.position_us     = static_cast<int64_t>(state_.elapsed_sec * 1e6);

    if (const UiTrack* cur = state_.current_track()) {
        mstate.length_us = static_cast<int64_t>(cur->duration_sec * 1e6);
        mstate.track_id  = cur->track_id;
        mstate.track_num = cur->track_num;
        mstate.disc_num  = cur->disc_num;
        mstate.bpm_int   = static_cast<int>(std::round(cur->bpm));
        std::snprintf(mstate.title,    sizeof(mstate.title),    "%s", cur->title.c_str());
        std::snprintf(mstate.artist,   sizeof(mstate.artist),   "%s", cur->artist.c_str());
        std::snprintf(mstate.album,    sizeof(mstate.album),    "%s", cur->album.c_str());
        std::snprintf(mstate.genre,    sizeof(mstate.genre),    "%s", cur->genre.c_str());
        std::snprintf(mstate.filepath, sizeof(mstate.filepath), "%s", cur->filepath.c_str());
        std::snprintf(mstate.art_url,  sizeof(mstate.art_url),  "%s", state_.cover_art_uri.c_str());
    }

    xcm_mpris_update_state(mpris_, &mstate);
}

int AppWindow::run_loop() {
    while (running_) {
        SDL_Event event{};
        while (SDL_PollEvent(&event)) {
            if (!window_hidden_to_tray_) {
                ImGui_ImplSDL3_ProcessEvent(&event);
            }
            if (event.type == SDL_EVENT_QUIT) {
                running_ = false;
            } else if (event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED &&
                       event.window.windowID == SDL_GetWindowID(window_)) {
                request_window_close_or_tray();
            }
        }

        uint64_t now_ns = SDL_GetTicksNS();
        double dt_sec = static_cast<double>(now_ns - last_ticks_) / 1e9;
        last_ticks_ = now_ns;
        if (dt_sec <= 0.0 || dt_sec > 0.25) {
            dt_sec = 1.0 / 60.0;
        }

        drain_pending_dialogs();
        state_.tick(dt_sec);
        process_mpris_and_tray();

        if (!window_hidden_to_tray_) {
            update_cover_art_texture();
            update_editor_art_texture();
            update_spectrogram_texture();
            render_frame(dt_sec);
        } else {
            SDL_Delay(16);
        }
    }
    return 0;
}

void AppWindow::handle_keyboard_shortcuts() {
    const ImGuiIO& io = ImGui::GetIO();

    // Global shortcuts (active regardless of text input focus)
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_Q, false)) {
        running_ = false;
        return;
    }
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_O, false)) {
        state_.workspace_tab = WorkspaceTab::BrowserFileInfo;
    }
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_L, false)) {
        state_.show_manage_library_modal = true;
    }
    if (ImGui::IsKeyPressed(ImGuiKey_F1, false)) {
        state_.workspace_tab = WorkspaceTab::MediaLibrary;
    }
    if (ImGui::IsKeyPressed(ImGuiKey_F2, false)) {
        state_.workspace_tab = WorkspaceTab::AutoDJ;
    }
    if (ImGui::IsKeyPressed(ImGuiKey_F3, false)) {
        state_.workspace_tab = WorkspaceTab::Visualizations;
    }
    if (ImGui::IsKeyPressed(ImGuiKey_F4, false)) {
        state_.workspace_tab = WorkspaceTab::BrowserFileInfo;
    }
    if (ImGui::IsKeyPressed(ImGuiKey_F5, false)) {
        state_.trigger_library_rescan();
    }

    // Do not intercept single-key transport or list shortcuts while typing in an InputText field
    if (io.WantTextInput) {
        return;
    }

    // Focused Active Queue / Local Media list shortcuts (when no modal/popup is open)
    if (!ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId)) {
        if (queue_pane_focused_) {
            if (ImGui::IsKeyPressed(ImGuiKey_Delete, false)) {
                state_.queue_remove_selected();
            }
            if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_A, false)) {
                state_.queue_select_all();
            }
            if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_I, false)) {
                state_.queue_invert_selection();
            }
        } else if (library_table_focused_) {
            if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_A, false)) {
                state_.library_select_all();
            }
        }
    }

    if (ImGui::IsKeyPressed(ImGuiKey_Space, false)) {
        state_.transport_play_pause_toggle();
    }
    if (!io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_S, false)) {
        state_.transport_stop();
    }
    if ((!io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_P, false)) ||
        (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_LeftArrow, false))) {
        state_.transport_prev();
    }
    if ((!io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_N, false)) ||
        (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_RightArrow, false))) {
        state_.transport_next();
    }
    if (!io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_LeftArrow, true)) {
        state_.transport_seek(state_.elapsed_sec - 5.0);
    }
    if (!io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_RightArrow, true)) {
        state_.transport_seek(state_.elapsed_sec + 5.0);
    }
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_UpArrow, true)) {
        state_.volume_pct = std::clamp(state_.volume_pct + 5.0f, 0.0f, 100.0f);
    }
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_DownArrow, true)) {
        state_.volume_pct = std::clamp(state_.volume_pct - 5.0f, 0.0f, 100.0f);
    }
    if (!io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_M, false)) {
        state_.shuffle_enabled = !state_.shuffle_enabled;
        state_.reset_shuffle_history();
    }
    if (!io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_R, false)) {
        state_.repeat_mode = static_cast<RepeatMode>((static_cast<int>(state_.repeat_mode) + 1) % 3);
    }
    if (!io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_E, false)) {
        state_.workspace_tab = WorkspaceTab::BrowserFileInfo;
    }
    if (!io.KeyCtrl && !io.KeyShift && ImGui::IsKeyPressed(ImGuiKey_Tab, false)) {
        state_.playlist_collapsed = !state_.playlist_collapsed;
    }
    if (!io.KeyCtrl && io.KeyShift && ImGui::IsKeyPressed(ImGuiKey_Slash, false)) {
        state_.show_shortcuts_modal = true;
    }
}

void AppWindow::render_frame(double /*dt_sec*/) {
    int win_w = 1360, win_h = 820;
    if (window_) {
        SDL_GetWindowSize(window_, &win_w, &win_h);
    }
    state_.ui_scale = compute_effective_ui_scale(static_cast<float>(win_w), static_cast<float>(win_h));

    const bool is_aero = (state_.theme_id == ThemeId::Windows7Aero);
    apply_imgui_theme(state_.theme_id, state_.ui_scale, state_.aero_tint_preset, state_.aero_glass_opacity);
    ThemePalette pal = get_theme_palette(state_.theme_id, state_.aero_tint_preset, state_.aero_glass_opacity);

    // Toggle Wayland compositor backdrop blur (ext_background_effect_v1 / org_kde_kwin_blur)
    // and opaque region seamlessly whenever switching to/from Windows 7 Aero Glass
    wayland_blur_.update(is_aero, win_w, win_h);

    ImGui_ImplOpenGL3_NewFrame();
    ImGui_ImplSDL3_NewFrame();
    ImGui::NewFrame();

    handle_keyboard_shortcuts();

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
        const float total_w = vp->Size.x;
        const float total_h = vp->Size.y;
        const float s       = state_.ui_scale;
        const float tb_h    = std::round(26.0f * s);
        const float deck_h  = std::round(155.0f * s);

        // 1. WINDOW TITLE & MENU BAR
        render_title_bar(total_w, pal);

        // 2. TOP DECK: MAIN PLAYER & MONITORING SHELL
        render_top_deck(total_w, pal);

        // 3. MAIN WORKSPACE: LEFT WORKSPACE + RIGHT DOCKED PLAYLIST EDITOR
        const float workspace_h = std::max(100.0f, total_h - tb_h - deck_h);
        render_workspace(total_w, workspace_h, pal);

        render_modals(pal);

        // Outer window frame border: Aero double-bevel glass rim vs 2px solid pro-audio frame
        ImDrawList* fg = ImGui::GetForegroundDrawList();
        if (is_aero) {
            draw_aero_glass_bevel(fg, vp->Pos, ImVec2(vp->Pos.x + total_w, vp->Pos.y + total_h),
                                  std::round(4.0f * s), false, false);
        } else {
            fg->AddRect(vp->Pos, ImVec2(vp->Pos.x + total_w, vp->Pos.y + total_h), pal.border_strong, 0.0f, 0, 2.0f);
        }
    }
    ImGui::End();

    ImGui::PopStyleVar(2);

    ImGui::Render();
    int fb_w = 0, fb_h = 0;
    SDL_GetWindowSizeInPixels(window_, &fb_w, &fb_h);
    glViewport(0, 0, fb_w, fb_h);

    if (is_aero) {
        // Translucent Wayland/OpenGL premultiplied-alpha composite + in-app Kawase frosted glass sheen
        if (aero_glass_.is_ready()) {
            glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
            glClear(GL_COLOR_BUFFER_BIT);
            aero_glass_.render_backdrop(
                fb_w, fb_h,
                state_.aero_tint_preset,
                state_.aero_glass_opacity,
                wayland_blur_.has_compositor_blur(),
                cover_art_gl_tex_,
                static_cast<float>(state_.anim_time_sec));
        } else {
            const AeroTintColor tint = get_aero_tint_preset(state_.aero_tint_preset);
            const float a = std::clamp(state_.aero_glass_opacity * 0.65f, 0.18f, 0.85f);
            glClearColor(tint.r * a, tint.g * a, tint.b * a, a);
            glClear(GL_COLOR_BUFFER_BIT);
        }
    } else {
        // Solid opaque framebuffer clear for non-Aero themes (zero desktop bleed-through)
        ImVec4 clear_col = ImGui::ColorConvertU32ToFloat4(pal.bg_main);
        glClearColor(clear_col.x, clear_col.y, clear_col.z, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
    }

    ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
    SDL_GL_SwapWindow(window_);
}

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
    const bool is_aero = (state_.theme_id == ThemeId::Windows7Aero);
    if (is_aero) {
        draw_aero_glass_bevel(dl, p_min, p_max, 0.0f, true, true);
    }

    ImGui::SetCursorPos(ImVec2(8.0f * s, 3.0f * s));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(6.0f * s, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(6.0f * s, 2.0f * s));

    // App Icon badge + Menus: [Icon] File | Play | Options | View | Help
    ImGui::PushStyleColor(ImGuiCol_Button, pal.accent_primary);
    ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(10, 12, 16, 255));
    ImGui::SmallButton("xc");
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

    ImVec2 btn_min[5];
    ImVec2 btn_max[5];
    for (int m = 0; m < 5; ++m) {
        ImGui::SameLine();
        const bool is_open = (open_menu_idx == m);
        if (is_open) {
            ImGui::PushStyleColor(ImGuiCol_Button, pal.bg_active_tab);
        }
        if (ImGui::Button(kMenuLabels[m])) {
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
            ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.text_secondary), "|");
        }
    }

    // Menu Popups — positioned directly below the top bar so they never obscure the buttons
    const float popup_y = p_min.y + tb_h;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.0f * s, 6.0f * s));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8.0f * s, 5.0f * s));

    ImGui::SetNextWindowPos(ImVec2(btn_min[0].x, popup_y), ImGuiCond_Always);
    if (ImGui::BeginPopup("Menu_File")) {
        if (ImGui::MenuItem("Open Audio File... (Eject)", "E / Ctrl+O")) {
            state_.workspace_tab = WorkspaceTab::BrowserFileInfo;
        }
        if (ImGui::MenuItem("Manage Library Folders...", "Ctrl+L")) {
            state_.show_manage_library_modal = true;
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

    ImGui::SetNextWindowPos(ImVec2(btn_min[1].x, popup_y), ImGuiCond_Always);
    if (ImGui::BeginPopup("Menu_Play")) {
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
        if (ImGui::MenuItem("Next Track", "N / Ctrl+Right")) {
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

    ImGui::SetNextWindowPos(ImVec2(btn_min[2].x, popup_y), ImGuiCond_Always);
    if (ImGui::BeginPopup("Menu_Options")) {
        if (ImGui::MenuItem("Equalizer Panel")) state_.top_deck_tab = TopDeckRightTab::Equalizer;
        if (ImGui::MenuItem("Audio Options Panel")) state_.top_deck_tab = TopDeckRightTab::Options;
        if (ImGui::MenuItem("Color Themes Panel")) state_.top_deck_tab = TopDeckRightTab::ColorThemes;
        ImGui::Separator();
        ImGui::MenuItem("Close [X] to System Tray", nullptr, &state_.close_to_tray);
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

    ImGui::SetNextWindowPos(ImVec2(btn_min[3].x, popup_y), ImGuiCond_Always);
    if (ImGui::BeginPopup("Menu_View")) {
        if (ImGui::MenuItem("Media Library", "F1", state_.workspace_tab == WorkspaceTab::MediaLibrary))
            state_.workspace_tab = WorkspaceTab::MediaLibrary;
        if (ImGui::MenuItem("AutoDJ Mixing Deck", "F2", state_.workspace_tab == WorkspaceTab::AutoDJ))
            state_.workspace_tab = WorkspaceTab::AutoDJ;
        if (ImGui::MenuItem("Visualizations", "F3", state_.workspace_tab == WorkspaceTab::Visualizations))
            state_.workspace_tab = WorkspaceTab::Visualizations;
        if (ImGui::MenuItem("Browser / File Info", "F4", state_.workspace_tab == WorkspaceTab::BrowserFileInfo))
            state_.workspace_tab = WorkspaceTab::BrowserFileInfo;
        ImGui::Separator();
        if (begin_aligned_submenu("UI Scale")) {
            static const char* kScaleLabels[6] = {
                "Auto (DPI / Resolution)",
                "100% (1.00x)",
                "125% (1.25x)",
                "150% (1.50x)",
                "175% (1.75x)",
                "200% (2.00x)"
            };
            for (int sm = 0; sm < 6; ++sm) {
                if (ImGui::MenuItem(kScaleLabels[sm], nullptr, state_.ui_scale_mode == sm)) {
                    state_.ui_scale_mode = sm;
                }
            }
            ImGui::EndMenu();
        }
        ImGui::MenuItem("Collapse Playlist Queue", "Tab", &state_.playlist_collapsed);
        ImGui::EndPopup();
    }

    ImGui::SetNextWindowPos(ImVec2(btn_min[4].x, popup_y), ImGuiCond_Always);
    if (ImGui::BeginPopup("Menu_Help")) {
        if (ImGui::MenuItem("Keyboard Shortcuts...", "?")) {
            state_.show_shortcuts_modal = true;
        }
        if (ImGui::MenuItem("Search Query Reference...")) {
            state_.show_search_help_modal = true;
        }
        ImGui::Separator();
        if (ImGui::MenuItem("About xcMusic...")) {
            state_.show_about_modal = true;
        }
        ImGui::EndPopup();
    }
    ImGui::PopStyleVar(2);

    // Centered Title: xcMusic (with soft Aero text-halo legibility when Aero Glass is active)
    const char* title_str = state_.autodj_enabled ? "xcMusic [AutoDJ Active]" : "xcMusic";
    ImVec2 title_sz = ImGui::CalcTextSize(title_str);
    draw_aero_halo_text(dl,
                        ImVec2(p_min.x + (width - title_sz.x) * 0.5f, p_min.y + (tb_h - title_sz.y) * 0.5f),
                        pal.text_primary, title_str, is_aero);

    // Right Window Controls: [_] [□] [X]
    ImGui::SetCursorPos(ImVec2(width - 96.0f * s, 3.0f * s));
    if (ImGui::Button("[_]", ImVec2(26.0f * s, 20.0f * s))) {
        SDL_MinimizeWindow(window_);
    }
    ImGui::SameLine();
    if (ImGui::Button("[#]", ImVec2(26.0f * s, 20.0f * s))) {
        SDL_WindowFlags wf = SDL_GetWindowFlags(window_);
        if (wf & SDL_WINDOW_MAXIMIZED) {
            SDL_RestoreWindow(window_);
        } else {
            SDL_MaximizeWindow(window_);
        }
    }
    ImGui::SameLine();
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, IM_COL32(210, 50, 50, 255));
    if (ImGui::Button("[X]", ImVec2(26.0f * s, 20.0f * s))) {
        request_window_close_or_tray();
    }
    ImGui::PopStyleColor();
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

// =============================================================================
// 2. TOP DECK: MAIN PLAYER & MONITORING SHELL (155px base height, scaled by ui_scale)
//    Grid: 280px | 1fr | 220px | 400px (+100px wider Now Playing per v0.2.1 spec)
// =============================================================================
void AppWindow::render_top_deck(float width, const ThemePalette& pal) {
    const float s           = state_.ui_scale;
    const float kDeckHeight = std::round(155.0f * s);
    const float kCol2A      = std::round(280.0f * s);
    const float kCol2C      = std::round(220.0f * s);
    const float kCol2D      = std::round(400.0f * s);
    const float kCol2B      = std::max(std::round(160.0f * s), width - kCol2A - kCol2C - kCol2D);

    ImGui::BeginChild("##TopDeck", ImVec2(width, kDeckHeight), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 deck_min = ImGui::GetWindowPos();
    ImVec2 deck_max(deck_min.x + width, deck_min.y + kDeckHeight);
    if (state_.theme_id == ThemeId::Windows7Aero) {
        draw_aero_glass_bevel(dl, deck_min, deck_max, 0.0f, false, true);
    }

    // 2A. Transport, Volume & Seek (280px base)
    ImGui::SetCursorPos(ImVec2(0.0f, 0.0f));
    render_top_deck_transport(kCol2A, kDeckHeight, pal);

    // 2B. Track Info, Time & Spectrum Analyzer (1fr)
    ImGui::SetCursorPos(ImVec2(kCol2A, 0.0f));
    render_top_deck_center(kCol2B, kDeckHeight, pal);

    // 2C. Multi-Function Tabbed Panel (EQ / Options / Color Themes) (220px base)
    ImGui::SetCursorPos(ImVec2(kCol2A + kCol2B, 0.0f));
    render_top_deck_tabs(kCol2C, kDeckHeight, pal);

    // 2D. Album Art / File Info Display (400px base — +100px wider leftward)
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
}

void AppWindow::render_top_deck_transport(float width, float height, const ThemePalette& pal) {
    const float s = state_.ui_scale;
    ImGui::BeginChild("##TopDeck2A", ImVec2(width, height), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 p0 = ImGui::GetWindowPos();

    // Box 1: Transport Controls ([Prev] [Play/Pause] [Stop] [Next] [Eject])
    ImVec2 b1_min(p0.x + 8.0f * s, p0.y + 8.0f * s);
    ImVec2 b1_max(p0.x + width - 8.0f * s, p0.y + 54.0f * s);
    dl->AddRectFilled(b1_min, b1_max, pal.bg_recessed);
    draw_dashed_rect(dl, b1_min, b1_max, pal.border_dashed);

    dl->AddText(ImVec2(b1_min.x + 68.0f * s, b1_min.y + 3.0f * s), pal.text_secondary, "Transport Controls");
    ImGui::SetCursorPos(ImVec2(13.0f * s, 26.0f * s));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(4.0f * s, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(4.0f * s, 3.0f * s));

    if (ImGui::Button("Prev", ImVec2(45.0f * s, 22.0f * s))) {
        state_.transport_prev();
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Previous Track (P / Ctrl+Left)");

    ImGui::SameLine();
    const bool is_playing = (state_.playback_status == PlaybackStatus::Playing);
    const bool is_paused  = (state_.playback_status == PlaybackStatus::Paused);
    const char* play_pause_btn_label = is_playing ? "Pause##PlayPauseBtn" : "Play##PlayPauseBtn";
    if (is_playing) {
        ImGui::PushStyleColor(ImGuiCol_Button, pal.accent_primary);
    } else if (is_paused) {
        ImGui::PushStyleColor(ImGuiCol_Button, pal.accent_secondary);
    }
    if (ImGui::Button(play_pause_btn_label, ImVec2(58.0f * s, 22.0f * s))) {
        state_.transport_play_pause_toggle();
    }
    if (is_playing || is_paused) {
        ImGui::PopStyleColor();
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Play / Pause Toggle (Space)");

    ImGui::SameLine();
    if (ImGui::Button("Stop", ImVec2(45.0f * s, 22.0f * s))) {
        state_.transport_stop();
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Stop Playback (S)");

    ImGui::SameLine();
    if (ImGui::Button("Next", ImVec2(45.0f * s, 22.0f * s))) {
        state_.transport_next();
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", state_.autodj_enabled
                                    ? "Next Track — Skip to AutoDJ Out-Cue (N / Ctrl+Right)"
                                    : "Next Track (N / Ctrl+Right)");
    }

    ImGui::SameLine();
    if (ImGui::Button("Eject", ImVec2(45.0f * s, 22.0f * s))) {
        state_.workspace_tab = WorkspaceTab::BrowserFileInfo;
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Open File Browser (E / Ctrl+O)");

    // Box 2: Volume Slider (flex: 2) & Pan / Bal (flex: 1)
    ImVec2 b2_vol_min(p0.x + 8.0f * s, p0.y + 60.0f * s);
    ImVec2 b2_vol_max(p0.x + 176.0f * s, p0.y + 96.0f * s);
    ImVec2 b2_pan_min(p0.x + 182.0f * s, p0.y + 60.0f * s);
    ImVec2 b2_pan_max(p0.x + width - 8.0f * s, p0.y + 96.0f * s);

    dl->AddRectFilled(b2_vol_min, b2_vol_max, pal.bg_recessed);
    draw_dashed_rect(dl, b2_vol_min, b2_vol_max, pal.border_dashed);
    dl->AddRectFilled(b2_pan_min, b2_pan_max, pal.bg_recessed);
    draw_dashed_rect(dl, b2_pan_min, b2_pan_max, pal.border_dashed);

    ImGui::SetCursorPos(ImVec2(14.0f * s, 68.0f * s));
    ImGui::SetNextItemWidth(156.0f * s);
    ImGui::SliderFloat("##VolSlider", &state_.volume_pct, 0.0f, 100.0f, "Vol: %.0f%%");

    ImGui::SetCursorPos(ImVec2(187.0f * s, 68.0f * s));
    ImGui::SetNextItemWidth(80.0f * s);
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

    // Deferred Seek Scrubbing: while dragging, audio playback continues normally and only
    // the Digital Clock preview updates; actual seek is committed upon mouse release.
    ImGui::SetCursorPos(ImVec2(14.0f * s, 112.0f * s));
    ImGui::SetNextItemWidth(148.0f * s);
    ImGui::SliderFloat("##SeekBar", &seek_val, 0.0f, std::max(1.0f, dur), "Seek");
    if (ImGui::IsItemActive()) {
        state_.seek_bar_dragging = true;
        state_.seek_preview_sec  = std::clamp(seek_val, 0.0f, std::max(1.0f, dur));
    }
    if (ImGui::IsItemDeactivatedAfterEdit() || (state_.seek_bar_dragging && !ImGui::IsItemActive())) {
        state_.transport_seek(static_cast<double>(state_.seek_preview_sec));
        state_.seek_bar_dragging = false;
    }

    ImGui::SameLine();
    const bool shuf_active = state_.shuffle_enabled;
    if (shuf_active) ImGui::PushStyleColor(ImGuiCol_Button, pal.accent_primary);
    if (ImGui::Button("Shuf", ImVec2(46.0f * s, 22.0f * s))) {
        state_.shuffle_enabled = !state_.shuffle_enabled;
        state_.reset_shuffle_history();
    }
    if (shuf_active) ImGui::PopStyleColor();
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Shuffle Mode (M)");

    ImGui::SameLine();
    const char* rep_label = (state_.repeat_mode == RepeatMode::One) ? "Rep:1" :
                            (state_.repeat_mode == RepeatMode::All) ? "Rep:A" : "Rep:0";
    const bool rep_active = (state_.repeat_mode != RepeatMode::Off);
    if (rep_active) ImGui::PushStyleColor(ImGuiCol_Button, pal.accent_secondary);
    if (ImGui::Button(rep_label, ImVec2(50.0f * s, 22.0f * s))) {
        state_.repeat_mode = static_cast<RepeatMode>((static_cast<int>(state_.repeat_mode) + 1) % 3);
    }
    if (rep_active) ImGui::PopStyleColor();
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Cycle Repeat Mode (R)");

    ImGui::PopStyleVar(2);
    ImGui::EndChild();
}

void AppWindow::render_top_deck_center(float width, float height, const ThemePalette& pal) {
    const float s = state_.ui_scale;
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
        // Use stride = max(text_w, box_w) and tile from clip_min_x - scroll_px across clip_max_x
        // so short titles travel cleanly across the full marquee box width and wrap seamlessly
        // from the right clip edge without ever popping into existence inside empty space.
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

    const char* status_badge = state_.seek_bar_dragging
                                   ? "[SEEKING]"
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
    dl->AddText(ImVec2(vis_min.x + 6.0f * s, vis_min.y + 5.0f * s), pal.text_secondary, vis_label);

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
}

void AppWindow::render_top_deck_tabs(float width, float height, const ThemePalette& pal) {
    const float s = state_.ui_scale;
    ImGui::BeginChild("##TopDeck2C", ImVec2(width, height), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 p0 = ImGui::GetWindowPos();

    // 22px Top Tab Strip: [EQ] | [Options] | [Color Themes]
    const float tab_h = std::round(22.0f * s);
    const float tab_w = std::floor(width / 3.0f);
    ImGui::SetCursorPos(ImVec2(0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, 0.0f));

    auto draw_top_tab = [&](const char* label, TopDeckRightTab tab_id, float w) {
        bool active = (state_.top_deck_tab == tab_id);
        if (active) ImGui::PushStyleColor(ImGuiCol_Button, pal.bg_active_tab);
        if (ImGui::Button(label, ImVec2(w, tab_h))) {
            state_.top_deck_tab = tab_id;
        }
        if (active) ImGui::PopStyleColor();
    };

    draw_top_tab("[EQ]", TopDeckRightTab::Equalizer, tab_w);
    ImGui::SameLine();
    draw_top_tab("[Options]", TopDeckRightTab::Options, tab_w);
    ImGui::SameLine();
    draw_top_tab("[Themes]", TopDeckRightTab::ColorThemes, width - 2.0f * tab_w);
    ImGui::PopStyleVar();

    dl->AddLine(ImVec2(p0.x, p0.y + tab_h), ImVec2(p0.x + width, p0.y + tab_h), pal.border_strong, 1.0f);

    // Tab Body
    ImGui::SetCursorPos(ImVec2(7.0f * s, 26.0f * s));
    if (state_.top_deck_tab == TopDeckRightTab::Equalizer) {
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(4.0f * s, 2.0f * s));
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(4.0f * s, 1.0f * s));

        const bool eq_on = state_.master_eq ? state_.master_eq->enabled : true;
        if (eq_on) ImGui::PushStyleColor(ImGuiCol_Button, pal.accent_secondary);
        if (ImGui::SmallButton("On")) {
            if (state_.master_eq) state_.master_eq->enabled = !state_.master_eq->enabled;
        }
        if (eq_on) ImGui::PopStyleColor();

        ImGui::SameLine();
        const bool eq_auto = state_.eq_auto;
        if (eq_auto) ImGui::PushStyleColor(ImGuiCol_Button, pal.accent_primary);
        if (ImGui::SmallButton("Auto")) {
            state_.eq_auto = !state_.eq_auto;
        }
        if (eq_auto) ImGui::PopStyleColor();

        ImGui::SameLine();
        if (ImGui::SmallButton("Presets")) {
            ImGui::OpenPopup("EQPresetsPopup");
        }
        if (ImGui::BeginPopup("EQPresetsPopup")) {
            static const char* kPresetNames[] = {"Flat", "Electronic / Club", "Rock", "Bass Boost", "Vocal Presence", "Classical"};
            for (int i = 0; i < 6; ++i) {
                if (ImGui::MenuItem(kPresetNames[i], nullptr, state_.eq_preset_idx == i)) {
                    state_.apply_eq_preset(i);
                }
            }
            ImGui::EndPopup();
        }

        // Preamp + 10 Frequency Sliders
        ImGui::SetCursorPos(ImVec2(6.0f * s, 48.0f * s));
        if (state_.master_eq) {
            ImGui::PushID("EQSliders");
            ImGui::VSliderFloat("##Pre", ImVec2(14.0f * s, 82.0f * s), &state_.master_eq->preamp_db, -12.0f, 12.0f, "");
            if (ImGui::IsItemHovered()) {
                if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
                    state_.master_eq->preamp_db = 0.0f;
                    ImGui::ClearActiveID();
                }
                ImGui::SetTooltip("Preamp: %+.1f dB (Double-click reset)", state_.master_eq->preamp_db);
            }

            static const char* kBandNames[XCM_EQ_BAND_COUNT] = {
                "31Hz", "62Hz", "125Hz", "250Hz", "500Hz", "1kHz", "2kHz", "4kHz", "8kHz", "16kHz"
            };
            for (size_t b = 0; b < XCM_EQ_BAND_COUNT; ++b) {
                ImGui::SameLine(0.0f, 4.0f * s);
                ImGui::PushID(static_cast<int>(b));
                float g = state_.master_eq->band_gains_db[b];
                if (ImGui::VSliderFloat("##B", ImVec2(14.0f * s, 82.0f * s), &g, -12.0f, 12.0f, "")) {
                    xcm_eq10_set_band_gain(state_.master_eq, b, g);
                }
                if (ImGui::IsItemHovered()) {
                    if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
                        g = 0.0f;
                        xcm_eq10_set_band_gain(state_.master_eq, b, 0.0f);
                        ImGui::ClearActiveID();
                    }
                    ImGui::SetTooltip("%s: %+.1f dB (Double-click reset)", kBandNames[b], g);
                }
                ImGui::PopID();
            }
            ImGui::PopID();
        }
        dl->AddText(ImVec2(p0.x + 8.0f * s, p0.y + height - 18.0f * s), pal.text_secondary, "Pre  31  62 125 250 500 1k  2k  4k  8k 16k");
        ImGui::PopStyleVar(2);

    } else if (state_.top_deck_tab == TopDeckRightTab::Options) {
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(5.0f * s, std::round(2.0f * s)));
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(4.0f * s, std::round(1.0f * s)));
        static const char* kBackends[] = {"Out: PipeWire", "Out: PulseAudio", "Out: ALSA Direct"};
        ImGui::SetCursorPosX(7.0f * s);
        ImGui::SetNextItemWidth(width - 14.0f * s);
        ImGui::Combo("##Backend", &state_.audio_backend_idx, kBackends, 3);

        ImGui::SetCursorPosX(7.0f * s);
        ImGui::SetNextItemWidth(width - 14.0f * s);
        ImGui::SliderInt("##Latency", &state_.buffer_latency_ms, 4, 40, "Buffer: %d ms");

        static const char* kScaleModes[] = {
            "Scale: Auto (DPI)",
            "Scale: 100%",
            "Scale: 125%",
            "Scale: 150%",
            "Scale: 175%",
            "Scale: 200%"
        };
        ImGui::SetCursorPosX(7.0f * s);
        ImGui::SetNextItemWidth(width - 14.0f * s);
        ImGui::Combo("##UIScaleMode", &state_.ui_scale_mode, kScaleModes, 6);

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
        ImGui::Checkbox("ReplayGain", &state_.replaygain_enabled);
        ImGui::SetCursorPosX(7.0f * s);
        ImGui::Checkbox("Close [X] to Tray", &state_.close_to_tray);
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("When enabled, pressing [X] hides the window to the system tray\nand keeps playback & MPRIS2 running (use Ctrl+Q or Tray menu to quit).");
        }
        ImGui::PopStyleVar(2);

    } else {
        const bool is_aero = (state_.theme_id == ThemeId::Windows7Aero);
        const float btn_h  = std::round((is_aero ? 17.5f : 21.0f) * s);
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(4.0f * s, std::round(2.0f * s)));
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(5.0f * s, std::round(1.0f * s)));
        auto theme_btn = [&](const char* name, ThemeId id) {
            ImGui::SetCursorPosX(7.0f * s);
            const bool active = (state_.theme_id == id);
            if (active) ImGui::PushStyleColor(ImGuiCol_Button, pal.accent_primary);
            if (active) ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(10, 14, 20, 255));
            if (ImGui::Button(name, ImVec2(width - 14.0f * s, btn_h))) {
                state_.theme_id = id;
            }
            if (active) ImGui::PopStyleColor(2);
        };
        theme_btn("1. Classic Dark (Pro Audio)", ThemeId::ClassicDark);
        theme_btn("2. Winamp Retro (Green/Gold)", ThemeId::WinampRetro);
        theme_btn("3. Amber CRT (Studio)", ThemeId::AmberCrt);
        theme_btn("4. Wireframe Light (Prototype)", ThemeId::WireframeLight);
        theme_btn("5. Windows 7 Aero (Glass)", ThemeId::Windows7Aero);

        if (is_aero) {
            ImGui::SetCursorPosX(7.0f * s);
            const float sw = std::round(14.0f * s);
            const float sh = std::round(16.0f * s);
            for (int tp = 0; tp < 5; ++tp) {
                const AeroTintColor tc = get_aero_tint_preset(tp);
                ImGui::PushID(tp);
                ImGui::PushStyleColor(ImGuiCol_Button,        ImVec4(tc.r, tc.g, tc.b, 0.92f));
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(std::min(1.0f, tc.r + 0.14f),
                                                                     std::min(1.0f, tc.g + 0.14f),
                                                                     std::min(1.0f, tc.b + 0.14f), 1.0f));
                ImGui::PushStyleColor(ImGuiCol_Border, (state_.aero_tint_preset == tp)
                                                           ? ImVec4(1.0f, 1.0f, 1.0f, 1.0f)
                                                           : ImVec4(0.1f, 0.2f, 0.3f, 0.8f));
                if (ImGui::Button("##AeroTint", ImVec2(sw, sh))) {
                    state_.aero_tint_preset = tp;
                }
                ImGui::PopStyleColor(3);
                if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip("Aero Glass Tint: %s\nBackdrop Blur: %s",
                                      tc.name, wayland_blur_.backend_name());
                }
                ImGui::PopID();
                ImGui::SameLine(0.0f, 3.0f * s);
            }
            const float slider_w = std::max(44.0f * s, width - 14.0f * s - (5.0f * sw + 15.0f * s));
            float op_pct = state_.aero_glass_opacity * 100.0f;
            ImGui::SetNextItemWidth(slider_w);
            if (ImGui::SliderFloat("##AeroOpacity", &op_pct, 25.0f, 90.0f, "Glass %.0f%%")) {
                state_.aero_glass_opacity = std::clamp(op_pct * 0.01f, 0.25f, 0.90f);
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("Aero Glass Opacity (Blur: %s)", wayland_blur_.backend_name());
            }
        }
        ImGui::PopStyleVar(2);
    }

    ImGui::EndChild();
}

void AppWindow::render_top_deck_now_playing(float width, float height, const ThemePalette& pal) {
    const float s = state_.ui_scale;
    ImGui::BeginChild("##TopDeck2D", ImVec2(width, height), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 p0 = ImGui::GetWindowPos();

    const UiTrack* cur = state_.current_track();

    // Left: 135x135 (1:1 Square, scaled) Album Art Box (renders decoded OpenGL texture if available)
    const float art_sz = std::round(135.0f * s);
    ImVec2 art_min(p0.x + 8.0f * s, p0.y + 8.0f * s);
    ImVec2 art_max(art_min.x + art_sz, p0.y + height - 8.0f * s);
    ImTextureID cov_tex = (cover_art_gl_tex_ != 0)
                              ? static_cast<ImTextureID>(cover_art_gl_tex_)
                              : ImTextureID_Invalid;
    draw_album_art_box(dl, art_min, art_max, cur, pal, state_.anim_time_sec,
                       state_.playback_status == PlaybackStatus::Playing, cov_tex);

    // Right: Now Playing Details Box (widened by +100px per v0.2.1 spec)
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
    ImGui::SetCursorPos(ImVec2(157.0f * s, 114.0f * s));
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
}

// =============================================================================
// 3. MAIN WORKSPACE: LEFT TABBED WORKSPACE + RIGHT DOCKED PLAYLIST QUEUE
// =============================================================================
void AppWindow::render_workspace(float width, float height, const ThemePalette& pal) {
    const float s = state_.ui_scale;
    const float right_pane_w = std::round((state_.playlist_collapsed ? 32.0f : 300.0f) * s);
    const float left_pane_w  = std::max(300.0f * s, width - right_pane_w);
    const float strip_h      = std::round(28.0f * s);

    ImGui::BeginChild("##MainWorkspace", ImVec2(width, height), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 ws_min = ImGui::GetWindowPos();

    // 3A. Left Workspace
    ImGui::SetCursorPos(ImVec2(0.0f, 0.0f));
    ImGui::BeginChild("##LeftWorkspace", ImVec2(left_pane_w, height), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar);
    {
        ImDrawList* ldl = ImGui::GetWindowDrawList();
        ImVec2 lp_min = ImGui::GetWindowPos();

        // Workspace Mode Switcher Tabs (28px base height)
        ImGui::PushStyleColor(ImGuiCol_ChildBg, pal.bg_header);
        ImGui::BeginChild("##WorkspaceTabStrip", ImVec2(left_pane_w, strip_h), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar);
        if (state_.theme_id == ThemeId::Windows7Aero) {
            ImVec2 ts_min = ImGui::GetWindowPos();
            draw_aero_glass_bevel(ImGui::GetWindowDrawList(), ts_min,
                                  ImVec2(ts_min.x + left_pane_w, ts_min.y + strip_h),
                                  0.0f, true, false);
        }
        ImGui::SetCursorPos(ImVec2(8.0f * s, 3.0f * s));
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(10.0f * s, 0.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(8.0f * s, 3.0f * s));

        auto ws_tab_btn = [&](const char* label, WorkspaceTab tab) {
            bool active = (state_.workspace_tab == tab);
            if (active) ImGui::PushStyleColor(ImGuiCol_Button, pal.accent_primary);
            if (active) ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(10, 12, 16, 255));
            if (ImGui::Button(label)) {
                state_.workspace_tab = tab;
            }
            if (active) ImGui::PopStyleColor(2);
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

        // Active Workspace Content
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
// 3A-1. MEDIA LIBRARY WORKSPACE TAB (SQLite3 WAL + TagLib + Playlists + History)
// =============================================================================
void AppWindow::render_media_library_tab(float width, float height, const ThemePalette& pal) {
    const float s             = state_.ui_scale;
    const float kTreeWidth    = std::round(200.0f * s);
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
        char local_lbl[64], pl_lbl[64], hist_lbl[64];
        std::snprintf(local_lbl, sizeof(local_lbl), "• Local Media (%zu)", local_media_cnt);
        std::snprintf(pl_lbl,    sizeof(pl_lbl),    "• Playlists (%zu)",   state_.playlists.size());
        std::snprintf(hist_lbl,  sizeof(hist_lbl),  "• History (%zu)",     state_.history_records.size());

        nav_item(local_lbl, LibraryNavNode::LocalMedia);
        nav_item(pl_lbl,    LibraryNavNode::Playlists);
        nav_item("• Devices / Portables", LibraryNavNode::Devices);
        nav_item(hist_lbl,  LibraryNavNode::History);
        ImGui::PopStyleVar();

        // Scanner status indicator if background scan is running
        if (state_.scanner.is_scanning()) {
            ImGui::SetCursorPos(ImVec2(10.0f * s, height - 62.0f * s));
            ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.accent_primary),
                               "Scanning: %zu / %zu",
                               state_.scanner.files_processed(),
                               state_.scanner.files_discovered());
        } else if (!state_.library_status_msg.empty()) {
            ImGui::SetCursorPos(ImVec2(10.0f * s, height - 58.0f * s));
            ImGui::PushTextWrapPos(kTreeWidth - 8.0f * s);
            ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.text_secondary),
                               "%s", state_.library_status_msg.c_str());
            ImGui::PopTextWrapPos();
        }

        // Bottom pinned [Library Actions / Manage]
        ImVec2 tree_pos = ImGui::GetWindowPos();
        dl->AddLine(ImVec2(tree_pos.x, tree_pos.y + height - 34.0f * s),
                    ImVec2(tree_pos.x + kTreeWidth, tree_pos.y + height - 34.0f * s), pal.border_strong, 1.0f);
        ImGui::SetCursorPos(ImVec2(8.0f * s, height - 28.0f * s));
        if (ImGui::Button("[Library Actions / Manage]", ImVec2(kTreeWidth - 16.0f * s, 22.0f * s))) {
            state_.show_manage_library_modal = true;
        }
    }
    ImGui::EndChild();

    dl->AddLine(ImVec2(p0.x + kTreeWidth, p0.y), ImVec2(p0.x + kTreeWidth, p0.y + height), pal.border_strong, 1.0f);

    // Right Media Library Content Area
    ImGui::SetCursorPos(ImVec2(kTreeWidth, 0.0f));
    ImGui::BeginChild("##LibContentArea", ImVec2(kContentWidth, height), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar);
    {
        ImVec2 cp0 = ImGui::GetWindowPos();

        if (state_.library_nav == LibraryNavNode::LocalMedia) {
            const float search_bar_h = std::round(32.0f * s);
            // 1. Focused Structured Search Bar + Sort / Rescan Controls (32px base)
            //    (Column visibility/reordering is now accessed via right-click on any column header)
            ImGui::SetCursorPos(ImVec2(8.0f * s, 5.0f * s));
            ImGui::AlignTextToFramePadding();
            ImGui::Text("Search:");
            ImGui::SameLine(0.0f, 8.0f * s);
            ImGui::SetNextItemWidth(std::max(120.0f * s, kContentWidth - 304.0f * s));
            if (ImGui::InputTextWithHint("##LibSearch", "Search or ?artist=\"Name\"&album=\"Title\"...",
                                         state_.search_query, sizeof(state_.search_query))) {
                state_.rebuild_library_filters();
            }
            ImGui::SameLine(0.0f, 5.0f * s);
            if (ImGui::Button("[Clear]", ImVec2(56.0f * s, 22.0f * s))) {
                state_.search_query[0] = '\0';
                state_.reset_library_filter_selections();
                state_.rebuild_library_filters();
            }

            ImGui::SameLine(0.0f, 5.0f * s);
            if (ImGui::Button("[Reset Sort]", ImVec2(88.0f * s, 22.0f * s))) {
                state_.reset_track_sort();
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("Reset multi-column sort history back to Artist -> Album -> Disc -> Track #\n"
                                  "(Tip: Clicking columns preserves previous sort order, e.g. click Track # then Disc)");
            }

            ImGui::SameLine(0.0f, 5.0f * s);
            if (ImGui::Button("[Rescan]", ImVec2(68.0f * s, 22.0f * s))) {
                state_.trigger_library_rescan();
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

                // Media Library Status Bar (24px)
                dl->AddLine(ImVec2(bp0.x + 8.0f, bp0.y + bottom_h - 28.0f),
                            ImVec2(bp0.x + kContentWidth - 8.0f, bp0.y + bottom_h - 28.0f), pal.border_strong, 1.0f);
                ImGui::SetCursorPos(ImVec2(8.0f, bottom_h - 24.0f));
                ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(6.0f, 0.0f));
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
                dl->AddText(ImVec2(bp0.x + kContentWidth - st_sz.x - 10.0f, bp0.y + bottom_h - 22.0f),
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
                        ImGui::TableSetColumnIndex(1);
                        ImGui::TextUnformatted(t.title.c_str());
                        ImGui::TableSetColumnIndex(2);
                        ImGui::TextUnformatted(t.artist.c_str());
                        ImGui::TableSetColumnIndex(3);
                        ImGui::TextUnformatted(t.album.c_str());
                        ImGui::TableSetColumnIndex(4);
                        ImGui::TextUnformatted(UiState::format_time(t.duration_sec).c_str());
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

// =============================================================================
// 3A-2. AUTODJ WORKSPACE TAB (Classical DSP Autonomous DJ Engine — Phase 9 Redesign)
// =============================================================================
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
    if (adj_online) ImGui::PushStyleColor(ImGuiCol_Button, pal.accent_secondary);
    if (ImGui::Button(adj_online ? "[AutoDJ: ONLINE]" : "[Enable AutoDJ]",
                      ImVec2(std::round(142.0f * s), std::round(24.0f * s)))) {
        state_.toggle_autodj_enabled();
    }
    if (adj_online) ImGui::PopStyleColor();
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
    }
    if (ImGui::Button(mir_busy ? "[Analyzing...]" : "[Analyze MIR]",
                      ImVec2(std::round(108.0f * s), std::round(24.0f * s)))) {
        const bool force_reanalyze = ImGui::GetIO().KeyShift;
        state_.trigger_mir_indexing_for_pool(force_reanalyze);
    }
    if (need_mir && !mir_busy) {
        ImGui::PopStyleColor();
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
        } else {
            ImGui::SetTooltip("All %zu tracked track(s) in this Mix Pool are up-to-date (Shift+Click to re-analyze).",
                              pool.tracked_count);
        }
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
        char ready_lbl[128];
        if (pool.untracked_count > 0) {
            std::snprintf(ready_lbl, sizeof(ready_lbl), "Pool Ready: %zu tracks (%zu untracked excluded)",
                          pool.ready_graph_nodes, pool.untracked_count);
        } else {
            std::snprintf(ready_lbl, sizeof(ready_lbl), "Pool Ready: %zu tracks", pool.ready_graph_nodes);
        }
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.accent_secondary), "%s", ready_lbl);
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
        if (last_plan.valid || cand_b.is_mir_fresh()) {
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

        dl->AddRectFilled(ImVec2(trk_x0, trk_y0), ImVec2(trk_x1, trk_y1), pal.bg_main, 2.0f * s);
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

        dl->AddRectFilled(ImVec2(trk_x0, trk_y0), ImVec2(trk_x1, trk_y1), pal.bg_main, 2.0f * s);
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
            ImU32 fill_col = lit ? ((b == 0) ? pal.vis_peak : pal.accent_secondary) : pal.bg_main;
            dl->AddRectFilled(led_min, led_max, fill_col, 2.0f * s);
            dl->AddRect(led_min, led_max, pal.border_subtle, 2.0f * s);
        }

        // Read-only live transition progress pill between title and Beat LEDs when mixing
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
        dl->AddRectFilled(fb_min, fb_max, pal.bg_panel, 2.0f * s);
        dl->AddRect(fb_min, fb_max, pal.border_subtle, 2.0f * s);

        const float fb_w       = fb_max.x - fb_min.x;
        const float split_x    = fb_min.x + std::floor(fb_w * 0.52f);
        const float inner_pad  = std::round(6.0f * s);

        dl->AddLine(ImVec2(split_x, fb_min.y + 4.0f * s), ImVec2(split_x, fb_max.y - 4.0f * s),
                    pal.border_subtle, 1.0f);

        const float ref_bpm_a = (ptr_a && ptr_a->bpm > 1.0f) ? ptr_a->bpm : 120.0f;
        const float stretch_ratio = is_outgoing
                                        ? (tel.post_glide_active ? tel.time_stretch_ratio : 1.000f)
                                        : (tel.transition_active
                                               ? tel.time_stretch_ratio
                                               : (trk ? std::clamp(trk->bpm / ref_bpm_a, 0.92f, 1.08f) : 1.000f));
        const float pitch_ct = is_outgoing
                                   ? (tel.post_glide_active ? tel.pitch_shift_cents : 0.0f)
                                   : (tel.transition_active
                                          ? tel.pitch_shift_cents
                                          : (last_plan.valid ? static_cast<float>(last_plan.command.semitone_shift) * 100.0f : 0.0f));

        const float g_low  = is_outgoing ? (tel.transition_active ? tel.gain_a_low  : 1.0f) : (tel.transition_active ? tel.gain_b_low  : 0.0f);
        const float g_mid  = is_outgoing ? (tel.transition_active ? tel.gain_a_mid  : 1.0f) : (tel.transition_active ? tel.gain_b_mid  : 0.0f);
        const float g_high = is_outgoing ? (tel.transition_active ? tel.gain_a_high : 1.0f) : (tel.transition_active ? tel.gain_b_high : 0.0f);

        char tempo_val[24];
        std::snprintf(tempo_val, sizeof(tempo_val), "%.3fx", stretch_ratio);
        const float tempo_norm = std::clamp((stretch_ratio - 1.0f) / 0.08f, -1.0f, 1.0f);

        char pitch_val[24];
        std::snprintf(pitch_val, sizeof(pitch_val), "%+.0f ct", pitch_ct);
        const float pitch_norm = std::clamp(pitch_ct / 100.0f, -1.0f, 1.0f);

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
            dl->AddRectFilled(wf_min, wf_max, pal.bg_main);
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
                dl->AddText(ImVec2(wf_min.x + (wf_w - psz.x) * 0.5f, cy - psz.y * 0.5f),
                            pal.text_secondary, placeholder);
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
                                  scale_alpha(pal.bg_main, 0.78f), 2.0f);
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

        // Subtle read-only transition progress bar along bottom edge when actively mixing
        if (tel.transition_active && is_outgoing) {
            const float p_clamped = std::clamp(tel.transition_progress, 0.0f, 1.0f);
            const float bar_y0 = d_max.y - std::round(3.0f * s);
            dl->AddRectFilled(ImVec2(d_min.x + 1.0f, bar_y0),
                              ImVec2(d_min.x + 1.0f + (d_max.x - d_min.x - 2.0f) * p_clamped, d_max.y - 1.0f),
                              pal.accent_secondary);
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
        ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(10, 14, 20, 255));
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
    dl->AddRectFilled(sq_min, sq_max, pal.bg_main);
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

// =============================================================================
// 3A-3. VISUALIZATIONS WORKSPACE TAB (6 Decoupled Classical DSP Studio Modes)
// =============================================================================
void AppWindow::render_visualizations_tab(float width, float height, const ThemePalette& pal) {
    ImGui::BeginChild("##FullVisualizations", ImVec2(width, height), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p0 = ImGui::GetWindowPos();
    const float s   = state_.ui_scale;
    const float pad = std::round(10.0f * s);
    const float bar_h = std::round(34.0f * s);

    ImGui::SetCursorPos(ImVec2(pad, std::round(6.0f * s)));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(std::round(6.0f * s), 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(std::round(7.0f * s), std::round(3.0f * s)));

    auto vis_mode_btn = [&](const char* label, FullVisMode mode) {
        const bool active = (state_.full_vis_mode == mode);
        if (active) {
            ImGui::PushStyleColor(ImGuiCol_Button, pal.accent_primary);
            ImGui::PushStyleColor(ImGuiCol_Text,   IM_COL32(10, 14, 20, 255));
        }
        if (ImGui::Button(label)) {
            state_.full_vis_mode = mode;
            if (mode == FullVisMode::Spectrogram) {
                state_.spectrogram_dirty = true;
            }
        }
        if (active) ImGui::PopStyleColor(2);
    };

    vis_mode_btn("Spectrum",      FullVisMode::Spectrum);
    ImGui::SameLine();
    vis_mode_btn("Oscilloscope",  FullVisMode::Oscilloscope);
    ImGui::SameLine();
    vis_mode_btn("Circular Beat", FullVisMode::CircularBeat);
    ImGui::SameLine();
    vis_mode_btn("Vectorscope",   FullVisMode::Vectorscope);
    ImGui::SameLine();
    vis_mode_btn("Spectrogram",   FullVisMode::Spectrogram);
    ImGui::SameLine();
    vis_mode_btn("VU / Phase",    FullVisMode::VuPeakPhase);

    ImGui::SameLine();
    const float rem_w = std::max(88.0f * s, width - ImGui::GetCursorPosX() - pad);
    ImGui::SetNextItemWidth(std::min(std::round(150.0f * s), rem_w));
    ImGui::SliderFloat("##VisSmooth", &state_.vis_smoothing, 0.20f, 0.95f, "Smooth: %.2f");
    ImGui::PopStyleVar(2);

    ImVec2 canvas_min(p0.x + pad, p0.y + bar_h + std::round(2.0f * s));
    ImVec2 canvas_max(p0.x + width - pad, p0.y + height - pad);
    ImTextureID spec_tex = (spectrogram_gl_tex_ != 0)
                               ? static_cast<ImTextureID>(spectrogram_gl_tex_)
                               : ImTextureID_Invalid;
    draw_full_visualizer_studio(dl, canvas_min, canvas_max, state_, pal, spec_tex);

    ImGui::EndChild();
}

// =============================================================================
// 3A-4. BROWSER / FILE INFO WORKSPACE TAB
// =============================================================================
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
                    std::string next_path = state_.browser_current_dir + "/" + entry.first;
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

// =============================================================================
// 3B. RIGHT DOCKED PANE: PLAYLIST EDITOR (CURRENT QUEUE) (300px or 32px collapsed)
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
    bool any_tracked = false;
    for (int tidx : targets) {
        if (tidx < 0 || tidx >= static_cast<int>(state_.all_tracks.size())) continue;
        if (seen_idx.insert(tidx).second) {
            unique_targets.push_back(tidx);
            if (state_.all_tracks[tidx].in_library && state_.all_tracks[tidx].track_id != 0) {
                any_tracked = true;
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

    // --- Group 1: Playback ---
    if (ImGui::MenuItem("Play")) {
        state_.queue_play_tracks(targets);
    }
    if (source == TrackContextSource::ActiveQueue && queue_pos >= 0) {
        if (ImGui::MenuItem("Jump to File")) {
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

    const bool can_add_playlist = (any_tracked && !state_.playlists.empty());
    if (begin_aligned_submenu("Add to Playlist", can_add_playlist)) {
        for (int p = 0; p < static_cast<int>(state_.playlists.size()); ++p) {
            if (ImGui::MenuItem(state_.playlists[p].name.c_str())) {
                state_.add_tracks_to_playlist(p, unique_targets);
            }
        }
        ImGui::EndMenu();
    }
    if (!any_tracked && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip("Untracked external files cannot be added to SQLite playlists");
    }

    if (ImGui::MenuItem("Send to AutoDJ Deck B", nullptr, false, primary_tracked)) {
        state_.autodj_deck_b_track = primary_track_idx;
        state_.workspace_tab = WorkspaceTab::AutoDJ;
    }
    if (!primary_tracked && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip("Untracked external files are disallowed in AutoDJ");
    }

    if (source == TrackContextSource::LocalMedia) {
        if (ImGui::MenuItem("Remove from Library", nullptr, false, any_tracked)) {
            state_.remove_tracks_from_library(unique_targets);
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
    if (begin_aligned_submenu("Set Rating", any_tracked)) {
        for (int r = 5; r >= 0; --r) {
            char r_lbl[32];
            if (r == 0) {
                std::snprintf(r_lbl, sizeof(r_lbl), "0 Stars (Clear)");
            } else {
                std::snprintf(r_lbl, sizeof(r_lbl), "%d Star%s", r, (r == 1) ? "" : "s");
            }
            const bool is_cur = (unique_targets.size() == 1 && primary_tracked && primary.rating == r);
            if (ImGui::MenuItem(r_lbl, nullptr, is_cur)) {
                for (int tidx : unique_targets) {
                    state_.set_track_rating(tidx, r);
                }
            }
        }
        ImGui::EndMenu();
    }
    if (!any_tracked && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip("Ratings are stored for tracked library files only");
    }

    char fi_lbl[64];
    if (unique_targets.size() > 1) {
        std::snprintf(fi_lbl, sizeof(fi_lbl), "File Info... (%zu)", unique_targets.size());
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
    if (ImGui::MenuItem("Explore Item Folder", nullptr, false, !primary.filepath.empty())) {
        explore_item_folder(primary.filepath);
    }
}

// =============================================================================
// 3B. RIGHT DOCKED PANE: PLAYLIST EDITOR / CURRENT QUEUE
// =============================================================================
void AppWindow::render_playlist_queue(float width, float height, const ThemePalette& pal) {
    const float s = state_.ui_scale;
    state_.sync_queue_selection_size();

    ImGui::BeginChild("##PlaylistQueuePane", ImVec2(width, height), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar);
    if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows)) {
        queue_pane_focused_    = true;
        library_table_focused_ = false;
    }

    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 p0 = ImGui::GetWindowPos();

    if (state_.playlist_collapsed) {
        ImGui::SetCursorPos(ImVec2(4.0f * s, 4.0f * s));
        if (ImGui::Button(">>", ImVec2(24.0f * s, 22.0f * s))) {
            state_.playlist_collapsed = false;
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Expand Playlist Editor (Current Queue)");
        }
        ImGui::EndChild();
        return;
    }

    const float hdr_h = std::round(28.0f * s);
    const float bar_h = std::round(36.0f * s);

    // Header (28px scaled): Playlist Editor (Current Queue) + [Collapse]
    ImGui::PushStyleColor(ImGuiCol_ChildBg, pal.bg_header);
    ImGui::BeginChild("##QueueHeader", ImVec2(width, hdr_h), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar);
    ImGui::SetCursorPos(ImVec2(8.0f * s, 6.0f * s));
    ImGui::Text("Playlist Editor (Current Queue)");
    ImGui::SameLine(width - 76.0f * s);
    ImGui::SetCursorPosY(3.0f * s);
    if (ImGui::Button("[Collapse]", ImVec2(68.0f * s, 22.0f * s))) {
        state_.playlist_collapsed = true;
    }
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
        char row_text[320];
        if (is_playing_row) {
            std::snprintf(row_text, sizeof(row_text), "> %d. %s - %s (%s) <",
                          i + 1, t.artist.c_str(), t.title.c_str(),
                          UiState::format_time(t.duration_sec).c_str());
            ImGui::PushStyleColor(ImGuiCol_Text, pal.accent_primary);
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
            if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
                state_.queue_jump_to(i);
            }
        }
        if (ImGui::IsItemHovered() && !t.filepath.empty()) {
            if (!t.in_library) {
                ImGui::SetTooltip("%s\n[Untracked / Queue-Only — Excluded from Library DB & AutoDJ]",
                                  t.filepath.c_str());
            } else {
                ImGui::SetTooltip("%s", t.filepath.c_str());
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

        if (is_playing_row) {
            ImGui::PopStyleColor();
        }
        ImGui::PopID();
    }
    ImGui::EndChild();

    // Playlist Bottom Action Bar (36px scaled)
    const float bar_y = height - bar_h;
    dl->AddLine(ImVec2(p0.x, p0.y + bar_y), ImVec2(p0.x + width, p0.y + bar_y), pal.border_strong, 1.0f);

    ImGui::SetCursorPos(ImVec2(6.0f * s, bar_y + 7.0f * s));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(3.0f * s, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(3.0f * s, 3.0f * s));

    // +Add Dropdown: Native SDL3 Wayland/Portal File & Directory Dialogs
    if (ImGui::SmallButton("+Add")) {
        ImGui::OpenPopup("QueueAddPopup");
    }
    if (ImGui::BeginPopup("QueueAddPopup")) {
        if (ImGui::MenuItem("Add File(s)...")) {
            open_add_files_dialog();
        }
        if (ImGui::MenuItem("Add Directory...")) {
            open_add_folder_dialog();
        }
        ImGui::EndPopup();
    }

    ImGui::SameLine();

    // -Rem Dropdown: Remove Selected, Crop Selection, Clear Playlist, Missing, Duplicates
    if (ImGui::SmallButton("-Rem")) {
        ImGui::OpenPopup("QueueRemPopup");
    }
    if (ImGui::BeginPopup("QueueRemPopup")) {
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

    ImGui::SameLine();

    // Sel Dropdown: Select All, Select None, Invert Selection
    if (ImGui::SmallButton("Sel")) {
        ImGui::OpenPopup("QueueSelPopup");
    }
    if (ImGui::BeginPopup("QueueSelPopup")) {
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

    ImGui::SameLine();

    // Misc Dropdown: Two Hover Submenus (File Info & Path | Sort Queue)
    if (ImGui::SmallButton("Misc")) {
        ImGui::OpenPopup("QueueMiscPopup");
    }
    if (ImGui::BeginPopup("QueueMiscPopup")) {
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

    ImGui::SameLine(0.0f, 5.0f * s);
    std::string q_time = UiState::format_time(state_.elapsed_sec) + " / " + UiState::format_time(queue_total_sec);
    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.text_secondary), "%s", q_time.c_str());

    ImGui::SameLine(width - 64.0f * s);
    if (ImGui::SmallButton("List Opts")) {
        ImGui::OpenPopup("ListOptsPopup");
    }
    if (ImGui::BeginPopup("ListOptsPopup")) {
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
    ImGui::EndChild();
}

void AppWindow::render_modals(const ThemePalette& pal) {
    const float s = state_.ui_scale;
    if (state_.show_manage_library_modal) {
        ImGui::OpenPopup("Manage Media Library");
        state_.show_manage_library_modal = false;
    }

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14.0f * s, 12.0f * s));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8.0f * s, 6.0f * s));
    if (ImGui::BeginPopupModal("Manage Media Library", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::Text("Watched Music Directories (SQLite3 WAL + Multi-Threaded TagLib Scanner):");
        ImGui::Separator();

        if (state_.watched_folders.empty()) {
            ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.text_secondary),
                               "No watched folders configured yet.");
        } else {
            std::string folder_to_remove;
            for (int i = 0; i < static_cast<int>(state_.watched_folders.size()); ++i) {
                ImGui::PushID(i);
                ImGui::BulletText("%s", state_.watched_folders[i].c_str());
                ImGui::SameLine(0.0f, 12.0f * s);
                if (ImGui::SmallButton("[- Remove]")) {
                    folder_to_remove = state_.watched_folders[i];
                }
                ImGui::PopID();
            }
            if (!folder_to_remove.empty()) {
                state_.remove_watched_folder(folder_to_remove);
            }
        }

        ImGui::Separator();
        ImGui::Text("Add Directory to Library:");
        ImGui::SetNextItemWidth(380.0f * s);
        ImGui::InputText("##NewWatchedDir", state_.new_folder_input, sizeof(state_.new_folder_input));
        ImGui::SameLine();
        if (ImGui::Button("[+ Add & Scan]")) {
            state_.add_watched_folder(state_.new_folder_input, true);
        }

        if (ImGui::Button("[Use Current File Browser Directory]")) {
            std::snprintf(state_.new_folder_input, sizeof(state_.new_folder_input),
                          "%s", state_.browser_current_dir.c_str());
        }

        ImGui::Separator();
        if (state_.scanner.is_scanning()) {
            size_t disc = std::max<size_t>(1, state_.scanner.files_discovered());
            size_t proc = state_.scanner.files_processed();
            float frac = std::clamp(static_cast<float>(proc) / static_cast<float>(disc), 0.0f, 1.0f);
            char prog_str[128];
            std::snprintf(prog_str, sizeof(prog_str), "Scanning: %zu / %zu files", proc, state_.scanner.files_discovered());
            ImGui::ProgressBar(frac, ImVec2(480.0f * s, 20.0f * s), prog_str);
        } else {
            size_t tracked_cnt = 0;
            for (const auto& t : state_.all_tracks) {
                if (t.in_library) tracked_cnt++;
            }
            ImGui::Text("Indexed Tracks in xcmusic.db: %zu tracks | %zu playlists",
                        tracked_cnt, state_.playlists.size());
        }

        if (ImGui::Button("[Rescan All Folders]", ImVec2(155.0f * s, 24.0f * s))) {
            state_.trigger_library_rescan();
        }
        ImGui::SameLine();
        if (ImGui::Button("[Prune Missing Files]", ImVec2(155.0f * s, 24.0f * s))) {
            state_.prune_library_missing_files();
        }
        ImGui::SameLine();
        if (ImGui::Button("[Clear Library DB]", ImVec2(145.0f * s, 24.0f * s))) {
            state_.clear_library_database();
        }

        ImGui::Separator();
        if (ImGui::Button("Close", ImVec2(120.0f * s, 24.0f * s))) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    // =========================================================================
    // KEYBOARD SHORTCUTS MODAL (Help -> Keyboard Shortcuts...)
    // =========================================================================
    if (state_.show_shortcuts_modal) {
        ImGui::OpenPopup("Keyboard Shortcuts");
        state_.show_shortcuts_modal = false;
    }
    if (ImGui::BeginPopupModal("Keyboard Shortcuts", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.accent_primary),
                           "xcMusic %s — Keyboard & Mouse Shortcuts Reference", XCMUSIC_VERSION_STRING);
        ImGui::Separator();

        static const struct { const char* shortcut; const char* action; } kShortcuts[] = {
            {"Space",                "Play / Pause Toggle (smooth micro fade-in/out)"},
            {"S",                    "Stop Playback (smooth micro fade-out & reset)"},
            {"P / Ctrl + Left",      "Previous Track (steps backward through Shuffle History when Shuffle is active)"},
            {"N / Ctrl + Right",     "Next Track"},
            {"Left / Right",         "Seek Backward / Forward (-5s / +5s)"},
            {"Ctrl + Up / Down",     "Master Volume Up / Down (+5% / -5%)"},
            {"M",                    "Toggle Shuffle Mode"},
            {"R",                    "Cycle Repeat Mode (Off -> Repeat All -> Repeat One)"},
            {"E / Ctrl + O",         "Open Audio File Browser (Eject)"},
            {"Ctrl + L",             "Open Manage Library Folders Dialog"},
            {"F1",                   "Switch Workspace to Media Library"},
            {"F2",                   "Switch Workspace to AutoDJ Mixing Deck"},
            {"F3",                   "Switch Workspace to Visualizations"},
            {"F4",                   "Switch Workspace to Browser / File Info"},
            {"F5",                   "Trigger Background Library Rescan"},
            {"Tab",                  "Collapse / Expand Right Docked Playlist Queue"},
            {"?",                    "Open this Keyboard Shortcuts Window"},
            {"Ctrl + Q",             "Quit xcMusic (even when Close [X] to Tray is enabled)"},
            {"Ctrl + Click",         "Toggle individual Artist / Album / Track / Queue row selection"},
            {"Shift + Click",        "Select contiguous range in Artist / Album / Track / Queue lists"},
            {"Del (Queue Focused)",  "Remove selected item(s) from Active Queue"},
            {"Ctrl + A (Queue/Lib)", "Select all items in Active Queue or Local Media Track Table"},
            {"Ctrl + I (Queue)",     "Invert selection in Active Queue"},
            {"Double-Click Slider",  "Reset Equalizer Band, Preamp, or Pan/Balance slider to 0.0"},
            {"Drag Seek Bar",        "Preview target timestamp on Digital Clock (commits seek on release)"}
        };

        if (ImGui::BeginTable("##ShortcutsTable", 2,
                              ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_BordersOuter,
                              ImVec2(640.0f * s, 0.0f))) {
            ImGui::TableSetupColumn("Shortcut / Gesture", ImGuiTableColumnFlags_WidthFixed, 175.0f * s);
            ImGui::TableSetupColumn("Action", ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableHeadersRow();
            for (const auto& sc : kShortcuts) {
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.accent_secondary), "%s", sc.shortcut);
                ImGui::TableSetColumnIndex(1);
                ImGui::TextUnformatted(sc.action);
            }
            ImGui::EndTable();
        }

        ImGui::Separator();
        if (ImGui::Button("Close", ImVec2(120.0f * s, 24.0f * s))) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    // =========================================================================
    // ABOUT XCMUSIC MODAL (Version, AGPLv3+ License & Clickable Library Links)
    // =========================================================================
    if (state_.show_about_modal) {
        ImGui::OpenPopup("About xcMusic");
        state_.show_about_modal = false;
    }
    if (ImGui::BeginPopupModal("About xcMusic", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.accent_primary),
                           "xcMusic %s  (Built %s)", XCMUSIC_VERSION_STRING, XCMUSIC_BUILD_DATE);
        ImGui::Text("Native Linux/Wayland High-Density Music Player + Classical DSP AutoDJ Engine");
        ImGui::Separator();

        ImGui::Text("Project License:");
        ImGui::SameLine();
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.accent_secondary),
                           "%s (%s)", XCMUSIC_LICENSE_NAME, XCMUSIC_LICENSE_SPDX);
        if (ImGui::SmallButton("[View GNU AGPLv3 License Online]")) {
            SDL_OpenURL("https://www.gnu.org/licenses/agpl-3.0.html");
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("[Open Local LICENSE.md]")) {
            std::error_code ec;
            auto abs_lic = std::filesystem::absolute("LICENSE.md", ec);
            if (!ec && std::filesystem::exists(abs_lic, ec)) {
                std::string uri = "file://" + abs_lic.string();
                SDL_OpenURL(uri.c_str());
            } else {
                SDL_OpenURL("https://www.gnu.org/licenses/agpl-3.0.html");
            }
        }

        ImGui::Separator();
        ImGui::Text("External Libraries & Open-Source Acknowledgements:");

        static const struct {
            const char* name;
            const char* role;
            const char* license;
            const char* url;
        } kLibs[] = {
            {"SDL3",               "Native Wayland windowing & OpenGL 3.3 Core context", "Zlib",             "https://github.com/libsdl-org/SDL"},
            {"Dear ImGui",         "Immediate-mode graphical user interface (docking)",  "MIT",              "https://github.com/ocornut/imgui"},
            {"miniaudio",          "Low-latency PipeWire / PulseAudio / ALSA audio I/O", "MIT-0 / PD",       "https://github.com/mackron/miniaudio"},
            {"SQLite3",            "Unified WAL media library & AutoDJ database",        "Public Domain",    "https://www.sqlite.org/"},
            {"TagLib",             "Audio metadata & embedded cover art extraction",     "LGPL-2.1 / MPL",   "https://github.com/taglib/taglib"},
            {"libvorbis",          "Ogg Vorbis codec backend (libvorbisfile)",           "BSD-3-Clause",     "https://xiph.org/vorbis/"},
            {"opusfile / libopus", "Ogg Opus 48 kHz codec backend",                      "BSD-3-Clause",     "https://opus-codec.org/"},
            {"libFLAC",            "Free Lossless Audio Codec support",                  "BSD-3-Clause",     "https://xiph.org/flac/"},
            {"FreeType 2",         "Dynamic multilingual Unicode font rasterization",    "FTL / GPLv2+",     "https://freetype.org/"},
            {"Rubber Band",        "Real-time time-stretching & pitch-shifting DSP",     "GPL-2.0-or-later", "https://breakfastquay.com/rubberband/"},
            {"FFTW3 (fftw3f)",     "Fast Fourier Transform for spectrum & MIR STFT",     "GPL-2.0-or-later", "https://www.fftw.org/"},
            {"xxHash",             "64-bit deterministic track_id hashing (xxHash64)",   "BSD-2-Clause",     "https://github.com/Cyan4973/xxHash"},
            {"systemd (sd-bus)",   "MPRIS2 D-Bus media player service integration",      "LGPL-2.1+",        "https://github.com/systemd/systemd"},
            {"stb_image",          "Album cover art PNG / JPEG decoding",                "MIT / PD",         "https://github.com/nothings/stb"}
        };

        if (ImGui::BeginTable("##AboutLibsTable", 4,
                              ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_BordersOuter,
                              ImVec2(720.0f * s, 230.0f * s))) {
            ImGui::TableSetupScrollFreeze(0, 1);
            ImGui::TableSetupColumn("Library",    ImGuiTableColumnFlags_WidthFixed, 130.0f * s);
            ImGui::TableSetupColumn("Role",       ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableSetupColumn("License",    ImGuiTableColumnFlags_WidthFixed, 115.0f * s);
            ImGui::TableSetupColumn("Repository", ImGuiTableColumnFlags_WidthFixed, 95.0f * s);
            ImGui::TableHeadersRow();

            for (int i = 0; i < static_cast<int>(sizeof(kLibs) / sizeof(kLibs[0])); ++i) {
                ImGui::PushID(i);
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.text_primary), "%s", kLibs[i].name);
                ImGui::TableSetColumnIndex(1);
                ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.text_secondary), "%s", kLibs[i].role);
                ImGui::TableSetColumnIndex(2);
                ImGui::TextUnformatted(kLibs[i].license);
                ImGui::TableSetColumnIndex(3);
                if (ImGui::SmallButton("[Open Repo]")) {
                    SDL_OpenURL(kLibs[i].url);
                }
                if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip("%s", kLibs[i].url);
                }
                ImGui::PopID();
            }
            ImGui::EndTable();
        }

        ImGui::Separator();
        if (ImGui::Button("OK", ImVec2(120.0f * s, 24.0f * s))) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    // =========================================================================
    // UNPLAYABLE / CORRUPTED AUDIO FILE ERROR MODAL
    // =========================================================================
    if (state_.show_playback_error_modal) {
        ImGui::OpenPopup("Unplayable Audio File");
        state_.show_playback_error_modal = false;
    }
    if (ImGui::BeginPopupModal("Unplayable Audio File", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.vis_peak),
                           "Decoder Error — File Cannot Be Played");
        ImGui::Separator();
        ImGui::PushTextWrapPos(480.0f * s);
        ImGui::TextUnformatted(state_.playback_error_msg.empty()
                                   ? "The selected file has an invalid magic signature or unsupported audio stream."
                                   : state_.playback_error_msg.c_str());
        ImGui::PopTextWrapPos();
        ImGui::Separator();
        if (ImGui::Button("Dismiss", ImVec2(120.0f * s, 24.0f * s))) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    render_change_path_modal(pal);
    render_search_help_modal(pal);
    render_metadata_editor_modal(pal);
    ImGui::PopStyleVar(2);
}

// =============================================================================
// SEARCH QUERY REFERENCE MODAL (Help -> Search Query Reference...)
// =============================================================================
void AppWindow::render_search_help_modal(const ThemePalette& pal) {
    const float s = state_.ui_scale;
    if (state_.show_search_help_modal) {
        ImGui::OpenPopup("Search Query Reference");
        state_.show_search_help_modal = false;
    }

    ImGui::SetNextWindowSize(ImVec2(760.0f * s, 0.0f), ImGuiCond_Appearing);
    if (!ImGui::BeginPopupModal("Search Query Reference", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        return;
    }

    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.accent_primary),
                       "Local Media Search & Structured Query Syntax");
    ImGui::Separator();

    ImGui::PushTextWrapPos(720.0f * s);
    ImGui::TextUnformatted(
        "Free-Text Mode (no leading '?'): matches substrings (case-insensitive) across Title, Artist, "
        "Album, Genre, Album Artist, Composer, Publisher, Comment, and Filename.\n"
        "Structured Query Mode (starts with '?'): evaluates one or more exact field clauses left-to-right "
        "(logical AND) separated by '&'. Wrap values with spaces or '&' in quotes (\"...\" or '...') and "
        "escape literal quotes with \\\". Field names ignore case, spaces, hyphens, and underscores.");
    ImGui::PopTextWrapPos();

    ImGui::Spacing();
    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.accent_secondary),
                       "Examples:  ?artist=\"Daft Punk\"&album=\"Discovery\"   |   ?genre=\"Electronic\"&bpm=\"124\"   |   ?key=\"8A\"&ext=\"flac\"");
    ImGui::Spacing();

    static const struct {
        const char* keyword;
        const char* description;
        const char* example;
    } kQueryKeywords[] = {
        {"artist",                   "Exact track artist name (case-insensitive)",                              "?artist=\"Daft Punk\""},
        {"album",                    "Exact album title (case-insensitive)",                                    "?album=\"Discovery\""},
        {"title",                    "Exact track title (case-insensitive)",                                    "?title=\"Aerodynamic\""},
        {"genre",                    "Exact genre tag (case-insensitive)",                                      "?genre=\"Electronic\""},
        {"albumartist",              "Exact album artist tag (also accepts album_artist / album-artist)",       "?albumartist=\"Various Artists\""},
        {"composer",                 "Exact composer credit (case-insensitive)",                                "?composer=\"Thomas Bangalter\""},
        {"publisher / label",        "Exact record label or publisher tag",                                     "?publisher=\"Virgin Records\""},
        {"comment",                  "Exact comment field text (case-insensitive)",                             "?comment=\"Club Edit\""},
        {"year / date",              "Exact 4-digit release year",                                              "?year=\"2001\""},
        {"track / tracknum / tracknumber", "Exact track number on disc",                                        "?track=\"2\""},
        {"disc / discnum / discnumber",    "Exact disc number",                                                 "?disc=\"1\""},
        {"rating",                   "Exact star rating (0 to 5)",                                              "?rating=\"5\""},
        {"bpm",                      "Effective BPM (integer: +/-0.5 tolerance, decimal: +/-0.06 tolerance)",   "?bpm=\"128\" or ?bpm=\"124.5\""},
        {"key / camelot / initialkey", "Camelot code (1A-12B) or musical key (Am, C, F#m, Bb maj)",            "?key=\"8A\" or ?key=\"Am\""},
        {"type / codec",             "Exact audio codec / format name (FLAC, MP3, Ogg Vorbis, Opus, WAV)",      "?type=\"FLAC\""},
        {"ext / extension",          "Exact file extension (leading dot optional)",                             "?ext=\"flac\" or ?ext=\".mp3\""},
        {"filename",                 "Exact filename including extension",                                      "?filename=\"01_Track.flac\""},
        {"filepath / path",          "Exact full canonical file path on disk",                                  "?path=\"/music/track.flac\""}
    };

    if (ImGui::BeginTable("##SearchQueryRefTable", 3,
                          ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg |
                          ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_BordersOuter,
                          ImVec2(730.0f * s, 320.0f * s))) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Keyword / Aliases", ImGuiTableColumnFlags_WidthFixed, 175.0f * s);
        ImGui::TableSetupColumn("Description",       ImGuiTableColumnFlags_WidthStretch, 1.5f);
        ImGui::TableSetupColumn("Example",           ImGuiTableColumnFlags_WidthFixed, 195.0f * s);
        ImGui::TableHeadersRow();

        for (const auto& kw : kQueryKeywords) {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.accent_secondary), "%s", kw.keyword);
            ImGui::TableSetColumnIndex(1);
            ImGui::TextUnformatted(kw.description);
            ImGui::TableSetColumnIndex(2);
            ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.text_secondary), "%s", kw.example);
        }
        ImGui::EndTable();
    }

    ImGui::Separator();
    if (ImGui::Button("Close", ImVec2(120.0f * s, 24.0f * s))) {
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

// =============================================================================
// CHANGE QUEUE ENTRY PATH MODAL (Local Active Queue Entry Only — No DB Writes)
// =============================================================================
void AppWindow::render_change_path_modal(const ThemePalette& pal) {
    const float s = state_.ui_scale;
    auto& cp = state_.change_path_modal;

    if (cp.open_requested) {
        ImGui::OpenPopup("Change Entry Path");
        cp.open_requested = false;
    }

    ImGui::SetNextWindowSize(ImVec2(580.0f * s, 0.0f), ImGuiCond_Appearing);
    if (!ImGui::BeginPopupModal("Change Entry Path", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        return;
    }

    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.accent_primary),
                       "Change Local Active Queue Entry Path");
    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.text_secondary),
                       "Updates only this active queue item without modifying the Media Library database.");
    ImGui::Separator();

    ImGui::Text("Current Path:");
    ImGui::PushTextWrapPos(540.0f * s);
    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.text_secondary),
                       "%s", cp.current_path.empty() ? "(empty)" : cp.current_path.c_str());
    ImGui::PopTextWrapPos();

    ImGui::Spacing();
    ImGui::Text("New Path:");
    ImGui::SetNextItemWidth(455.0f * s);
    bool submit = ImGui::InputText("##ChangeEntryNewPath", cp.new_path, sizeof(cp.new_path),
                                   ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::SameLine();
    if (ImGui::Button("Browse...", ImVec2(82.0f * s, 0.0f))) {
        open_change_path_browse_dialog();
    }

    if (!cp.error_msg.empty()) {
        ImGui::Spacing();
        ImGui::PushTextWrapPos(540.0f * s);
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.vis_peak), "%s", cp.error_msg.c_str());
        ImGui::PopTextWrapPos();
    }

    ImGui::Separator();
    if (ImGui::Button("Apply", ImVec2(110.0f * s, 24.0f * s)) || submit) {
        std::string err;
        if (state_.queue_change_entry_path(cp.queue_pos, cp.new_path, &err)) {
            cp.error_msg.clear();
            ImGui::CloseCurrentPopup();
        } else {
            cp.error_msg = err.empty() ? "Failed to update entry path." : err;
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("Cancel", ImVec2(110.0f * s, 24.0f * s))) {
        cp.error_msg.clear();
        ImGui::CloseCurrentPopup();
    }

    ImGui::EndPopup();
}

// =============================================================================
// TABBED METADATA EDITOR MODAL (Basic Tags | Credits & DJ / ReplayGain | File Properties & Artwork)
// =============================================================================
void AppWindow::render_metadata_editor_modal(const ThemePalette& pal) {
    const float s = state_.ui_scale;
    auto& ed = state_.metadata_editor;

    if (ed.open_requested) {
        ImGui::OpenPopup("Metadata Editor / File Info");
        ed.open_requested = false;
    }

    ImGui::SetNextWindowSize(ImVec2(660.0f * s, 500.0f * s), ImGuiCond_Appearing);
    bool modal_open = true;
    if (!ImGui::BeginPopupModal("Metadata Editor / File Info", &modal_open, ImGuiWindowFlags_None)) {
        ed.is_open = false;
        return;
    }
    ed.is_open = true;

    const size_t n_targets = ed.target_track_indices.size();
    const bool is_batch = (n_targets > 1);
    const UiTrack* single_trk = (!is_batch && n_targets == 1 &&
                                 ed.target_track_indices[0] >= 0 &&
                                 ed.target_track_indices[0] < static_cast<int>(state_.all_tracks.size()))
                                    ? &state_.all_tracks[ed.target_track_indices[0]]
                                    : nullptr;

    // Header summary + Tracked/Untracked status badge
    if (single_trk) {
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.accent_primary),
                           "%s — %s", single_trk->artist.c_str(), single_trk->title.c_str());
    } else {
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.accent_primary),
                           "Batch Editing %zu Tracks", n_targets);
    }

    bool any_overrides = false;
    for (int tidx : ed.target_track_indices) {
        if (tidx >= 0 && tidx < static_cast<int>(state_.all_tracks.size()) &&
            state_.all_tracks[tidx].override_mask != 0u) {
            any_overrides = true;
            break;
        }
    }

    if (ed.all_targets_tracked) {
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.accent_secondary),
                           "%s", any_overrides
                                     ? "[Tracked Library File(s) — DB Overrides Active]"
                                     : "[Tracked Library File(s) — xcmusic.db]");
    } else {
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.vis_peak),
                           "[Untracked / External File(s) — Save to Database & Save Both Disabled]");
    }

    ImGui::Separator();

    const float avail_w = ImGui::GetContentRegionAvail().x;
    const float field_w = std::max(180.0f * s, avail_w - 135.0f * s);
    const float footer_reserve = 92.0f * s;
    const float body_h = std::max(180.0f * s, ImGui::GetContentRegionAvail().y - footer_reserve);

    auto hint_for = [&](uint32_t bit, const char* normal_hint) -> const char* {
        if (is_batch && (ed.multi_value_mask & bit) && !(ed.dirty_field_mask & bit)) {
            return "<multiple values — leave blank to keep>";
        }
        return normal_hint;
    };

    auto labeled_text = [&](const char* label, const char* id, char* buf, size_t buf_sz, uint32_t bit, const char* hint = "") {
        ImGui::AlignTextToFramePadding();
        ImGui::Text("%-14s", label);
        ImGui::SameLine(125.0f * s);
        ImGui::SetNextItemWidth(field_w);
        if (ImGui::InputTextWithHint(id, hint_for(bit, hint), buf, buf_sz)) {
            ed.dirty_field_mask |= bit;
            ed.multi_value_mask &= ~bit;
        }
        if (is_batch && (ed.dirty_field_mask & bit)) {
            ImGui::SameLine();
            ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.accent_primary), "*");
        }
    };

    ImGui::BeginChild("##MetadataTabsRegion", ImVec2(0.0f, body_h), ImGuiChildFlags_None);
    if (ImGui::BeginTabBar("##MetadataEditorTabs")) {
        // ---------------------------------------------------------------------
        // Tab 1: Basic Tags
        // ---------------------------------------------------------------------
        if (ImGui::BeginTabItem("Basic Tags")) {
            ImGui::Dummy(ImVec2(1.0f, 4.0f * s));
            labeled_text("Title:",        "##EdTitle",       ed.title,        sizeof(ed.title),        OVR_TITLE);
            labeled_text("Artist:",       "##EdArtist",      ed.artist,       sizeof(ed.artist),       OVR_ARTIST);
            labeled_text("Album:",        "##EdAlbum",       ed.album,        sizeof(ed.album),        OVR_ALBUM);
            labeled_text("Album Artist:", "##EdAlbumArtist", ed.album_artist, sizeof(ed.album_artist), OVR_ALBUM_ARTIST);
            labeled_text("Genre:",        "##EdGenre",       ed.genre,        sizeof(ed.genre),        OVR_GENRE);

            // Compact numeric row: Year | Track # | Disc #
            ImGui::AlignTextToFramePadding();
            ImGui::Text("%-14s", "Year / # / D:");
            ImGui::SameLine(125.0f * s);
            const float num_w = std::max(60.0f * s, (field_w - 135.0f * s) / 3.0f);
            ImGui::SetNextItemWidth(num_w);
            if (ImGui::InputTextWithHint("##EdYear", hint_for(OVR_YEAR, "Year"), ed.year_str, sizeof(ed.year_str),
                                         ImGuiInputTextFlags_CharsDecimal)) {
                ed.dirty_field_mask |= OVR_YEAR;
                ed.multi_value_mask &= ~OVR_YEAR;
            }
            ImGui::SameLine();
            ImGui::Text("Trk:");
            ImGui::SameLine();
            ImGui::SetNextItemWidth(num_w);
            if (ImGui::InputTextWithHint("##EdTrk", hint_for(OVR_TRACK_NUM, "#"), ed.track_num_str, sizeof(ed.track_num_str),
                                         ImGuiInputTextFlags_CharsDecimal)) {
                ed.dirty_field_mask |= OVR_TRACK_NUM;
                ed.multi_value_mask &= ~OVR_TRACK_NUM;
            }
            ImGui::SameLine();
            ImGui::Text("Disc:");
            ImGui::SameLine();
            ImGui::SetNextItemWidth(num_w);
            if (ImGui::InputTextWithHint("##EdDisc", hint_for(OVR_DISC_NUM, "1"), ed.disc_num_str, sizeof(ed.disc_num_str),
                                         ImGuiInputTextFlags_CharsDecimal)) {
                ed.dirty_field_mask |= OVR_DISC_NUM;
                ed.multi_value_mask &= ~OVR_DISC_NUM;
            }

            // Rating selector (persisted in SQLite tracks table)
            ImGui::AlignTextToFramePadding();
            ImGui::Text("%-14s", "Rating:");
            ImGui::SameLine(125.0f * s);
            ImGui::BeginDisabled(!ed.all_targets_tracked);
            for (int r = 0; r <= 5; ++r) {
                ImGui::PushID(r);
                char r_btn[16];
                if (r == 0) std::snprintf(r_btn, sizeof(r_btn), "Clear");
                else        std::snprintf(r_btn, sizeof(r_btn), "%d*", r);
                const bool active = (!ed.rating_multi_value || ed.rating_dirty) && (ed.rating == r);
                if (active) ImGui::PushStyleColor(ImGuiCol_Button, pal.accent_primary);
                if (ImGui::SmallButton(r_btn)) {
                    ed.rating             = r;
                    ed.rating_dirty       = true;
                    ed.rating_multi_value = false;
                }
                if (active) ImGui::PopStyleColor();
                if (r < 5) ImGui::SameLine();
                ImGui::PopID();
            }
            ImGui::EndDisabled();

            // Multi-line Comment
            ImGui::AlignTextToFramePadding();
            ImGui::Text("%-14s", "Comment:");
            ImGui::SameLine(125.0f * s);
            if (ImGui::InputTextMultiline("##EdComment", ed.comment, sizeof(ed.comment),
                                          ImVec2(field_w, 72.0f * s))) {
                ed.dirty_field_mask |= OVR_COMMENT;
                ed.multi_value_mask &= ~OVR_COMMENT;
            }

            ImGui::EndTabItem();
        }

        // ---------------------------------------------------------------------
        // Tab 2: Credits & DJ / ReplayGain
        // ---------------------------------------------------------------------
        if (ImGui::BeginTabItem("Credits & DJ / ReplayGain")) {
            ImGui::Dummy(ImVec2(1.0f, 4.0f * s));
            labeled_text("Composer:",  "##EdComposer",  ed.composer,  sizeof(ed.composer),  OVR_COMPOSER);
            labeled_text("Publisher:", "##EdPublisher", ed.publisher, sizeof(ed.publisher), OVR_PUBLISHER, "Record Label / Organization");

            ImGui::Separator();
            ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.accent_secondary), "DJ Tempo & Harmonic Key (Authoritative BPM Precedence)");

            ImGui::AlignTextToFramePadding();
            ImGui::Text("%-14s", "BPM (Tag):");
            ImGui::SameLine(125.0f * s);
            ImGui::SetNextItemWidth(130.0f * s);
            if (ImGui::InputTextWithHint("##EdBpm", hint_for(OVR_TAG_BPM, "e.g. 124.0"), ed.bpm_str, sizeof(ed.bpm_str))) {
                ed.dirty_field_mask |= OVR_TAG_BPM;
                ed.multi_value_mask &= ~OVR_TAG_BPM;
                ed.copy_mir_bpm_batch_pending = false;
            }
            ImGui::SameLine();
            if (single_trk) {
                if (single_trk->mir_status == 1 && single_trk->mir_bpm > 0.0f) {
                    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.text_secondary),
                                       "MIR: %.1f BPM", single_trk->mir_bpm);
                } else {
                    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.text_secondary),
                                       "MIR: pending");
                }
            }

            // Explicit Copy MIR nominal_bpm to BPM Tag action
            auto is_blank_str = [](const char* p) {
                if (!p) return true;
                while (*p) {
                    if (!std::isspace(static_cast<unsigned char>(*p))) return false;
                    ++p;
                }
                return true;
            };
            const bool can_copy_mir = single_trk
                                          ? (single_trk->mir_status == 1 && single_trk->mir_bpm > 0.0f && is_blank_str(ed.bpm_str))
                                          : ed.any_missing_bpm_with_mir;
            ImGui::SetCursorPosX(125.0f * s);
            ImGui::BeginDisabled(!can_copy_mir);
            if (ImGui::Button("[Copy MIR nominal_bpm to BPM Tag]")) {
                state_.metadata_editor_copy_mir_bpm();
            }
            ImGui::EndDisabled();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
                ImGui::SetTooltip("Copies AutoDJ MIR-estimated nominal_bpm into the BPM Tag field\n"
                                  "(available when BPM Tag is empty and MIR analysis has completed).");
            }

            ImGui::AlignTextToFramePadding();
            ImGui::Text("%-14s", "Key (Camelot):");
            ImGui::SameLine(125.0f * s);
            ImGui::SetNextItemWidth(130.0f * s);
            if (ImGui::InputTextWithHint("##EdKey", hint_for(OVR_CAMELOT_KEY, "e.g. 8A or Am"), ed.key_str, sizeof(ed.key_str))) {
                ed.dirty_field_mask |= OVR_CAMELOT_KEY;
                ed.multi_value_mask &= ~OVR_CAMELOT_KEY;
            }
            ImGui::SameLine();
            ImGui::SetNextItemWidth(115.0f * s);
            if (ImGui::BeginCombo("##EdKeyCombo", "Pick Key...")) {
                if (ImGui::Selectable("(Clear Key)", false)) {
                    ed.key_str[0] = '\0';
                    ed.dirty_field_mask |= OVR_CAMELOT_KEY;
                    ed.multi_value_mask &= ~OVR_CAMELOT_KEY;
                }
                for (int k = 0; k < 24; ++k) {
                    const char* kname = UiState::camelot_key_name(static_cast<uint8_t>(k));
                    if (ImGui::Selectable(kname, std::strcmp(ed.key_str, kname) == 0)) {
                        std::snprintf(ed.key_str, sizeof(ed.key_str), "%s", kname);
                        ed.dirty_field_mask |= OVR_CAMELOT_KEY;
                        ed.multi_value_mask &= ~OVR_CAMELOT_KEY;
                    }
                }
                ImGui::EndCombo();
            }

            ImGui::Separator();
            ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.accent_secondary), "ReplayGain Loudness Normalization (dB)");

            labeled_text("Track Gain:", "##EdTrkGain", ed.track_gain_str, sizeof(ed.track_gain_str), OVR_TRACK_GAIN, "e.g. -6.42 (blank to clear)");
            labeled_text("Album Gain:", "##EdAlbGain", ed.album_gain_str, sizeof(ed.album_gain_str), OVR_ALBUM_GAIN, "e.g. -5.80 (blank to clear)");

            if (any_overrides && ed.all_targets_tracked) {
                ImGui::Separator();
                if (ImGui::Button("[Clear DB Overrides (Revert to File Tags)]")) {
                    state_.metadata_editor_clear_db_overrides();
                }
            }

            ImGui::EndTabItem();
        }

        // ---------------------------------------------------------------------
        // Tab 3: File Properties & Artwork
        // ---------------------------------------------------------------------
        if (ImGui::BeginTabItem("File Properties & Artwork")) {
            ImGui::Dummy(ImVec2(1.0f, 4.0f * s));
            if (single_trk) {
                const float art_sz = 148.0f * s;
                if (ImGui::BeginTable("##EdFilePropsSplit", 2, ImGuiTableFlags_None)) {
                    ImGui::TableSetupColumn("Art",   ImGuiTableColumnFlags_WidthFixed, art_sz + 14.0f * s);
                    ImGui::TableSetupColumn("Props", ImGuiTableColumnFlags_WidthStretch);
                    ImGui::TableNextRow();
                    ImGui::TableSetColumnIndex(0);

                    ImVec2 art_min = ImGui::GetCursorScreenPos();
                    ImVec2 art_max(art_min.x + art_sz, art_min.y + art_sz);
                    ImDrawList* edl = ImGui::GetWindowDrawList();
                    ImTextureID art_tex = (editor_art_gl_tex_ != 0)
                                              ? static_cast<ImTextureID>(editor_art_gl_tex_)
                                              : ImTextureID_Invalid;
                    draw_album_art_box(edl, art_min, art_max, single_trk, pal, state_.anim_time_sec, false, art_tex);
                    ImGui::Dummy(ImVec2(art_sz, art_sz));
                    if (ed.art_width > 0 && ed.art_height > 0) {
                        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.text_secondary),
                                           "Artwork: %dx%d", ed.art_width, ed.art_height);
                    } else {
                        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.text_secondary),
                                           "No Embedded Art");
                    }

                    ImGui::TableSetColumnIndex(1);
                    ImGui::TextWrapped("Path: %s", single_trk->filepath.c_str());
                    ImGui::Text("Filename:     %s (%s)", single_trk->filename.c_str(), single_trk->extension.c_str());
                    ImGui::Text("Codec Type:   %s", single_trk->codec_type.empty() ? "Unknown" : single_trk->codec_type.c_str());
                    ImGui::Text("Stream:       %d kbps | %d Hz | %d ch | %s",
                                single_trk->bitrate_kbps, single_trk->sample_rate_hz, single_trk->channels,
                                UiState::format_time(single_trk->duration_sec).c_str());
                    ImGui::Text("File Size:    %s (%llu bytes)",
                                UiState::format_file_size(single_trk->file_size_bytes).c_str(),
                                static_cast<unsigned long long>(single_trk->file_size_bytes));
                    ImGui::Text("Track ID:     0x%016llx (%s)",
                                static_cast<unsigned long long>(single_trk->track_id),
                                single_trk->in_library ? "Tracked" : "Untracked");
                    ImGui::Text("File Time:    %s", UiState::format_timestamp(single_trk->mtime).c_str());
                    ImGui::Text("Date Added:   %s", UiState::format_timestamp(single_trk->date_added).c_str());
                    ImGui::Text("Last Updated: %s", UiState::format_timestamp(single_trk->last_updated_at).c_str());
                    ImGui::Text("Played:       %d time(s) (Last: %s)",
                                single_trk->play_count,
                                UiState::format_timestamp(single_trk->last_played_at).c_str());
                    ImGui::Text("AutoDJ MIR:   %s | MIR BPM: %.1f | Key: %s | Beats: %u",
                                single_trk->mir_status == 1 ? "DONE" : (single_trk->mir_status == 2 ? "FAILED" : "PENDING"),
                                single_trk->mir_bpm,
                                UiState::camelot_key_name(single_trk->camelot_key),
                                single_trk->num_beats);
                    ImGui::EndTable();
                }
            } else {
                uint64_t total_sz = 0;
                double total_dur = 0.0;
                size_t tracked_cnt = 0;
                for (int tidx : ed.target_track_indices) {
                    if (tidx >= 0 && tidx < static_cast<int>(state_.all_tracks.size())) {
                        const UiTrack& t = state_.all_tracks[tidx];
                        total_sz += t.file_size_bytes;
                        total_dur += t.duration_sec;
                        if (t.in_library) tracked_cnt++;
                    }
                }
                ImGui::Text("Selected Tracks: %zu (%zu tracked in DB, %zu external)",
                            n_targets, tracked_cnt, n_targets - tracked_cnt);
                ImGui::Text("Combined Size:   %s | Combined Length: %s",
                            UiState::format_file_size(total_sz).c_str(),
                            UiState::format_time(total_dur).c_str());
                ImGui::Separator();
                ImGui::BeginChild("##BatchFileList", ImVec2(0.0f, 160.0f * s), ImGuiChildFlags_Borders);
                for (int tidx : ed.target_track_indices) {
                    if (tidx >= 0 && tidx < static_cast<int>(state_.all_tracks.size())) {
                        const UiTrack& t = state_.all_tracks[tidx];
                        ImGui::BulletText("%s — %s  [%s]", t.artist.c_str(), t.title.c_str(), t.filepath.c_str());
                    }
                }
                ImGui::EndChild();
            }
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }
    ImGui::EndChild();

    // Feedback / Error Area
    ImGui::Separator();
    if (!ed.error_msg.empty()) {
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.vis_peak), "Error: %s", ed.error_msg.c_str());
    } else if (!ed.status_msg.empty()) {
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.accent_secondary), "%s", ed.status_msg.c_str());
    } else {
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.text_secondary),
                           "Choose where to save changes: Database override, Audio File tags, or Both.");
    }

    // Bottom Save Mode Bar: [Save to Database] [Write to File] [Save Both] [Close]
    ImGui::BeginDisabled(!ed.all_targets_tracked);
    if (ImGui::Button("[Save to Database]", ImVec2(150.0f * s, 26.0f * s))) {
        state_.metadata_editor_apply_save(MetadataSaveMode::DatabaseOnly);
    }
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip("%s", ed.all_targets_tracked
                                    ? "Save edits to xcmusic.db override layer without touching files on disk\n(preserved across library rescans)."
                                    : "Disabled: only tracked library files can save metadata to the database.");
    }

    ImGui::SameLine();
    if (ImGui::Button("[Write to File]", ImVec2(130.0f * s, 26.0f * s))) {
        state_.metadata_editor_apply_save(MetadataSaveMode::FileOnly);
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Write tags permanently to audio file(s) via TagLib::FileRef::save()\nand refresh mtime, file size, playback stream, UI, and MPRIS2.");
    }

    ImGui::SameLine();
    ImGui::BeginDisabled(!ed.all_targets_tracked);
    if (ImGui::Button("[Save Both]", ImVec2(120.0f * s, 26.0f * s))) {
        state_.metadata_editor_apply_save(MetadataSaveMode::Both);
    }
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip("%s", ed.all_targets_tracked
                                    ? "Write tags permanently to audio file(s) AND synchronize xcmusic.db."
                                    : "Disabled: only tracked library files support Save Both.");
    }

    ImGui::SameLine();
    if (ImGui::Button("Close", ImVec2(95.0f * s, 26.0f * s))) {
        ed.is_open = false;
        ImGui::CloseCurrentPopup();
    }

    ImGui::EndPopup();
}

void AppWindow::shutdown() {
    state_.scanner.stop();
    if (window_ || gl_context_) {
        state_.save_session_to_db();
    }
    if (gl_context_) {
        if (cover_art_gl_tex_ != 0) {
            GLuint tex = cover_art_gl_tex_;
            glDeleteTextures(1, &tex);
            cover_art_gl_tex_ = 0;
        }
        if (editor_art_gl_tex_ != 0) {
            GLuint tex = editor_art_gl_tex_;
            glDeleteTextures(1, &tex);
            editor_art_gl_tex_ = 0;
        }
        if (spectrogram_gl_tex_ != 0) {
            GLuint tex = spectrogram_gl_tex_;
            glDeleteTextures(1, &tex);
            spectrogram_gl_tex_ = 0;
        }
        aero_glass_.shutdown();
        ImGui_ImplOpenGL3_Shutdown();
        ImGui_ImplSDL3_Shutdown();
        ImGui::DestroyContext();
        SDL_GL_DestroyContext(gl_context_);
        gl_context_ = nullptr;
    }
    wayland_blur_.shutdown();
    if (window_) {
        SDL_DestroyWindow(window_);
        window_ = nullptr;
        SDL_Quit();
    }
}

bool AppWindow::verify_headless_ui_pass(xcm_eq10_t* eq_ptr, AudioEngine* audio_ptr, DatabaseManager* db_ptr) {
    state_.init_defaults(eq_ptr, audio_ptr, db_ptr);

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

    // Exercise all combinations of TopDeckRightTab, WorkspaceTab, LibraryNavNode, ThemeId, UI Scale, and Modals
    const WorkspaceTab ws_tabs[] = {
        WorkspaceTab::MediaLibrary,
        WorkspaceTab::AutoDJ,
        WorkspaceTab::Visualizations,
        WorkspaceTab::BrowserFileInfo
    };
    const TopDeckRightTab td_tabs[] = {
        TopDeckRightTab::Equalizer,
        TopDeckRightTab::Options,
        TopDeckRightTab::ColorThemes
    };
    const LibraryNavNode nav_nodes[] = {
        LibraryNavNode::LocalMedia,
        LibraryNavNode::Playlists,
        LibraryNavNode::Devices,
        LibraryNavNode::History
    };

    for (int i = 0; i < 10; ++i) {
        if (i < 2) {
            state_.workspace_tab = WorkspaceTab::MediaLibrary;
            state_.library_nav   = LibraryNavNode::LocalMedia;
        } else if (i >= 4 && i < 10) {
            // Exercise all 6 decoupled [Visualizations] studio modes on frames 4..9!
            state_.workspace_tab = WorkspaceTab::Visualizations;
            state_.full_vis_mode = static_cast<FullVisMode>(i - 4);
            state_.mini_vis_mode = static_cast<MiniVisMode>(i % 2);
        } else {
            state_.workspace_tab = ws_tabs[(i - 1) % 4];
            state_.library_nav   = nav_nodes[(i - 1) % 4];
        }
        state_.top_deck_tab  = td_tabs[i % 3];
        state_.theme_id      = static_cast<ThemeId>(i % 5); // Includes ThemeId::Windows7Aero!
        state_.aero_tint_preset = i % 5;
        state_.repeat_mode   = static_cast<RepeatMode>(i % 3);
        state_.shuffle_enabled = (i % 2 == 1);
        state_.playlist_collapsed = (i == 5);
        state_.ui_scale_mode = (i == 2) ? 2 : 0; // Test 125% scaling on frame 2
        state_.ui_scale      = compute_effective_ui_scale(io.DisplaySize.x, io.DisplaySize.y);
        if (i == 0) {
            state_.table_column_mask = kAllTrackTableColMask; // Apply all 28 columns on frame 0, read back on frame 1
            state_.tracks_table_layout.visibility_mask = kAllTrackTableColMask;
            state_.tracks_layout_apply_pending = true;
        } else if (i == 1) {
            state_.show_shortcuts_modal = true;
        } else if (i == 2) {
            state_.show_about_modal = true;
        } else if (i == 3 && !state_.all_tracks.empty()) {
            state_.open_metadata_editor_single(0);
        } else if (i == 4 && !state_.queue_track_indices.empty()) {
            state_.open_change_path_modal(0);
        } else if (i == 5) {
            state_.show_search_help_modal = true;
        }
        if (i == 1 || i == 2 || i == 3) {
            state_.transport_play_pause_toggle();
        }
        apply_imgui_theme(state_.theme_id, state_.ui_scale, state_.aero_tint_preset, state_.aero_glass_opacity);
        state_.tick(1.0 / 60.0);

        ThemePalette pal = get_theme_palette(state_.theme_id, state_.aero_tint_preset, state_.aero_glass_opacity);
        ImGui::NewFrame();
        handle_keyboard_shortcuts();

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
            const float s = state_.ui_scale;
            render_title_bar(vp->Size.x, pal);
            render_top_deck(vp->Size.x, pal);
            render_workspace(vp->Size.x, vp->Size.y - std::round(26.0f * s) - std::round(155.0f * s), pal);
            render_modals(pal);

            // Exercise dynamic FreeType rasterization for Latin-Ext, Cyrillic, Japanese, Chinese & Korean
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
                        std::fprintf(stderr, "[AppWindow] Missing glyph for Unicode U+%04X\n", static_cast<unsigned int>(cp));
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

    ImGui::DestroyContext(ctx);
    return true;
}

bool AppWindow::verify_full_table_autofit_headless() {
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

    // Create 100 tracks where rows 0..98 have tiny title "A" and off-screen row 99 has a very long title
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
        ImGui::SetNextWindowSize(ImVec2(800, 220)); // Short viewport: row 99 is far off-screen!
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
                    // Simulate user clicking "Size column to fit" on COL_TITLE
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

} // namespace xcm
