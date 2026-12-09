#pragma once

#include "autodj/autodj_types.h"

#include <cstdint>
#include <mutex>
#include <sqlite3.h>
#include <string>
#include <vector>

namespace xcm {

enum MetadataOverrideBits : uint32_t {
    OVR_NONE         = 0u,
    OVR_TITLE        = 1u << 0,
    OVR_ARTIST       = 1u << 1,
    OVR_ALBUM        = 1u << 2,
    OVR_ALBUM_ARTIST = 1u << 3,
    OVR_GENRE        = 1u << 4,
    OVR_COMPOSER     = 1u << 5,
    OVR_PUBLISHER    = 1u << 6,
    OVR_COMMENT      = 1u << 7,
    OVR_YEAR         = 1u << 8,
    OVR_TRACK_NUM    = 1u << 9,
    OVR_DISC_NUM     = 1u << 10,
    OVR_TAG_BPM      = 1u << 11,
    OVR_CAMELOT_KEY  = 1u << 12,
    OVR_ALBUM_GAIN   = 1u << 13,
    OVR_TRACK_GAIN   = 1u << 14
};

struct DbTrackMetadataOverride {
    uint64_t    track_id       = 0;
    uint32_t    override_mask  = 0;
    std::string title;
    std::string artist;
    std::string album;
    std::string album_artist;
    std::string genre;
    std::string composer;
    std::string publisher;
    std::string comment;
    int         year           = 0;
    int         track_num      = 0;
    int         disc_num       = 1;
    float       tag_bpm        = 0.0f;
    uint8_t     camelot_key    = 7;
    bool        has_album_gain = false;
    float       album_gain_db  = 0.0f;
    bool        has_track_gain = false;
    float       track_gain_db  = 0.0f;
    int64_t     updated_at     = 0;
};

struct DbTableLayout {
    uint64_t             visibility_mask = 0;
    std::vector<int16_t> column_order;  // DisplayOrder for column 0..N-1
    std::vector<float>   column_widths; // Normalized widths/weights (at ui_scale = 1.0)
    int                  sort_col_id     = -1;
    bool                 sort_ascending  = true;

    std::string serialize() const;
    static bool deserialize(const std::string& text, DbTableLayout& out_layout);
};

// Minimum MIR schema version playable by AutoDJ (v4: waveforms + arousal/valence;
// v4 tracks remain playable with T1-T4 + T6-T8 while [Analyze MIR] upgrades to v5)
inline constexpr int    kMinPlayableMirVersion = 4;
// Current MIR analysis schema/feature version (v5: per-cue side_mid_ratio + onset_density for T5/T9/T10)
inline constexpr int    kCurrentMirVersion     = 5;
inline constexpr size_t kMirWaveformBins       = 160; // 160 temporal bins x 3 bands (Low, Mid, High) = 480 bytes

struct MirTrackAnalysis {
    uint64_t              track_id       = 0;
    int                   status         = 0; // 0=PENDING, 1=DONE, 2=FAILED
    int                   mir_version    = 0; // Per-track MIR version freshness (fresh when >= kCurrentMirVersion)
    float                 nominal_bpm    = 120.0f;
    uint8_t               camelot_key    = 7; // 0..23
    float                 global_energy  = 0.70f;
    float                 vocal_activity = 0.25f;
    float                 arousal        = 0.50f; // Continuous [0.0, 1.0]: Calm <-> Exciting
    float                 valence        = 0.50f; // Continuous [0.0, 1.0]: Passionate <-> Joyful
    std::vector<double>   beat_timestamps;        // Length = num_beats
    std::vector<uint8_t>  is_downbeat;            // Length = num_beats (1 if Bar Beat 1)
    std::vector<uint8_t>  waveform_rgb;           // Length = kMirWaveformBins * 3 (Low, Mid, High u8 per bin)
    std::vector<CuePoint> cues;                   // Up to 16 candidate entry/exit keypoints
};

struct DbTrackRecord {
    uint64_t    track_id        = 0;
    std::string filepath;
    int64_t     mtime           = 0;
    uint64_t    file_size       = 0;
    std::string title;
    std::string artist;
    uint32_t    artist_hash     = 0;
    std::string album;
    uint32_t    album_hash      = 0;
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
    int         sample_rate     = 44100;
    int         channels        = 2;
    int         rating          = 0; // 0..5 stars
    int         play_count      = 0;
    int64_t     last_played_at  = 0;
    bool        has_album_gain  = false;
    float       album_gain_db   = 0.0f;
    bool        has_track_gain  = false;
    float       track_gain_db   = 0.0f;
    float       tag_bpm         = 0.0f; // Explicit BPM tag / override (> 0.0 means authoritative)
    int         tag_camelot_key = -1;   // Explicit Key tag / override (0..23 authoritative; -1 = untagged)
    std::string tag_mood;               // Optional standard MOOD / TMOO tag
    int64_t     date_added      = 0;    // Preserved across rescans
    int64_t     last_updated_at = 0;    // Updated on scan or metadata edit
    uint32_t    override_mask   = 0;    // Active DB metadata override bits

    // AutoDJ analysis descriptors (joined from autodj_analysis & autodj_cues)
    int         mir_status      = 0;      // 0=PENDING, 1=DONE, 2=FAILED
    int         mir_version     = 0;      // Per-track MIR version freshness
    float       mir_bpm         = 0.0f;   // Raw MIR-estimated BPM from autodj_analysis
    float       nominal_bpm     = 120.0f; // Effective BPM (authoritative tag_bpm > 0 ? tag_bpm : mir_bpm)
    uint8_t     camelot_key     = 7;      // 0..23
    float       global_energy   = 0.70f;
    float       vocal_activity  = 0.25f;
    float       arousal         = 0.50f;  // Continuous [0.0, 1.0]: Calm <-> Exciting
    float       valence         = 0.50f;  // Continuous [0.0, 1.0]: Passionate <-> Joyful
    uint32_t    num_beats       = 0;
    uint64_t    audio_hash      = 0;      // Track N1: tag-independent XXH64 of audio stream payload
    uint64_t    recording_key   = 0;      // Track N1: normalized (artist|album|disc|track|title) XXH64
};

struct DbFolderRecord {
    int64_t     folder_id    = 0;
    std::string path;
    int64_t     added_at     = 0;
    int64_t     last_scan    = 0;
    bool        share_on_lan = false; // Track N1: opt-in per-folder LAN sharing (default Off)
};

struct DbLanNodeConfig {
    bool        lan_enabled      = false; // Global LAN Federation opt-in (default Off)
    std::string node_uuid;
    std::string display_name;
    uint16_t    https_port       = 42871;
    uint16_t    discovery_port   = 42870;
    std::string cert_pem;
    std::string privkey_pem;
    std::string cert_fingerprint;
    int64_t     catalog_revision = 1;
    std::string firewall_ack_sig; // Persisted zone:udp:tcp signature once inbound LAN/firewall is verified
};

struct DbNetworkPeer {
    std::string peer_uuid;
    std::string display_name;
    std::string last_host;
    uint16_t    https_port       = 42871;
    std::string cert_fingerprint; // Pinned lowercase 64-char SHA-256 hex of peer DER cert
    std::string auth_token_hex;   // Shared 256-bit hex bearer token established during PIN pairing
    int64_t     paired_at        = 0;
    int64_t     last_seen_at     = 0;
    int64_t     last_synced_rev  = 0;
    int         remote_track_cnt = 0;
    bool        muted            = false;
};

// Track N2: Live Ogg/Opus Internet Radio & Companion API Configuration
enum class RadioTlsMode : int {
    ReverseProxyHttp = 0, // Plain HTTP intended for LAN or Reverse Proxy (Caddy/Nginx/Cloudflare/Tailscale)
    DirectSelfSigned = 1, // Direct mbedTLS HTTPS using auto-generated ECDSA P-256 cert (QR-pinned)
    DirectCustomPem  = 2  // Direct mbedTLS HTTPS using host-supplied PEM certificate & private key files
};

struct DbRadioConfig {
    bool        radio_enabled       = false; // Persisted broadcast enabled preference
    std::string station_name;                // Defaults to "<hostname> Radio"
    std::string bind_address        = "0.0.0.0";
    uint16_t    port                = 42880; // Isolated from LAN Mesh port (42871)
    int         bitrate_kbps        = 128;   // 96..192 kbps Opus
    bool        public_stream       = true;  // true = open listening, false = auth required to listen
    int         tls_mode            = 0;     // RadioTlsMode (0=HTTP, 1=Self-Signed HTTPS, 2=Custom PEM HTTPS)
    std::string custom_cert_path;
    std::string custom_key_path;
    std::string public_url;                  // Optional external URL for Web Listener & QR pairing
    std::string cert_pem;                    // Dedicated self-signed radio TLS cert (isolated from LAN cert)
    std::string privkey_pem;
    std::string cert_fingerprint;
    bool        mute_local_speakers = false;
    std::string firewall_ack_sig;            // "radio:<port>" once user configured/dismissed Linux firewall
};

struct DbRadioUser {
    int64_t     user_id         = 0;
    std::string username;
    bool        can_control     = true;  // Playback, queue, AutoDJ, Music Squares control
    bool        can_download    = false; // Opt-in track download (off by default)
    bool        revoked         = false;
    int64_t     created_at      = 0;
    int64_t     last_seen_at    = 0;
    int         active_sessions = 0;     // Non-revoked bound devices count
};

struct DbRadioSession {
    int64_t     session_id   = 0;
    int64_t     user_id      = 0;
    std::string username;
    std::string device_name;
    int64_t     created_at   = 0;
    int64_t     last_used_at = 0;
    bool        revoked      = false;
};

struct DbRemoteTrackRecord {
    std::string peer_uuid;
    uint64_t    remote_track_id    = 0;
    uint64_t    synthetic_track_id = 0; // Deterministic XXH64("xcm_remote|" + peer_uuid + "|" + remote_track_id)
    std::string relative_path;
    std::string filename;
    int64_t     mtime              = 0;
    uint64_t    file_size          = 0;
    std::string title;
    std::string artist;
    uint32_t    artist_hash        = 0;
    std::string album;
    uint32_t    album_hash         = 0;
    std::string album_artist;
    std::string genre;
    std::string composer;
    std::string publisher;
    std::string comment;
    std::string codec_type;
    int         year               = 0;
    int         track_num          = 0;
    int         disc_num           = 1;
    double      duration_sec       = 0.0;
    int         bitrate_kbps       = 0;
    int         sample_rate        = 44100;
    int         channels           = 2;
    bool        has_album_gain     = false;
    float       album_gain_db      = 0.0f;
    bool        has_track_gain     = false;
    float       track_gain_db      = 0.0f;
    float       tag_bpm            = 0.0f;
    int64_t     date_added         = 0;
    int64_t     last_updated_at    = 0;
    uint64_t    audio_hash         = 0;
    uint64_t    recording_key      = 0;
    bool        has_artwork        = false;

    // Strictly isolated local user stats (stored only on this machine in remote_user_stats)
    int         local_rating       = 0;
    int         local_play_count   = 0;
    int64_t     local_last_played  = 0;

    // Owner-analyzed MIR v5 descriptors (joined from remote_autodj_analysis & remote_autodj_cues)
    int         mir_status         = 0;
    int         mir_version        = 0;
    float       mir_bpm            = 0.0f;
    float       nominal_bpm        = 120.0f;
    uint8_t     camelot_key        = 7;
    float       global_energy      = 0.70f;
    float       vocal_activity     = 0.25f;
    float       arousal            = 0.50f;
    float       valence            = 0.50f;
    uint32_t    num_beats          = 0;
};

struct DbLanSharedTrackExport {
    DbTrackRecord    track;
    std::string      relative_path;
    std::string      filename;
    bool             has_artwork = false;
    bool             has_mir     = false;
    MirTrackAnalysis mir;
};

struct DbLanCatalogPage {
    int64_t                             server_revision   = 1;
    bool                                has_more          = false;
    uint64_t                            next_after_id     = 0;
    std::vector<DbLanSharedTrackExport> upserts;
    std::vector<uint64_t>               deleted_track_ids;
};

struct DbPlaylistRecord {
    int64_t     playlist_id = 0;
    std::string name;
    int         track_count = 0;
    int64_t     created_at  = 0;
    int64_t     updated_at  = 0;
};

struct DbHistoryRecord {
    int64_t     history_id     = 0;
    uint64_t    track_id       = 0;
    std::string filepath;
    std::string title;
    std::string artist;
    std::string album;
    double      duration_sec   = 0.0;
    int64_t     played_at      = 0;
    bool        autodj_session = false;
};

struct DbSessionQueueItem {
    uint64_t    track_id = 0; // Non-zero for tracked library files; 0 for untracked/ephemeral files
    std::string filepath;     // Non-empty ONLY for untracked/ephemeral files (persisted by filepath only)
};

struct DbSessionState {
    float                 volume_pct           = 82.0f;
    float                 pan_balance          = 0.0f;
    double                elapsed_sec          = 0.0;
    int                   active_queue_pos     = 0;
    int                   selected_queue_pos   = 0;
    int                   repeat_mode          = 1; // 0=Off, 1=All, 2=One
    bool                  shuffle_enabled      = false;
    bool                  clock_show_remaining = false;
    int                   mini_vis_mode        = 0;
    float                 vis_smoothing        = 0.72f;
    int                   theme_id             = 0;
    int                   workspace_tab        = 0;
    int                   top_deck_tab         = 0;
    int                   library_nav          = 0;
    bool                  playlist_collapsed   = false;
    bool                  eq_enabled           = true;
    bool                  eq_auto              = false;
    int                   eq_preset_idx        = 0;
    float                 preamp_db            = 0.0f;
    float                 eq_bands_db[10]      = {0.0f};
    int                   sort_column_idx      = -1;
    bool                  sort_ascending       = true;
    std::string           browser_current_dir;
    int                   audio_backend_idx    = 0;
    int                   buffer_latency_ms    = 12;
    bool                  gapless_playback     = true;
    bool                  replaygain_enabled   = true;
    bool                  close_to_tray        = false;
    int                   ui_scale_mode        = 0; // 0=Auto, 1=100%, 2=125%, 3=150%, 4=175%, 5=200%
    uint64_t              table_column_mask    = 0; // 64-bit bitmask of visible Track Table columns
    std::string                      tracks_table_layout;      // Serialized DbTableLayout for Local Media Tracks
    std::string                      artists_table_layout;     // Serialized DbTableLayout for Local Media Artists
    std::string                      albums_table_layout;      // Serialized DbTableLayout for Local Media Albums
    int                              autodj_source_idx       = 0;     // 0=Current Queue, 1=Entire Library, 2=Active Filter View
    bool                             autodj_allow_fx_transitions = true; // Phase 16: allow T7-T10 FX strategies (auto-gated by arousal)
    float                            music_square_valence    = 0.50f; // [0.0, 1.0] Passionate <-> Joyful
    float                            music_square_arousal    = 0.50f; // [0.0, 1.0] Calm <-> Exciting
    float                            music_square_sharpness  = 0.35f; // [0.0, 1.0] Bias sharpness
    bool                             music_square_enabled    = false; // Explicit On/Off toggle for Music Squares
    float                            standard_crossfade_sec  = 0.0f;  // 0.0..12.0s queue crossfade (non-AutoDJ only)
    int                              full_vis_mode           = 0;     // 0..5 decoupled [Visualizations] studio mode
    int                              aero_tint_preset        = 0;     // 0=Sky, 1=Frost, 2=Cobalt, 3=Graphite, 4=Emerald
    float                            aero_glass_opacity      = 0.62f; // [0.25, 0.90] Windows 7 Aero Glass opacity
    std::string                      active_theme_key;                // External/built-in .theme id (e.g. "classic_dark", custom slug)
    std::vector<uint64_t>            queue_track_ids;          // Legacy tracked-only queue IDs
    std::vector<DbSessionQueueItem>  queue_items;              // Tracked (track_id) + untracked (filepath only) queue items
};

class DatabaseManager {
public:
    DatabaseManager() = default;
    ~DatabaseManager();

    DatabaseManager(const DatabaseManager&) = delete;
    DatabaseManager& operator=(const DatabaseManager&) = delete;

    bool open(const std::string& db_path);
    void close();
    bool initialize_schema();
    void release_cache_memory() noexcept;

    sqlite3* handle() const noexcept { return db_; }

    // Watched Library Folders
    bool add_library_folder(const std::string& path);
    bool remove_library_folder(const std::string& path);
    std::vector<DbFolderRecord> list_library_folders();
    bool update_folder_scan_time(const std::string& path, int64_t scan_time);
    bool set_library_folder_share_on_lan(const std::string& path, bool share_on_lan);
    size_t count_shared_local_tracks();
    bool is_filepath_shared_on_lan(const std::string& filepath);

    // LAN Mesh Node Configuration & Paired Peers (Track N1)
    bool load_lan_node_config(DbLanNodeConfig& out_cfg);
    bool save_lan_node_config(const DbLanNodeConfig& cfg);
    int64_t bump_lan_catalog_revision();

    bool upsert_network_peer(const DbNetworkPeer& peer);
    std::vector<DbNetworkPeer> list_network_peers();
    bool get_network_peer(const std::string& peer_uuid, DbNetworkPeer& out_peer);
    bool update_network_peer_seen(const std::string& peer_uuid,
                                  const std::string& display_name,
                                  const std::string& last_host,
                                  uint16_t https_port,
                                  int64_t seen_at,
                                  int remote_track_cnt);
    bool set_network_peer_muted(const std::string& peer_uuid, bool muted);
    bool remove_network_peer(const std::string& peer_uuid);

    // Live Radio Broadcast & Companion Auth (Track N2)
    bool load_radio_config(DbRadioConfig& out_cfg);
    bool save_radio_config(const DbRadioConfig& cfg);

    bool create_radio_user(const std::string& username,
                           bool can_control,
                           bool can_download,
                           int64_t& out_user_id);
    std::vector<DbRadioUser> list_radio_users();
    bool get_radio_user_by_id(int64_t user_id, DbRadioUser& out_user);
    bool get_radio_user_by_name(const std::string& username, DbRadioUser& out_user);
    bool update_radio_user_permissions(int64_t user_id, bool can_control, bool can_download);
    bool set_radio_user_revoked(int64_t user_id, bool revoked);
    bool delete_radio_user(int64_t user_id);

    bool create_radio_pairing_token(int64_t user_id,
                                    const std::string& code_hash,
                                    int64_t expires_at);
    bool consume_radio_pairing_token(const std::string& code_hash,
                                     int64_t now_unix,
                                     const std::string& device_name,
                                     const std::string& session_token_hash,
                                     DbRadioUser& out_user,
                                     int64_t& out_session_id);
    bool validate_radio_session(const std::string& session_token_hash,
                                int64_t now_unix,
                                DbRadioUser& out_user,
                                DbRadioSession& out_session);
    std::vector<DbRadioSession> list_radio_sessions(int64_t filter_user_id = 0);
    bool revoke_radio_session(int64_t session_id);
    bool revoke_radio_session_by_hash(const std::string& session_token_hash);
    void prune_expired_radio_pairing_tokens(int64_t now_unix);

    // LAN Catalog Delta Export, Remote Cache & Isolated Personal Stats (Milestone N1.2)
    bool export_shared_catalog_changes(int64_t since_rev,
                                       uint64_t after_track_id,
                                       size_t limit,
                                       DbLanCatalogPage& out_page);

    bool apply_remote_catalog_page(const std::string& peer_uuid,
                                   const std::vector<DbLanSharedTrackExport>& upserts,
                                   const std::vector<uint64_t>& deleted_remote_ids,
                                   int64_t new_synced_rev,
                                   bool update_synced_rev);

    std::vector<DbRemoteTrackRecord> load_remote_tracks(const std::string& filter_peer_uuid = {});
    bool clear_remote_peer_catalog(const std::string& peer_uuid);
    size_t count_cached_remote_tracks(const std::string& peer_uuid);

    bool update_remote_user_rating(uint64_t recording_key, int rating);
    bool record_remote_play_history(const std::string& peer_uuid,
                                    uint64_t remote_track_id,
                                    uint64_t recording_key,
                                    const std::string& stream_uri,
                                    const std::string& title,
                                    const std::string& artist,
                                    const std::string& album,
                                    double duration_sec,
                                    bool autodj_session);

    // Tracks CRUD
    bool upsert_track(const DbTrackRecord& rec);
    bool upsert_tracks_batch(const std::vector<DbTrackRecord>& records);
    std::vector<DbTrackRecord> load_all_tracks();
    bool load_track_by_id(uint64_t track_id, DbTrackRecord& out_rec);
    bool has_track(uint64_t track_id);
    bool has_track_by_filepath(const std::string& filepath, uint64_t* out_track_id = nullptr);
    bool update_track_rating(uint64_t track_id, int rating);
    bool delete_track(uint64_t track_id);
    int  delete_tracks(const std::vector<uint64_t>& track_ids);
    int  prune_missing_tracks();
    bool clear_all_tracks();

    // DB Metadata Override Layer & File-Write Sync (Phase 7)
    bool save_track_metadata_override(const DbTrackMetadataOverride& ovr);
    bool load_track_metadata_override(uint64_t track_id, DbTrackMetadataOverride& out_ovr);
    bool clear_track_metadata_override(uint64_t track_id, uint32_t clear_mask = 0xFFFFFFFFu);
    bool update_track_after_file_write(const DbTrackRecord& updated_rec, uint32_t clear_override_mask = 0xFFFFFFFFu);

    // AutoDJ MIR Analysis & Structural Cues Persistence (Phase 5 & Phase 9)
    std::vector<DbTrackRecord> load_pending_mir_tracks(bool include_failed = false);
    std::vector<DbTrackRecord> load_mir_tracks_by_ids(const std::vector<uint64_t>& track_ids,
                                                      bool only_stale_or_pending = true);
    bool save_mir_analysis(const MirTrackAnalysis& analysis);
    bool save_mir_analysis_batch(const std::vector<MirTrackAnalysis>& batch);
    bool mark_mir_analysis_failed(uint64_t track_id);
    bool reset_all_mir_status();
    bool load_mir_analysis(uint64_t track_id, MirTrackAnalysis& out_analysis);
    std::vector<MirTrackAnalysis> load_all_mir_analyses();

    // Play History
    bool record_play_history(uint64_t track_id, bool autodj_session);
    std::vector<DbHistoryRecord> load_play_history(int limit = 200);
    bool clear_play_history();

    // SQLite Internal Playlists
    int64_t create_playlist(const std::string& name);
    bool rename_playlist(int64_t playlist_id, const std::string& new_name);
    bool delete_playlist(int64_t playlist_id);
    std::vector<DbPlaylistRecord> list_playlists();
    bool save_playlist_tracks(int64_t playlist_id, const std::vector<uint64_t>& track_ids);
    std::vector<uint64_t> load_playlist_tracks(int64_t playlist_id);

    // External .m3u / .m3u8 Import & Export
    static bool export_m3u8(const std::string& m3u_path, const std::vector<DbTrackRecord>& tracks);
    static std::vector<std::string> import_m3u8(const std::string& m3u_path);

    // Persistent Player Session State (Volume, Seek, Queue, EQ, Layout)
    bool save_session_state(const DbSessionState& state,
                            bool write_session_row = true,
                            bool write_queue = true);
    bool load_session_state(DbSessionState& out_state);

    uint64_t session_row_write_count() const noexcept { return session_row_writes_; }
    uint64_t session_queue_write_count() const noexcept { return session_queue_writes_; }

    // Hashing Utilities
    static uint64_t compute_track_id(const std::string& canonical_path, int64_t mtime);
    static uint64_t compute_remote_synthetic_track_id(const std::string& peer_uuid, uint64_t remote_track_id);
    static uint64_t compute_recording_key(const std::string& artist,
                                          const std::string& album,
                                          int disc_num,
                                          int track_num,
                                          const std::string& title);
    static uint64_t compute_audio_hash_file(const std::string& filepath,
                                            const std::string& codec_type,
                                            double duration_sec,
                                            uint64_t file_size);
    static std::string make_remote_stream_uri(const std::string& peer_uuid,
                                              uint64_t remote_track_id,
                                              const std::string& filename);
    static bool parse_remote_stream_uri(const std::string& uri,
                                        std::string& out_peer_uuid,
                                        uint64_t& out_remote_track_id,
                                        std::string* out_filename = nullptr);
    static uint32_t compute_string_hash32(const std::string& normalized_str);
    static std::string normalize_for_hash(const std::string& str);

private:
    bool execute_sql_unlocked(const char* sql);
    bool upsert_track_unlocked(const DbTrackRecord& rec, sqlite3_stmt* stmt_track, sqlite3_stmt* stmt_mir);
    int64_t bump_lan_catalog_revision_unlocked();

    mutable std::mutex mutex_;
    sqlite3* db_ = nullptr;
    uint64_t session_row_writes_        = 0;
    uint64_t session_queue_writes_      = 0;
    bool     shared_track_count_valid_  = false;
    size_t   cached_shared_track_count_ = 0;
};

} // namespace xcm
