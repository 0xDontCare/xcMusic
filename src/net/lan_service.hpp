#pragma once

#include "db/database.hpp"
#include "net/http_tls.hpp"
#include "net/lan_firewall.hpp"
#include "net/net_identity.hpp"
#include "net/net_socket.hpp"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace xcm::net {

inline constexpr const char* kLanMulticastGroup    = "239.255.88.67";
inline constexpr uint16_t    kDefaultDiscoveryPort = 42870;
inline constexpr uint16_t    kDefaultHttpsPort     = 42871;

struct DiscoveredLanPeer {
    std::string peer_uuid;
    std::string display_name;
    std::string host;
    uint16_t    https_port       = kDefaultHttpsPort;
    std::string cert_fingerprint;
    int         shared_tracks    = 0;
    int64_t     catalog_revision = 1;
    int64_t     last_seen_unix   = 0;
};

struct PairedPeerStatus {
    std::string peer_uuid;
    std::string display_name;
    std::string host;
    uint16_t    https_port        = kDefaultHttpsPort;
    std::string cert_fingerprint;
    bool        muted             = false;
    bool        online            = false;
    float       ewma_rtt_ms       = 0.0f;
    float       reliability_score = 0.0f; // [0.0, 1.0] source election health metric
    int         shared_tracks     = 0;
    int64_t     catalog_revision  = 0;
    int64_t     last_synced_rev   = 0;
    int64_t     last_seen_unix    = 0;
};

struct IncomingPairPrompt {
    bool        active            = false;
    std::string client_uuid;
    std::string client_name;
    std::string client_ip;
    uint16_t    client_https_port = 0;
    std::string pin_6digits;
    int         seconds_remaining = 0;
};

struct OutgoingPairSession {
    bool        awaiting_pin      = false;
    bool        busy              = false;
    std::string target_host;
    uint16_t    target_port       = kDefaultHttpsPort;
    std::string peer_uuid;
    std::string peer_name;
    std::string server_cert_fp;
    std::string challenge_nonce;
    int         expires_in_sec    = 0;
    std::string status_msg;
    std::string error_msg;
};

struct PeerHelloInfo {
    std::string peer_uuid;
    std::string display_name;
    uint16_t    https_port       = kDefaultHttpsPort;
    std::string cert_fingerprint;
    int         shared_tracks    = 0;
    int64_t     catalog_revision = 1;
};

struct PairedPeerEndpoint {
    std::string          peer_uuid;
    std::string          display_name;
    std::string          host;
    uint16_t             https_port       = kDefaultHttpsPort;
    std::string          cert_fingerprint;
    std::string          auth_token_hex;
    NodeIdentityMaterial local_identity;
    bool                 online           = false;
    bool                 muted            = false;
};

class LanMeshService {
public:
    using CustomApiHandlerFn = std::function<bool(const HttpRequest& req,
                                                  const DbNetworkPeer& authed_peer,
                                                  HttpResponse& resp)>;

    LanMeshService();
    ~LanMeshService();

    LanMeshService(const LanMeshService&) = delete;
    LanMeshService& operator=(const LanMeshService&) = delete;

    // Initializes config & paired peers from SQLite. If lan_enabled was persisted true, starts server/discovery.
    bool init(DatabaseManager* db,
              uint16_t override_https_port = 0,
              uint16_t override_discovery_port = 0,
              bool enable_multicast = true);

    void shutdown();

    bool set_enabled(bool enabled, std::string* out_err = nullptr);
    bool is_enabled() const noexcept { return enabled_.load(); }
    bool is_running() const noexcept { return server_.is_running(); }

    uint16_t bound_https_port() const noexcept { return server_.bound_port(); }
    uint16_t bound_discovery_port() const noexcept { return bound_discovery_port_.load(); }

    DbLanNodeConfig get_node_config_snapshot() const;
    bool set_display_name(const std::string& new_name);
    bool set_configured_https_port(uint16_t new_port, std::string* out_err = nullptr);

    std::vector<std::string> local_ipv4_addresses() const;
    size_t local_shared_track_count() const;

    // Discovery & Heartbeat controls
    void broadcast_discovery_beacon_now();
    void trigger_immediate_heartbeat();

    // One-time explicit Linux firewalld Polkit setup (never runs automatically at startup!)
    LanFirewallStatus get_firewall_status() const;
    void allow_ports_in_firewall_async();
    void dismiss_firewall_tip();

    std::vector<DiscoveredLanPeer> list_discovered_unpaired_peers() const;
    std::vector<PairedPeerStatus>  list_paired_peers_status() const;

    // Incoming 6-digit PIN prompt (shown on target machine being paired with)
    bool get_incoming_pair_prompt(IncomingPairPrompt& out_prompt) const;
    void cancel_incoming_pair_prompt();

    // Synchronous pairing & probe operations (usable directly from worker threads & CTest)
    bool probe_peer_hello(const std::string& host, uint16_t port,
                          PeerHelloInfo& out_hello, std::string* out_err = nullptr);

    bool begin_outgoing_pairing(const std::string& host, uint16_t port,
                                std::string* out_err = nullptr);

    bool complete_outgoing_pairing(const std::string& pin_6digits,
                                   std::string* out_err = nullptr);

    void cancel_outgoing_pairing();
    OutgoingPairSession get_outgoing_pair_session() const;

    // Non-blocking UI wrappers for pairing so UI frame rendering never stalls on network I/O
    void begin_outgoing_pairing_async(const std::string& host, uint16_t port);
    void complete_outgoing_pairing_async(const std::string& pin_6digits);

    // Paired peer management
    bool set_peer_muted(const std::string& peer_uuid, bool muted);
    bool unpair_peer(const std::string& peer_uuid, bool notify_remote = true);
    void unpair_peer_async(const std::string& peer_uuid);

    // Milestone N1.2: Catalog Delta Sync, Artwork Fetch & UI Generation Counter
    uint64_t catalog_generation() const noexcept {
        return catalog_generation_.load(std::memory_order_acquire);
    }
    bool sync_peer_catalog_now(const std::string& peer_uuid, std::string* out_err = nullptr);
    void sync_all_paired_peers_async();
    bool clear_peer_cached_catalog(const std::string& peer_uuid, bool trigger_resync_if_online = false);
    bool fetch_peer_artwork(const std::string& peer_uuid,
                            uint64_t remote_track_id,
                            std::vector<uint8_t>& out_bytes,
                            std::string* out_mime = nullptr);

    // Authenticated client request helper to a paired peer (enforces pinned TLS cert + Bearer token)
    bool request_paired_peer(const std::string& peer_uuid,
                             const std::string& method,
                             const std::string& target,
                             const std::vector<std::pair<std::string, std::string>>& extra_headers,
                             const std::string& body,
                             HttpsClientResult& out_res,
                             const HttpsClientConnection::BodySinkFn& sink = nullptr);

    // Milestone N1.3: Thread-safe endpoint snapshot & streaming health feedback for RemoteTrackCache
    bool resolve_paired_peer_endpoint(const std::string& peer_uuid, PairedPeerEndpoint& out_ep) const;
    void report_peer_stream_result(const std::string& peer_uuid, bool ok, float rtt_ms = 0.0f);

    // Optional hook for Milestone N1.2 catalog/artwork routes
    void set_custom_authenticated_handler(CustomApiHandlerFn fn);

private:
    bool ensure_identity_locked(std::string* out_err);
    bool start_network_lifecycle(std::string* out_err);
    void stop_network_lifecycle();

    void handle_https_request(const HttpRequest& req, HttpResponse& resp);
    bool authenticate_peer_request(const HttpRequest& req, DbNetworkPeer& out_peer, HttpResponse& resp);
    void handle_stream_track(const HttpRequest& req, uint64_t track_id, HttpResponse& resp);
    void handle_catalog_changes(const HttpRequest& req, HttpResponse& resp);
    void handle_artwork_track(uint64_t track_id, HttpResponse& resp);

    void discovery_and_heartbeat_loop();
    void wake_background_loop() noexcept;
    std::string build_discovery_beacon_payload(bool is_reply, uint16_t* out_disc_port = nullptr);
    void send_discovery_beacon(bool refresh_multicast);
    void process_discovery_packet(const std::string& payload,
                                  const std::string& sender_ip,
                                  uint16_t sender_port);
    void poll_paired_peers_once();
    bool ping_single_peer(const DbNetworkPeer& peer, const std::string& host_override, uint16_t port_override);

    struct IncomingChallengeState {
        bool        active            = false;
        std::string client_uuid;
        std::string client_name;
        std::string client_ip;
        uint16_t    client_https_port = 0;
        std::string client_cert_fp;
        std::string pin_6digits;
        std::string challenge_nonce;
        int64_t     expires_at_unix   = 0;
        int         failed_attempts   = 0;
    };

    struct RuntimePeerEntry {
        DbNetworkPeer db_peer;
        bool          online               = false;
        float         ewma_rtt_ms          = 0.0f;
        float         reliability_score    = 0.0f;
        int           consecutive_failures = 0;
        int64_t       remote_catalog_rev   = 0;
    };

    DatabaseManager* db_ = nullptr;
    uint16_t         override_https_port_     = 0;
    uint16_t         override_discovery_port_ = 0;
    bool             enable_multicast_        = true;

    mutable std::mutex             lifecycle_mtx_;
    mutable std::mutex             state_mtx_;
    DbLanNodeConfig                cfg_;
    NodeIdentityMaterial           identity_;
    std::vector<DiscoveredLanPeer> discovered_;
    std::vector<RuntimePeerEntry>  peers_;
    IncomingChallengeState         incoming_pair_;
    OutgoingPairSession            outgoing_pair_;
    LanFirewallStatus              firewall_status_;
    CustomApiHandlerFn             custom_handler_;
    std::unordered_map<std::string, int64_t> last_unicast_echo_ms_;

    HttpsServer                    server_;
    NetSocket                      udp_sock_;
    std::atomic<bool>              enabled_{false};
    std::atomic<bool>              bg_running_{false};
    std::atomic<bool>              force_beacon_{false};
    std::atomic<bool>              force_heartbeat_{false};
    std::atomic<uint16_t>          bound_discovery_port_{0};
    std::atomic<uint64_t>          catalog_generation_{1};

    std::mutex                     bg_wake_mtx_;
    std::condition_variable        bg_wake_cv_;
    std::thread                    bg_thread_;
    std::thread                    async_ui_op_thread_;
    std::mutex                     firewall_thread_mtx_;
    std::thread                    firewall_op_thread_;
};

} // namespace xcm::net
