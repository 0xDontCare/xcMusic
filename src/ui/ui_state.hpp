#pragma once

#include "audio/replaygain_scanner.hpp"
#include "autodj/autodj_types.h"
#include "autodj/indexer.hpp"
#include "autodj/mixer.hpp"
#include "autodj/planner.hpp"
#include "db/database.hpp"
#include "db/library_scanner.hpp"
#include "dsp/dsp_primitives.h"
#include "dsp/fft_analyzer.hpp"
#include "mpris/mpris_service.h"
#include "net/lan_service.hpp"
#include "net/radio_service.hpp"
#include "ui/ui_async_worker.hpp"

#include <cstdint>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace xcm {

class AudioEngine;

enum class ThemeId : int {
    ClassicDark    = 0,
    WinampRetro    = 1,
    AmberCrt       = 2,
    WireframeLight = 3,
    Windows7Aero   = 4
};

enum class WorkspaceTab : int {
    MediaLibrary    = 0,
    AutoDJ          = 1,
    Visualizations  = 2,
    BrowserFileInfo = 3
};

enum class TopDeckRightTab : int {
    Equalizer = 0,
    Options   = 1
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
    Oscilloscope = 1
};

enum class FullVisMode : int {
    Spectrum     = 0, // 64-Band FFT Spectrum Analyzer
    Oscilloscope = 1, // Dual-Trace Stereo Oscilloscope
    CircularBeat = 2, // Circular 64-Band Radial Beat Visualizer
    Vectorscope  = 3, // Stereo Vectorscope (Goniometer Lissajous)
    Spectrogram  = 4, // Scrolling Waterfall Spectrogram Heatmap
    VuPeakPhase  = 5  // Dual Stereo VU / Peak Meter + Phase Correlation Bar
};

enum class LibraryNavNode : int {
    LocalMedia      = 0,
    Playlists       = 1,
    Devices         = 2,
    History         = 3,
    SharedLibraries = 4,
    LiveRadio       = 5
};

// Media Library Track Table Column IDs (29 columns, uint64_t visibility bitmask)
enum TrackTableColId : int {
    COL_TRACK_NUM    = 0,  // Track #
    COL_DISC_NUM     = 1,  // Disc
    COL_TITLE        = 2,  // Title
    COL_ARTIST       = 3,  // Artist
    COL_ALBUM        = 4,  // Album
    COL_GENRE        = 5,  // Genre
    COL_YEAR         = 6,  // Year
    COL_RATING       = 7,  // Rating
    COL_BPM          = 8,  // BPM
    COL_KEY          = 9,  // Key
    COL_BITRATE      = 10, // Bitrate
    COL_PLAY_COUNT   = 11, // Play Count
    COL_LENGTH       = 12, // Length
    COL_PLAYED_LAST  = 13, // Played Last
    COL_FILENAME     = 14, // Filename
    COL_LAST_UPDATED = 15, // Last Updated
    COL_FILE_TIME    = 16, // File Time
    COL_COMMENT      = 17, // Comment
    COL_FILE_SIZE    = 18, // File Size
    COL_TYPE         = 19, // Type (Codec)
    COL_ALBUM_ARTIST = 20, // Album Artist
    COL_FILE_PATH    = 21, // File Path
    COL_ALBUM_GAIN   = 22, // Album Gain
    COL_TRACK_GAIN   = 23, // Track Gain
    COL_PUBLISHER    = 24, // Publisher
    COL_COMPOSER     = 25, // Composer
    COL_EXTENSION    = 26, // Extension
    COL_DATE_ADDED   = 27, // Date Added
    COL_SOURCE       = 28, // Source ("Local", "Both", "Peer(s)")
    COL_COUNT        = 29
};

// Default visible Track Table columns: Track #, Disc, Title, Artist, Album, BPM, Key, Length, Source
constexpr uint64_t kDefaultTrackTableColMask =
    (1ULL << COL_TRACK_NUM) |
    (1ULL << COL_DISC_NUM)  |
    (1ULL << COL_TITLE)     |
    (1ULL << COL_ARTIST)    |
    (1ULL << COL_ALBUM)     |
    (1ULL << COL_BPM)       |
    (1ULL << COL_KEY)       |
    (1ULL << COL_LENGTH)    |
    (1ULL << COL_SOURCE);

constexpr uint64_t kAllTrackTableColMask = (1ULL << COL_COUNT) - 1ULL;

// Local Media Artists Filter Table Column IDs (5 columns)
enum ArtistTableColId : int {
    ART_COL_ARTIST = 0,
    ART_COL_ALBUMS = 1,
    ART_COL_TRACKS = 2,
    ART_COL_SIZE   = 3,
    ART_COL_LENGTH = 4,
    ART_COL_COUNT  = 5
};

constexpr uint64_t kDefaultArtistTableColMask = (1ULL << ART_COL_COUNT) - 1ULL;

// Local Media Albums Filter Table Column IDs (6 columns)
enum AlbumTableColId : int {
    ALB_COL_ALBUM      = 0,
    ALB_COL_YEAR       = 1,
    ALB_COL_TRACKS     = 2,
    ALB_COL_ALBUM_GAIN = 3,
    ALB_COL_SIZE       = 4,
    ALB_COL_LENGTH     = 5,
    ALB_COL_COUNT      = 6
};

constexpr uint64_t kDefaultAlbumTableColMask = (1ULL << ALB_COL_COUNT) - 1ULL;

struct ArtistFilterRow {
    std::string artist;
    int         album_count        = 0;
    int         track_count        = 0;
    uint64_t    total_size_bytes   = 0;
    double      total_duration_sec = 0.0;
    bool        is_all_row         = false;
};

struct AlbumFilterRow {
    std::string key; // Internal grouping key (album + year)
    std::string album;
    int         year               = 0;
    int         track_count        = 0;
    bool        has_album_gain     = false;
    float       album_gain_db      = 0.0f;
    uint64_t    total_size_bytes   = 0;
    double      total_duration_sec = 0.0;
    bool        is_all_row         = false;
};

enum class SearchCompareOp : uint8_t {
    Eq = 0, // =
    Lt = 1, // <
    Le = 2, // <=
    Gt = 3, // >
    Ge = 4  // >=
};

struct SearchQueryBranch {
    SearchCompareOp op     = SearchCompareOp::Eq;
    std::string     value;
    bool            quoted = false;
};

struct SearchQueryClause {
    std::string                    field;
    SearchCompareOp                op = SearchCompareOp::Eq; // First branch's op (compat)
    std::string                    value;                     // First branch's value (compat)
    std::vector<SearchQueryBranch> alternatives;              // Attribute-scoped OR ('|') branches
    bool                           invalid = false;           // True on malformed syntax (e.g. cross-attribute '|')
};

struct ParsedSearchQuery {
    bool                           is_structured = false;
    std::vector<SearchQueryClause> clauses;
    std::string                    free_text;
    bool                           has_error     = false;
    size_t                         error_pos     = 0; // 0-based byte offset in raw_query
    size_t                         error_len     = 0; // Error highlight span length
    std::string                    error_message;     // Human-readable syntax/value diagnostic
};

enum class MetadataSaveMode : int {
    DatabaseOnly = 0,
    FileOnly     = 1,
    Both         = 2
};

enum class QueueSortMode : int {
    ByTitle           = 0,
    ByFilename        = 1,
    ByPathAndFilename = 2,
    Reverse           = 3,
    Randomize         = 4
};

struct ChangePathModalState {
    bool        open_requested = false;
    int         queue_pos      = -1;
    std::string current_path;
    char        new_path[1024] = {0};
    std::string error_msg;
};

struct MetadataEditorState {
    bool             open_requested             = false;
    bool             is_open                    = false;
    std::vector<int> target_track_indices;
    bool             all_targets_tracked        = false;
    bool             is_read_only_remote        = false; // True when inspecting Peer(s) track(s) (local rating allowed, tag writing disabled)
    bool             any_missing_bpm_with_mir   = false;
    bool             copy_mir_bpm_batch_pending = false;

    uint32_t         dirty_field_mask           = 0;
    uint32_t         multi_value_mask           = 0;
    bool             rating_dirty               = false;
    bool             rating_multi_value         = false;

    char             title[256]                 = {0};
    char             artist[256]                = {0};
    char             album[256]                 = {0};
    char             album_artist[256]          = {0};
    char             genre[128]                 = {0};
    char             composer[256]              = {0};
    char             publisher[256]             = {0};
    char             comment[1024]              = {0};
    char             year_str[16]               = {0};
    char             track_num_str[16]          = {0};
    char             disc_num_str[16]           = {0};
    char             bpm_str[32]                = {0};
    char             key_str[32]                = {0};
    char             track_gain_str[32]         = {0};
    char             album_gain_str[32]         = {0};
    int              rating                     = 0;

    // ReplayGain 2.0 (EBU R128 / BS.1770-4) calculated values ready for Save (Phase 13)
    bool                           batch_track_gains_pending = false;
    std::unordered_map<int, float> calculated_track_gains;
    std::unordered_map<int, float> calculated_track_peaks;
    bool                           batch_album_gains_pending = false;
    std::unordered_map<int, float> calculated_album_gains;
    std::unordered_map<int, float> calculated_album_peaks;
    bool                           has_calculated_album_peak = false;
    float                          calculated_album_peak     = 0.0f;
    std::string                    rg_summary_msg;

    // Single-track artwork preview
    std::vector<uint8_t> art_rgba;
    int                  art_width              = 0;
    int                  art_height             = 0;
    int                  art_orig_width         = 0;
    int                  art_orig_height        = 0;
    CoverArtSource       art_source             = CoverArtSource::None;
    std::string          art_source_label;
    bool                 art_dirty              = false;

    std::string      status_msg;
    std::string      error_msg;
};

struct AlbumArtViewerState {
    bool                 open_requested    = false;
    bool                 is_open           = false;
    bool                 opened_this_frame = false;
    bool                 loading           = false;
    bool                 from_editor       = false;
    std::string          filepath;
    std::string          title;
    std::string          artist;
    std::string          album;
    int                  width             = 0;
    int                  height            = 0;
    int                  original_width    = 0;
    int                  original_height   = 0;
    CoverArtSource       source            = CoverArtSource::None;
    std::string          source_label;
    std::vector<uint8_t> rgba;
    bool                 art_dirty         = false;
};

enum class TrackSourceKind : uint8_t {
    LocalOnly = 0, // "Local"
    Both      = 1, // "Both" (Local + >=1 online unmuted LAN peer)
    PeersOnly = 2  // "Peer(s)" (>=1 online unmuted LAN peer, no local copy)
};

enum class TrackMirOrigin : uint8_t {
    None  = 0, // No playable MIR analysis available
    Local = 1, // Native local autodj_analysis
    Peer  = 2  // Peer-owned MIR or strict audio_hash dynamic fallback from synced remote_autodj_*
};

struct RemoteTrackSource {
    std::string peer_uuid;
    std::string peer_name;
    uint64_t    remote_track_id    = 0;
    uint64_t    synthetic_track_id = 0;
    std::string stream_uri;
    std::string codec_type;
    int         bitrate_kbps       = 0;
    int         sample_rate_hz     = 44100;
    uint64_t    file_size_bytes    = 0;
    bool        online             = false;
    float       reliability_score  = 0.0f;
    float       ewma_rtt_ms        = 0.0f;
    int         mir_status         = 0;
    int         mir_version        = 0;
};

struct UiTrack {
    uint64_t    track_id        = 0;
    bool        in_library      = true; // false for untracked/external files & offline peer placeholders
    std::string filepath;
    std::string local_filepath;         // Preserved local disk path when source_kind == Both
    std::string filename;
    std::string extension;
    std::string title;
    std::string artist;
    std::string album;
    std::string album_artist;
    std::string genre;
    std::string composer;
    std::string publisher;
    std::string comment;
    std::string codec_type;
    int         year            = 0;
    int         track_num       = 0;
    int         disc_num        = 1;
    double      duration_sec    = 0.0;
    int         bitrate_kbps    = 0;
    int         sample_rate_hz  = 44100;
    int         channels        = 2;
    uint64_t    file_size_bytes = 0;
    int64_t     mtime           = 0;
    int64_t     date_added      = 0;
    int64_t     last_updated_at = 0;
    int         rating          = 0; // 0..5
    int         play_count      = 0;
    int64_t     last_played_at  = 0;
    bool        has_album_gain  = false;
    float       album_gain_db   = 0.0f;
    bool        has_track_gain  = false;
    float       track_gain_db   = 0.0f;
    float       tag_bpm         = 0.0f;   // Explicit tag / DB override BPM (> 0 = authoritative)
    int         tag_camelot_key = -1;     // Explicit key tag (0..23 authoritative; -1 = untagged)
    float       mir_bpm         = 0.0f;   // MIR-estimated nominal_bpm
    float       bpm             = 120.0f; // Effective BPM (tag_bpm > 0 ? tag_bpm : mir_bpm)
    uint8_t     camelot_key     = 7;      // 0..23
    float       global_energy   = 0.72f;
    float       vocal_activity  = 0.25f;
    float       arousal         = 0.50f;  // Continuous [0.0, 1.0]: Calm <-> Exciting
    float       valence         = 0.50f;  // Continuous [0.0, 1.0]: Passionate <-> Joyful
    int         mir_status      = 0;      // 0=PENDING, 1=DONE, 2=FAILED
    int         mir_version     = 0;      // Per-track MIR version freshness
    uint32_t    num_beats       = 0;
    uint32_t    override_mask   = 0;
    TrackMirOrigin mir_origin   = TrackMirOrigin::None; // Phase 19: Local vs Peer MIR provenance
    uint64_t    mir_fallback_synthetic_id = 0;          // Non-zero when local track borrows peer MIR via audio_hash
    std::string mir_fallback_peer_name;                 // Owning peer display name when borrowing peer MIR

    // Milestone N1.2: Multi-source deduplication & offline peer state
    TrackSourceKind                source_kind             = TrackSourceKind::LocalOnly;
    uint64_t                       audio_hash              = 0;
    uint64_t                       recording_key           = 0;
    std::string                    active_source_peer_uuid; // Empty = Local; non-empty = streaming from peer
    bool                           is_offline_remote       = false;
    std::string                    offline_peer_name;
    std::vector<RemoteTrackSource> remote_sources;

    bool is_remote_only() const noexcept {
        return source_kind == TrackSourceKind::PeersOnly || is_offline_remote;
    }

    const char* source_label() const noexcept {
        if (is_offline_remote) return "Offline";
        switch (source_kind) {
            case TrackSourceKind::LocalOnly: return "Local";
            case TrackSourceKind::Both:      return "Both";
            case TrackSourceKind::PeersOnly: return "Peer(s)";
        }
        return "Local";
    }

    bool is_mir_playable() const noexcept {
        return in_library && track_id != 0 && mir_status == 1 && mir_version >= kMinPlayableMirVersion;
    }

    bool is_mir_fresh() const noexcept {
        return in_library && track_id != 0 && mir_status == 1 && mir_version >= kCurrentMirVersion;
    }

    float effective_replaygain_db(bool prefer_album) const noexcept {
        if (prefer_album) {
            if (has_album_gain) return album_gain_db;
            if (has_track_gain) return track_gain_db;
            return 0.0f;
        }
        if (has_track_gain) return track_gain_db;
        if (has_album_gain) return album_gain_db;
        return 0.0f;
    }
};

struct AutoDjPoolStatus {
    size_t                total_items          = 0; // All entries in selected Mix Pool source
    size_t                tracked_count        = 0; // Unique tracked library tracks in source
    size_t                untracked_count      = 0; // Untracked/external items excluded from AutoDJ
    size_t                analyzed_fresh_count = 0; // Tracked items with status==1 & mir_version>=kCurrentMirVersion (v5)
    size_t                analyzed_compat_count = 0;// Playable legacy v4 items upgradeable to v5 via [Analyze MIR]
    size_t                peer_mir_fallback_count = 0; // Local tracks borrowing matched peer MIR via audio_hash
    size_t                pending_or_stale_cnt = 0; // Tracked items missing playable MIR analysis (< v4)
    size_t                failed_count         = 0; // Tracked items with status==2 at current mir_version
    size_t                ready_graph_nodes    = 0; // Valid planner graph nodes with real MIR cues
    bool                  ready                = false;
    std::string           block_reason;
    std::vector<uint64_t> pool_tracked_ids;         // Unique tracked IDs in selected Mix Pool
    std::vector<uint64_t> stale_or_pending_ids;     // Tracked IDs needing MIR analysis
};

struct UiState {
    UiState() = default;
    ~UiState();

    UiState(const UiState&) = delete;
    UiState& operator=(const UiState&) = delete;

    // Window, scaling & modal state
    ThemeId         theme_id = ThemeId::ClassicDark;
    std::string     active_theme_key = "classic_dark"; // External/built-in .theme id (Phase 12)
    int             aero_tint_preset = 0;     // 0=Sky, 1=Frost, 2=Cobalt, 3=Graphite, 4=Emerald
    float           aero_glass_opacity = 0.62f; // [0.25, 0.90] Windows 7 Aero Glass opacity
    WorkspaceTab    workspace_tab = WorkspaceTab::MediaLibrary;
    TopDeckRightTab top_deck_tab = TopDeckRightTab::Equalizer;
    LibraryNavNode  library_nav = LibraryNavNode::LocalMedia;
    bool            playlist_collapsed = false;
    bool            use_custom_titlebar = true;
    bool            show_manage_library_modal = false;
    bool            show_about_modal = false;
    bool            show_shortcuts_modal = false;
    bool            show_search_help_modal = false;
    bool            show_theme_help_modal = false;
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
    double          marquee_scroll_sec = 0.0;

    // Equalizer UI mirror (synchronized atomically into AudioEngine at DSP block boundaries)
    bool                 eq_enabled = true;
    bool                 eq_auto = false;
    int                  eq_preset_idx = 0;
    float                eq_preamp_db = 0.0f;
    float                eq_bands_db[XCM_EQ_BAND_COUNT] = {0.0f};

    // Audio Engine, MPRIS2, SQLite Database & Background Workers
    AudioEngine*         audio_engine = nullptr;
    DatabaseManager*     db_manager = nullptr;
    xcm_mpris_service_t* mpris_service = nullptr;
    LibraryScanner       scanner{};
    MirIndexer           mir_indexer{};
    ReplayGainScanner    replaygain_scanner{};
    AutoDjPlanner        autodj_planner{};
    UiAsyncWorker        async_worker{};
    net::LanMeshService  lan_service{};
    net::RadioService    radio_service{};

    // Decoded Cover Art & MPRIS2 artUrl for Active Track
    std::vector<uint8_t> cover_art_rgba;
    int                  cover_art_width = 0;
    int                  cover_art_height = 0;
    int                  cover_art_orig_width = 0;
    int                  cover_art_orig_height = 0;
    CoverArtSource       cover_art_source = CoverArtSource::None;
    std::string          cover_art_source_label;
    bool                 cover_art_dirty = false;
    std::string          cover_art_uri;

    // Click-to-Enlarge High-Resolution Album Art Viewer modal state (Phase 15)
    AlbumArtViewerState  album_art_viewer{};

    // Options tab state
    int             audio_backend_idx = 0; // 0=PipeWire, 1=PulseAudio, 2=ALSA Direct
    int             buffer_latency_ms = 12;
    bool            gapless_playback = true;
    float           standard_crossfade_sec = 0.0f; // 0.0=Off .. 12.0s queue crossfade (non-AutoDJ only)
    bool            replaygain_enabled = true;
    bool            close_to_tray = false;
    bool            mute_local_speakers = false; // Track N2: mute local speakers while Live Radio stays full level

    // Media Library state (SQLite backed)
    std::vector<UiTrack>         all_tracks;
    std::vector<int>             filtered_track_indices;
    std::vector<ArtistFilterRow> artist_filters; // Row 0 = "All Artists" (pinned)
    std::vector<AlbumFilterRow>  album_filters;  // Row 0 = "All Albums" (pinned)
    std::vector<uint8_t>         selected_artist_mask; // 1 = selected (index 0 = All Artists)
    std::vector<uint8_t>         selected_album_mask;  // 1 = selected (index 0 = All Albums)
    std::vector<uint8_t>         selected_library_mask;// Multi-row selection aligned to filtered_track_indices
    int                          last_clicked_artist_idx = 0;
    int                          last_clicked_album_idx = 0;
    int                          last_clicked_library_row = 0;
    char                         search_query[512] = {0}; // Committed active query used by filter/table views
    char                         search_input[512] = {0}; // Editable draft input in Local Media search bar
    ParsedSearchQuery            active_parsed_query{};   // Cached parse & syntax diagnostics for search_query
    int                          selected_artist_idx = 0; // 0 = All Artists (primary selection)
    int                          selected_album_idx = 0;  // 0 = All Albums (primary selection)
    int                          selected_library_row = 0;

    // Artists / Albums / Tracks table sorting & persistent column layout (order, widths, visibility)
    int                                  sort_column_idx = -1;
    bool                                 sort_ascending = true;
    std::vector<std::pair<int, bool>>    sort_history; // (TrackTableColId, ascending) oldest -> newest
    uint64_t                             table_column_mask = kDefaultTrackTableColMask;

    int                                  artist_sort_col = ART_COL_ARTIST;
    bool                                 artist_sort_ascending = true;
    int                                  album_sort_col = ALB_COL_ALBUM;
    bool                                 album_sort_ascending = true;

    DbTableLayout                        tracks_table_layout{};
    DbTableLayout                        artists_table_layout{};
    DbTableLayout                        albums_table_layout{};
    bool                                 tracks_layout_apply_pending = false;
    bool                                 artists_layout_apply_pending = false;
    bool                                 albums_layout_apply_pending = false;
    double                               session_autosave_timer = 0.0;

    // Dirty session persistence tracking (Phase 14)
    bool                                 session_dirty_          = false;
    bool                                 queue_dirty_            = false;
    bool                                 session_persisted_once_ = false;
    uint64_t                             last_saved_session_hash_ = 0;
    uint64_t                             last_saved_queue_hash_   = 0;

    // Tabbed Metadata Editor modal state (Phase 7) & Queue Change Entry Path modal (Phase 8)
    MetadataEditorState                  metadata_editor{};
    ChangePathModalState                 change_path_modal{};

    // Watched Library Folders & Scanner UI state
    std::vector<std::string>    watched_folders;
    std::vector<DbFolderRecord> watched_folder_records;
    char                        new_folder_input[512] = {0};
    std::string                 library_status_msg;

    // LAN Library Federation & Pairing UI state (Track N1)
    char                                  lan_node_name_input[64]    = {0};
    int                                   lan_https_port_input       = 42871;
    char                                  lan_manual_peer_input[128] = {0};
    char                                  lan_pair_pin_input[16]     = {0};
    std::string                           lan_ui_status_msg;
    std::string                           lan_dismissed_challenge_uuid;
    uint64_t                              last_lan_catalog_gen       = 0;
    std::string                           selected_shared_peer_uuid;
    std::vector<DbRemoteTrackRecord>      shared_peer_browser_tracks;
    int                                   selected_shared_peer_track_row = 0;

    // Live Internet Radio & Companion Auth UI state (Track N2)
    char                                  radio_station_name_input[96]  = {0};
    char                                  radio_public_url_input[256]   = {0};
    char                                  radio_custom_cert_input[512]  = {0};
    char                                  radio_custom_key_input[512]   = {0};
    int                                   radio_port_input              = 42880;
    int                                   radio_bitrate_kbps            = 128;
    bool                                  radio_public_stream           = true;
    bool                                  radio_bind_localhost          = false;
    int                                   radio_tls_mode                = 0;
    char                                  radio_new_username_input[64]  = {0};
    bool                                  radio_new_can_control         = true;
    bool                                  radio_new_can_download        = false;
    bool                                  radio_show_active_ticket      = false;
    net::RadioPairingTicket               radio_active_ticket{};
    std::string                           radio_ui_status_msg;
    double                                radio_sync_accum_sec_         = 0.0;
    uint64_t                              radio_last_np_hash_           = 0;

    // SQLite Playlists & .m3u8 state
    std::vector<DbPlaylistRecord> playlists;
    int                           selected_playlist_idx = 0;
    std::vector<int>              selected_playlist_track_indices;
    int                           selected_playlist_row = 0;
    char                          playlist_name_input[128] = "My Mix";
    char                          m3u8_path_input[512] = "playlist.m3u8";

    // Play History & Portable Devices state
    std::vector<DbHistoryRecord>  history_records;
    int                           selected_history_row = 0;
    std::vector<std::string>      portable_mounts;
    int                           selected_device_idx = 0;

    // Active Queue (Playlist Editor), Multi-Selection, Cached Active Playback & Shuffle History
    std::vector<int>     queue_track_indices; // Indices into all_tracks
    std::vector<uint8_t> selected_queue_mask; // Multi-row selection aligned to queue_track_indices
    int                  active_queue_pos = 0;
    int                  selected_queue_pos = 0;
    int                  last_clicked_queue_pos = 0;
    bool                 has_cached_active_track = false; // Playing/paused track kept cached after queue removal until EOF
    UiTrack              cached_active_track{};
    std::vector<int>     shuffle_history;     // Visited queue positions for replayable Shuffle Prev/Next
    int                  shuffle_history_cursor = -1;
    int                  pending_shuffle_next_pos = -1; // Pre-chosen next shuffle pos for Gapless/Crossfade continuity
    uint32_t             shuffle_prng_state = 0x9E3779B9U;

    // Standard Queue Continuity pre-load tracking (Phase 11 & Phase 14 async offload)
    int                  preloaded_next_queue_pos = -1; // -1 = none, -2 = cached active track (Repeat One)
    std::string          preloaded_next_filepath;
    int                  preload_inflight_qpos = -1;
    std::string          preload_inflight_filepath;

    // AutoDJ state
    bool                 autodj_enabled = false;
    int                  autodj_source_idx = 0; // 0=Current Queue, 1=Entire Library, 2=Active Filter View
    bool                 autodj_allow_fx_transitions = true; // Phase 16: persisted FX strategy toggle (T7-T10)
    TransitionTemplateId autodj_active_template = TRANS_T1_PHRASE_BLEND_BASS_SWAP;
    float                autodj_transition_progress = 0.0f; // 0.0 .. 1.0
    bool                 autodj_transition_active = false;
    bool                 autodj_prefetch_triggered = false;
    int                  autodj_deck_a_track = -1;
    int                  autodj_deck_b_track = -1;
    uint64_t             autodj_loaded_deck_b_id = 0;
    AutoDjPoolStatus     autodj_pool_status{};
    MusicSquareBias      music_square_bias{};
    bool                 music_square_replan_pending = false;
    double               music_square_replan_timer   = 0.0;
    AutoDjTelemetry      autodj_telemetry{};

    // Full Visualizations studio state (decoupled from Top Deck MiniVisMode)
    static constexpr int kSpectrogramCols = 192;
    FullVisMode       full_vis_mode = FullVisMode::Spectrum;
    float             vis_smoothing = 0.72f;
    float             spectrum_bars[64]  = {0.0f};
    float             spectrum_peaks[64] = {0.0f};
    float             scope_samples[256] = {0.0f};
    float             scope_left[256]    = {0.0f};
    float             scope_right[256]   = {0.0f};
    VisAudioTelemetry vis_telemetry{};
    float             vu_rms_left          = 0.0f;
    float             vu_rms_right         = 0.0f;
    float             vu_peak_left         = 0.0f;
    float             vu_peak_right        = 0.0f;
    float             vu_peak_hold_left    = 0.0f;
    float             vu_peak_hold_right   = 0.0f;
    double            vu_peak_hold_timer_l = 0.0;
    double            vu_peak_hold_timer_r = 0.0;
    float             vu_phase_corr        = 0.0f;
    float             vis_beat_pulse       = 0.0f;
    uint8_t           prev_autodj_beat_bar = 255;
    std::vector<float> spectrogram_history; // kSpectrogramCols * 64 normalized [0..1]
    int               spectrogram_write_col = 0;
    double            spectrogram_accum_sec = 0.0;
    bool              spectrogram_dirty     = true;

    // File Browser / Info state
    std::string browser_current_dir;
    std::vector<std::pair<std::string, bool>> browser_entries; // (name, is_dir)
    int         browser_selected_idx = 0;

    void init_defaults(AudioEngine* engine_ptr = nullptr,
                       DatabaseManager* db_ptr = nullptr);
    void stop_background_workers();

    // Thread-safe EQ & Audio Output helpers (Phase 14)
    void set_eq_enabled(bool enabled);
    void set_eq_preamp_db(float preamp_db);
    void set_eq_band_gain(size_t band_idx, float gain_db);
    void sync_eq_to_audio_engine();
    void apply_audio_output_settings();
    void set_local_speakers_muted(bool muted);

    // Live Radio Broadcast & Companion API integration (Track N2)
    void init_radio_integration();
    void sync_radio_ui_buffers_from_config();
    bool apply_radio_settings_from_ui(bool restart_if_running = true);
    void sync_radio_catalog_snapshot();
    void sync_radio_now_playing_snapshot(bool force_sse = false);
    void poll_radio_control_commands();

    // Non-blocking background I/O & compute helpers (Phase 14 & Phase 15)
    void request_cover_art_async(const std::string& filepath);
    void request_editor_art_async(const std::string& filepath);
    void open_album_art_viewer(const UiTrack& track, bool from_editor = false);
    void close_album_art_viewer();
    void request_autodj_next_plan_async(bool commit_step = false, bool deterministic_preview = false);
    void poll_async_tasks();
    void wait_for_async_tasks();

    // SQLite Library, Folder, Playlist & History Management
    void reload_from_database();
    bool is_path_in_watched_folders(const std::string& filepath) const;
    void add_watched_folder(const std::string& folder_path, bool trigger_scan = true);
    void remove_watched_folder(const std::string& folder_path);
    void set_watched_folder_share_on_lan(const std::string& folder_path, bool share_on_lan);
    bool is_watched_folder_shared_on_lan(const std::string& folder_path) const;
    void trigger_library_rescan();
    void trigger_mir_indexing(bool reanalyze_all = false);
    void trigger_mir_indexing_for_pool(bool force_reanalyze = false);
    void rebuild_autodj_planner_pool();
    bool set_autodj_enabled(bool enable);
    bool toggle_autodj_enabled();
    void set_autodj_source(int source_idx);
    void set_autodj_allow_fx_transitions(bool allow);
    void set_music_square_bias(bool enabled,
                               float valence,
                               float arousal,
                               float sharpness,
                               bool immediate_replan = true);
    void compute_autodj_next_plan(bool commit_step = false, bool deterministic_preview = false);
    void prune_library_missing_files();
    void clear_library_database();
    int  remove_tracks_from_library(const std::vector<int>& track_indices);
    void set_track_rating(int track_idx, int rating);
    void set_current_track_rating(int rating);
    void record_track_play_stats(const UiTrack& track, bool autodj_session);
    void play_track_from_source(int track_idx, const std::string& peer_uuid);
    std::vector<std::string> build_playback_source_candidates(const UiTrack& track,
                                                              const std::string& exclude_uri = {}) const;
    std::string apply_resolved_source_uri(UiTrack& track, const std::string& resolved_uri);
    bool attempt_deck_a_failover(double resume_pos_sec,
                                 bool auto_play,
                                 const std::string& failed_uri = {});
    void refresh_shared_peer_browser();
    void play_shared_peer_browser_row(int row, bool enqueue_only = false);
    void add_tracks_to_playlist(int playlist_idx, const std::vector<int>& track_indices);
    void search_library_artist(const std::string& artist);
    void search_library_album(const std::string& album);
    int  find_track_index_by_id_or_path(uint64_t track_id, const std::string& filepath) const;

    // Tabbed Metadata Editor actions (Phase 7 & Phase 13 ReplayGain 2.0)
    void open_metadata_editor(const std::vector<int>& track_indices);
    void open_metadata_editor_single(int track_idx);
    void metadata_editor_copy_mir_bpm();
    void metadata_editor_calculate_replaygain(ReplayGainScanMode mode);
    void metadata_editor_cancel_replaygain();
    void poll_replaygain_scanner();
    bool metadata_editor_apply_save(MetadataSaveMode mode);
    bool metadata_editor_clear_db_overrides();

    void create_new_playlist(const std::string& name, bool from_current_queue);
    void rename_selected_playlist(const std::string& new_name);
    void delete_selected_playlist();
    void refresh_selected_playlist_tracks();
    void load_selected_playlist_to_queue(bool auto_play);
    void save_current_queue_to_selected_playlist();
    bool export_queue_to_m3u8(const std::string& m3u_path);
    bool import_m3u8_to_queue(const std::string& m3u_path, bool auto_play = false);
    void refresh_portable_devices();

    // Focused Structured Query Search Engine (Phase 7)
    static ParsedSearchQuery parse_search_query(const std::string& raw_query);
    static bool matches_search_query(const UiTrack& track, const ParsedSearchQuery& parsed);
    static bool matches_search_query(const UiTrack& track, const std::string& raw_query);
    bool is_search_input_dirty() const noexcept;
    void commit_search_query();
    void clear_search_query();
    void revert_search_input();

    void rebuild_library_filters();
    void sort_artist_filters();
    void sort_album_filters();
    void sort_filtered_tracks();
    void apply_artist_column_sort(int col_id, bool ascending);
    void apply_album_column_sort(int col_id, bool ascending);
    void apply_column_sort(int col_id, bool ascending);
    void reset_track_sort();
    bool is_column_visible(int col_id) const noexcept;
    void set_column_visible(int col_id, bool visible) noexcept;

    bool is_artist_selected(int idx) const;
    bool is_album_selected(int idx) const;
    bool is_library_row_selected(int row) const;
    void select_artist_item(int idx, bool ctrl_held, bool shift_held);
    void select_album_item(int idx, bool ctrl_held, bool shift_held);
    void select_library_row(int row, bool ctrl_held, bool shift_held);
    void library_select_all();
    void reset_library_filter_selections();
    std::vector<int> get_tracks_for_artist_selection() const;
    std::vector<int> get_tracks_for_album_selection() const;
    std::vector<int> get_selected_library_track_indices() const;
    void play_filtered_tracks_from_row(int row);

    // Active Queue Multi-Selection, Management, Sorting & Untracked File Handling (Phase 8)
    void sync_queue_selection_size();
    bool is_queue_pos_selected(int qpos) const;
    void select_queue_pos(int qpos, bool ctrl_held, bool shift_held);
    void queue_select_all();
    void queue_select_none();
    void queue_invert_selection();
    std::vector<int> get_selected_queue_positions() const;
    std::vector<int> get_selected_queue_track_indices() const;

    void cache_active_track_if_playing();
    void queue_clear();
    int  queue_remove_positions(const std::vector<int>& positions_to_remove);
    int  queue_remove_selected();
    int  queue_crop_selection();
    int  queue_remove_missing_items();
    int  queue_remove_duplicates();
    void queue_sort(QueueSortMode mode);
    void queue_play_tracks(const std::vector<int>& track_indices);
    void queue_jump_to(int qpos);
    void queue_enqueue_tracks(const std::vector<int>& track_indices);
    int  enqueue_external_file(const std::string& filepath, bool play_now = false);
    size_t add_files_to_queue(const std::vector<std::string>& filepaths);
    size_t add_directory_to_queue(const std::string& dir_path);
    void open_change_path_modal(int qpos);
    bool queue_change_entry_path(int qpos, const std::string& new_path, std::string* out_error = nullptr);

    void reset_shuffle_history();
    void record_shuffle_visit(int queue_pos);
    int  peek_next_queue_pos();
    void invalidate_standard_next_preload();
    void sync_standard_next_track_preload();
    void sync_active_replaygain();

    // Dirty-tracked session & queue persistence (Phase 14)
    void mark_session_dirty() noexcept { session_dirty_ = true; }
    void mark_queue_dirty() noexcept { queue_dirty_ = true; session_dirty_ = true; }
    bool is_session_dirty() const noexcept { return session_dirty_; }
    bool is_queue_dirty() const noexcept { return queue_dirty_; }
    void snapshot_clean_session_hashes();
    void save_session_to_db(bool force = false);
    void load_session_from_db();

    void apply_eq_preset(int preset_idx);
    void select_theme_by_key(const std::string& key);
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
    static std::string format_time_mmss(double seconds);
    static std::string format_file_size(uint64_t bytes);
    static std::string format_timestamp(int64_t unix_sec);
    static std::string format_gain_db(bool has_gain, float gain_db);
    static const char* camelot_key_name(uint8_t key);
};

} // namespace xcm
