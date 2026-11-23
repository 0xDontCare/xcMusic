#pragma once

#include "db/database.hpp"
#include "ui/ui_state.hpp"

#include <cstdint>
#include <imgui.h>
#include <imgui_internal.h>

namespace xcm {

void sync_imgui_table_layout(DbTableLayout& layout,
                             bool& apply_pending,
                             int col_count,
                             float ui_scale,
                             uint64_t required_visible_mask);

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

float measure_artist_table_column_width(const UiState& state, int col_id);
float measure_album_table_column_width(const UiState& state, int col_id);
float measure_track_table_column_width(const UiState& state, int col_id);

} // namespace xcm
