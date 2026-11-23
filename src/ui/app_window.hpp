#pragma once

#include "ui/aero_glass.hpp"
#include "ui/theme.hpp"
#include "ui/ui_state.hpp"
#include "ui/wayland_blur.hpp"
#include <SDL3/SDL.h>
#include <mutex>
#include <string>
#include <vector>

namespace xcm {

enum class TrackContextSource : int {
    LocalMedia  = 0,
    ActiveQueue = 1,
    Playlist    = 2,
    History     = 3
};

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

// Compute flush parent-aligned submenu placement:
// - Opens right by default, flips left if insufficient horizontal space.
// - Aligns first entry with parent entry by default, flips upward aligning last entry
//   with parent entry if insufficient vertical space below.
SubmenuPos compute_aligned_submenu_pos(SubmenuRect parent_win,
                                       SubmenuRect parent_item,
                                       float submenu_w,
                                       float submenu_h,
                                       SubmenuRect outer_bounds,
                                       float window_pad_y,
                                       float border_size) noexcept;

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
    static bool verify_full_table_autofit_headless();

    UiState& state() noexcept { return state_; }

private:
    static SDL_HitTestResult SDLCALL hit_test_callback(SDL_Window* win, const SDL_Point* area, void* data);
    static void SDLCALL on_add_files_dialog(void* userdata, const char* const* filelist, int filter);
    static void SDLCALL on_add_folder_dialog(void* userdata, const char* const* filelist, int filter);
    static void SDLCALL on_change_path_dialog(void* userdata, const char* const* filelist, int filter);

    void open_add_files_dialog();
    void open_add_folder_dialog();
    void open_change_path_browse_dialog();
    void drain_pending_dialogs();
    void explore_item_folder(const std::string& filepath);

    float compute_effective_ui_scale(float vp_w, float vp_h) const;
    void update_cover_art_texture();
    void update_editor_art_texture();
    void update_spectrogram_texture();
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
    void render_track_context_menu(TrackContextSource source,
                                   const std::vector<int>& target_track_indices,
                                   int primary_track_idx,
                                   int queue_pos = -1,
                                   const std::vector<int>& selected_queue_positions = {});
    void render_change_path_modal(const ThemePalette& pal);
    void render_search_help_modal(const ThemePalette& pal);
    void render_metadata_editor_modal(const ThemePalette& pal);
    void render_modals(const ThemePalette& pal);

    SDL_Window*              window_                   = nullptr;
    SDL_GLContext            gl_context_               = nullptr;
    xcm_mpris_service_t*     mpris_                    = nullptr;
    WaylandBackdropBlur      wayland_blur_{};
    AeroGlassRenderer        aero_glass_{};
    unsigned int             cover_art_gl_tex_         = 0;
    unsigned int             editor_art_gl_tex_        = 0;
    unsigned int             spectrogram_gl_tex_       = 0;
    ThemeId                  spectrogram_last_theme_   = ThemeId::ClassicDark;
    bool                     window_transparent_       = false;
    bool                     running_                  = false;
    bool                     window_hidden_to_tray_    = false;
    bool                     queue_pane_focused_       = false;
    bool                     library_table_focused_    = false;
    uint64_t                 last_ticks_               = 0;
    std::mutex               pending_dialog_mutex_;
    std::vector<std::string> pending_add_files_;
    std::vector<std::string> pending_add_dirs_;
    std::string              pending_change_path_file_;
    UiState                  state_{};
};

} // namespace xcm
