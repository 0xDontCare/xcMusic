#pragma once

#include <imgui.h>

namespace xcm {

struct SubmenuRect {
    float min_x = 0.0f;
    float min_y = 0.0f;
    float max_x = 0.0f;
    float max_y = 0.0f;
};

struct SubmenuPos {
    float x           = 0.0f;
    float y           = 0.0f;
    bool  opened_left = false;
    bool  opened_up   = false;
};

/**
 * Computes flush parent-aligned submenu placement inside a vertical menu:
 *  - Opens to the right of the parent menu by default; flips left if horizontal space is constrained.
 *  - Aligns its first entry with the parent item by default; flips upward aligning its last entry
 *    with the parent item if vertical space below is constrained.
 */
SubmenuPos compute_aligned_submenu_pos(SubmenuRect parent_win,
                                       SubmenuRect parent_item,
                                       float submenu_w,
                                       float submenu_h,
                                       SubmenuRect outer_bounds,
                                       float window_pad_y,
                                       float border_size) noexcept;

/**
 * Computes flush parent-aligned dropdown placement anchored to a trigger button or toolbar item:
 *  - Opens directly below the anchor button by default (or above when `prefer_up` is true),
 *    automatically flipping vertically when space on the preferred side is constrained.
 *  - Left-aligns flush with the anchor's left edge by default, automatically right-aligning
 *    flush with the anchor's right edge when horizontal space to the right is constrained.
 */
SubmenuPos compute_aligned_dropdown_pos(SubmenuRect anchor_rect,
                                        float popup_w,
                                        float popup_h,
                                        SubmenuRect outer_bounds,
                                        float border_size,
                                        bool prefer_up = false) noexcept;

/**
 * Vertical submenu widget with flush parent-item alignment (right/left & down/up flipping).
 * Close with `ImGui::EndMenu()` when it returns true.
 */
bool begin_aligned_submenu(const char* label, bool enabled = true);

/**
 * Button/toolbar-anchored dropdown popup with flush parent alignment (below/above & left/right flipping).
 * Open via `ImGui::OpenPopup(popup_id)` and close with `ImGui::EndPopup()` when it returns true.
 */
bool begin_aligned_dropdown(const char* popup_id,
                            ImVec2 anchor_min,
                            ImVec2 anchor_max,
                            bool prefer_up = false,
                            ImGuiWindowFlags extra_flags = 0);

} // namespace xcm
