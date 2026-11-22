#pragma once

#include "ui/theme.hpp"
#include "ui/ui_state.hpp"
#include <SDL3/SDL.h>

namespace xcm {

class AppWindow {
public:
    AppWindow() = default;
    ~AppWindow();

    AppWindow(const AppWindow&) = delete;
    AppWindow& operator=(const AppWindow&) = delete;

    bool init(const char* title, int width, int height,
              xcm_eq10_t* eq_ptr,
              AudioEngine* audio_ptr = nullptr,
              DatabaseManager* db_ptr = nullptr,
              xcm_mpris_service_t* mpris_ptr = nullptr);
    int  run_loop();
    void shutdown();
    void process_mpris_and_tray();
    void request_window_close_or_tray();
    void restore_from_tray();
    bool is_hidden_to_tray() const noexcept { return window_hidden_to_tray_; }
    bool verify_headless_ui_pass(xcm_eq10_t* eq_ptr,
                                 AudioEngine* audio_ptr = nullptr,
                                 DatabaseManager* db_ptr = nullptr);

    UiState& state() noexcept { return state_; }

private:
    static SDL_HitTestResult SDLCALL hit_test_callback(SDL_Window* win, const SDL_Point* area, void* data);

    float compute_effective_ui_scale(float vp_w, float vp_h) const;
    void update_cover_art_texture();
    void update_editor_art_texture();
    void handle_keyboard_shortcuts();
    void render_frame(double dt_sec);
    void render_title_bar(float width, const ThemePalette& pal);
    void render_top_deck(float width, const ThemePalette& pal);
    void render_top_deck_transport(float width, float height, const ThemePalette& pal);
    void render_top_deck_center(float width, float height, const ThemePalette& pal);
    void render_top_deck_tabs(float width, float height, const ThemePalette& pal);
    void render_top_deck_now_playing(float width, float height, const ThemePalette& pal);

    void render_workspace(float width, float height, const ThemePalette& pal);
    void render_media_library_tab(float width, float height, const ThemePalette& pal);
    void render_autodj_tab(float width, float height, const ThemePalette& pal);
    void render_visualizations_tab(float width, float height, const ThemePalette& pal);
    void render_browser_tab(float width, float height, const ThemePalette& pal);
    void render_playlist_queue(float width, float height, const ThemePalette& pal);
    void render_metadata_editor_modal(const ThemePalette& pal);
    void render_modals(const ThemePalette& pal);

    SDL_Window*          window_                 = nullptr;
    SDL_GLContext        gl_context_             = nullptr;
    xcm_mpris_service_t* mpris_                  = nullptr;
    unsigned int         cover_art_gl_tex_       = 0;
    unsigned int         editor_art_gl_tex_      = 0;
    bool                 running_                = false;
    bool                 window_hidden_to_tray_  = false;
    uint64_t             last_ticks_             = 0;
    UiState              state_{};
};

} // namespace xcm
