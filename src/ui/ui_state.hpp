#pragma once

#include "autodj/autodj_types.h"
#include "autodj/indexer.hpp"
#include "autodj/mixer.hpp"
#include "autodj/planner.hpp"
#include "db/database.hpp"
#include "db/library_scanner.hpp"
#include "dsp/dsp_primitives.h"
#include "mpris/mpris_service.h"

#include <cstdint>
#include <string>
#include <utility>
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

// Media Library Track Table Column IDs (used for sorting & column visibility bitmask)
enum TrackTableColId : int {
    COL_ROW_INDEX  = 0,
    COL_TRACK_NUM  = 1,
    COL_DISC_NUM   = 2,
    COL_TITLE      = 3,
    COL_ARTIST     = 4,
    COL_ALBUM      = 5,
    COL_GENRE      = 6,
    COL_YEAR       = 7,
    COL_RATING     = 8,
    COL_BPM_KEY    = 9,
    COL_BITRATE    = 10,
    COL_PLAY_COUNT = 11,
    COL_LENGTH     = 12,
    COL_COUNT      = 13
};

// Default visible columns bitmask: #, Track#, Disc#, Title, Artist, Album, BPM/Key, Length
constexpr uint32_t kDefaultTrackTableColMask =
    (1U << COL_ROW_INDEX) |
    (1U << COL_TRACK_NUM) |
    (1U << COL_DISC_NUM)  |
    (1U << COL_TITLE)     |
    (1U << COL_ARTIST)    |
    (1U << COL_ALBUM)     |
    (1U << COL_BPM_KEY)   |
    (1U << COL_LENGTH);

struct UiTrack {
    uint64_t    track_id = 0;
    std::string filepath;
    std::string title;
    std::string artist;
    std::string album;
    std::string genre;
    int         year = 0;
    int         track_num = 0;
    int         disc_num = 1;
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
    int         mir_status = 0;  // 0=PENDING, 1=DONE, 2=FAILED
    uint32_t    num_beats = 0;
};

struct UiState {
    // Window, scaling & modal state
    ThemeId         theme_id = ThemeId::ClassicDark;
    WorkspaceTab    workspace_tab = WorkspaceTab::MediaLibrary;
    TopDeckRightTab top_deck_tab = TopDeckRightTab::Equalizer;
    LibraryNavNode  library_nav = LibraryNavNode::LocalMedia;
    bool            playlist_collapsed = false;
    bool            use_custom_titlebar = true;
    bool            show_manage_library_modal = false;
    bool            show_about_modal = false;
    bool            show_shortcuts_modal = false;
    bool            show_playback_error_modal = false;
    std::string     playback_error_msg;

    // UI Scaling: 0=Auto (Wayland/Monitor DPI), 1=100%, 2=125%, 3=150%, 4=175%, 5=200%
    int             ui_scale_mode = 0;
    float           ui_scale = 1.0f;

    // Playback transport & deferred seek scrubbing state
    PlaybackStatus  playback_status = PlaybackStatus::Stopped;
    RepeatMode      repeat_mode = RepeatMode::All;
    bool            shuffle_enabled = false;
    float           volume_pct = 82.0f;   // 0..100
    float           pan_balance = 0.0f;   // -1.0 (L) .. +1.0 (R)
    double          elapsed_sec = 0.0;
    bool            seek_bar_dragging = false;
    float           seek_preview_sec = 0.0f;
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
    MirIndexer           mir_indexer{};
    AutoDjPlanner        autodj_planner{};

    // Decoded Cover Art & MPRIS2 artUrl for Active Track
    std::vector<uint8_t> cover_art_rgba;
    int                  cover_art_width = 0;
    int                  cover_art_height = 0;
    bool                 cover_art_dirty = false;
    std::string          cover_art_uri;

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

    // Cumulative multi-level sorting & toggleable column mask
    int                                  sort_column_idx = 0;
    bool                                 sort_ascending = true;
    std::vector<std::pair<int, bool>>    sort_history; // (TrackTableColId, ascending) oldest -> newest
    uint32_t                             table_column_mask = kDefaultTrackTableColMask;
    double                               session_autosave_timer = 0.0;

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

    // Active Queue (Playlist Editor) & Shuffle History state
    std::vector<int> queue_track_indices; // Indices into all_tracks
    int              active_queue_pos = 0;
    int              selected_queue_pos = 0;
    std::vector<int> shuffle_history;     // Visited queue positions for replayable Shuffle Prev/Next
    int              shuffle_history_cursor = -1;
    uint32_t         shuffle_prng_state = 0x9E3779B9U;

    // AutoDJ state
    bool                 autodj_enabled = false;
    int                  autodj_source_idx = 0; // 0=Current Queue, 1=Entire Library, 2=Filtered View
    TransitionTemplateId autodj_active_template = TRANS_T1_PHRASE_BLEND_BASS_SWAP;
    float                autodj_transition_progress = 0.0f; // 0.0 .. 1.0
    bool                 autodj_transition_active = false;
    bool                 autodj_prefetch_triggered = false;
    int                  autodj_deck_a_track = 0;
    int                  autodj_deck_b_track = 0;
    int                  autodj_tracks_played_in_arc = 0;
    AutoDjTelemetry      autodj_telemetry{};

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
    void trigger_mir_indexing(bool reanalyze_all = false);
    void rebuild_autodj_planner_pool();
    void compute_autodj_next_plan(bool commit_step = false);
    void trigger_autodj_transition_now();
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
    void apply_column_sort(int col_id, bool ascending);
    void reset_track_sort();
    bool is_column_visible(int col_id) const noexcept;
    void set_column_visible(int col_id, bool visible) noexcept;

    bool is_artist_selected(int idx) const;
    bool is_album_selected(int idx) const;
    void select_artist_item(int idx, bool ctrl_held, bool shift_held);
    void select_album_item(int idx, bool ctrl_held, bool shift_held);
    void reset_library_filter_selections();
    std::vector<int> get_tracks_for_artist_selection() const;
    std::vector<int> get_tracks_for_album_selection() const;

    void reset_shuffle_history();
    void record_shuffle_visit(int queue_pos);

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
