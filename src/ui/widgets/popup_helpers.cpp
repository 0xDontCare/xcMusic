#include "ui/widgets/popup_helpers.hpp"

#include <algorithm>
#include <cmath>
#include <imgui_internal.h>

namespace xcm {

namespace {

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

SubmenuPos compute_aligned_dropdown_pos(SubmenuRect anchor_rect,
                                        float popup_w,
                                        float popup_h,
                                        SubmenuRect outer_bounds,
                                        float border_size,
                                        bool prefer_up) noexcept {
    SubmenuPos out{};
    const float w = std::max(1.0f, popup_w);
    const float h = std::max(1.0f, popup_h);

    // Horizontal: flush left-aligned with parent trigger by default; flip flush right-aligned if clipped
    const float left_aligned_x  = anchor_rect.min_x;
    const float right_aligned_x = anchor_rect.max_x - w;
    const bool fits_left_align  = (left_aligned_x + w <= outer_bounds.max_x) && (left_aligned_x >= outer_bounds.min_x);
    const bool fits_right_align = (right_aligned_x >= outer_bounds.min_x) && (right_aligned_x + w <= outer_bounds.max_x);

    if (fits_left_align) {
        out.x = left_aligned_x;
        out.opened_left = false;
    } else if (fits_right_align) {
        out.x = right_aligned_x;
        out.opened_left = true;
    } else {
        const float space_right = outer_bounds.max_x - anchor_rect.min_x;
        const float space_left  = anchor_rect.max_x - outer_bounds.min_x;
        if (space_right >= space_left) {
            out.x = left_aligned_x;
            out.opened_left = false;
        } else {
            out.x = right_aligned_x;
            out.opened_left = true;
        }
    }
    out.x = std::clamp(out.x, outer_bounds.min_x, std::max(outer_bounds.min_x, outer_bounds.max_x - w));

    // Vertical: open flush below trigger by default (or above when prefer_up), flipping cleanly if clipped
    const float down_y = anchor_rect.max_y - border_size;
    const float up_y   = anchor_rect.min_y - h + border_size;
    const bool fits_down = (down_y + h <= outer_bounds.max_y);
    const bool fits_up   = (up_y >= outer_bounds.min_y);

    if (prefer_up) {
        if (fits_up) {
            out.y = up_y;
            out.opened_up = true;
        } else if (fits_down) {
            out.y = down_y;
            out.opened_up = false;
        } else {
            out.y = std::clamp(up_y, outer_bounds.min_y, std::max(outer_bounds.min_y, outer_bounds.max_y - h));
            out.opened_up = true;
        }
    } else {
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
    }

    out.x = std::floor(out.x);
    out.y = std::floor(out.y);
    return out;
}

bool begin_aligned_submenu(const char* label, bool enabled) {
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
            ImGui::SetNextWindowPos(ImVec2(aligned.x + sz.x * 0.5f, aligned.y + sz.y * 0.5f),
                                    ImGuiCond_Always, ImVec2(0.5f, 0.5f));
        } else {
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

bool begin_aligned_dropdown(const char* popup_id,
                            ImVec2 anchor_min,
                            ImVec2 anchor_max,
                            bool prefer_up,
                            ImGuiWindowFlags extra_flags) {
    ImGuiWindow* window = ImGui::GetCurrentWindow();
    if (!window) {
        return false;
    }

    ImGuiContext& g = *GImGui;
    const ImGuiStyle& style = g.Style;
    const ImGuiID id = window->GetID(popup_id);
    if (!ImGui::IsPopupOpen(id, ImGuiPopupFlags_None)) {
        return false;
    }

    ImGuiWindow* existing_popup = nullptr;
    for (int i = g.BeginPopupStack.Size; i < g.OpenPopupStack.Size; ++i) {
        if (g.OpenPopupStack[i].PopupId == id) {
            existing_popup = g.OpenPopupStack[i].Window;
            break;
        }
    }

    const ImRect r_outer_im = ImGui::GetPopupAllowedExtentRect(existing_popup ? existing_popup : window);
    const SubmenuRect anchor_rect{anchor_min.x, anchor_min.y, anchor_max.x, anchor_max.y};
    const SubmenuRect outer_rect{r_outer_im.Min.x, r_outer_im.Min.y, r_outer_im.Max.x, r_outer_im.Max.y};

    if (existing_popup != nullptr && existing_popup->Size.x > 1.0f && existing_popup->Size.y > 1.0f) {
        const ImVec2 sz = ImGui::CalcWindowNextAutoFitSize(existing_popup);
        const SubmenuPos aligned = compute_aligned_dropdown_pos(
            anchor_rect, sz.x, sz.y, outer_rect, style.WindowBorderSize, prefer_up);
        ImGui::SetNextWindowPos(ImVec2(aligned.x + sz.x * 0.5f, aligned.y + sz.y * 0.5f),
                                ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    } else {
        // Frame-1 pixel-exact pivot anchoring before auto-fit dimensions are cached
        const bool open_up = prefer_up ||
                             ((outer_rect.max_y - anchor_rect.max_y) < 160.0f &&
                              (anchor_rect.min_y - outer_rect.min_y) > (outer_rect.max_y - anchor_rect.max_y));
        const bool align_right = ((outer_rect.max_x - anchor_rect.min_x) < 180.0f &&
                                  (anchor_rect.max_x - outer_rect.min_x) > (outer_rect.max_x - anchor_rect.min_x));
        const float px = align_right ? anchor_rect.max_x : anchor_rect.min_x;
        const float py = open_up
                             ? (anchor_rect.min_y + style.WindowBorderSize)
                             : (anchor_rect.max_y - style.WindowBorderSize);
        ImGui::SetNextWindowPos(ImVec2(std::floor(px), std::floor(py)),
                                ImGuiCond_Always,
                                ImVec2(align_right ? 1.0f : 0.0f, open_up ? 1.0f : 0.0f));
    }

    return ImGui::BeginPopup(popup_id, extra_flags);
}

} // namespace xcm
