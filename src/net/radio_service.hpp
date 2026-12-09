#pragma once

#include "db/database.hpp"
#include "net/lan_firewall.hpp"
#include "net/qr_code.hpp"
#include "net/radio_broadcaster.hpp"
#include "net/radio_http_server.hpp"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace xcm {
class AudioEngine;
}

namespace xcm::net {

class LanMeshService;

inline constexpr uint16_t kDefaultRadioPort = 42880;

struct RadioTrackView {
    uint64_t    track_id        = 0;
    std::string title;
    std::string artist;
    std::string album;
    std::string album_artist;
    std::string genre;
    std::string composer;
    std::string publisher;
    std::string comment;
    std::string codec_type;
    std::string filename;
    std::string extension;
    int         year            = 0;
    int         track_num       = 0;
    int         disc_num        = 1;
    double      duration_sec    = 0.0;
    int         bitrate_kbps    = 0;
    int         sample_rate_hz  = 44100;
    uint64_t    file_size_bytes = 0;
    float       bpm             = 0.0f;
    uint8_t     camelot_key     = 7;
    int         rating          = 0;
    int         play_count      = 0;
    bool        has_mir         = false;
    int         mir_version     = 0;
    bool        mir_from_peer   = false;
    std::string source_label    = "Local"; // "Local", "Both", "Peer(s)"
    bool        in_library      = true;
    bool        is_local        = true;
    std::string local_filepath;
    std::string remote_peer_uuid;
    uint64_t    remote_track_id = 0;
};

struct RadioPlaylistView {
    int64_t               playlist_id = 0;
    std::string           name;
    std::vector<uint64_t> track_ids;
};

struct RadioCatalogSnapshot {
    std::vector<RadioTrackView>                   tracks;
    std::unordered_map<uint64_t, size_t>          id_to_index;
    std::vector<RadioPlaylistView>                playlists;
};

struct RadioNowPlayingSnapshot {
    std::string    playback_status       = "stopped"; // "playing", "paused", "stopped"
    double         elapsed_sec           = 0.0;
    double         duration_sec          = 0.0;
    bool           shuffle_enabled       = false;
    std::string    repeat_mode           = "all";     // "off", "all", "one"
    bool           autodj_enabled        = false;
    bool           autodj_pool_ready     = false;
    std::string    autodj_block_reason;
    int            autodj_source_idx     = 0;
    bool           autodj_allow_fx       = true;
    std::string    autodj_active_tpl;
    bool           autodj_has_plan       = false;
    bool           autodj_transition_active = false;
    float          autodj_transition_progress = 0.0f;
    std::string    autodj_planned_tpl;
    double         autodj_out_cue_sec    = 0.0;
    double         autodj_in_cue_sec     = 0.0;
    int            autodj_overlap_bars   = 0;
    bool           has_autodj_next_track = false;
    RadioTrackView autodj_next_track;
    bool           music_square_enabled  = false;
    float          music_square_valence  = 0.50f;
    float          music_square_arousal  = 0.50f;
    float          music_square_sharpness = 0.35f;
    bool           mute_local_speakers   = false;
    int            active_queue_pos      = -1;
    bool           has_current_track     = false;
    RadioTrackView current_track;
    std::vector<RadioTrackView> queue;
    int            lan_online_peers      = 0;
    int            lan_total_peers       = 0;
};

enum class RadioControlAction : uint8_t {
    PlaybackPlay = 0,
    PlaybackPause,
    PlaybackToggle,
    PlaybackStop,
    PlaybackNext,
    PlaybackPrev,
    PlaybackSeek,
    SetModes,
    QueuePlayTrack,
    QueuePlayTracks,
    QueueEnqueueTracks,
    QueuePlayNextTracks,
    QueuePlayPlaylist,
    QueueJumpIndex,
    QueueRemoveIndex,
    QueueRemoveIndices,
    QueueClear,
    QueueMoveItem,
    QueueMoveIndices,
    SetAutoDj,
    SetMusicSquares
};

struct RadioControlCommand {
    RadioControlAction    action            = RadioControlAction::PlaybackToggle;
    std::string           actor_username;
    double                seek_sec          = 0.0;
    bool                  has_shuffle       = false;
    bool                  shuffle           = false;
    bool                  has_repeat        = false;
    int                   repeat_mode       = 1; // 0=Off, 1=All, 2=One
    uint64_t              track_id          = 0;
    std::vector<uint64_t> track_ids;
    int64_t               playlist_id       = 0;
    int                   index_a           = -1;
    int                   index_b           = -1;
    std::vector<int>      indices;
    bool                  has_autodj_en     = false;
    bool                  autodj_enabled    = false;
    bool                  has_autodj_src    = false;
    int                   autodj_source_idx = 0;
    bool                  has_autodj_fx     = false;
    bool                  autodj_allow_fx   = true;
    bool                  has_ms_enabled    = false;
    bool                  ms_enabled        = false;
    bool                  has_ms_coords     = false;
    float                 ms_valence        = 0.5f;
    float                 ms_arousal        = 0.5f;
    bool                  has_ms_sharp      = false;
    float                 ms_sharpness      = 0.35f;
};

struct RadioPairingTicket {
    int64_t     user_id        = 0;
    std::string username;
    std::string code;          // Formatted "XXXX-XXXX"
    std::string pair_uri;      // "xcmusic-radio://pair?url=...&code=...[&fp=...]"
    int64_t     expires_at     = 0;
    QrCode      qr;
};

struct RadioEventLogEntry {
    int64_t     timestamp_unix = 0;
    std::string message;
};

/**
 * Live Internet Radio & Companion API Orchestrator (Track N2, Milestone N2.1).
 *
 * Isolates all public/companion endpoints on its own configurable port (default 42880),
 * supports Reverse-Proxy HTTP and direct mbedTLS HTTPS, enforces host-created named users
 * with one-time QR/code binding and SHA-256 hashed revocable bearer sessions, and enforces
 * strict read-only library boundaries.
 */
class RadioService {
public:
    // Optional stateless search filter hook (reuses UiState's structured `?` query parser)
    using CatalogFilterFn = std::function<std::vector<size_t>(
        const std::string& query, const std::vector<RadioTrackView>& tracks)>;

    RadioService() = default;
    ~RadioService();

    RadioService(const RadioService&) = delete;
    RadioService& operator=(const RadioService&) = delete;

    bool init(DatabaseManager* db,
              AudioEngine* audio,
              LanMeshService* lan_service = nullptr);
    void shutdown();

    // Runtime overrides (e.g., CLI flags --radio-port / --public-url)
    void apply_cli_overrides(uint16_t override_port, const std::string& override_public_url);

    // Broadcast lifecycle
    bool start_broadcast(std::string* out_err = nullptr);
    void stop_broadcast(bool persist_disabled = true);
    bool is_broadcasting() const noexcept {
        return server_.is_running() && broadcaster_.is_running();
    }
    bool is_tls_active() const noexcept { return server_.is_tls(); }
    uint16_t bound_port() const noexcept { return server_.bound_port(); }
    int  active_listener_count() const noexcept { return broadcaster_.active_listener_count(); }

    // Configuration (persisted in radio_config)
    DbRadioConfig get_config_snapshot() const;
    bool update_config(const DbRadioConfig& new_cfg, bool restart_if_running, std::string* out_err = nullptr);
    std::string effective_base_url() const;
    std::string effective_stream_url() const;
    std::vector<std::string> local_lan_base_urls() const;

    // Linux Firewall helper (passive capability check; Polkit invoked ONLY on explicit user click)
    LanFirewallStatus get_firewall_status() const;
    void allow_radio_port_in_firewall_async();
    void dismiss_firewall_tip();

    // Host user & QR pairing management (local host only — never exposed to Companion API)
    bool create_user_and_pairing_ticket(const std::string& username,
                                        bool can_control,
                                        bool can_download,
                                        RadioPairingTicket& out_ticket,
                                        std::string* out_err = nullptr);
    bool generate_pairing_ticket_for_user(int64_t user_id,
                                          RadioPairingTicket& out_ticket,
                                          std::string* out_err = nullptr);
    std::vector<DbRadioUser>    list_users() const;
    std::vector<DbRadioSession> list_sessions(int64_t filter_user_id = 0) const;
    bool update_user_permissions(int64_t user_id, bool can_control, bool can_download);
    bool set_user_revoked(int64_t user_id, bool revoked);
    bool delete_user(int64_t user_id);
    bool revoke_session(int64_t session_id);

    // State publishing from UiState / HeadlessTui (lock-free atomic/shared_ptr snapshots)
    void set_catalog_filter_fn(CatalogFilterFn fn);
    void publish_catalog_snapshot(std::shared_ptr<const RadioCatalogSnapshot> catalog);
    void publish_now_playing_snapshot(std::shared_ptr<const RadioNowPlayingSnapshot> now_playing,
                                      bool major_change = false);

    // Control command queue drained on host main thread
    std::vector<RadioControlCommand> poll_control_commands();

    // Rolling event log for Desktop UI & Headless TUI
    void push_event_log(const std::string& msg);
    std::vector<RadioEventLogEntry> recent_events(size_t max_count = 16) const;

    // Static pairing code helpers (useful for unit tests)
    static std::string generate_pairing_code();
    static std::string normalize_pairing_code(const std::string& raw);
    static std::string url_encode(const std::string& raw);
    static std::string url_decode(const std::string& raw);

private:
    bool ensure_radio_tls_material_locked(std::string& out_cert_pem,
                                          std::string& out_key_pem,
                                          std::string& out_fp,
                                          std::string* out_err);

    void handle_http_request(const HttpRequest& req, RadioHttpResponse& resp);

    // Auth & rate-limiting helpers
    std::string extract_bearer_token(const HttpRequest& req) const;
    bool authenticate_request(const HttpRequest& req,
                              DbRadioUser& out_user,
                              DbRadioSession& out_session) const;
    bool check_pair_rate_limit(const std::string& client_ip);
    void record_pair_failure(const std::string& client_ip);

    // Route handlers
    void handle_web_listener_html(const HttpRequest& req, RadioHttpResponse& resp);
    void handle_info(const HttpRequest& req, RadioHttpResponse& resp);
    void handle_stream_ogg(const HttpRequest& req, RadioHttpResponse& resp);
    void handle_sse_events(const HttpRequest& req, RadioHttpResponse& resp);
    void handle_auth_pair(const HttpRequest& req, RadioHttpResponse& resp);
    void handle_auth_me(const HttpRequest& req, RadioHttpResponse& resp);
    void handle_auth_logout(const HttpRequest& req, RadioHttpResponse& resp);
    void handle_now_playing(const HttpRequest& req, RadioHttpResponse& resp);
    void handle_artwork(const HttpRequest& req, const std::string& id_segment, RadioHttpResponse& resp);
    void handle_library_tracks(const HttpRequest& req, RadioHttpResponse& resp);
    void handle_library_artists(const HttpRequest& req, RadioHttpResponse& resp);
    void handle_library_albums(const HttpRequest& req, RadioHttpResponse& resp);
    void handle_playlists(const HttpRequest& req, RadioHttpResponse& resp);
    void handle_playlist_detail(const HttpRequest& req, int64_t playlist_id, RadioHttpResponse& resp);
    void handle_queue_get(const HttpRequest& req, RadioHttpResponse& resp);
    void handle_control_route(const HttpRequest& req, const std::string& subroute, RadioHttpResponse& resp);
    void handle_track_download(const HttpRequest& req, uint64_t track_id, RadioHttpResponse& resp);

    std::string build_now_playing_json(const RadioNowPlayingSnapshot* np,
                                       bool include_download_flag) const;
    void notify_sse_state_changed();
    void refresh_firewall_capabilities_locked();
    void note_remote_lan_peer_reached(const std::string& peer_ip);

    DatabaseManager* db_          = nullptr;
    AudioEngine*     audio_       = nullptr;
    LanMeshService*  lan_service_ = nullptr;

    mutable std::mutex cfg_mtx_;
    DbRadioConfig      cfg_;
    uint16_t           cli_override_port_ = 0;
    std::string        cli_override_public_url_;
    LanFirewallStatus  firewall_status_{};
    std::mutex         firewall_thread_mtx_;
    std::thread        firewall_op_thread_;

    RadioBroadcaster   broadcaster_;
    RadioHttpServer    server_;

    mutable std::mutex                          snap_mtx_;
    std::shared_ptr<const RadioCatalogSnapshot> catalog_snap_;
    std::shared_ptr<const RadioNowPlayingSnapshot> now_playing_snap_;
    CatalogFilterFn                             catalog_filter_fn_;

    std::mutex                       cmd_mtx_;
    std::vector<RadioControlCommand> pending_cmds_;

    std::mutex              sse_mtx_;
    std::condition_variable sse_cv_;
    uint64_t                sse_seq_ = 1;
    std::atomic<bool>       sse_stopping_{false};

    std::mutex                                          rate_mtx_;
    std::unordered_map<std::string, std::deque<int64_t>> pair_fail_times_;

    mutable std::mutex             log_mtx_;
    std::deque<RadioEventLogEntry> event_log_;
};

} // namespace xcm::net
