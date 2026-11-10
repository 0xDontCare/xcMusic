#pragma once

#include "autodj/autodj_types.h"
#include "db/database.hpp"
#include "db/library_scanner.hpp"
#include "dsp/dsp_primitives.h"
#include "mpris/mpris_service.h"

#include <cstdint>
#include <string>
#include <vector>

namespace xcm {

class AudioEngine;

enum class ThemeId : int {
    ClassicDark    = 0,
    WinampRetro    = 1,
    AmberCrt       = 2,
    WireframeLight = 3
};

enum class WorkspaceTab : int {
    MediaLibrary    = 0,
    AutoDJ          = 1,
    Visualizations  = 2,
    BrowserFileInfo = 3
};

enum class TopDeckRightTab : int {
    Equalizer   = 0,
    Options     = 1,
    ColorThemes = 2
};

enum class PlaybackStatus : int {
    Stopped = 0,
    Playing = 1,
    Paused  = 2
};

enum class RepeatMode : int {
    Off = 0,
    All = 1,
    One = 2
};

enum class MiniVisMode : int {
    Spectrum     = 0,
    Oscilloscope = 1,
    Both         = 2
};

enum class LibraryNavNode : int {
    LocalMedia = 0,
    Playlists  = 1,
    Devices    = 2,
    History    = 3
};

struct UiTrack {
    uint64_t    track_id = 0;
    std::string filepath;
    std::string title;
    std::string artist;
    std::string album;
    std::string genre;
    int         year = 0;
    int         track_num = 0;
    double      duration_sec = 0.0;
    int         bitrate_kbps = 0;
    int         sample_rate_hz = 44100;
    int         channels = 2;
    uint64_t    file_size_bytes = 0;
    int         rating = 0; // 0..5
    int         play_count = 0;
    int64_t     last_played_at = 0;
    float       bpm = 120.0f;
    uint8_t     camelot_key = 7; // 0..23
    float       global_energy = 0.72f;
    float       vocal_activity = 0.25f;
};

struct UiState {
    // Window & layout state
    ThemeId         theme_id = ThemeId::ClassicDark;
    WorkspaceTab    workspace_tab = WorkspaceTab::MediaLibrary;
    TopDeckRightTab top_deck_tab = TopDeckRightTab::Equalizer;
    LibraryNavNode  library_nav = LibraryNavNode::LocalMedia;
    bool            playlist_collapsed = false;
    bool            use_custom_titlebar = true;
    bool            show_manage_library_modal = false;
    bool            show_about_modal = false;

    // Playback transport state
    PlaybackStatus  playback_status = PlaybackStatus::Stopped;
    RepeatMode      repeat_mode = RepeatMode::All;
    bool            shuffle_enabled = false;
    float           volume_pct = 82.0f;   // 0..100
    float           pan_balance = 0.0f;   // -1.0 (L) .. +1.0 (R)
    double          elapsed_sec = 0.0;
    bool            clock_show_remaining = false;
    MiniVisMode     mini_vis_mode = MiniVisMode::Spectrum;
    double          anim_time_sec = 0.0;

    // Equalizer, Audio Engine, MPRIS2 & SQLite Database binding
    bool                 eq_auto = false;
    int                  eq_preset_idx = 0;
    xcm_eq10_t*          master_eq = nullptr;
    AudioEngine*         audio_engine = nullptr;
    DatabaseManager*     db_manager = nullptr;
    xcm_mpris_service_t* mpris_service = nullptr;
    LibraryScanner       scanner{};

    // Decoded Cover Art for Active Track (uploaded to OpenGL texture by AppWindow)
    std::vector<uint8_t> cover_art_rgba;
    int                  cover_art_width = 0;
    int                  cover_art_height = 0;
    bool                 cover_art_dirty = false;

    // Options tab state
    int             audio_backend_idx = 0; // 0=PipeWire, 1=PulseAudio, 2=ALSA
    int             buffer_latency_ms = 12;
    bool            gapless_playback = true;
    bool            replaygain_enabled = true;
    bool            close_to_tray = false;

    // Media Library state (SQLite backed)
    std::vector<UiTrack> all_tracks;
    std::vector<int>     filtered_track_indices;
    std::vector<std::pair<std::string, int>> artist_filters; // (Artist, count)
    std::vector<std::pair<std::string, int>> album_filters;  // (Album, count)
    std::vector<uint8_t> selected_artist_mask;               // 1 = selected (index 0 = All Artists)
    std::vector<uint8_t> selected_album_mask;                // 1 = selected (index 0 = All Albums)
    int                  last_clicked_artist_idx = 0;
    int                  last_clicked_album_idx = 0;
    char                 search_query[256] = {0};
    int                  selected_artist_idx = 0; // 0 = All Artists (primary selection)
    int                  selected_album_idx = 0;  // 0 = All Albums (primary selection)
    int                  selected_library_row = 0;
    int                  sort_column_idx = 0;     // 0=Default, 1=Title, 2=Artist, 3=Album, 4=BPM, 5=Length
    bool                 sort_ascending = true;
    double               session_autosave_timer = 0.0;

    // Watched Library Folders & Scanner UI state
    std::vector<std::string> watched_folders;
    char                     new_folder_input[512] = {0};
    std::string              library_status_msg;

    // SQLite Playlists & .m3u8 state
    std::vector<DbPlaylistRecord> playlists;
    int                           selected_playlist_idx = 0;
    std::vector<int>              selected_playlist_track_indices;
    char                          playlist_name_input[128] = "My Mix";
    char                          m3u8_path_input[512] = "playlist.m3u8";

    // Play History & Portable Devices state
    std::vector<DbHistoryRecord>  history_records;
    std::vector<std::string>      portable_mounts;
    int                           selected_device_idx = 0;

    // Active Queue (Playlist Editor) state
    std::vector<int> queue_track_indices; // Indices into all_tracks
    int              active_queue_pos = 0;
    int              selected_queue_pos = 0;

    // AutoDJ state
    bool                 autodj_enabled = false;
    int                  autodj_source_idx = 0; // 0=Current Queue, 1=Entire Library, 2=Filtered View
    TransitionTemplateId autodj_active_template = TRANS_T1_PHRASE_BLEND_BASS_SWAP;
    float                autodj_transition_progress = 0.0f; // 0.0 .. 1.0
    bool                 autodj_transition_active = false;
    int                  autodj_deck_a_track = 0;
    int                  autodj_deck_b_track = 0;
    int                  autodj_tracks_played_in_arc = 0;

    // Full Visualizations tab state
    int   full_vis_mode = 0; // 0=Spectrum, 1=Oscilloscope, 2=Vectorscope, 3=Spectrogram
    float vis_smoothing = 0.72f;
    float spectrum_bars[64] = {0.0f};
    float spectrum_peaks[64] = {0.0f};
    float scope_samples[256] = {0.0f};

    // File Browser / Info state
    std::string browser_current_dir;
    std::vector<std::pair<std::string, bool>> browser_entries; // (name, is_dir)
    int         browser_selected_idx = 0;

    void init_defaults(xcm_eq10_t* eq_ptr,
                       AudioEngine* engine_ptr = nullptr,
                       DatabaseManager* db_ptr = nullptr);

    // SQLite Library, Folder, Playlist & History Management
    void reload_from_database();
    void add_watched_folder(const std::string& folder_path, bool trigger_scan = true);
    void remove_watched_folder(const std::string& folder_path);
    void trigger_library_rescan();
    void prune_library_missing_files();
    void clear_library_database();
    void set_track_rating(int track_idx, int rating);

    void create_new_playlist(const std::string& name, bool from_current_queue);
    void rename_selected_playlist(const std::string& new_name);
    void delete_selected_playlist();
    void refresh_selected_playlist_tracks();
    void load_selected_playlist_to_queue(bool auto_play);
    void save_current_queue_to_selected_playlist();
    bool export_queue_to_m3u8(const std::string& m3u_path);
    bool import_m3u8_to_queue(const std::string& m3u_path, bool auto_play = false);
    void refresh_portable_devices();

    void rebuild_library_filters();
    void sort_filtered_tracks();
    bool is_artist_selected(int idx) const;
    bool is_album_selected(int idx) const;
    void select_artist_item(int idx, bool ctrl_held, bool shift_held);
    void select_album_item(int idx, bool ctrl_held, bool shift_held);
    void reset_library_filter_selections();
    std::vector<int> get_tracks_for_artist_selection() const;
    std::vector<int> get_tracks_for_album_selection() const;

    void save_session_to_db();
    void load_session_from_db();

    void apply_eq_preset(int preset_idx);
    void tick(double dt_sec);
    void refresh_browser_dir(const std::string& path);

    // Transport & Queue playback actions wired to AudioEngine
    void load_active_queue_track(bool auto_play);
    void transport_play();
    void transport_pause_toggle();
    void transport_play_pause_toggle();
    void transport_stop();
    void transport_prev();
    void transport_next();
    void transport_seek(double sec);
    void play_external_file(const std::string& filepath);

    const UiTrack* current_track() const;
    UiTrack*       current_track_mut();

    static std::string format_time(double seconds, bool negative_prefix = false);
    static const char* camelot_key_name(uint8_t key);
};

} // namespace xcm
