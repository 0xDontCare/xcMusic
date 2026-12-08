#include "ui/app_window.hpp"
#include "audio/audio_engine.hpp"
#include "core/app_paths.hpp"
#include "core/version.hpp"
#include "platform/platform_desktop.hpp"
#include "platform/platform_fs.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>

namespace xcm {

AppWindow::~AppWindow() {
    shutdown();
}

void AppWindow::open_user_themes_folder() {
    ThemeRegistry::ensure_user_themes_dir();
    const std::string dir = ThemeRegistry::user_themes_dir();
    if (dir.empty()) {
        state_.library_status_msg = "Unable to resolve user themes directory";
        return;
    }
#ifdef _WIN32
    open_url_or_path_utf8(dir);
#else
    open_url_or_path_utf8(path_to_file_uri(dir));
#endif
    state_.library_status_msg = "Opened themes folder: " + dir;
}

void AppWindow::open_user_manual() {
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path exe_dir = fs_from_utf8(executable_directory());
    const fs::path candidates[] = {
        exe_dir / "manual.html",
        exe_dir / "docs" / "manual.html",
        exe_dir.parent_path() / "docs" / "manual.html",
        exe_dir.parent_path().parent_path() / "docs" / "manual.html",
        fs_from_utf8("docs/manual.html"),
        fs_from_utf8("manual.html")
    };

    for (const auto& cand : candidates) {
        if (!cand.empty() && fs::is_regular_file(cand, ec)) {
            fs::path canon = fs::weakly_canonical(cand, ec);
            const std::string abs_path = (ec || canon.empty()) ? fs_to_utf8(cand) : fs_to_utf8(canon);
#ifdef _WIN32
            open_url_or_path_utf8(abs_path);
#else
            open_url_or_path_utf8(path_to_file_uri(abs_path));
#endif
            state_.library_status_msg = "Opened User Manual in default browser.";
            return;
        }
    }
    state_.library_status_msg = "User Manual (manual.html) not found alongside xcMusic.";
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
    fs::path p = fs_from_utf8(filepath);
    fs::path canon = fs::weakly_canonical(p, ec);
    std::string abs_path = (ec || canon.empty()) ? filepath : fs_to_utf8(canon);

    // 1. Prefer native desktop file manager selection (Freedesktop FileManager1 on Linux,
    //    SHOpenFolderAndSelectItems / explorer.exe /select on Windows)
    if (xcm_mpris_show_item_in_file_manager(mpris_, abs_path.c_str())) {
        return;
    }

    // 2. Fallback: open parent directory in OS file manager
    fs::path dir_path = fs_from_utf8(abs_path);
    if (!fs::is_directory(dir_path, ec) && dir_path.has_parent_path()) {
        dir_path = dir_path.parent_path();
    }
#ifdef _WIN32
    open_url_or_path_utf8(fs_to_utf8(dir_path));
#else
    open_url_or_path_utf8(path_to_file_uri(fs_to_utf8(dir_path)));
#endif
}

float AppWindow::compute_effective_ui_scale(float vp_w, float vp_h) const {
    switch (state_.ui_scale_mode) {
        case 6: return 0.75f;
        case 7: return 0.85f;
        case 8: return 0.90f;
        case 1: return 1.00f;
        case 2: return 1.25f;
        case 3: return 1.50f;
        case 4: return 1.75f;
        case 5: return 2.00f;
        case 0:
        default: {
            float dpi_scale = backend_display_dpi_scale();
            if (dpi_scale <= 0.1f) dpi_scale = 1.0f;

            // High-DPI / High-Resolution upscale (1440p / 4K)
            if (dpi_scale > 1.05f || vp_h >= 1150.0f || vp_w >= 2000.0f) {
                float res_scale = 1.0f;
                if (vp_h >= 1150.0f || vp_w >= 2000.0f) {
                    res_scale = std::min(vp_w / 1480.0f, vp_h / 900.0f);
                    res_scale = std::round(res_scale * 20.0f) / 20.0f;
                }
                return std::clamp(std::max(dpi_scale, res_scale), 1.0f, 2.25f);
            }

            // Compact / Legacy Low-Resolution downscale (e.g. 1280x800 WXGA -> 0.85..0.90x, 1024x768 XGA -> 0.75..0.80x)
            if (vp_w > 100.0f && vp_h > 100.0f && (vp_w < 1340.0f || vp_h < 810.0f)) {
                float compact = std::min(vp_w / 1310.0f, vp_h / 880.0f);
                compact = std::round(compact * 20.0f) / 20.0f; // Clean 5% steps (0.75, 0.80, 0.85, 0.90, 0.95)
                return std::clamp(compact, 0.75f, 1.0f);
            }
            return 1.0f;
        }
    }
}

bool AppWindow::init(const char* title, int width, int height,
                     AudioEngine* audio_ptr,
                     DatabaseManager* db_ptr,
                     xcm_mpris_service_t* mpris_ptr) {
    ThemeRegistry::instance().ensure_loaded();

    mpris_ = mpris_ptr;
    state_.init_defaults(audio_ptr, db_ptr);
    state_.mpris_service = mpris_ptr;

    if (!backend_init(title, width, height)) {
        return false;
    }

    running_ = true;
    return true;
}

int AppWindow::run_loop() {
    return backend_run_loop();
}

void AppWindow::destroy_all_gpu_textures() {
    backend_destroy_texture(cover_art_tex_);
    backend_destroy_texture(editor_art_tex_);
    backend_destroy_texture(viewer_art_tex_);
    backend_destroy_texture(spectrogram_tex_);
    spectrogram_tex_w_ = 0;
    spectrogram_tex_h_ = 0;
}

void AppWindow::sync_gpu_textures_and_hibernation() {
    if (!backend_) return;

    // 1. Playing Track Cover Art
    if (state_.cover_art_dirty) {
        state_.cover_art_dirty = false;
        if (state_.cover_art_rgba.empty() || state_.cover_art_width <= 0 || state_.cover_art_height <= 0) {
            backend_destroy_texture(cover_art_tex_);
        } else {
            cover_art_tex_ = backend_upload_rgba_texture(
                cover_art_tex_, state_.cover_art_width, state_.cover_art_height,
                state_.cover_art_rgba.data(), false);
            // Release CPU RGBA copy once uploaded to GPU texture (width/height stay valid for aspect ratio)
            std::vector<uint8_t>().swap(state_.cover_art_rgba);
        }
    }

    // 2. Metadata Editor Artwork (hibernate GPU texture immediately when modal closes)
    auto& ed = state_.metadata_editor;
    if (!ed.is_open && editor_art_tex_ != ImTextureID_Invalid) {
        backend_destroy_texture(editor_art_tex_);
        std::vector<uint8_t>().swap(ed.art_rgba);
    } else if (ed.art_dirty) {
        ed.art_dirty = false;
        if (ed.art_rgba.empty() || ed.art_width <= 0 || ed.art_height <= 0) {
            backend_destroy_texture(editor_art_tex_);
        } else {
            editor_art_tex_ = backend_upload_rgba_texture(
                editor_art_tex_, ed.art_width, ed.art_height, ed.art_rgba.data(), false);
            std::vector<uint8_t>().swap(ed.art_rgba);
        }
    }

    // 3. Full-Resolution Album Art Viewer (hibernate GPU texture immediately when viewer closes)
    auto& vw = state_.album_art_viewer;
    if (!vw.is_open && viewer_art_tex_ != ImTextureID_Invalid) {
        backend_destroy_texture(viewer_art_tex_);
    } else if (vw.art_dirty) {
        vw.art_dirty = false;
        if (vw.rgba.empty() || vw.width <= 0 || vw.height <= 0) {
            backend_destroy_texture(viewer_art_tex_);
        } else {
            viewer_art_tex_ = backend_upload_rgba_texture(
                viewer_art_tex_, vw.width, vw.height, vw.rgba.data(), false);
            // Free up to 10 MB (1600x1600x4) of CPU RAM immediately after GPU texture upload
            std::vector<uint8_t>().swap(vw.rgba);
        }
    }

    // 4. Scrolling Waterfall Spectrogram (hibernate GPU texture whenever Spectrogram mode is inactive)
    const bool spec_active = (state_.workspace_tab == WorkspaceTab::Visualizations &&
                              state_.full_vis_mode == FullVisMode::Spectrogram);
    if (!spec_active) {
        if (spectrogram_tex_ != ImTextureID_Invalid) {
            backend_destroy_texture(spectrogram_tex_);
            spectrogram_tex_w_ = 0;
            spectrogram_tex_h_ = 0;
        }
        return;
    }

    if (!state_.spectrogram_dirty &&
        spectrogram_last_theme_key_ == state_.active_theme_key &&
        spectrogram_tex_ != ImTextureID_Invalid) {
        return;
    }
    if (state_.spectrogram_history.size() != static_cast<size_t>(UiState::kSpectrogramCols * 64)) {
        return;
    }

    state_.spectrogram_dirty    = false;
    spectrogram_last_theme_key_ = state_.active_theme_key;

    const ThemePalette pal = get_theme_palette(
        state_.active_theme_key, state_.theme_id, state_.aero_tint_preset, state_.aero_glass_opacity);

    constexpr int kW = UiState::kSpectrogramCols;
    constexpr int kH = 64;
    std::vector<uint32_t> rgba_buf(static_cast<size_t>(kW * kH), 0u);

    for (int x = 0; x < kW; ++x) {
        const int hist_col = (state_.spectrogram_write_col + x) % kW;
        const float* col_ptr = &state_.spectrogram_history[static_cast<size_t>(hist_col) * kH];
        for (int y = 0; y < kH; ++y) {
            const int band = (kH - 1) - y;
            rgba_buf[static_cast<size_t>(y * kW + x)] =
                spectrogram_heatmap_color(col_ptr[band], pal);
        }
    }

    const bool can_sub_update = (spectrogram_tex_ != ImTextureID_Invalid &&
                                 spectrogram_tex_w_ == kW && spectrogram_tex_h_ == kH);
    spectrogram_tex_ = backend_upload_rgba_texture(
        spectrogram_tex_, kW, kH, reinterpret_cast<const uint8_t*>(rgba_buf.data()), can_sub_update);
    spectrogram_tex_w_ = kW;
    spectrogram_tex_h_ = kH;
}

void AppWindow::request_window_close_or_tray() {
    if (state_.close_to_tray) {
        window_hidden_to_tray_ = true;
        backend_set_window_visible(false);
        if (state_.audio_engine) {
            state_.audio_engine->set_visualizer_active(false);
        }
        state_.save_session_to_db();
        release_unused_process_memory();
    } else {
        running_ = false;
    }
}

void AppWindow::restore_from_tray() {
    window_hidden_to_tray_ = false;
    if (state_.audio_engine) {
        state_.audio_engine->set_visualizer_active(true);
    }
    backend_set_window_visible(true);
}

void AppWindow::enqueue_launch_paths(const std::vector<std::string>& paths) {
    if (paths.empty()) return;
    namespace fs = std::filesystem;
    std::error_code ec;
    bool played_first = false;
    for (const std::string& p : paths) {
        if (p.empty()) continue;
        const fs::path fp = fs_from_utf8(p);
        if (fs::is_directory(fp, ec)) {
            const size_t before_sz = state_.queue_track_indices.size();
            if (state_.add_directory_to_queue(p) > 0 && !played_first) {
                state_.queue_jump_to(static_cast<int>(before_sz));
                played_first = true;
            }
        } else if (fs::is_regular_file(fp, ec)) {
            if (state_.enqueue_external_file(p, !played_first) >= 0) {
                played_first = true;
            }
        }
    }
}

void AppWindow::process_single_instance_ipc() {
    if (!single_instance_) return;
    auto messages = single_instance_->poll_messages();
    if (messages.empty()) return;

    bool should_activate = false;
    std::vector<std::string> combined_paths;
    for (auto& m : messages) {
        if (m.activate_window) {
            should_activate = true;
        }
        for (auto& p : m.launch_paths) {
            combined_paths.push_back(std::move(p));
        }
    }
    if (!combined_paths.empty()) {
        enqueue_launch_paths(combined_paths);
    }
    if (should_activate) {
        restore_from_tray();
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
        if (io.KeyShift) {
            open_user_manual();
        } else {
            state_.workspace_tab = WorkspaceTab::MediaLibrary;
        }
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

void AppWindow::build_ui_frame(const ThemePalette& pal) {
    handle_keyboard_shortcuts();

    const ImGuiViewport* vp = ImGui::GetMainViewport();

#ifdef _WIN32
    // When running Windows 7 Aero Glass without OS DWM blur (e.g. Classic/Basic theme or VM),
    // render a lightweight zero-FBO frosted Aero gradient + optional subtle cover-art wash.
    if (pal.translucent_window && !wayland_blur_.has_compositor_blur()) {
        ImDrawList* bg = ImGui::GetBackgroundDrawList();
        const float op = std::clamp(pal.glass_opacity, 0.25f, 0.90f);
        auto col_u32 = [](float r, float g, float b, float a) -> ImU32 {
            return ImGui::ColorConvertFloat4ToU32(ImVec4(
                std::clamp(r, 0.0f, 1.0f),
                std::clamp(g, 0.0f, 1.0f),
                std::clamp(b, 0.0f, 1.0f),
                std::clamp(a, 0.0f, 1.0f)));
        };
        const ImU32 c_top = col_u32(pal.tint_r * 0.58f + 0.14f, pal.tint_g * 0.66f + 0.18f, pal.tint_b * 0.76f + 0.22f, 1.0f);
        const ImU32 c_bot = col_u32(pal.tint_r * 0.34f + 0.06f, pal.tint_g * 0.42f + 0.09f, pal.tint_b * 0.52f + 0.14f, 1.0f);
        bg->AddRectFilledMultiColor(vp->Pos, ImVec2(vp->Pos.x + vp->Size.x, vp->Pos.y + vp->Size.y),
                                    c_top, c_top, c_bot, c_bot);
        if (pal.ambient_cover_refraction && cover_art_tex_ != ImTextureID_Invalid) {
            bg->AddImage(cover_art_tex_,
                         vp->Pos,
                         ImVec2(vp->Pos.x + vp->Size.x, vp->Pos.y + vp->Size.y),
                         ImVec2(0.15f, 0.15f), ImVec2(0.85f, 0.85f),
                         IM_COL32(255, 255, 255, static_cast<int>(std::round(op * 42.0f))));
        }
    }
#endif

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

        render_title_bar(total_w, pal);
        render_top_deck(total_w, pal);

        const float workspace_h = std::max(100.0f, total_h - tb_h - deck_h);
        render_workspace(total_w, workspace_h, pal);
        render_modals(pal);

        ImDrawList* fg = ImGui::GetForegroundDrawList();
        if (pal.double_bevel) {
            draw_aero_glass_bevel(fg, vp->Pos, ImVec2(vp->Pos.x + total_w, vp->Pos.y + total_h),
                                  std::round(pal.window_rounding * s), false, false,
                                  pal.bevel_inner_color, pal.bevel_outer_color);
        } else {
            fg->AddRect(vp->Pos, ImVec2(vp->Pos.x + total_w, vp->Pos.y + total_h), pal.border_strong, 0.0f, 0, 2.0f);
        }
    }
    ImGui::End();
    ImGui::PopStyleVar(2);

    any_popup_open_ = ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId);
}

void AppWindow::shutdown() {
    desktop_detach_main_window(mpris_);
    mpris_ = nullptr;
    state_.mpris_service = nullptr;

    state_.stop_background_workers();
    if (backend_) {
        state_.save_session_to_db(true);
    }
    backend_shutdown();
}

} // namespace xcm
