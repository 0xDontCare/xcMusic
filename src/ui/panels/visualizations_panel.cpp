#include "ui/app_window.hpp"

#include <algorithm>
#include <cmath>
#include <imgui.h>

namespace xcm {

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
            ImGui::PushStyleColor(ImGuiCol_Text,   pal.text_on_accent);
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

} // namespace xcm
