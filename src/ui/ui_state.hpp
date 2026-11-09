#pragma once

#include "autodj/autodj_types.h"
#include "dsp/dsp_primitives.h"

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
    int         year = 2024;
    int         track_num = 1;
    double      duration_sec = 0.0;
    int         bitrate_kbps = 320;
    int         sample_rate_hz = 44100;
    int         channels = 2;
    uint64_t    file_size_bytes = 0;
    int         rating = 4; // 0..5
    float       bpm = 124.0f;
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
    PlaybackStatus  playback_status = PlaybackStatus::Playing;
    RepeatMode      repeat_mode = RepeatMode::All;
    bool            shuffle_enabled = false;
    float           volume_pct = 82.0f;   // 0..100
    float           pan_balance = 0.0f;   // -1.0 (L) .. +1.0 (R)
    double          elapsed_sec = 165.0;  // 02:45
    bool            clock_show_remaining = false;
    MiniVisMode     mini_vis_mode = MiniVisMode::Spectrum;
    double          anim_time_sec = 0.0;

    // Equalizer & Audio Engine binding
    bool            eq_auto = false;
    int             eq_preset_idx = 0;
    xcm_eq10_t*     master_eq = nullptr;
    AudioEngine*    audio_engine = nullptr;

    // Options tab state
    int             audio_backend_idx = 0; // 0=PipeWire, 1=PulseAudio, 2=ALSA
    int             buffer_latency_ms = 12;
    bool            gapless_playback = true;
    bool            replaygain_enabled = true;

    // Media Library state
    std::vector<UiTrack> all_tracks;
    std::vector<int>     filtered_track_indices;
    std::vector<std::pair<std::string, int>> artist_filters; // (Artist, count)
    std::vector<std::pair<std::string, int>> album_filters;  // (Album, count)
    char                 search_query[256] = {0};
    int                  selected_artist_idx = 0; // 0 = All Artists
    int                  selected_album_idx = 0;  // 0 = All Albums
    int                  selected_library_row = 0;
    std::vector<std::string> watched_folders;

    // Active Queue (Playlist Editor) state
    std::vector<int> queue_track_indices; // Indices into all_tracks
    int              active_queue_pos = 1;
    int              selected_queue_pos = 1;

    // AutoDJ state (Phase 1 interactive preview)
    bool                 autodj_enabled = false;
    int                  autodj_source_idx = 0; // 0=Current Queue, 1=Entire Library, 2=Filtered View
    TransitionTemplateId autodj_active_template = TRANS_T1_PHRASE_BLEND_BASS_SWAP;
    float                autodj_transition_progress = 0.35f; // 0.0 .. 1.0
    bool                 autodj_transition_active = false;
    int                  autodj_deck_a_track = 1;
    int                  autodj_deck_b_track = 2;
    int                  autodj_tracks_played_in_arc = 3;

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

    void init_defaults(xcm_eq10_t* eq_ptr, AudioEngine* engine_ptr = nullptr);
    void rebuild_library_filters();
    void apply_eq_preset(int preset_idx);
    void tick(double dt_sec);
    void refresh_browser_dir(const std::string& path);

    // Transport & Queue playback actions wired to AudioEngine
    void load_active_queue_track(bool auto_play);
    void transport_play();
    void transport_pause_toggle();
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
