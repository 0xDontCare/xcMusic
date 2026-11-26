#include "ui/app_window.hpp"
#include "audio/audio_engine.hpp"
#include "core/app_paths.hpp"
#include "core/version.hpp"
#include "platform/platform_desktop.hpp"
#include "platform/platform_fs.hpp"

#include <SDL3/SDL_opengl.h>
#include <SDL3/SDL_opengl_glext.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <imgui.h>
#include <imgui_impl_opengl3.h>
#include <imgui_impl_sdl3.h>
#include <stb_image.h>

namespace xcm {

namespace {

void apply_window_icon_from_assets(SDL_Window* window) {
    if (!window) return;
    namespace fs = std::filesystem;
    std::error_code ec;

    std::vector<fs::path> candidates;
    const std::string exe_dir = executable_directory();
    if (!exe_dir.empty()) {
        const fs::path ed = fs_from_utf8(exe_dir);
        candidates.push_back(ed / "assets" / "icons" / "xcmusic.png");
        candidates.push_back(ed / ".." / "assets" / "icons" / "xcmusic.png");
    }
    candidates.push_back(fs_from_utf8("assets") / "icons" / "xcmusic.png");

    for (const auto& candidate : candidates) {
        if (!fs::is_regular_file(candidate, ec) || ec) {
            ec.clear();
            continue;
        }
        int w = 0, h = 0, ch = 0;
        unsigned char* pixels = nullptr;
        if (std::FILE* fp = fopen_utf8(fs_to_utf8(candidate), "rb")) {
            pixels = stbi_load_from_file(fp, &w, &h, &ch, 4);
            std::fclose(fp);
        }
        if (!pixels || w <= 0 || h <= 0) {
            if (pixels) stbi_image_free(pixels);
            continue;
        }
        SDL_Surface* surf = SDL_CreateSurfaceFrom(w, h, SDL_PIXELFORMAT_RGBA32, pixels, w * 4);
        if (surf) {
            SDL_SetWindowIcon(window, surf);
            SDL_DestroySurface(surf);
        }
        stbi_image_free(pixels);
        return;
    }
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
        std::filesystem::path p = fs_from_utf8(state_.change_path_modal.new_path);
        if (p.has_parent_path() && std::filesystem::is_directory(p.parent_path(), ec)) {
            init_dir = fs_to_utf8(p.parent_path());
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
    const std::string uri = path_to_file_uri(dir);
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
    fs::path p = fs_from_utf8(filepath);
    fs::path canon = fs::weakly_canonical(p, ec);
    std::string abs_path = (ec || canon.empty()) ? filepath : fs_to_utf8(canon);

    // 1. Prefer native desktop file manager selection (Freedesktop FileManager1 on Linux,
    //    SHOpenFolderAndSelectItems / explorer.exe /select on Windows)
    if (xcm_mpris_show_item_in_file_manager(mpris_, abs_path.c_str())) {
        return;
    }

    // 2. Fallback: open parent directory via SDL_OpenURL(file://...)
    fs::path dir_path = fs_from_utf8(abs_path);
    if (!fs::is_directory(dir_path, ec) && dir_path.has_parent_path()) {
        dir_path = dir_path.parent_path();
    }
    std::string uri = path_to_file_uri(fs_to_utf8(dir_path));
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
                     AudioEngine* audio_ptr,
                     DatabaseManager* db_ptr, xcm_mpris_service_t* mpris_ptr) {
    ThemeRegistry::instance().ensure_loaded();

    mpris_ = mpris_ptr;
    state_.init_defaults(audio_ptr, db_ptr);
    state_.mpris_service = mpris_ptr;

    SDL_SetAppMetadata("xcMusic", XCMUSIC_VERSION_STRING, "xcmusic");
    SDL_SetHint(SDL_HINT_APP_ID, "xcmusic");
    if (!SDL_getenv("SDL_VIDEODRIVER")) {
#ifdef _WIN32
        SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "windows");
#else
        SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "wayland,x11");
#endif
    }
    SDL_SetHint(SDL_HINT_QUIT_ON_LAST_WINDOW_CLOSE, "0");

    if (!SDL_Init(SDL_INIT_VIDEO)) {
        std::fprintf(stderr, "[AppWindow] SDL_Init failed: %s\n", SDL_GetError());
        return false;
    }

    const SDL_WindowFlags win_flags = SDL_WINDOW_OPENGL |
                                      SDL_WINDOW_RESIZABLE |
                                      SDL_WINDOW_HIGH_PIXEL_DENSITY |
                                      SDL_WINDOW_BORDERLESS;

    auto try_create_gl_window = [&](bool legacy_gl21) -> bool {
        SDL_GL_ResetAttributes();
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS, 0);
        if (legacy_gl21) {
            SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, 0);
            SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 2);
            SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 1);
        } else {
            SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
            SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
            SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
        }
        SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
        SDL_GL_SetAttribute(SDL_GL_RED_SIZE, 8);
        SDL_GL_SetAttribute(SDL_GL_GREEN_SIZE, 8);
        SDL_GL_SetAttribute(SDL_GL_BLUE_SIZE, 8);
        SDL_GL_SetAttribute(SDL_GL_ALPHA_SIZE, 8);
        SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 24);
        SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 8);

        window_ = SDL_CreateWindow(title, width, height, win_flags | SDL_WINDOW_TRANSPARENT);
        if (window_) {
            window_transparent_ = true;
        } else {
            window_transparent_ = false;
            window_ = SDL_CreateWindow(title, width, height, win_flags);
        }
        if (!window_) {
            return false;
        }

        gl_context_ = SDL_GL_CreateContext(window_);
        if (!gl_context_) {
            SDL_DestroyWindow(window_);
            window_ = nullptr;
            return false;
        }
        SDL_GL_MakeCurrent(window_, gl_context_);

        const char* ver_str = reinterpret_cast<const char*>(glGetString(GL_VERSION));
        int parsed_major = 0, parsed_minor = 0;
        if (ver_str) {
            // Skip optional "OpenGL ES " prefix if any driver reports it
            const char* p = ver_str;
            while (*p && (*p < '0' || *p > '9')) ++p;
            std::sscanf(p, "%d.%d", &parsed_major, &parsed_minor);
        }
        // Reject unaccelerated OpenGL 1.1 GDI Generic if GL 2.1+ shaders are absent
        if (parsed_major < 2) {
            SDL_GL_DestroyContext(gl_context_);
            gl_context_ = nullptr;
            SDL_DestroyWindow(window_);
            window_ = nullptr;
            return false;
        }
        if (!legacy_gl21 && (parsed_major < 3 || (parsed_major == 3 && parsed_minor < 3))) {
            // Driver returned a pre-3.3 context; switch cleanly to GL 2.1 (#version 120) mode
            gl21_fallback_active_ = true;
        } else {
            gl21_fallback_active_ = legacy_gl21;
        }
        return true;
    };

    const char* force_gl21_env = std::getenv("XCMUSIC_FORCE_GL21");
    const bool  force_gl21     = (force_gl21_env && force_gl21_env[0] == '1');

    bool gl_ok = false;
    if (!force_gl21) {
        gl_ok = try_create_gl_window(false);
    }
    if (!gl_ok) {
        gl_ok = try_create_gl_window(true);
    }
    if (!gl_ok || !window_ || !gl_context_) {
        std::fprintf(stderr, "[AppWindow] Failed to create OpenGL 3.3 Core or OpenGL 2.1 context: %s\n",
                     SDL_GetError());
        return false;
    }

    SDL_SetWindowMinimumSize(window_, 980, 600);
    SDL_SetWindowHitTest(window_, &AppWindow::hit_test_callback, this);
    apply_window_icon_from_assets(window_);
    desktop_attach_main_window(mpris_, window_);

    SDL_GL_SetSwapInterval(1);

    const char* glsl_version = gl21_fallback_active_ ? "#version 120" : "#version 330 core";
    const char* gl_ver_str   = reinterpret_cast<const char*>(glGetString(GL_VERSION));
    const char* gl_ren_str   = reinterpret_cast<const char*>(glGetString(GL_RENDERER));
    std::fprintf(stderr, "[AppWindow] OpenGL active: %s (%s) [GLSL %s]\n",
                 gl_ver_str ? gl_ver_str : "unknown",
                 gl_ren_str ? gl_ren_str : "unknown",
                 glsl_version);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr; // Keep deterministic fixed layout matching prototype

    configure_multilingual_fonts(13.0f);
    apply_imgui_theme(state_.active_theme_key, state_.theme_id, 1.0f,
                      state_.aero_tint_preset, state_.aero_glass_opacity);

    ImGui_ImplSDL3_InitForOpenGL(window_, gl_context_);
    if (!ImGui_ImplOpenGL3_Init(glsl_version)) {
        std::fprintf(stderr, "[AppWindow] ImGui_ImplOpenGL3_Init(%s) failed.\n", glsl_version);
        shutdown();
        return false;
    }

    wayland_blur_.init(window_);
    aero_glass_.init(gl21_fallback_active_);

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

void AppWindow::update_viewer_art_texture() {
    auto& vw = state_.album_art_viewer;
    if (!gl_context_ || !vw.art_dirty) {
        return;
    }
    vw.art_dirty = false;

    if (vw.rgba.empty() || vw.width <= 0 || vw.height <= 0) {
        if (viewer_art_gl_tex_ != 0) {
            GLuint tex = viewer_art_gl_tex_;
            glDeleteTextures(1, &tex);
            viewer_art_gl_tex_ = 0;
        }
        return;
    }

    if (viewer_art_gl_tex_ == 0) {
        GLuint tex = 0;
        glGenTextures(1, &tex);
        viewer_art_gl_tex_ = tex;
    }

    glBindTexture(GL_TEXTURE_2D, viewer_art_gl_tex_);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA,
                 vw.width, vw.height,
                 0, GL_RGBA, GL_UNSIGNED_BYTE, vw.rgba.data());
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
            update_viewer_art_texture();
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
    desktop_detach_main_window(mpris_);
    mpris_ = nullptr;
    state_.mpris_service = nullptr;

    state_.stop_background_workers();
    if (window_ || gl_context_) {
        state_.save_session_to_db(true);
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
        if (viewer_art_gl_tex_ != 0) {
            GLuint tex = viewer_art_gl_tex_;
            glDeleteTextures(1, &tex);
            viewer_art_gl_tex_ = 0;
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

} // namespace xcm
