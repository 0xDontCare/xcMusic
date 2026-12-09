#pragma once

#include "platform/single_instance.hpp"
#include "ui/aero_glass.hpp"
#include "ui/theme.hpp"
#include "ui/theme_loader.hpp"
#include "ui/ui_state.hpp"
#include "ui/wayland_blur.hpp"
#include "ui/widgets/popup_helpers.hpp"

#include <cstdint>
#include <imgui.h>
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

class AppWindow {
public:
    struct PlatformBackend;

    AppWindow() = default;
    ~AppWindow();

    AppWindow(const AppWindow&) = delete;
    AppWindow& operator=(const AppWindow&) = delete;

    bool init(const char* title, int width, int height,
              AudioEngine* audio_ptr = nullptr,
              DatabaseManager* db_ptr = nullptr,
              xcm_mpris_service_t* mpris_ptr = nullptr);
    int  run_loop();
    void shutdown();
    void process_mpris_and_tray();
    void set_single_instance(SingleInstanceGuard* guard) noexcept { single_instance_ = guard; }
    void process_single_instance_ipc();
    void enqueue_launch_paths(const std::vector<std::string>& paths);
    void request_window_close_or_tray();
    void restore_from_tray();
    bool is_hidden_to_tray() const noexcept { return window_hidden_to_tray_; }

    UiState& state() noexcept { return state_; }

private:
    friend struct AppWindowTestAccessor;

    // Platform windowing & graphics backend (SDL3 + OpenGL on Linux; Native Win32 + Direct3D on Windows)
    bool        backend_init(const char* title, int width, int height);
    int         backend_run_loop();
    void        backend_shutdown();
    void        backend_set_window_visible(bool visible);
    void        minimize_window();
    void        toggle_maximize_window();
    bool        is_window_maximized() const noexcept;
    float       backend_display_dpi_scale() const noexcept;
    ImTextureID backend_upload_rgba_texture(ImTextureID existing,
                                            int w,
                                            int h,
                                            const uint8_t* rgba_pixels,
                                            bool dynamic_update = false);
    void        backend_destroy_texture(ImTextureID& tex);

    void open_add_files_dialog();
    void open_add_folder_dialog();
    void open_change_path_browse_dialog();
    void open_user_themes_folder();
    void open_user_manual();
    void drain_pending_dialogs();
    void explore_item_folder(const std::string& filepath);

    float compute_effective_ui_scale(float vp_w, float vp_h) const;
    void  sync_gpu_textures_and_hibernation();
    void  destroy_all_gpu_textures();
    void  handle_keyboard_shortcuts();
    void  build_ui_frame(const ThemePalette& pal);

    void render_title_bar(float width, const ThemePalette& pal);
    void render_top_deck(float width, const ThemePalette& pal);
    void render_top_deck_transport(float width, float height, const ThemePalette& pal);
    void render_top_deck_center(float width, float height, const ThemePalette& pal);
    void render_top_deck_tabs(float width, float height, const ThemePalette& pal);
    void render_top_deck_now_playing(float width, float height, const ThemePalette& pal);

    void render_workspace(float width, float height, const ThemePalette& pal);
    void render_media_library_tab(float width, float height, const ThemePalette& pal);
    void render_live_radio_view(float width, float height, const ThemePalette& pal);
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
    void render_theme_help_modal(const ThemePalette& pal);
    void render_metadata_editor_modal(const ThemePalette& pal);
    void render_album_art_viewer_modal(const ThemePalette& pal);
    void render_modals(const ThemePalette& pal);

    PlatformBackend*         backend_                    = nullptr;
    xcm_mpris_service_t*     mpris_                      = nullptr;
    SingleInstanceGuard*     single_instance_            = nullptr;
    WaylandBackdropBlur      wayland_blur_{};
    ImTextureID              cover_art_tex_              = ImTextureID_Invalid;
    ImTextureID              editor_art_tex_             = ImTextureID_Invalid;
    ImTextureID              viewer_art_tex_             = ImTextureID_Invalid;
    ImTextureID              spectrogram_tex_            = ImTextureID_Invalid;
    int                      spectrogram_tex_w_          = 0;
    int                      spectrogram_tex_h_          = 0;
    std::string              spectrogram_last_theme_key_ = "classic_dark";
    float                    titlebar_drag_min_x_        = 320.0f;
    float                    titlebar_drag_max_x_        = 960.0f;
    bool                     any_popup_open_             = false;
    bool                     running_                    = false;
    bool                     window_hidden_to_tray_      = false;
    bool                     queue_pane_focused_         = false;
    bool                     library_table_focused_      = false;
    uint64_t                 last_ticks_                 = 0;
    std::mutex               pending_dialog_mutex_;
    std::vector<std::string> pending_add_files_;
    std::vector<std::string> pending_add_dirs_;
    std::string              pending_change_path_file_;
    UiState                  state_{};
};

} // namespace xcm
