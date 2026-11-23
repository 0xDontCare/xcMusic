#include "ui/app_window.hpp"
#include "ui/widgets/table_helpers.hpp"
#include "audio/audio_engine.hpp"
#include "core/version.hpp"

#include <SDL3/SDL_opengl.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <imgui.h>
#include <imgui_internal.h>
#include <imgui_impl_opengl3.h>
#include <imgui_impl_sdl3.h>

namespace xcm {

namespace {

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

} // namespace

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

void AppWindow::open_user_themes_folder() {
    ThemeRegistry::ensure_user_themes_dir();
    const std::string dir = ThemeRegistry::user_themes_dir();
    if (dir.empty()) {
        state_.library_status_msg = "Unable to resolve user themes directory";
        return;
    }
    const std::string uri = build_percent_encoded_file_uri(dir);
    SDL_OpenURL(uri.c_str());
    state_.library_status_msg = "Opened themes folder: " + dir;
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
    ThemeRegistry::instance().ensure_loaded();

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

    // Request translucent framebuffer for Aero / custom glass themes; fall back gracefully if unsupported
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
    apply_imgui_theme(state_.active_theme_key, state_.theme_id, 1.0f,
                      state_.aero_tint_preset, state_.aero_glass_opacity);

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
    if (!state_.spectrogram_dirty &&
        spectrogram_last_theme_key_ == state_.active_theme_key &&
        spectrogram_gl_tex_ != 0) {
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
    static std::vector<uint32_t> rgba_buf(static_cast<size_t>(kW * kH), 0u);

    for (int x = 0; x < kW; ++x) {
        const int hist_col = (state_.spectrogram_write_col + x) % kW;
        const float* col_ptr = &state_.spectrogram_history[static_cast<size_t>(hist_col) * kH];
        for (int y = 0; y < kH; ++y) {
            const int band = (kH - 1) - y; // Row 0 = highest frequency (top), row 63 = lowest (bottom)
            rgba_buf[static_cast<size_t>(y * kW + x)] =
                spectrogram_heatmap_color(col_ptr[band], pal);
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

    const ThemeDefinition& theme_def = ThemeRegistry::instance().resolve(state_.active_theme_key, state_.theme_id);
    apply_imgui_theme(theme_def, state_.ui_scale, state_.aero_tint_preset, state_.aero_glass_opacity);
    ThemePalette pal = resolve_theme_palette(theme_def, state_.aero_tint_preset, state_.aero_glass_opacity);

    // Toggle Wayland compositor backdrop blur (ext_background_effect_v1 / org_kde_kwin_blur)
    // and opaque region seamlessly whenever switching to/from translucent glass themes
    wayland_blur_.update(pal.translucent_window && pal.compositor_blur, win_w, win_h);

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

    ImGui::Render();
    int fb_w = 0, fb_h = 0;
    SDL_GetWindowSizeInPixels(window_, &fb_w, &fb_h);
    glViewport(0, 0, fb_w, fb_h);

    if (pal.translucent_window) {
        // Translucent Wayland/OpenGL premultiplied-alpha composite + optional Kawase frosted glass sheen
        if (pal.kawase_blur && aero_glass_.is_ready()) {
            glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
            glClear(GL_COLOR_BUFFER_BIT);
            aero_glass_.render_backdrop_rgb(
                fb_w, fb_h,
                pal.tint_r, pal.tint_g, pal.tint_b,
                pal.glass_opacity,
                wayland_blur_.has_compositor_blur(),
                cover_art_gl_tex_,
                pal.ambient_cover_refraction,
                static_cast<float>(state_.anim_time_sec));
        } else {
            const float a = std::clamp(pal.glass_opacity * 0.65f, 0.18f, 0.85f);
            glClearColor(pal.tint_r * a, pal.tint_g * a, pal.tint_b * a, a);
            glClear(GL_COLOR_BUFFER_BIT);
        }
    } else {
        // Solid opaque framebuffer clear for non-glass themes (zero desktop bleed-through)
        ImVec4 clear_col = ImGui::ColorConvertU32ToFloat4(pal.bg_main);
        glClearColor(clear_col.x, clear_col.y, clear_col.z, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
    }

    ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
    SDL_GL_SwapWindow(window_);
}

void AppWindow::shutdown() {
    state_.scanner.stop();
    state_.replaygain_scanner.stop();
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
    ThemeRegistry::instance().ensure_loaded();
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

    // Exercise all combinations of TopDeckRightTab (EQ / Options), WorkspaceTab, LibraryNavNode,
    // all loaded INI Themes, UI Scale, and Modals (including Custom Theme Guide)
    const WorkspaceTab ws_tabs[] = {
        WorkspaceTab::MediaLibrary,
        WorkspaceTab::AutoDJ,
        WorkspaceTab::Visualizations,
        WorkspaceTab::BrowserFileInfo
    };
    const TopDeckRightTab td_tabs[] = {
        TopDeckRightTab::Equalizer,
        TopDeckRightTab::Options
    };
    const LibraryNavNode nav_nodes[] = {
        LibraryNavNode::LocalMedia,
        LibraryNavNode::Playlists,
        LibraryNavNode::Devices,
        LibraryNavNode::History
    };
    const auto& loaded_themes = ThemeRegistry::instance().themes();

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
        state_.top_deck_tab  = td_tabs[i % 2];
        if (!loaded_themes.empty()) {
            state_.select_theme_by_key(loaded_themes[static_cast<size_t>(i) % loaded_themes.size()].id);
        } else {
            state_.theme_id = static_cast<ThemeId>(i % 5);
        }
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
        } else if (i == 6) {
            state_.show_theme_help_modal = true;
        }
        if (i == 1 || i == 2 || i == 3) {
            state_.transport_play_pause_toggle();
        }

        const ThemeDefinition& tdef = ThemeRegistry::instance().resolve(state_.active_theme_key, state_.theme_id);
        apply_imgui_theme(tdef, state_.ui_scale, state_.aero_tint_preset, state_.aero_glass_opacity);
        state_.tick(1.0 / 60.0);

        ThemePalette pal = resolve_theme_palette(tdef, state_.aero_tint_preset, state_.aero_glass_opacity);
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
