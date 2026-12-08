#ifndef _WIN32

#include "ui/app_window.hpp"
#include "audio/audio_engine.hpp"
#include "core/app_paths.hpp"
#include "core/version.hpp"
#include "platform/platform_desktop.hpp"
#include "platform/platform_fs.hpp"

#include <SDL3/SDL.h>
#include <SDL3/SDL_opengl.h>
#include <SDL3/SDL_opengl_glext.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <imgui.h>
#include <imgui_impl_opengl3.h>
#include <imgui_impl_sdl3.h>
#include <stb_image.h>

namespace xcm {

struct AppWindow::PlatformBackend {
    SDL_Window*       window                = nullptr;
    SDL_GLContext     gl_context            = nullptr;
    AeroGlassRenderer aero_glass{};
    bool              window_transparent    = false;
    bool              gl21_fallback_active  = false;
};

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

struct SdlDialogCallbackCtx {
    std::mutex*               mtx        = nullptr;
    std::vector<std::string>* out_list   = nullptr;
    std::string*              out_single = nullptr;
};

void SDLCALL on_sdl_multi_dialog(void* userdata, const char* const* filelist, int /*filter*/) {
    auto* ctx = static_cast<SdlDialogCallbackCtx*>(userdata);
    if (!ctx || !filelist || !ctx->mtx || !ctx->out_list) return;
    std::lock_guard<std::mutex> lock(*ctx->mtx);
    for (size_t i = 0; filelist[i] != nullptr; ++i) {
        if (filelist[i][0] != '\0') {
            ctx->out_list->emplace_back(filelist[i]);
        }
    }
}

void SDLCALL on_sdl_single_dialog(void* userdata, const char* const* filelist, int /*filter*/) {
    auto* ctx = static_cast<SdlDialogCallbackCtx*>(userdata);
    if (!ctx || !filelist || !filelist[0] || filelist[0][0] == '\0' || !ctx->mtx || !ctx->out_single) return;
    std::lock_guard<std::mutex> lock(*ctx->mtx);
    *ctx->out_single = filelist[0];
}

} // namespace

void AppWindow::open_add_files_dialog() {
    if (!backend_ || !backend_->window) return;
    static const SDL_DialogFileFilter kFilters[] = {
        {"Audio Files", "flac;mp3;ogg;opus;wav;m4a;aac;wv;aiff;aif;mp4;oga"},
        {"All Files",   "*"}
    };
    static SdlDialogCallbackCtx ctx{};
    ctx.mtx      = &pending_dialog_mutex_;
    ctx.out_list = &pending_add_files_;
    const char* default_loc = !state_.browser_current_dir.empty()
                                  ? state_.browser_current_dir.c_str()
                                  : nullptr;
    SDL_ShowOpenFileDialog(on_sdl_multi_dialog, &ctx, backend_->window, kFilters, 2, default_loc, true);
}

void AppWindow::open_add_folder_dialog() {
    if (!backend_ || !backend_->window) return;
    static SdlDialogCallbackCtx ctx{};
    ctx.mtx      = &pending_dialog_mutex_;
    ctx.out_list = &pending_add_dirs_;
    const char* default_loc = !state_.browser_current_dir.empty()
                                  ? state_.browser_current_dir.c_str()
                                  : nullptr;
    SDL_ShowOpenFolderDialog(on_sdl_multi_dialog, &ctx, backend_->window, default_loc, true);
}

void AppWindow::open_change_path_browse_dialog() {
    if (!backend_ || !backend_->window) return;
    static const SDL_DialogFileFilter kFilters[] = {
        {"Audio Files", "flac;mp3;ogg;opus;wav;m4a;aac;wv;aiff;aif;mp4;oga"},
        {"All Files",   "*"}
    };
    static SdlDialogCallbackCtx ctx{};
    ctx.mtx        = &pending_dialog_mutex_;
    ctx.out_single = &pending_change_path_file_;
    std::string init_dir = state_.browser_current_dir;
    if (state_.change_path_modal.new_path[0] != '\0') {
        std::error_code ec;
        std::filesystem::path p = fs_from_utf8(state_.change_path_modal.new_path);
        if (p.has_parent_path() && std::filesystem::is_directory(p.parent_path(), ec)) {
            init_dir = fs_to_utf8(p.parent_path());
        }
    }
    const char* default_loc = !init_dir.empty() ? init_dir.c_str() : nullptr;
    SDL_ShowOpenFileDialog(on_sdl_single_dialog, &ctx, backend_->window, kFilters, 2, default_loc, false);
}

void AppWindow::minimize_window() {
    if (backend_ && backend_->window) {
        SDL_MinimizeWindow(backend_->window);
    }
}

void AppWindow::toggle_maximize_window() {
    if (!backend_ || !backend_->window) return;
    if (SDL_GetWindowFlags(backend_->window) & SDL_WINDOW_MAXIMIZED) {
        SDL_RestoreWindow(backend_->window);
    } else {
        SDL_MaximizeWindow(backend_->window);
    }
}

bool AppWindow::is_window_maximized() const noexcept {
    if (!backend_ || !backend_->window) return false;
    return (SDL_GetWindowFlags(backend_->window) & SDL_WINDOW_MAXIMIZED) != 0;
}

void AppWindow::backend_set_window_visible(bool visible) {
    if (!backend_ || !backend_->window) return;
    if (visible) {
        SDL_ShowWindow(backend_->window);
        if (SDL_GetWindowFlags(backend_->window) & SDL_WINDOW_MINIMIZED) {
            SDL_RestoreWindow(backend_->window);
        }
        SDL_RaiseWindow(backend_->window);
    } else {
        SDL_HideWindow(backend_->window);
    }
}

float AppWindow::backend_display_dpi_scale() const noexcept {
    if (!backend_ || !backend_->window) return 1.0f;
    float s = SDL_GetWindowDisplayScale(backend_->window);
    return (s > 0.1f) ? s : 1.0f;
}

ImTextureID AppWindow::backend_upload_rgba_texture(ImTextureID existing,
                                                   int w,
                                                   int h,
                                                   const uint8_t* rgba_pixels,
                                                   bool dynamic_update) {
    if (!backend_ || !backend_->gl_context || !rgba_pixels || w <= 0 || h <= 0) {
        return existing;
    }
    GLuint tex = (existing != ImTextureID_Invalid) ? static_cast<GLuint>(existing) : 0u;
    const bool is_new = (tex == 0u);
    if (is_new) {
        glGenTextures(1, &tex);
    }
    glBindTexture(GL_TEXTURE_2D, tex);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    if (is_new || !dynamic_update) {
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba_pixels);
    } else {
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, rgba_pixels);
    }
    glBindTexture(GL_TEXTURE_2D, 0);
    return static_cast<ImTextureID>(tex);
}

void AppWindow::backend_destroy_texture(ImTextureID& tex) {
    if (tex != ImTextureID_Invalid && backend_ && backend_->gl_context) {
        GLuint gl_id = static_cast<GLuint>(tex);
        glDeleteTextures(1, &gl_id);
    }
    tex = ImTextureID_Invalid;
}

bool AppWindow::backend_init(const char* title, int width, int height) {
    SDL_SetAppMetadata("xcMusic", XCMUSIC_VERSION_STRING, "xcmusic");
    SDL_SetHint(SDL_HINT_APP_ID, "xcmusic");
    if (!SDL_getenv("SDL_VIDEODRIVER")) {
        SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "wayland,x11");
    }
    SDL_SetHint(SDL_HINT_QUIT_ON_LAST_WINDOW_CLOSE, "0");

    if (!SDL_Init(SDL_INIT_VIDEO)) {
        std::fprintf(stderr, "[AppWindow] SDL_Init failed: %s\n", SDL_GetError());
        return false;
    }

    // Clamp initial window size to usable desktop bounds so compact displays (e.g. 1024x768 XGA,
    // 1280x800 WXGA) never launch oversized off-screen.
    int init_w = width;
    int init_h = height;
    SDL_DisplayID prim_disp = SDL_GetPrimaryDisplay();
    if (prim_disp != 0) {
        SDL_Rect usable{};
        if (SDL_GetDisplayUsableBounds(prim_disp, &usable) && usable.w >= 800 && usable.h >= 540) {
            init_w = std::min(init_w, std::max(900, usable.w - 24));
            init_h = std::min(init_h, std::max(580, usable.h - 24));
        }
    }

    backend_ = new PlatformBackend{};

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

        backend_->window = SDL_CreateWindow(title, init_w, init_h, win_flags | SDL_WINDOW_TRANSPARENT);
        if (backend_->window) {
            backend_->window_transparent = true;
        } else {
            backend_->window_transparent = false;
            backend_->window = SDL_CreateWindow(title, init_w, init_h, win_flags);
        }
        if (!backend_->window) {
            return false;
        }

        backend_->gl_context = SDL_GL_CreateContext(backend_->window);
        if (!backend_->gl_context) {
            SDL_DestroyWindow(backend_->window);
            backend_->window = nullptr;
            return false;
        }
        SDL_GL_MakeCurrent(backend_->window, backend_->gl_context);

        const char* ver_str = reinterpret_cast<const char*>(glGetString(GL_VERSION));
        int parsed_major = 0, parsed_minor = 0;
        if (ver_str) {
            const char* p = ver_str;
            while (*p && (*p < '0' || *p > '9')) ++p;
            std::sscanf(p, "%d.%d", &parsed_major, &parsed_minor);
        }
        if (parsed_major < 2) {
            SDL_GL_DestroyContext(backend_->gl_context);
            backend_->gl_context = nullptr;
            SDL_DestroyWindow(backend_->window);
            backend_->window = nullptr;
            return false;
        }
        if (!legacy_gl21 && (parsed_major < 3 || (parsed_major == 3 && parsed_minor < 3))) {
            backend_->gl21_fallback_active = true;
        } else {
            backend_->gl21_fallback_active = legacy_gl21;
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
    if (!gl_ok || !backend_->window || !backend_->gl_context) {
        std::fprintf(stderr, "[AppWindow] Failed to create OpenGL 3.3 Core or OpenGL 2.1 context: %s\n",
                     SDL_GetError());
        delete backend_;
        backend_ = nullptr;
        SDL_Quit();
        return false;
    }

    SDL_SetWindowMinimumSize(backend_->window, 900, 580);

    // Hit-test uses dynamically measured titlebar button bounds so "Help" & window controls
    // are always 100% clickable at any resolution or sub-100% UI scale.
    SDL_SetWindowHitTest(
        backend_->window,
        [](SDL_Window* win, const SDL_Point* area, void* data) -> SDL_HitTestResult {
            int w = 0, h = 0;
            SDL_GetWindowSize(win, &w, &h);
            const auto* self = static_cast<const AppWindow*>(data);
            const float s = self ? std::clamp(self->state_.ui_scale, 0.70f, 2.5f) : 1.0f;
            const bool is_max = (SDL_GetWindowFlags(win) & SDL_WINDOW_MAXIMIZED) != 0;

            if (!is_max) {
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

            if (self && !self->any_popup_open_) {
                const int tb_h = static_cast<int>(std::round(26.0f * s));
                const int drag_x0 = static_cast<int>(std::ceil(self->titlebar_drag_min_x_));
                const int drag_x1 = static_cast<int>(std::floor(self->titlebar_drag_max_x_));
                if (area->y >= 0 && area->y < tb_h && drag_x1 > drag_x0 &&
                    area->x > drag_x0 && area->x < drag_x1) {
                    return SDL_HITTEST_DRAGGABLE;
                }
            }
            return SDL_HITTEST_NORMAL;
        },
        this);

    apply_window_icon_from_assets(backend_->window);
    desktop_attach_main_window(mpris_, backend_->window);
    SDL_GL_SetSwapInterval(1);

    const char* glsl_version = backend_->gl21_fallback_active ? "#version 120" : "#version 330 core";

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;

    configure_multilingual_fonts(13.0f);
    apply_imgui_theme(state_.active_theme_key, state_.theme_id, 1.0f,
                      state_.aero_tint_preset, state_.aero_glass_opacity);

    ImGui_ImplSDL3_InitForOpenGL(backend_->window, backend_->gl_context);
    if (!ImGui_ImplOpenGL3_Init(glsl_version)) {
        std::fprintf(stderr, "[AppWindow] ImGui_ImplOpenGL3_Init(%s) failed.\n", glsl_version);
        backend_shutdown();
        return false;
    }

    wayland_blur_.init(backend_->window);
    last_ticks_ = SDL_GetTicksNS();
    return true;
}

int AppWindow::backend_run_loop() {
    while (running_) {
        SDL_Event event{};
        bool had_input_event = false;
        while (SDL_PollEvent(&event)) {
            had_input_event = true;
            if (!window_hidden_to_tray_) {
                ImGui_ImplSDL3_ProcessEvent(&event);
            }
            if (event.type == SDL_EVENT_QUIT) {
                running_ = false;
            } else if (event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED &&
                       backend_ && backend_->window &&
                       event.window.windowID == SDL_GetWindowID(backend_->window)) {
                request_window_close_or_tray();
            }
        }

        uint64_t now_ns = SDL_GetTicksNS();
        double dt_sec = static_cast<double>(now_ns - last_ticks_) / 1e9;
        last_ticks_ = now_ns;
        if (dt_sec <= 0.0 || dt_sec > 0.25) {
            dt_sec = 1.0 / 60.0;
        }

        const bool is_minimized = backend_ && backend_->window &&
                                  ((SDL_GetWindowFlags(backend_->window) & SDL_WINDOW_MINIMIZED) != 0);
        const bool ui_visible   = !window_hidden_to_tray_ && !is_minimized;
        if (state_.audio_engine) {
            state_.audio_engine->set_visualizer_active(ui_visible);
        }

        drain_pending_dialogs();
        state_.tick(dt_sec);
        process_mpris_and_tray();
        process_single_instance_ipc();

        if (ui_visible && backend_ && backend_->window) {
            sync_gpu_textures_and_hibernation();

            int win_w = 1360, win_h = 820;
            SDL_GetWindowSize(backend_->window, &win_w, &win_h);
            state_.ui_scale = compute_effective_ui_scale(static_cast<float>(win_w), static_cast<float>(win_h));

            const ThemeDefinition& theme_def = ThemeRegistry::instance().resolve(state_.active_theme_key, state_.theme_id);
            apply_imgui_theme(theme_def, state_.ui_scale, state_.aero_tint_preset, state_.aero_glass_opacity);
            ThemePalette pal = resolve_theme_palette(theme_def, state_.aero_tint_preset, state_.aero_glass_opacity);

            wayland_blur_.update(pal.translucent_window && pal.compositor_blur, win_w, win_h);

            // Dynamic AeroGlassRenderer FBO hibernation: only allocate Kawase FBOs when a translucent
            // Kawase theme is active, and release them immediately when switching to an opaque theme.
            if (pal.translucent_window && pal.kawase_blur) {
                if (!backend_->aero_glass.is_ready()) {
                    backend_->aero_glass.init(backend_->gl21_fallback_active);
                }
            } else if (backend_->aero_glass.is_ready()) {
                backend_->aero_glass.shutdown();
            }

            ImGui_ImplOpenGL3_NewFrame();
            ImGui_ImplSDL3_NewFrame();
            ImGui::NewFrame();

            build_ui_frame(pal);

            ImGui::Render();
            int fb_w = 0, fb_h = 0;
            SDL_GetWindowSizeInPixels(backend_->window, &fb_w, &fb_h);
            glViewport(0, 0, fb_w, fb_h);

            if (pal.translucent_window) {
                if (pal.kawase_blur && backend_->aero_glass.is_ready()) {
                    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
                    glClear(GL_COLOR_BUFFER_BIT);
                    const unsigned int cov_gl = (cover_art_tex_ != ImTextureID_Invalid)
                                                    ? static_cast<unsigned int>(cover_art_tex_)
                                                    : 0u;
                    backend_->aero_glass.render_backdrop_rgb(
                        fb_w, fb_h,
                        pal.tint_r, pal.tint_g, pal.tint_b,
                        pal.glass_opacity,
                        wayland_blur_.has_compositor_blur(),
                        cov_gl,
                        pal.ambient_cover_refraction,
                        static_cast<float>(state_.anim_time_sec));
                } else {
                    const float a = std::clamp(pal.glass_opacity * 0.65f, 0.18f, 0.85f);
                    glClearColor(pal.tint_r * a, pal.tint_g * a, pal.tint_b * a, a);
                    glClear(GL_COLOR_BUFFER_BIT);
                }
            } else {
                ImVec4 clear_col = ImGui::ColorConvertU32ToFloat4(pal.bg_main);
                glClearColor(clear_col.x, clear_col.y, clear_col.z, 1.0f);
                glClear(GL_COLOR_BUFFER_BIT);
            }

            ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
            SDL_GL_SwapWindow(backend_->window);

            // Low-strain idle pacing when playback is stopped/paused and no popups or input are active
            if (!had_input_event && !any_popup_open_ &&
                state_.playback_status != PlaybackStatus::Playing &&
                !state_.scanner.is_scanning() && !state_.mir_indexer.is_indexing()) {
                SDL_WaitEventTimeout(nullptr, 33);
            }
        } else {
            SDL_WaitEventTimeout(nullptr, 40);
        }
    }
    return 0;
}

void AppWindow::backend_shutdown() {
    if (!backend_) return;

    if (backend_->gl_context) {
        destroy_all_gpu_textures();
        backend_->aero_glass.shutdown();
        ImGui_ImplOpenGL3_Shutdown();
        ImGui_ImplSDL3_Shutdown();
        if (ImGui::GetCurrentContext()) {
            ImGui::DestroyContext();
        }
        SDL_GL_DestroyContext(backend_->gl_context);
        backend_->gl_context = nullptr;
    }
    wayland_blur_.shutdown();
    if (backend_->window) {
        SDL_DestroyWindow(backend_->window);
        backend_->window = nullptr;
        SDL_Quit();
    }
    delete backend_;
    backend_ = nullptr;
}

} // namespace xcm

#endif // !_WIN32
