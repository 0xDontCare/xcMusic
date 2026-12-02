#include "net/lan_service.hpp"
#include "db/library_scanner.hpp"
#include "net/mini_json.hpp"
#include "platform/platform_fs.hpp"

#include <mbedtls/base64.h>

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace xcm::net {

namespace {

int64_t now_unix_sec() {
    using namespace std::chrono;
    return duration_cast<seconds>(system_clock::now().time_since_epoch()).count();
}

int64_t now_steady_ms() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

void write_json_response(HttpResponse& resp, int status, const JsonValue& obj) {
    resp.status       = status;
    resp.content_type = "application/json; charset=utf-8";
    resp.body         = obj.dump();
}

void write_json_error(HttpResponse& resp, int status, const char* code, const std::string& message = {}) {
    JsonValue obj = JsonValue::make_object();
    obj.set_bool("ok", false);
    obj.set_str("error", code ? code : "error");
    if (!message.empty()) {
        obj.set_str("message", message);
    }
    write_json_response(resp, status, obj);
}

std::string guess_audio_mime(const std::string& codec_type, const std::string& filepath) {
    if (codec_type == "FLAC")       return "audio/flac";
    if (codec_type == "MP3")        return "audio/mpeg";
    if (codec_type == "WAV")        return "audio/wav";
    if (codec_type == "Ogg Vorbis") return "audio/ogg";
    if (codec_type == "Opus")       return "audio/opus";
    if (codec_type == "AIFF")       return "audio/aiff";
    size_t dot = filepath.rfind('.');
    if (dot != std::string::npos) {
        std::string ext = filepath.substr(dot + 1);
        for (char& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (ext == "flac") return "audio/flac";
        if (ext == "mp3")  return "audio/mpeg";
        if (ext == "wav")  return "audio/wav";
        if (ext == "ogg")  return "audio/ogg";
        if (ext == "opus") return "audio/opus";
    }
    return "application/octet-stream";
}

int fseek64_portable(std::FILE* fp, int64_t offset, int origin) {
#ifdef _WIN32
    return _fseeki64(fp, offset, origin);
#else
    return fseeko(fp, static_cast<off_t>(offset), origin);
#endif
}

int64_t ftell64_portable(std::FILE* fp) {
#ifdef _WIN32
    return _ftelli64(fp);
#else
    return static_cast<int64_t>(ftello(fp));
#endif
}

std::string make_firewall_port_sig(uint16_t disc_port, uint16_t https_port) {
    if (disc_port == 0 || https_port == 0) return {};
    return std::to_string(disc_port) + ":" + std::to_string(https_port);
}

bool firewall_ack_matches(const std::string& saved_ack, uint16_t disc_port, uint16_t https_port) {
    const std::string want = make_firewall_port_sig(disc_port, https_port);
    if (want.empty() || saved_ack.empty()) return false;
    if (saved_ack == want) return true;
    const std::string suffix = ":" + want;
    return saved_ack.size() > suffix.size() &&
           saved_ack.compare(saved_ack.size() - suffix.size(), suffix.size(), suffix) == 0;
}

std::string base64_encode_bytes(const uint8_t* data, size_t len) {
    if (!data || len == 0) return {};
    size_t olen = 0;
    mbedtls_base64_encode(nullptr, 0, &olen, data, len);
    if (olen == 0) return {};
    std::string out(olen, '\0');
    size_t written = 0;
    if (mbedtls_base64_encode(reinterpret_cast<unsigned char*>(out.data()), out.size(),
                              &written, data, len) != 0) {
        return {};
    }
    out.resize(written);
    return out;
}

bool base64_decode_bytes(const std::string& b64, std::vector<uint8_t>& out) {
    out.clear();
    if (b64.empty()) return true;
    size_t olen = 0;
    int rc = mbedtls_base64_decode(nullptr, 0, &olen,
                                   reinterpret_cast<const unsigned char*>(b64.data()), b64.size());
    if (rc == MBEDTLS_ERR_BASE64_INVALID_CHARACTER) return false;
    if (olen == 0) return true;
    out.resize(olen);
    size_t written = 0;
    if (mbedtls_base64_decode(out.data(), out.size(), &written,
                              reinterpret_cast<const unsigned char*>(b64.data()), b64.size()) != 0) {
        out.clear();
        return false;
    }
    out.resize(written);
    return true;
}

std::string get_query_param(const std::string& query, const char* key) {
    if (query.empty() || !key || !*key) return {};
    const size_t klen = std::strlen(key);
    size_t pos = 0;
    while (pos < query.size()) {
        const size_t amp = query.find('&', pos);
        const size_t seg_end = (amp == std::string::npos) ? query.size() : amp;
        const size_t eq = query.find('=', pos);
        if (eq != std::string::npos && eq < seg_end && (eq - pos) == klen &&
            query.compare(pos, klen, key) == 0) {
            return query.substr(eq + 1, seg_end - (eq + 1));
        }
        if (amp == std::string::npos) break;
        pos = amp + 1;
    }
    return {};
}

} // namespace

LanMeshService::LanMeshService() = default;

LanMeshService::~LanMeshService() {
    shutdown();
}

bool LanMeshService::init(DatabaseManager* db,
                          uint16_t override_https_port,
                          uint16_t override_discovery_port,
                          bool enable_multicast) {
    shutdown();
    if (!db) return false;

    std::lock_guard<std::mutex> life_lk(lifecycle_mtx_);
    bool want_start = false;
    {
        std::lock_guard<std::mutex> lk(state_mtx_);
        db_                      = db;
        override_https_port_     = override_https_port;
        override_discovery_port_ = override_discovery_port;
        enable_multicast_        = enable_multicast;

        db_->load_lan_node_config(cfg_);
        if (cfg_.display_name.empty()) {
            cfg_.display_name = get_local_hostname();
        }
        if (cfg_.https_port == 0)     cfg_.https_port     = kDefaultHttpsPort;
        if (cfg_.discovery_port == 0) cfg_.discovery_port = kDefaultDiscoveryPort;

        peers_.clear();
        for (auto& p : db_->list_network_peers()) {
            RuntimePeerEntry rt;
            rt.remote_catalog_rev = p.last_synced_rev;
            rt.db_peer            = std::move(p);
            peers_.push_back(std::move(rt));
        }
        want_start = cfg_.lan_enabled;
    }

    if (want_start) {
        std::string start_err;
        if (!start_network_lifecycle(&start_err)) {
            std::lock_guard<std::mutex> lk(state_mtx_);
            cfg_.lan_enabled = false;
            enabled_.store(false);
            return false;
        }
    }
    return true;
}

void LanMeshService::shutdown() {
    if (async_ui_op_thread_.joinable()) {
        async_ui_op_thread_.join();
    }
    {
        std::lock_guard<std::mutex> flk(firewall_thread_mtx_);
        if (firewall_op_thread_.joinable()) {
            firewall_op_thread_.join();
        }
    }
    std::lock_guard<std::mutex> life_lk(lifecycle_mtx_);
    stop_network_lifecycle();
}

bool LanMeshService::ensure_identity_locked(std::string* out_err) {
    identity_.node_uuid        = cfg_.node_uuid;
    identity_.display_name     = cfg_.display_name.empty() ? get_local_hostname() : cfg_.display_name;
    identity_.cert_pem         = cfg_.cert_pem;
    identity_.privkey_pem      = cfg_.privkey_pem;
    identity_.cert_fingerprint = cfg_.cert_fingerprint;

    std::string computed_fp;
    if (!identity_.node_uuid.empty() && !identity_.cert_pem.empty() && !identity_.privkey_pem.empty() &&
        validate_node_identity(identity_, computed_fp)) {
        identity_.cert_fingerprint = computed_fp;
        if (cfg_.cert_fingerprint != computed_fp && db_) {
            cfg_.cert_fingerprint = computed_fp;
            db_->save_lan_node_config(cfg_);
        }
        return true;
    }

    NodeIdentityMaterial fresh;
    if (!generate_node_identity(identity_.display_name, fresh, out_err)) {
        return false;
    }
    identity_             = std::move(fresh);
    cfg_.node_uuid        = identity_.node_uuid;
    cfg_.display_name     = identity_.display_name;
    cfg_.cert_pem         = identity_.cert_pem;
    cfg_.privkey_pem      = identity_.privkey_pem;
    cfg_.cert_fingerprint = identity_.cert_fingerprint;
    if (db_) {
        db_->save_lan_node_config(cfg_);
    }
    return true;
}

bool LanMeshService::start_network_lifecycle(std::string* out_err) {
    stop_network_lifecycle();

    NodeIdentityMaterial id_snap;
    uint16_t target_https_port = 0;
    uint16_t target_disc_port  = 0;
    uint16_t ovr_https         = 0;
    bool use_mcast             = true;
    {
        std::lock_guard<std::mutex> lk(state_mtx_);
        if (!ensure_identity_locked(out_err)) {
            return false;
        }
        id_snap           = identity_;
        ovr_https         = override_https_port_;
        target_https_port = (override_https_port_ != 0) ? override_https_port_ : cfg_.https_port;
        target_disc_port  = (override_discovery_port_ != 0) ? override_discovery_port_ : cfg_.discovery_port;
        use_mcast         = enable_multicast_;
    }

    std::string srv_err;
    bool srv_ok = server_.start(
        id_snap, "0.0.0.0", target_https_port,
        [this](const HttpRequest& req, HttpResponse& resp) {
            handle_https_request(req, resp);
        },
        &srv_err);

    // If default port 42871 is already bound (e.g. second local xcMusic instance), bind ephemeral port cleanly
    if (!srv_ok && ovr_https == 0 && target_https_port != 0) {
        srv_ok = server_.start(
            id_snap, "0.0.0.0", 0,
            [this](const HttpRequest& req, HttpResponse& resp) {
                handle_https_request(req, resp);
            },
            &srv_err);
    }
    if (!srv_ok) {
        if (out_err) *out_err = srv_err;
        return false;
    }

    uint16_t actual_disc_port = 0;
    std::string mcast_grp = use_mcast ? std::string(kLanMulticastGroup) : std::string();
    if (!udp_open_discovery(target_disc_port, mcast_grp, udp_sock_, &actual_disc_port, nullptr)) {
        udp_open_discovery(0, mcast_grp, udp_sock_, &actual_disc_port, nullptr);
    }
    bound_discovery_port_.store(actual_disc_port);

    // Passive file-existence check only (`access()`, ZERO subprocesses / ZERO Polkit calls on startup!)
    if (ovr_https == 0 && use_mcast) {
        LanFirewallStatus passive = get_passive_linux_firewall_capabilities(actual_disc_port, server_.bound_port());
        std::lock_guard<std::mutex> lk(state_mtx_);
        passive.verified_working = firewall_ack_matches(cfg_.firewall_ack_sig, actual_disc_port, server_.bound_port());
        firewall_status_         = std::move(passive);
    }

    enabled_.store(true);
    bg_running_.store(true);
    force_beacon_.store(true);
    force_heartbeat_.store(true);

    bg_thread_ = std::thread([this]() {
        discovery_and_heartbeat_loop();
    });
    return true;
}

void LanMeshService::wake_background_loop() noexcept {
    bg_wake_cv_.notify_all();
    const uint16_t port = bound_discovery_port_.load(std::memory_order_acquire);
    if (port > 0 && udp_sock_.valid()) {
        static constexpr char kWake[4] = {'W', 'A', 'K', 'E'};
        udp_send_to(udp_sock_, "127.0.0.1", port, kWake, sizeof(kWake));
    }
}

void LanMeshService::stop_network_lifecycle() {
    enabled_.store(false);
    bg_running_.store(false);
    wake_background_loop();

    // Join background threads BEFORE closing udp_sock_ and WITHOUT holding state_mtx_
    if (bg_thread_.joinable()) {
        bg_thread_.join();
    }
    udp_sock_.close();
    bound_discovery_port_.store(0);
    {
        std::lock_guard<std::mutex> flk(firewall_thread_mtx_);
        if (firewall_op_thread_.joinable()) {
            firewall_op_thread_.join();
        }
    }
    server_.stop();

    {
        std::lock_guard<std::mutex> lk(state_mtx_);
        discovered_.clear();
        last_unicast_echo_ms_.clear();
        incoming_pair_   = IncomingChallengeState{};
        firewall_status_ = LanFirewallStatus{};
        for (auto& p : peers_) {
            p.online               = false;
            p.reliability_score    = 0.0f;
            p.consecutive_failures = 0;
        }
    }
    catalog_generation_.fetch_add(1, std::memory_order_release);
}

bool LanMeshService::set_enabled(bool enabled, std::string* out_err) {
    std::lock_guard<std::mutex> life_lk(lifecycle_mtx_);
    if (enabled == enabled_.load() && (!enabled || server_.is_running())) {
        return true;
    }
    if (enabled) {
        if (!start_network_lifecycle(out_err)) {
            std::lock_guard<std::mutex> lk(state_mtx_);
            cfg_.lan_enabled = false;
            if (db_) db_->save_lan_node_config(cfg_);
            return false;
        }
        std::lock_guard<std::mutex> lk(state_mtx_);
        cfg_.lan_enabled = true;
        if (db_) db_->save_lan_node_config(cfg_);
        return true;
    } else {
        stop_network_lifecycle();
        std::lock_guard<std::mutex> lk(state_mtx_);
        cfg_.lan_enabled = false;
        if (db_) db_->save_lan_node_config(cfg_);
        return true;
    }
}

DbLanNodeConfig LanMeshService::get_node_config_snapshot() const {
    std::lock_guard<std::mutex> lk(state_mtx_);
    DbLanNodeConfig snap = cfg_;
    if (snap.display_name.empty()) {
        snap.display_name = get_local_hostname();
    }
    return snap;
}

bool LanMeshService::set_display_name(const std::string& new_name) {
    std::string trimmed = new_name;
    while (!trimmed.empty() && (trimmed.front() == ' ' || trimmed.front() == '\t')) trimmed.erase(trimmed.begin());
    while (!trimmed.empty() && (trimmed.back() == ' ' || trimmed.back() == '\t')) trimmed.pop_back();
    if (trimmed.empty()) trimmed = get_local_hostname();
    if (trimmed.size() > 64) trimmed.resize(64);

    std::lock_guard<std::mutex> lk(state_mtx_);
    cfg_.display_name      = trimmed;
    identity_.display_name = trimmed;
    bool ok = db_ ? db_->save_lan_node_config(cfg_) : true;
    if (enabled_.load()) {
        force_beacon_.store(true);
        wake_background_loop();
    }
    return ok;
}

bool LanMeshService::set_configured_https_port(uint16_t new_port, std::string* out_err) {
    if (new_port == 0) new_port = kDefaultHttpsPort;
    std::lock_guard<std::mutex> life_lk(lifecycle_mtx_);
    {
        std::lock_guard<std::mutex> lk(state_mtx_);
        if (cfg_.https_port == new_port) return true;
        cfg_.https_port = new_port;
        if (db_) db_->save_lan_node_config(cfg_);
    }
    if (enabled_.load()) {
        return start_network_lifecycle(out_err);
    }
    return true;
}

std::vector<std::string> LanMeshService::local_ipv4_addresses() const {
    std::vector<std::string> primary_ips;
    std::vector<std::string> bridge_ips;
    for (const auto& iface : list_local_ipv4_interfaces()) {
        if (!iface.is_loopback && !iface.ip.empty()) {
            if (iface.is_virtual_bridge) {
                bridge_ips.push_back(iface.ip);
            } else {
                primary_ips.push_back(iface.ip);
            }
        }
    }
    primary_ips.insert(primary_ips.end(), bridge_ips.begin(), bridge_ips.end());
    if (primary_ips.empty()) {
        primary_ips.push_back("127.0.0.1");
    }
    return primary_ips;
}

size_t LanMeshService::local_shared_track_count() const {
    DatabaseManager* db = nullptr;
    {
        std::lock_guard<std::mutex> lk(state_mtx_);
        db = db_;
    }
    return db ? db->count_shared_local_tracks() : 0;
}

void LanMeshService::broadcast_discovery_beacon_now() {
    force_beacon_.store(true);
    wake_background_loop();
}

void LanMeshService::trigger_immediate_heartbeat() {
    force_heartbeat_.store(true);
    wake_background_loop();
}

LanFirewallStatus LanMeshService::get_firewall_status() const {
    std::lock_guard<std::mutex> lk(state_mtx_);
    return firewall_status_;
}

void LanMeshService::allow_ports_in_firewall_async() {
    uint16_t disc_port  = bound_discovery_port_.load();
    uint16_t https_port = server_.bound_port();
    {
        std::lock_guard<std::mutex> lk(state_mtx_);
        if (firewall_status_.busy) return;
        firewall_status_.busy            = true;
        firewall_status_.last_action_msg = "Waiting for Linux firewall authorization (Polkit)...";
        if (disc_port == 0)  disc_port  = cfg_.discovery_port;
        if (https_port == 0) https_port = cfg_.https_port;
    }

    std::lock_guard<std::mutex> flk(firewall_thread_mtx_);
    if (firewall_op_thread_.joinable()) {
        firewall_op_thread_.join();
    }

    firewall_op_thread_ = std::thread([this, disc_port, https_port]() {
        std::string action_msg;
        bool ok = allow_lan_ports_via_polkit(disc_port, https_port, &action_msg);

        DatabaseManager* db_to_save = nullptr;
        DbLanNodeConfig cfg_snap;
        {
            std::lock_guard<std::mutex> lk(state_mtx_);
            firewall_status_.busy            = false;
            firewall_status_.last_action_msg = std::move(action_msg);
            if (ok) {
                firewall_status_.verified_working = true;
                const std::string ack_sig = make_firewall_port_sig(disc_port, https_port);
                if (!ack_sig.empty() && cfg_.firewall_ack_sig != ack_sig) {
                    cfg_.firewall_ack_sig = ack_sig;
                    cfg_snap              = cfg_;
                    db_to_save            = db_;
                }
            }
        }
        if (db_to_save) {
            db_to_save->save_lan_node_config(cfg_snap);
        }
        if (ok && enabled_.load()) {
            broadcast_discovery_beacon_now();
            trigger_immediate_heartbeat();
        }
    });
}

void LanMeshService::dismiss_firewall_tip() {
    DatabaseManager* db_to_save = nullptr;
    DbLanNodeConfig cfg_snap;
    {
        std::lock_guard<std::mutex> lk(state_mtx_);
        firewall_status_.verified_working = true;
        uint16_t dp = bound_discovery_port_.load();
        uint16_t hp = server_.bound_port();
        if (dp == 0) dp = cfg_.discovery_port;
        if (hp == 0) hp = cfg_.https_port;
        const std::string ack_sig = make_firewall_port_sig(dp, hp);
        if (!ack_sig.empty() && cfg_.firewall_ack_sig != ack_sig) {
            cfg_.firewall_ack_sig = ack_sig;
            cfg_snap              = cfg_;
            db_to_save            = db_;
        }
    }
    if (db_to_save) {
        db_to_save->save_lan_node_config(cfg_snap);
    }
}

std::vector<DiscoveredLanPeer> LanMeshService::list_discovered_unpaired_peers() const {
    std::lock_guard<std::mutex> lk(state_mtx_);
    return discovered_;
}

std::vector<PairedPeerStatus> LanMeshService::list_paired_peers_status() const {
    std::lock_guard<std::mutex> lk(state_mtx_);
    std::vector<PairedPeerStatus> out;
    out.reserve(peers_.size());
    for (const auto& rt : peers_) {
        PairedPeerStatus s;
        s.peer_uuid         = rt.db_peer.peer_uuid;
        s.display_name      = rt.db_peer.display_name;
        s.host              = rt.db_peer.last_host;
        s.https_port        = rt.db_peer.https_port;
        s.cert_fingerprint  = rt.db_peer.cert_fingerprint;
        s.muted             = rt.db_peer.muted;
        s.online            = rt.online && !rt.db_peer.muted;
        s.ewma_rtt_ms       = rt.ewma_rtt_ms;
        s.reliability_score = rt.reliability_score;
        s.shared_tracks     = rt.db_peer.remote_track_cnt;
        s.catalog_revision  = rt.remote_catalog_rev;
        s.last_synced_rev   = rt.db_peer.last_synced_rev;
        s.last_seen_unix    = rt.db_peer.last_seen_at;
        out.push_back(std::move(s));
    }
    return out;
}

bool LanMeshService::get_incoming_pair_prompt(IncomingPairPrompt& out_prompt) const {
    std::lock_guard<std::mutex> lk(state_mtx_);
    out_prompt = IncomingPairPrompt{};
    if (!incoming_pair_.active) return false;
    int64_t rem = incoming_pair_.expires_at_unix - now_unix_sec();
    if (rem <= 0) return false;

    out_prompt.active            = true;
    out_prompt.client_uuid       = incoming_pair_.client_uuid;
    out_prompt.client_name       = incoming_pair_.client_name;
    out_prompt.client_ip         = incoming_pair_.client_ip;
    out_prompt.client_https_port = incoming_pair_.client_https_port;
    out_prompt.pin_6digits       = incoming_pair_.pin_6digits;
    out_prompt.seconds_remaining = static_cast<int>(rem);
    return true;
}

void LanMeshService::cancel_incoming_pair_prompt() {
    std::lock_guard<std::mutex> lk(state_mtx_);
    incoming_pair_ = IncomingChallengeState{};
}

OutgoingPairSession LanMeshService::get_outgoing_pair_session() const {
    std::lock_guard<std::mutex> lk(state_mtx_);
    return outgoing_pair_;
}

void LanMeshService::cancel_outgoing_pairing() {
    std::lock_guard<std::mutex> lk(state_mtx_);
    outgoing_pair_ = OutgoingPairSession{};
}

void LanMeshService::set_custom_authenticated_handler(CustomApiHandlerFn fn) {
    std::lock_guard<std::mutex> lk(state_mtx_);
    custom_handler_ = std::move(fn);
}

// =============================================================================
// HTTPS /xcmusic/v1/* Server Dispatch
// =============================================================================
bool LanMeshService::authenticate_peer_request(const HttpRequest& req,
                                               DbNetworkPeer& out_peer,
                                               HttpResponse& resp) {
    std::string peer_uuid = req.get_header("X-XCM-Peer-UUID");
    std::string auth_hdr  = req.get_header("Authorization");
    if (peer_uuid.empty() || auth_hdr.rfind("Bearer ", 0) != 0) {
        write_json_error(resp, 401, "missing_credentials");
        return false;
    }
    std::string token = auth_hdr.substr(7);
    if (req.peer_cert_fingerprint.size() != 64) {
        write_json_error(resp, 401, "client_cert_required");
        return false;
    }

    std::lock_guard<std::mutex> lk(state_mtx_);
    for (const auto& rt : peers_) {
        if (rt.db_peer.peer_uuid == peer_uuid) {
            if (!constant_time_equal(req.peer_cert_fingerprint, rt.db_peer.cert_fingerprint) ||
                !constant_time_equal(token, rt.db_peer.auth_token_hex)) {
                write_json_error(resp, 403, "invalid_peer_credentials");
                return false;
            }
            out_peer = rt.db_peer;
            return true;
        }
    }

    write_json_error(resp, 401, "unknown_or_unpaired_peer");
    return false;
}

void LanMeshService::handle_stream_track(const HttpRequest& req, uint64_t track_id, HttpResponse& resp) {
    DatabaseManager* db = nullptr;
    {
        std::lock_guard<std::mutex> lk(state_mtx_);
        db = db_;
    }
    if (!db || track_id == 0) {
        write_json_error(resp, 404, "track_not_found");
        return;
    }

    DbTrackRecord rec;
    if (!db->load_track_by_id(track_id, rec) || rec.filepath.empty()) {
        write_json_error(resp, 404, "track_not_found");
        return;
    }

    // Strictly enforce opt-in per-folder Share on LAN boundary!
    if (!db->is_filepath_shared_on_lan(rec.filepath)) {
        write_json_error(resp, 403, "folder_not_shared_on_lan");
        return;
    }

    std::FILE* fp = fopen_utf8(rec.filepath, "rb");
    if (!fp) {
        write_json_error(resp, 404, "file_unreadable");
        return;
    }
    if (fseek64_portable(fp, 0, SEEK_END) != 0) {
        std::fclose(fp);
        write_json_error(resp, 500, "seek_failed");
        return;
    }
    int64_t file_sz_i64 = ftell64_portable(fp);
    std::fclose(fp);

    if (file_sz_i64 <= 0) {
        write_json_error(resp, 404, "empty_file");
        return;
    }
    const uint64_t total_size = static_cast<uint64_t>(file_sz_i64);

    uint64_t first_byte = 0;
    uint64_t last_byte  = total_size - 1;
    std::string range_hdr = req.get_header("Range");
    RangeParseResult rpr = resolve_http_byte_range(range_hdr, total_size, first_byte, last_byte);

    resp.set_header("Accept-Ranges", "bytes");
    if (rpr == RangeParseResult::Unsatisfiable) {
        resp.set_header("Content-Range", "bytes */" + std::to_string(total_size));
        write_json_error(resp, 416, "range_not_satisfiable");
        return;
    }

    const uint64_t slice_len = (last_byte - first_byte) + 1;
    resp.status       = (rpr == RangeParseResult::Satisfiable) ? 206 : 200;
    resp.content_type = guess_audio_mime(rec.codec_type, rec.filepath);
    if (rpr == RangeParseResult::Satisfiable) {
        char cr_buf[96];
        std::snprintf(cr_buf, sizeof(cr_buf), "bytes %llu-%llu/%llu",
                      static_cast<unsigned long long>(first_byte),
                      static_cast<unsigned long long>(last_byte),
                      static_cast<unsigned long long>(total_size));
        resp.set_header("Content-Range", cr_buf);
    }

    const std::string path_copy = rec.filepath;
    resp.use_stream_producer    = true;
    resp.stream_content_length  = slice_len;
    resp.stream_producer        = [path_copy, first_byte, slice_len](const HttpResponse::ChunkSinkFn& sink) -> bool {
        std::FILE* f = fopen_utf8(path_copy, "rb");
        if (!f) return false;
        if (fseek64_portable(f, static_cast<int64_t>(first_byte), SEEK_SET) != 0) {
            std::fclose(f);
            return false;
        }
        uint8_t buf[65536];
        uint64_t rem = slice_len;
        bool ok = true;
        while (rem > 0) {
            size_t want = static_cast<size_t>(std::min<uint64_t>(sizeof(buf), rem));
            size_t got  = std::fread(buf, 1, want, f);
            if (got == 0) {
                ok = false;
                break;
            }
            if (!sink(buf, got)) {
                ok = false;
                break;
            }
            rem -= got;
        }
        std::fclose(f);
        return ok;
    };
}

void LanMeshService::handle_catalog_changes(const HttpRequest& req, HttpResponse& resp) {
    DatabaseManager* db = nullptr;
    {
        std::lock_guard<std::mutex> lk(state_mtx_);
        db = db_;
    }
    if (!db) {
        write_json_error(resp, 500, "database_unavailable");
        return;
    }

    int64_t since_rev = 0;
    uint64_t after_id = 0;
    size_t limit      = 150;

    const std::string since_str = get_query_param(req.query, "since_rev");
    if (!since_str.empty()) {
        since_rev = std::max<int64_t>(0, std::strtoll(since_str.c_str(), nullptr, 10));
    }
    const std::string after_str = get_query_param(req.query, "after_id");
    if (!after_str.empty()) {
        after_id = static_cast<uint64_t>(std::strtoull(after_str.c_str(), nullptr, 10));
    }
    const std::string limit_str = get_query_param(req.query, "limit");
    if (!limit_str.empty()) {
        limit = std::clamp<size_t>(static_cast<size_t>(std::strtoull(limit_str.c_str(), nullptr, 10)), 1, 500);
    }

    DbLanCatalogPage page;
    if (!db->export_shared_catalog_changes(since_rev, after_id, limit, page)) {
        write_json_error(resp, 500, "catalog_export_failed");
        return;
    }

    JsonValue out = JsonValue::make_object();
    out.set_bool("ok", true);
    out.set_int("server_revision", page.server_revision);
    out.set_bool("has_more", page.has_more);
    out.set_uint("next_after_id", page.next_after_id);

    JsonValue del_arr = JsonValue::make_array();
    for (uint64_t tid : page.deleted_track_ids) {
        del_arr.push_back(JsonValue::make_uint(tid));
    }
    out.set("deleted_track_ids", std::move(del_arr));

    JsonValue trk_arr = JsonValue::make_array();
    std::vector<uint8_t> packed_beats;
    for (const auto& exp : page.upserts) {
        const DbTrackRecord& r = exp.track;
        JsonValue tj = JsonValue::make_object();
        tj.set_uint("id", r.track_id);
        tj.set_str("rel_path", exp.relative_path);
        tj.set_str("filename", exp.filename);
        tj.set_int("mtime", r.mtime);
        tj.set_uint("size", r.file_size);
        tj.set_str("title", r.title);
        tj.set_str("artist", r.artist);
        tj.set_str("album", r.album);
        tj.set_str("album_artist", r.album_artist);
        tj.set_str("genre", r.genre);
        tj.set_str("composer", r.composer);
        tj.set_str("publisher", r.publisher);
        tj.set_str("comment", r.comment);
        tj.set_str("codec", r.codec_type);
        tj.set_int("year", r.year);
        tj.set_int("track_num", r.track_num);
        tj.set_int("disc_num", r.disc_num);
        tj.set_double("duration", r.duration_sec);
        tj.set_int("bitrate", r.bitrate_kbps);
        tj.set_int("sample_rate", r.sample_rate);
        tj.set_int("channels", r.channels);
        tj.set_bool("has_ag", r.has_album_gain);
        if (r.has_album_gain) tj.set_double("ag_db", r.album_gain_db);
        tj.set_bool("has_tg", r.has_track_gain);
        if (r.has_track_gain) tj.set_double("tg_db", r.track_gain_db);
        tj.set_double("tag_bpm", r.tag_bpm);
        tj.set_int("date_added", r.date_added);
        tj.set_int("updated_at", r.last_updated_at);
        tj.set_uint("audio_hash", r.audio_hash);
        tj.set_uint("recording_key", r.recording_key);
        tj.set_bool("has_art", exp.has_artwork);

        if (exp.has_mir && exp.mir.status == 1) {
            const MirTrackAnalysis& m = exp.mir;
            JsonValue mj = JsonValue::make_object();
            mj.set_int("ver", m.mir_version);
            mj.set_double("bpm", m.nominal_bpm);
            mj.set_int("key", m.camelot_key % 24);
            mj.set_double("energy", m.global_energy);
            mj.set_double("arousal", m.arousal);
            mj.set_double("valence", m.valence);

            const size_t n_beats  = std::min(m.beat_timestamps.size(), m.is_downbeat.size());
            const size_t ts_bytes = n_beats * sizeof(double);
            const size_t db_bytes = n_beats * sizeof(uint8_t);
            packed_beats.resize(ts_bytes + db_bytes);
            if (n_beats > 0) {
                std::memcpy(packed_beats.data(), m.beat_timestamps.data(), ts_bytes);
                std::memcpy(packed_beats.data() + ts_bytes, m.is_downbeat.data(), db_bytes);
            }
            mj.set_int("n_beats", static_cast<int64_t>(n_beats));
            if (!packed_beats.empty()) {
                mj.set_str("beats_b64", base64_encode_bytes(packed_beats.data(), packed_beats.size()));
            }
            if (!m.waveform_rgb.empty()) {
                mj.set_str("wf_b64", base64_encode_bytes(m.waveform_rgb.data(), m.waveform_rgb.size()));
            }

            JsonValue cues_arr = JsonValue::make_array();
            const size_t max_cues = std::min<size_t>(16, m.cues.size());
            for (size_t ci = 0; ci < max_cues; ++ci) {
                const CuePoint& c = m.cues[ci];
                JsonValue cj = JsonValue::make_object();
                cj.set_int("type", static_cast<int>(c.type));
                cj.set_int("beat_idx", static_cast<int64_t>(c.beat_index));
                cj.set_double("ts", c.timestamp_sec);
                cj.set_int("bars", c.phrase_length_bars);
                cj.set_int("key", c.camelot_key % 24);
                cj.set_double("rl", c.rms_low);
                cj.set_double("rm", c.rms_mid);
                cj.set_double("rh", c.rms_high);
                cj.set_double("vp", c.vocal_activity);
                cj.set_double("smr", c.side_mid_ratio);
                cj.set_double("od", c.onset_density);
                cj.set_str("mfcc_b64", base64_encode_bytes(
                    reinterpret_cast<const uint8_t*>(c.mfcc_mean), sizeof(c.mfcc_mean)));
                cues_arr.push_back(std::move(cj));
            }
            mj.set("cues", std::move(cues_arr));
            tj.set("mir", std::move(mj));
        }

        trk_arr.push_back(std::move(tj));
    }
    out.set("tracks", std::move(trk_arr));
    write_json_response(resp, 200, out);
}

void LanMeshService::handle_artwork_track(uint64_t track_id, HttpResponse& resp) {
    DatabaseManager* db = nullptr;
    {
        std::lock_guard<std::mutex> lk(state_mtx_);
        db = db_;
    }
    if (!db || track_id == 0) {
        write_json_error(resp, 404, "track_not_found");
        return;
    }

    DbTrackRecord rec;
    if (!db->load_track_by_id(track_id, rec) || rec.filepath.empty()) {
        write_json_error(resp, 404, "track_not_found");
        return;
    }
    if (!db->is_filepath_shared_on_lan(rec.filepath)) {
        write_json_error(resp, 403, "folder_not_shared_on_lan");
        return;
    }

    std::vector<uint8_t> raw_bytes;
    std::string mime;
    CoverArtSource art_src = CoverArtSource::None;
    if (!LibraryScanner::extract_raw_cover_art_bytes(rec.filepath, raw_bytes, mime, art_src) || raw_bytes.empty()) {
        write_json_error(resp, 404, "artwork_not_found");
        return;
    }

    resp.status       = 200;
    resp.content_type = mime.empty() ? "image/jpeg" : mime;
    resp.body.assign(reinterpret_cast<const char*>(raw_bytes.data()), raw_bytes.size());
}

void LanMeshService::handle_https_request(const HttpRequest& req, HttpResponse& resp) {
    if (!req.peer_ip.empty() && req.peer_ip.rfind("127.", 0) != 0) {
        DatabaseManager* db_ack = nullptr;
        DbLanNodeConfig cfg_snap;
        {
            std::lock_guard<std::mutex> lk(state_mtx_);
            if (!firewall_status_.verified_working) {
                firewall_status_.verified_working = true;
                const std::string ack = make_firewall_port_sig(bound_discovery_port_.load(), server_.bound_port());
                if (!ack.empty() && cfg_.firewall_ack_sig != ack) {
                    cfg_.firewall_ack_sig = ack;
                    cfg_snap              = cfg_;
                    db_ack                = db_;
                }
            }
        }
        if (db_ack) {
            db_ack->save_lan_node_config(cfg_snap);
        }
    }

    // 1. Public discovery / handshake endpoint: GET /xcmusic/v1/hello
    if (req.method == "GET" && req.path == "/xcmusic/v1/hello") {
        std::string uuid, name, fp;
        int64_t rev = 1;
        DatabaseManager* db = nullptr;
        {
            std::lock_guard<std::mutex> lk(state_mtx_);
            uuid = identity_.node_uuid;
            name = cfg_.display_name;
            fp   = identity_.cert_fingerprint;
            db   = db_;
        }
        if (db) {
            DbLanNodeConfig latest;
            if (db->load_lan_node_config(latest)) {
                rev = latest.catalog_revision;
            }
        }
        size_t shared_cnt = db ? db->count_shared_local_tracks() : 0;

        JsonValue obj = JsonValue::make_object();
        obj.set_bool("ok", true);
        obj.set_int("protocol", 1);
        obj.set_str("node_uuid", uuid);
        obj.set_str("display_name", name);
        obj.set_int("https_port", static_cast<int64_t>(server_.bound_port()));
        obj.set_str("cert_fingerprint", fp);
        obj.set_int("shared_tracks", static_cast<int64_t>(shared_cnt));
        obj.set_int("catalog_revision", rev);
        write_json_response(resp, 200, obj);
        return;
    }

    // 2. Step 1 of 6-digit PIN mutual TOFU pairing: POST /xcmusic/v1/pair/request
    if (req.method == "POST" && req.path == "/xcmusic/v1/pair/request") {
        if (req.peer_cert_fingerprint.size() != 64) {
            write_json_error(resp, 400, "client_cert_required", "Mutual TLS client certificate is required for pairing.");
            return;
        }
        JsonValue body_json;
        if (!JsonValue::parse(req.body, body_json) || !body_json.is_object()) {
            write_json_error(resp, 400, "invalid_json");
            return;
        }
        std::string client_uuid = body_json.get_str("client_uuid");
        std::string client_name = body_json.get_str("client_name");
        int64_t client_port_i64 = body_json.get_int64("client_https_port", kDefaultHttpsPort);
        if (client_uuid.empty() || client_name.empty() || client_port_i64 <= 0 || client_port_i64 > 65535) {
            write_json_error(resp, 400, "invalid_pair_request");
            return;
        }

        const int64_t now = now_unix_sec();
        std::string nonce;
        {
            std::lock_guard<std::mutex> lk(state_mtx_);
            if (client_uuid == identity_.node_uuid) {
                write_json_error(resp, 400, "cannot_pair_with_self");
                return;
            }
            // Prevent concurrent third-party challenge overwrite while an active prompt is displayed,
            // unless the same client is retrying its own request.
            if (incoming_pair_.active && incoming_pair_.expires_at_unix > now &&
                incoming_pair_.client_uuid != client_uuid) {
                write_json_error(resp, 429, "pairing_busy", "Another pairing PIN prompt is currently active on this peer.");
                return;
            }

            incoming_pair_.active            = true;
            incoming_pair_.client_uuid       = client_uuid;
            incoming_pair_.client_name       = client_name.substr(0, 64);
            incoming_pair_.client_ip         = req.peer_ip;
            incoming_pair_.client_https_port = static_cast<uint16_t>(client_port_i64);
            incoming_pair_.client_cert_fp    = req.peer_cert_fingerprint;
            incoming_pair_.pin_6digits       = generate_six_digit_pin();
            incoming_pair_.challenge_nonce   = generate_random_hex(24);
            incoming_pair_.expires_at_unix   = now + 60;
            incoming_pair_.failed_attempts   = 0;
            nonce                            = incoming_pair_.challenge_nonce;
        }

        JsonValue out = JsonValue::make_object();
        out.set_bool("ok", true);
        out.set_str("challenge_nonce", nonce);
        out.set_int("expires_in_sec", 60);
        write_json_response(resp, 200, out);
        return;
    }

    // 3. Step 2 of 6-digit PIN mutual TOFU pairing: POST /xcmusic/v1/pair/verify
    if (req.method == "POST" && req.path == "/xcmusic/v1/pair/verify") {
        if (req.peer_cert_fingerprint.size() != 64) {
            write_json_error(resp, 400, "client_cert_required");
            return;
        }
        JsonValue body_json;
        if (!JsonValue::parse(req.body, body_json) || !body_json.is_object()) {
            write_json_error(resp, 400, "invalid_json");
            return;
        }
        std::string client_uuid  = body_json.get_str("client_uuid");
        std::string nonce        = body_json.get_str("challenge_nonce");
        std::string client_proof = body_json.get_str("client_proof");

        DbNetworkPeer new_peer;
        std::string server_proof;
        std::string my_name;
        DatabaseManager* db = nullptr;
        {
            std::lock_guard<std::mutex> lk(state_mtx_);
            const int64_t now = now_unix_sec();
            if (!incoming_pair_.active || incoming_pair_.expires_at_unix <= now) {
                incoming_pair_ = IncomingChallengeState{};
                write_json_error(resp, 400, "challenge_expired", "Pairing PIN expired. Please request pairing again.");
                return;
            }
            if (incoming_pair_.client_uuid != client_uuid ||
                !constant_time_equal(incoming_pair_.challenge_nonce, nonce) ||
                !constant_time_equal(incoming_pair_.client_cert_fp, req.peer_cert_fingerprint)) {
                write_json_error(resp, 403, "challenge_mismatch");
                return;
            }

            std::string expected_proof = compute_pairing_client_proof(
                incoming_pair_.pin_6digits,
                incoming_pair_.client_cert_fp,
                identity_.cert_fingerprint,
                incoming_pair_.challenge_nonce);

            if (!constant_time_equal(client_proof, expected_proof)) {
                incoming_pair_.failed_attempts++;
                if (incoming_pair_.failed_attempts >= 3) {
                    incoming_pair_ = IncomingChallengeState{};
                    write_json_error(resp, 403, "pin_locked_out", "Too many incorrect PIN attempts; challenge invalidated.");
                } else {
                    write_json_error(resp, 403, "invalid_pin", "Incorrect 6-digit PIN.");
                }
                return;
            }

            std::string auth_token = generate_random_hex(32);
            server_proof = compute_pairing_server_proof(
                incoming_pair_.pin_6digits,
                identity_.cert_fingerprint,
                incoming_pair_.client_cert_fp,
                incoming_pair_.challenge_nonce,
                auth_token);

            new_peer.peer_uuid        = incoming_pair_.client_uuid;
            new_peer.display_name     = incoming_pair_.client_name;
            new_peer.last_host        = req.peer_ip;
            new_peer.https_port       = incoming_pair_.client_https_port;
            new_peer.cert_fingerprint = incoming_pair_.client_cert_fp;
            new_peer.auth_token_hex   = auth_token;
            new_peer.paired_at        = now;
            new_peer.last_seen_at     = now;
            new_peer.muted            = false;

            incoming_pair_ = IncomingChallengeState{};
            my_name        = cfg_.display_name;
            db             = db_;

            // Remove from unpaired discovered list & insert/update runtime paired peers
            discovered_.erase(std::remove_if(discovered_.begin(), discovered_.end(),
                                             [&](const DiscoveredLanPeer& d) {
                                                 return d.peer_uuid == new_peer.peer_uuid;
                                             }),
                              discovered_.end());

            bool updated_existing = false;
            for (auto& rt : peers_) {
                if (rt.db_peer.peer_uuid == new_peer.peer_uuid) {
                    rt.db_peer              = new_peer;
                    rt.online               = true;
                    rt.reliability_score    = 0.95f;
                    rt.consecutive_failures = 0;
                    updated_existing        = true;
                    break;
                }
            }
            if (!updated_existing) {
                RuntimePeerEntry rt;
                rt.db_peer           = new_peer;
                rt.online            = true;
                rt.reliability_score = 0.95f;
                peers_.push_back(std::move(rt));
            }
        }

        int64_t rev = 1;
        size_t shared_cnt = 0;
        if (db) {
            db->upsert_network_peer(new_peer);
            DbLanNodeConfig latest;
            if (db->load_lan_node_config(latest)) rev = latest.catalog_revision;
            shared_cnt = db->count_shared_local_tracks();
        }
        catalog_generation_.fetch_add(1, std::memory_order_release);
        trigger_immediate_heartbeat();

        JsonValue out = JsonValue::make_object();
        out.set_bool("ok", true);
        out.set_str("auth_token", new_peer.auth_token_hex);
        out.set_str("server_proof", server_proof);
        out.set_str("display_name", my_name);
        out.set_int("catalog_revision", rev);
        out.set_int("shared_tracks", static_cast<int64_t>(shared_cnt));
        write_json_response(resp, 200, out);
        return;
    }

    // All remaining endpoints require mutual pinned TLS certificate + paired Bearer token!
    DbNetworkPeer authed_peer;
    if (!authenticate_peer_request(req, authed_peer, resp)) {
        return;
    }

    // 4. Authenticated Heartbeat: GET /xcmusic/v1/ping
    if (req.method == "GET" && req.path == "/xcmusic/v1/ping") {
        std::string uuid, name;
        DatabaseManager* db = nullptr;
        {
            std::lock_guard<std::mutex> lk(state_mtx_);
            uuid = identity_.node_uuid;
            name = cfg_.display_name;
            db   = db_;
            for (auto& rt : peers_) {
                if (rt.db_peer.peer_uuid == authed_peer.peer_uuid) {
                    rt.db_peer.last_seen_at = now_unix_sec();
                    if (!req.peer_ip.empty()) rt.db_peer.last_host = req.peer_ip;
                    break;
                }
            }
        }
        int64_t rev = 1;
        size_t shared_cnt = 0;
        if (db) {
            DbLanNodeConfig latest;
            if (db->load_lan_node_config(latest)) rev = latest.catalog_revision;
            shared_cnt = db->count_shared_local_tracks();
        }

        JsonValue out = JsonValue::make_object();
        out.set_bool("ok", true);
        out.set_str("node_uuid", uuid);
        out.set_str("display_name", name);
        out.set_int("catalog_revision", rev);
        out.set_int("shared_tracks", static_cast<int64_t>(shared_cnt));
        write_json_response(resp, 200, out);
        return;
    }

    // 5. Authenticated Unpair Notification: POST /xcmusic/v1/unpair
    if (req.method == "POST" && req.path == "/xcmusic/v1/unpair") {
        DatabaseManager* db = nullptr;
        {
            std::lock_guard<std::mutex> lk(state_mtx_);
            db = db_;
            peers_.erase(std::remove_if(peers_.begin(), peers_.end(),
                                        [&](const RuntimePeerEntry& rt) {
                                            return rt.db_peer.peer_uuid == authed_peer.peer_uuid;
                                        }),
                         peers_.end());
        }
        if (db) {
            db->remove_network_peer(authed_peer.peer_uuid);
        }
        catalog_generation_.fetch_add(1, std::memory_order_release);
        JsonValue out = JsonValue::make_object();
        out.set_bool("ok", true);
        write_json_response(resp, 200, out);
        return;
    }

    // 6. Authenticated HTTP Byte-Range Audio Stream: GET|HEAD /xcmusic/v1/stream/<track_id>
    static constexpr const char* kStreamPrefix = "/xcmusic/v1/stream/";
    if ((req.method == "GET" || req.method == "HEAD") &&
        req.path.rfind(kStreamPrefix, 0) == 0) {
        std::string id_str = req.path.substr(std::strlen(kStreamPrefix));
        uint64_t track_id = std::strtoull(id_str.c_str(), nullptr, 10);
        handle_stream_track(req, track_id, resp);
        return;
    }

    // 7. Authenticated Incremental Catalog & Owner MIR v5 Sync: GET /xcmusic/v1/catalog/changes
    if (req.method == "GET" && req.path == "/xcmusic/v1/catalog/changes") {
        handle_catalog_changes(req, resp);
        return;
    }

    // 8. Authenticated Embedded/Folder Cover Art Fetch: GET /xcmusic/v1/artwork/<track_id>
    static constexpr const char* kArtworkPrefix = "/xcmusic/v1/artwork/";
    if (req.method == "GET" && req.path.rfind(kArtworkPrefix, 0) == 0) {
        std::string id_str = req.path.substr(std::strlen(kArtworkPrefix));
        uint64_t track_id = std::strtoull(id_str.c_str(), nullptr, 10);
        handle_artwork_track(track_id, resp);
        return;
    }

    // 9. Extensible custom handler hook
    CustomApiHandlerFn custom;
    {
        std::lock_guard<std::mutex> lk(state_mtx_);
        custom = custom_handler_;
    }
    if (custom && custom(req, authed_peer, resp)) {
        return;
    }

    write_json_error(resp, 404, "route_not_found");
}

// =============================================================================
// Client-Side Pairing, Probe & Authenticated Requests
// =============================================================================
bool LanMeshService::probe_peer_hello(const std::string& host, uint16_t port,
                                      PeerHelloInfo& out_hello, std::string* out_err) {
    out_hello = PeerHelloInfo{};
    NodeIdentityMaterial my_id;
    {
        std::lock_guard<std::mutex> lk(state_mtx_);
        if (!ensure_identity_locked(out_err)) return false;
        my_id = identity_;
    }

    HttpsClientOptions opts;
    opts.host               = host;
    opts.port               = (port == 0) ? kDefaultHttpsPort : port;
    opts.connect_timeout_ms = 3000;
    opts.io_timeout_ms      = 4000;
    opts.client_identity    = &my_id;

    HttpsClientResult res;
    if (!https_request_oneshot(opts, "GET", "/xcmusic/v1/hello", {}, {}, res)) {
        if (out_err) *out_err = res.error_msg;
        return false;
    }
    JsonValue j;
    if (res.status != 200 || !JsonValue::parse(res.body, j) || !j.get_bool("ok")) {
        if (out_err) *out_err = "Invalid /hello response from peer";
        return false;
    }

    std::string body_fp = j.get_str("cert_fingerprint");
    if (!constant_time_equal(body_fp, res.server_cert_fingerprint)) {
        if (out_err) *out_err = "Peer TLS certificate fingerprint mismatch on /hello";
        return false;
    }

    out_hello.peer_uuid        = j.get_str("node_uuid");
    out_hello.display_name     = j.get_str("display_name", "LAN Peer");
    out_hello.https_port       = static_cast<uint16_t>(j.get_int64("https_port", opts.port));
    out_hello.cert_fingerprint = res.server_cert_fingerprint;
    out_hello.shared_tracks    = static_cast<int>(j.get_int64("shared_tracks", 0));
    out_hello.catalog_revision = j.get_int64("catalog_revision", 1);
    return !out_hello.peer_uuid.empty();
}

bool LanMeshService::begin_outgoing_pairing(const std::string& host, uint16_t port,
                                            std::string* out_err) {
    if (!enabled_.load()) {
        if (!set_enabled(true, out_err)) {
            return false;
        }
    }

    PeerHelloInfo hello;
    std::string err;
    if (!probe_peer_hello(host, port, hello, &err)) {
        std::lock_guard<std::mutex> lk(state_mtx_);
        outgoing_pair_           = OutgoingPairSession{};
        outgoing_pair_.error_msg = err;
        if (out_err) *out_err = err;
        return false;
    }

    NodeIdentityMaterial my_id;
    uint16_t my_port = server_.bound_port();
    {
        std::lock_guard<std::mutex> lk(state_mtx_);
        if (hello.peer_uuid == identity_.node_uuid) {
            err = "Cannot pair with this same xcMusic instance.";
            outgoing_pair_           = OutgoingPairSession{};
            outgoing_pair_.error_msg = err;
            if (out_err) *out_err = err;
            return false;
        }
        my_id = identity_;
    }

    JsonValue req_body = JsonValue::make_object();
    req_body.set_str("client_uuid", my_id.node_uuid);
    req_body.set_str("client_name", my_id.display_name);
    req_body.set_int("client_https_port", my_port > 0 ? my_port : kDefaultHttpsPort);

    HttpsClientOptions opts;
    opts.host                    = host;
    opts.port                    = (port == 0) ? hello.https_port : port;
    opts.connect_timeout_ms      = 3000;
    opts.io_timeout_ms           = 4000;
    opts.client_identity         = &my_id;
    opts.expected_server_cert_fp = hello.cert_fingerprint;

    HttpsClientResult res;
    if (!https_request_oneshot(opts, "POST", "/xcmusic/v1/pair/request", {}, req_body.dump(), res)) {
        std::lock_guard<std::mutex> lk(state_mtx_);
        outgoing_pair_           = OutgoingPairSession{};
        outgoing_pair_.error_msg = res.error_msg;
        if (out_err) *out_err = res.error_msg;
        return false;
    }

    JsonValue j;
    if (!JsonValue::parse(res.body, j)) {
        err = "Malformed pairing response";
        std::lock_guard<std::mutex> lk(state_mtx_);
        outgoing_pair_           = OutgoingPairSession{};
        outgoing_pair_.error_msg = err;
        if (out_err) *out_err = err;
        return false;
    }
    if (res.status != 200 || !j.get_bool("ok")) {
        std::string fallback_err = j.get_str("error", "Peer rejected pairing request");
        err = j.get_str("message", fallback_err.c_str());
        std::lock_guard<std::mutex> lk(state_mtx_);
        outgoing_pair_           = OutgoingPairSession{};
        outgoing_pair_.error_msg = err;
        if (out_err) *out_err = err;
        return false;
    }

    {
        std::lock_guard<std::mutex> lk(state_mtx_);
        outgoing_pair_                 = OutgoingPairSession{};
        outgoing_pair_.awaiting_pin    = true;
        outgoing_pair_.target_host     = host;
        outgoing_pair_.target_port     = opts.port;
        outgoing_pair_.peer_uuid       = hello.peer_uuid;
        outgoing_pair_.peer_name       = hello.display_name;
        outgoing_pair_.server_cert_fp  = hello.cert_fingerprint;
        outgoing_pair_.challenge_nonce = j.get_str("challenge_nonce");
        outgoing_pair_.expires_in_sec  = static_cast<int>(j.get_int64("expires_in_sec", 60));
        outgoing_pair_.status_msg      = "Enter the 6-digit PIN displayed on '" + hello.display_name + "'.";
    }
    return true;
}

bool LanMeshService::complete_outgoing_pairing(const std::string& pin_6digits,
                                               std::string* out_err) {
    std::string norm_pin = normalize_six_digit_pin(pin_6digits);
    if (norm_pin.empty()) {
        std::string err = "Please enter all 6 digits of the pairing PIN.";
        std::lock_guard<std::mutex> lk(state_mtx_);
        outgoing_pair_.error_msg = err;
        if (out_err) *out_err = err;
        return false;
    }

    OutgoingPairSession sess;
    NodeIdentityMaterial my_id;
    {
        std::lock_guard<std::mutex> lk(state_mtx_);
        if (!outgoing_pair_.awaiting_pin || outgoing_pair_.challenge_nonce.empty()) {
            std::string err = "No active outgoing pairing session.";
            outgoing_pair_.error_msg = err;
            if (out_err) *out_err = err;
            return false;
        }
        sess  = outgoing_pair_;
        my_id = identity_;
    }

    std::string client_proof = compute_pairing_client_proof(
        norm_pin, my_id.cert_fingerprint, sess.server_cert_fp, sess.challenge_nonce);

    JsonValue req_body = JsonValue::make_object();
    req_body.set_str("client_uuid", my_id.node_uuid);
    req_body.set_str("challenge_nonce", sess.challenge_nonce);
    req_body.set_str("client_proof", client_proof);

    HttpsClientOptions opts;
    opts.host                    = sess.target_host;
    opts.port                    = sess.target_port;
    opts.connect_timeout_ms      = 3000;
    opts.io_timeout_ms           = 4000;
    opts.client_identity         = &my_id;
    opts.expected_server_cert_fp = sess.server_cert_fp;

    HttpsClientResult res;
    if (!https_request_oneshot(opts, "POST", "/xcmusic/v1/pair/verify", {}, req_body.dump(), res)) {
        std::lock_guard<std::mutex> lk(state_mtx_);
        outgoing_pair_.busy      = false;
        outgoing_pair_.error_msg = res.error_msg;
        if (out_err) *out_err = res.error_msg;
        return false;
    }

    JsonValue j;
    if (!JsonValue::parse(res.body, j)) {
        std::string err = "Malformed pairing verification response";
        std::lock_guard<std::mutex> lk(state_mtx_);
        outgoing_pair_.busy      = false;
        outgoing_pair_.error_msg = err;
        if (out_err) *out_err = err;
        return false;
    }

    if (res.status != 200 || !j.get_bool("ok")) {
        std::string err_code = j.get_str("error");
        std::string fallback = err_code.empty() ? std::string("PIN verification failed") : err_code;
        std::string err      = j.get_str("message", fallback.c_str());
        std::lock_guard<std::mutex> lk(state_mtx_);
        outgoing_pair_.busy      = false;
        outgoing_pair_.error_msg = err;
        if (err_code == "pin_locked_out" || err_code == "challenge_expired") {
            outgoing_pair_.awaiting_pin = false;
        }
        if (out_err) *out_err = err;
        return false;
    }

    std::string auth_token   = j.get_str("auth_token");
    std::string server_proof = j.get_str("server_proof");
    std::string expected_srv = compute_pairing_server_proof(
        norm_pin, sess.server_cert_fp, my_id.cert_fingerprint, sess.challenge_nonce, auth_token);

    if (auth_token.size() != 64 || !constant_time_equal(server_proof, expected_srv)) {
        std::string err = "Server pairing proof mismatch (aborting TOFU pin)!";
        std::lock_guard<std::mutex> lk(state_mtx_);
        outgoing_pair_           = OutgoingPairSession{};
        outgoing_pair_.error_msg = err;
        if (out_err) *out_err = err;
        return false;
    }

    const int64_t now = now_unix_sec();
    DbNetworkPeer new_peer;
    new_peer.peer_uuid        = sess.peer_uuid;
    new_peer.display_name     = j.get_str("display_name", sess.peer_name.c_str());
    new_peer.last_host        = sess.target_host;
    new_peer.https_port       = sess.target_port;
    new_peer.cert_fingerprint = sess.server_cert_fp;
    new_peer.auth_token_hex   = auth_token;
    new_peer.paired_at        = now;
    new_peer.last_seen_at     = now;
    new_peer.remote_track_cnt = static_cast<int>(j.get_int64("shared_tracks", 0));
    new_peer.muted            = false;

    int64_t remote_rev = j.get_int64("catalog_revision", 1);
    DatabaseManager* db = nullptr;
    {
        std::lock_guard<std::mutex> lk(state_mtx_);
        db = db_;
        discovered_.erase(std::remove_if(discovered_.begin(), discovered_.end(),
                                         [&](const DiscoveredLanPeer& d) {
                                             return d.peer_uuid == new_peer.peer_uuid;
                                         }),
                          discovered_.end());

        bool updated = false;
        for (auto& rt : peers_) {
            if (rt.db_peer.peer_uuid == new_peer.peer_uuid) {
                rt.db_peer              = new_peer;
                rt.online               = true;
                rt.reliability_score    = 1.0f;
                rt.consecutive_failures = 0;
                rt.remote_catalog_rev   = remote_rev;
                updated                 = true;
                break;
            }
        }
        if (!updated) {
            RuntimePeerEntry rt;
            rt.db_peer            = new_peer;
            rt.online             = true;
            rt.reliability_score  = 1.0f;
            rt.remote_catalog_rev = remote_rev;
            peers_.push_back(std::move(rt));
        }

        outgoing_pair_            = OutgoingPairSession{};
        outgoing_pair_.status_msg = "Successfully paired with '" + new_peer.display_name + "'!";
    }

    if (db) {
        db->upsert_network_peer(new_peer);
    }
    catalog_generation_.fetch_add(1, std::memory_order_release);
    trigger_immediate_heartbeat();
    return true;
}

void LanMeshService::begin_outgoing_pairing_async(const std::string& host, uint16_t port) {
    if (async_ui_op_thread_.joinable()) {
        async_ui_op_thread_.join();
    }
    {
        std::lock_guard<std::mutex> lk(state_mtx_);
        outgoing_pair_            = OutgoingPairSession{};
        outgoing_pair_.busy       = true;
        outgoing_pair_.status_msg = "Connecting to " + host + ":" + std::to_string(port) + "...";
    }
    async_ui_op_thread_ = std::thread([this, host, port]() {
        begin_outgoing_pairing(host, port, nullptr);
        std::lock_guard<std::mutex> lk(state_mtx_);
        outgoing_pair_.busy = false;
    });
}

void LanMeshService::complete_outgoing_pairing_async(const std::string& pin_6digits) {
    if (async_ui_op_thread_.joinable()) {
        async_ui_op_thread_.join();
    }
    {
        std::lock_guard<std::mutex> lk(state_mtx_);
        outgoing_pair_.busy      = true;
        outgoing_pair_.error_msg.clear();
    }
    async_ui_op_thread_ = std::thread([this, pin_6digits]() {
        complete_outgoing_pairing(pin_6digits, nullptr);
        std::lock_guard<std::mutex> lk(state_mtx_);
        outgoing_pair_.busy = false;
    });
}

bool LanMeshService::set_peer_muted(const std::string& peer_uuid, bool muted) {
    DatabaseManager* db = nullptr;
    {
        std::lock_guard<std::mutex> lk(state_mtx_);
        db = db_;
        for (auto& rt : peers_) {
            if (rt.db_peer.peer_uuid == peer_uuid) {
                rt.db_peer.muted = muted;
                break;
            }
        }
    }
    bool ok = db ? db->set_network_peer_muted(peer_uuid, muted) : false;
    catalog_generation_.fetch_add(1, std::memory_order_release);
    if (!muted && enabled_.load()) {
        trigger_immediate_heartbeat();
    }
    return ok;
}

bool LanMeshService::unpair_peer(const std::string& peer_uuid, bool notify_remote) {
    DbNetworkPeer target;
    NodeIdentityMaterial my_id;
    DatabaseManager* db = nullptr;
    bool found = false;
    {
        std::lock_guard<std::mutex> lk(state_mtx_);
        db    = db_;
        my_id = identity_;
        for (auto it = peers_.begin(); it != peers_.end(); ++it) {
            if (it->db_peer.peer_uuid == peer_uuid) {
                target = it->db_peer;
                peers_.erase(it);
                found = true;
                break;
            }
        }
    }

    if (notify_remote && found && !target.last_host.empty() && target.https_port > 0 &&
        !my_id.cert_pem.empty()) {
        HttpsClientOptions opts;
        opts.host                    = target.last_host;
        opts.port                    = target.https_port;
        opts.connect_timeout_ms      = 700;
        opts.io_timeout_ms           = 1000;
        opts.client_identity         = &my_id;
        opts.expected_server_cert_fp = target.cert_fingerprint;

        std::vector<std::pair<std::string, std::string>> hdrs = {
            {"X-XCM-Peer-UUID", my_id.node_uuid},
            {"Authorization",   "Bearer " + target.auth_token_hex}
        };
        HttpsClientResult res;
        https_request_oneshot(opts, "POST", "/xcmusic/v1/unpair", hdrs, "{}", res);
    }

    const bool removed = db ? db->remove_network_peer(peer_uuid) : found;
    catalog_generation_.fetch_add(1, std::memory_order_release);
    return removed;
}

void LanMeshService::unpair_peer_async(const std::string& peer_uuid) {
    if (async_ui_op_thread_.joinable()) {
        async_ui_op_thread_.join();
    }
    async_ui_op_thread_ = std::thread([this, peer_uuid]() {
        unpair_peer(peer_uuid, true);
    });
}

bool LanMeshService::sync_peer_catalog_now(const std::string& peer_uuid, std::string* out_err) {
    DatabaseManager* db = nullptr;
    int64_t since_rev   = 0;
    int64_t known_rev   = 0;
    bool peer_found     = false;
    {
        std::lock_guard<std::mutex> lk(state_mtx_);
        db = db_;
        for (const auto& rt : peers_) {
            if (rt.db_peer.peer_uuid == peer_uuid) {
                since_rev  = std::max<int64_t>(0, rt.db_peer.last_synced_rev);
                known_rev  = rt.remote_catalog_rev;
                peer_found = true;
                break;
            }
        }
    }
    if (!db || !peer_found) {
        if (out_err) *out_err = "Peer not paired";
        return false;
    }

    // If the remote peer reset its DB (server_revision < last_synced_rev), wipe stale cache first
    if (known_rev > 0 && since_rev > known_rev) {
        db->clear_remote_peer_catalog(peer_uuid);
        since_rev = 0;
        std::lock_guard<std::mutex> lk(state_mtx_);
        for (auto& rt : peers_) {
            if (rt.db_peer.peer_uuid == peer_uuid) {
                rt.db_peer.last_synced_rev  = 0;
                rt.db_peer.remote_track_cnt = 0;
                break;
            }
        }
    }

    uint64_t after_id   = 0;
    int64_t server_rev  = since_rev;
    bool any_mutation   = false;
    std::vector<uint8_t> raw_beats;
    std::vector<uint8_t> raw_wf;
    std::vector<uint8_t> raw_mfcc;

    for (int page_num = 0; page_num < 500; ++page_num) {
        char target[256];
        std::snprintf(target, sizeof(target),
                      "/xcmusic/v1/catalog/changes?since_rev=%lld&after_id=%llu&limit=150",
                      static_cast<long long>(since_rev),
                      static_cast<unsigned long long>(after_id));

        HttpsClientResult res;
        if (!request_paired_peer(peer_uuid, "GET", target, {}, {}, res)) {
            if (out_err) *out_err = res.error_msg;
            return false;
        }
        JsonValue j;
        if (res.status != 200 || !JsonValue::parse(res.body, j) || !j.get_bool("ok")) {
            if (out_err) *out_err = "Catalog sync HTTP " + std::to_string(res.status);
            return false;
        }

        server_rev = j.get_int64("server_revision", 1);
        if (page_num == 0 && since_rev > server_rev) {
            // Peer DB was recreated between ping and sync; restart from revision 0
            db->clear_remote_peer_catalog(peer_uuid);
            since_rev    = 0;
            after_id     = 0;
            any_mutation = true;
            continue;
        }

        const bool has_more         = j.get_bool("has_more", false);
        const uint64_t next_after   = j.get_uint64("next_after_id", 0);

        std::vector<uint64_t> deleted_ids;
        if (const JsonValue* del_v = j.find("deleted_track_ids"); del_v && del_v->is_array()) {
            for (const auto& elem : del_v->as_array()) {
                const uint64_t tid = elem.as_uint64(0);
                if (tid != 0) deleted_ids.push_back(tid);
            }
        }

        std::vector<DbLanSharedTrackExport> upserts;
        if (const JsonValue* trk_v = j.find("tracks"); trk_v && trk_v->is_array()) {
            const auto& arr = trk_v->as_array();
            upserts.reserve(arr.size());
            for (const auto& tj : arr) {
                if (!tj.is_object()) continue;
                const uint64_t tid = tj.get_uint64("id", 0);
                if (tid == 0) continue;

                DbLanSharedTrackExport exp;
                exp.relative_path         = tj.get_str("rel_path");
                exp.filename              = tj.get_str("filename");
                exp.has_artwork           = tj.get_bool("has_art", false);

                DbTrackRecord& r          = exp.track;
                r.track_id                = tid;
                r.mtime                   = tj.get_int64("mtime", 0);
                r.file_size               = tj.get_uint64("size", 0);
                r.title                   = tj.get_str("title");
                r.artist                  = tj.get_str("artist");
                r.album                   = tj.get_str("album");
                r.album_artist            = tj.get_str("album_artist");
                r.genre                   = tj.get_str("genre");
                r.composer                = tj.get_str("composer");
                r.publisher               = tj.get_str("publisher");
                r.comment                 = tj.get_str("comment");
                r.codec_type              = tj.get_str("codec");
                r.year                    = static_cast<int>(tj.get_int64("year", 0));
                r.track_num               = static_cast<int>(tj.get_int64("track_num", 0));
                r.disc_num                = std::max(1, static_cast<int>(tj.get_int64("disc_num", 1)));
                r.duration_sec            = tj.get_double("duration", 0.0);
                r.bitrate_kbps            = static_cast<int>(tj.get_int64("bitrate", 0));
                r.sample_rate             = static_cast<int>(tj.get_int64("sample_rate", 44100));
                r.channels                = static_cast<int>(tj.get_int64("channels", 2));
                r.has_album_gain          = tj.get_bool("has_ag", false);
                r.album_gain_db           = r.has_album_gain ? static_cast<float>(tj.get_double("ag_db", 0.0)) : 0.0f;
                r.has_track_gain          = tj.get_bool("has_tg", false);
                r.track_gain_db           = r.has_track_gain ? static_cast<float>(tj.get_double("tg_db", 0.0)) : 0.0f;
                r.tag_bpm                 = static_cast<float>(tj.get_double("tag_bpm", 0.0));
                r.date_added              = tj.get_int64("date_added", 0);
                r.last_updated_at         = tj.get_int64("updated_at", 0);
                r.audio_hash              = tj.get_uint64("audio_hash", 0);
                r.recording_key           = tj.get_uint64("recording_key", 0);
                r.rating                  = 0;
                r.play_count              = 0;
                r.last_played_at          = 0;

                if (const JsonValue* mj = tj.find("mir"); mj && mj->is_object()) {
                    exp.has_mir           = true;
                    MirTrackAnalysis& m   = exp.mir;
                    m.track_id            = tid;
                    m.status              = 1;
                    m.mir_version         = static_cast<int>(mj->get_int64("ver", 0));
                    m.nominal_bpm         = static_cast<float>(mj->get_double("bpm", 120.0));
                    m.camelot_key         = static_cast<uint8_t>(std::clamp<int64_t>(mj->get_int64("key", 7), 0, 23));
                    m.global_energy       = static_cast<float>(std::clamp(mj->get_double("energy", 0.7), 0.0, 1.0));
                    m.arousal             = static_cast<float>(std::clamp(mj->get_double("arousal", 0.5), 0.0, 1.0));
                    m.valence             = static_cast<float>(std::clamp(mj->get_double("valence", 0.5), 0.0, 1.0));

                    const size_t n_beats  = static_cast<size_t>(std::max<int64_t>(0, mj->get_int64("n_beats", 0)));
                    const std::string bb  = mj->get_str("beats_b64");
                    if (n_beats > 0 && n_beats <= 32768 && !bb.empty() && base64_decode_bytes(bb, raw_beats)) {
                        const size_t ts_bytes = n_beats * sizeof(double);
                        if (raw_beats.size() >= ts_bytes + n_beats) {
                            m.beat_timestamps.resize(n_beats);
                            m.is_downbeat.resize(n_beats);
                            std::memcpy(m.beat_timestamps.data(), raw_beats.data(), ts_bytes);
                            std::memcpy(m.is_downbeat.data(), raw_beats.data() + ts_bytes, n_beats);
                        }
                    }

                    const std::string wb = mj->get_str("wf_b64");
                    if (!wb.empty() && base64_decode_bytes(wb, raw_wf) && raw_wf.size() <= 4096) {
                        m.waveform_rgb = raw_wf;
                    }

                    if (const JsonValue* cv = mj->find("cues"); cv && cv->is_array()) {
                        for (const auto& cj : cv->as_array()) {
                            if (!cj.is_object() || m.cues.size() >= 16) break;
                            CuePoint c{};
                            c.type               = static_cast<SectionType>(std::clamp<int64_t>(cj.get_int64("type", 0), 0, 3));
                            c.beat_index         = static_cast<uint32_t>(std::max<int64_t>(0, cj.get_int64("beat_idx", 0)));
                            c.timestamp_sec      = cj.get_double("ts", 0.0);
                            c.phrase_length_bars = static_cast<uint8_t>(std::clamp<int64_t>(cj.get_int64("bars", 8), 1, 64));
                            c.camelot_key        = static_cast<uint8_t>(std::clamp<int64_t>(cj.get_int64("key", 7), 0, 23));
                            c.rms_low            = static_cast<float>(cj.get_double("rl", 0.0));
                            c.rms_mid            = static_cast<float>(cj.get_double("rm", 0.0));
                            c.rms_high           = static_cast<float>(cj.get_double("rh", 0.0));
                            c.vocal_activity     = static_cast<float>(std::clamp(cj.get_double("vp", 0.0), 0.0, 1.0));
                            c.side_mid_ratio     = static_cast<float>(std::clamp(cj.get_double("smr", 0.0), 0.0, 4.0));
                            c.onset_density      = static_cast<float>(std::clamp(cj.get_double("od", 0.0), 0.0, 1.0));
                            const std::string mb = cj.get_str("mfcc_b64");
                            if (!mb.empty() && base64_decode_bytes(mb, raw_mfcc) &&
                                raw_mfcc.size() >= sizeof(c.mfcc_mean)) {
                                std::memcpy(c.mfcc_mean, raw_mfcc.data(), sizeof(c.mfcc_mean));
                            }
                            m.cues.push_back(c);
                        }
                    }
                }

                upserts.push_back(std::move(exp));
            }
        }

        if (!upserts.empty() || !deleted_ids.empty()) {
            any_mutation = true;
        }
        if (!db->apply_remote_catalog_page(peer_uuid, upserts, deleted_ids, server_rev, !has_more)) {
            if (out_err) *out_err = "Failed to persist synced remote catalog page";
            return false;
        }

        if (!has_more || next_after == 0 || next_after <= after_id) {
            break;
        }
        after_id = next_after;
    }

    const int cached_cnt = static_cast<int>(db->count_cached_remote_tracks(peer_uuid));
    {
        std::lock_guard<std::mutex> lk(state_mtx_);
        for (auto& rt : peers_) {
            if (rt.db_peer.peer_uuid == peer_uuid) {
                rt.db_peer.last_synced_rev  = server_rev;
                rt.db_peer.remote_track_cnt = cached_cnt;
                rt.remote_catalog_rev       = server_rev;
                break;
            }
        }
    }

    if (any_mutation || since_rev != server_rev) {
        catalog_generation_.fetch_add(1, std::memory_order_release);
    }
    return true;
}

void LanMeshService::sync_all_paired_peers_async() {
    if (enabled_.load()) {
        trigger_immediate_heartbeat();
    }
}

bool LanMeshService::clear_peer_cached_catalog(const std::string& peer_uuid, bool trigger_resync_if_online) {
    DatabaseManager* db = nullptr;
    bool is_online_unmuted = false;
    {
        std::lock_guard<std::mutex> lk(state_mtx_);
        db = db_;
        for (auto& rt : peers_) {
            if (rt.db_peer.peer_uuid == peer_uuid) {
                rt.db_peer.last_synced_rev  = 0;
                rt.db_peer.remote_track_cnt = 0;
                is_online_unmuted = rt.online && !rt.db_peer.muted;
                break;
            }
        }
    }
    if (!db) return false;
    const bool ok = db->clear_remote_peer_catalog(peer_uuid);
    catalog_generation_.fetch_add(1, std::memory_order_release);
    if (ok && trigger_resync_if_online && is_online_unmuted && enabled_.load()) {
        trigger_immediate_heartbeat();
    }
    return ok;
}

bool LanMeshService::fetch_peer_artwork(const std::string& peer_uuid,
                                        uint64_t remote_track_id,
                                        std::vector<uint8_t>& out_bytes,
                                        std::string* out_mime) {
    out_bytes.clear();
    if (out_mime) out_mime->clear();
    if (peer_uuid.empty() || remote_track_id == 0 || !enabled_.load()) return false;

    HttpsClientResult res;
    const std::string target = "/xcmusic/v1/artwork/" + std::to_string(remote_track_id);
    if (!request_paired_peer(peer_uuid, "GET", target, {}, {}, res)) {
        return false;
    }
    if (res.status != 200 || res.body.empty() || res.body.size() > (16u * 1024u * 1024u)) {
        return false;
    }
    out_bytes.assign(reinterpret_cast<const uint8_t*>(res.body.data()),
                     reinterpret_cast<const uint8_t*>(res.body.data()) + res.body.size());
    if (out_mime) {
        *out_mime = res.get_header("Content-Type");
    }
    return true;
}

bool LanMeshService::request_paired_peer(
    const std::string& peer_uuid,
    const std::string& method,
    const std::string& target,
    const std::vector<std::pair<std::string, std::string>>& extra_headers,
    const std::string& body,
    HttpsClientResult& out_res,
    const HttpsClientConnection::BodySinkFn& sink) {
    DbNetworkPeer peer;
    NodeIdentityMaterial my_id;
    bool found = false;
    {
        std::lock_guard<std::mutex> lk(state_mtx_);
        my_id = identity_;
        for (const auto& rt : peers_) {
            if (rt.db_peer.peer_uuid == peer_uuid) {
                peer  = rt.db_peer;
                found = true;
                break;
            }
        }
    }
    if (!found || peer.last_host.empty() || peer.https_port == 0) {
        out_res = HttpsClientResult{};
        out_res.error_msg = "Unknown or unreachable paired peer";
        return false;
    }

    HttpsClientOptions opts;
    opts.host                    = peer.last_host;
    opts.port                    = peer.https_port;
    opts.connect_timeout_ms      = 3000;
    opts.io_timeout_ms           = 8000;
    opts.client_identity         = &my_id;
    opts.expected_server_cert_fp = peer.cert_fingerprint;

    std::vector<std::pair<std::string, std::string>> hdrs = extra_headers;
    hdrs.emplace_back("X-XCM-Peer-UUID", my_id.node_uuid);
    hdrs.emplace_back("Authorization",   "Bearer " + peer.auth_token_hex);

    return https_request_oneshot(opts, method, target, hdrs, body, out_res, sink);
}

bool LanMeshService::resolve_paired_peer_endpoint(const std::string& peer_uuid,
                                                  PairedPeerEndpoint& out_ep) const {
    out_ep = PairedPeerEndpoint{};
    if (peer_uuid.empty() || !enabled_.load()) return false;

    std::lock_guard<std::mutex> lk(state_mtx_);
    for (const auto& rt : peers_) {
        if (rt.db_peer.peer_uuid == peer_uuid) {
            if (rt.db_peer.muted || rt.db_peer.last_host.empty() || rt.db_peer.https_port == 0) {
                return false;
            }
            out_ep.peer_uuid        = rt.db_peer.peer_uuid;
            out_ep.display_name     = rt.db_peer.display_name;
            out_ep.host             = rt.db_peer.last_host;
            out_ep.https_port       = rt.db_peer.https_port;
            out_ep.cert_fingerprint = rt.db_peer.cert_fingerprint;
            out_ep.auth_token_hex   = rt.db_peer.auth_token_hex;
            out_ep.local_identity   = identity_;
            out_ep.online           = rt.online;
            out_ep.muted            = rt.db_peer.muted;
            return true;
        }
    }
    return false;
}

void LanMeshService::report_peer_stream_result(const std::string& peer_uuid, bool ok, float rtt_ms) {
    if (peer_uuid.empty()) return;
    bool trigger_hb = false;
    {
        std::lock_guard<std::mutex> lk(state_mtx_);
        for (auto& rt : peers_) {
            if (rt.db_peer.peer_uuid == peer_uuid) {
                if (ok) {
                    rt.consecutive_failures = 0;
                    if (rtt_ms > 0.0f) {
                        rt.ewma_rtt_ms = (rt.ewma_rtt_ms <= 0.0f)
                                             ? rtt_ms
                                             : (0.20f * rtt_ms + 0.80f * rt.ewma_rtt_ms);
                    }
                    const float rtt_bonus = std::clamp(1.0f - (rt.ewma_rtt_ms / 250.0f) * 0.25f, 0.75f, 1.0f);
                    rt.reliability_score  = std::min(1.0f, rt.reliability_score * 0.90f + 0.10f * rtt_bonus);
                } else {
                    rt.consecutive_failures++;
                    rt.reliability_score *= 0.50f;
                    trigger_hb = true;
                }
                break;
            }
        }
    }
    if (trigger_hb && enabled_.load()) {
        trigger_immediate_heartbeat();
    }
}

// =============================================================================
// Background UDP Discovery + Heartbeat RTT/Reliability Worker
// =============================================================================
std::string LanMeshService::build_discovery_beacon_payload(bool is_reply, uint16_t* out_disc_port) {
    if (!enabled_.load()) return {};

    std::string uuid, name, fp;
    uint16_t https_port = server_.bound_port();
    uint16_t disc_port  = 0;
    DatabaseManager* db = nullptr;
    {
        std::lock_guard<std::mutex> lk(state_mtx_);
        uuid      = identity_.node_uuid;
        name      = cfg_.display_name;
        fp        = identity_.cert_fingerprint;
        disc_port = (override_discovery_port_ != 0) ? override_discovery_port_ : cfg_.discovery_port;
        db        = db_;
    }
    if (out_disc_port) *out_disc_port = disc_port;
    if (uuid.empty() || https_port == 0 || disc_port == 0) return {};

    int64_t rev = 1;
    size_t shared_cnt = 0;
    if (db) {
        DbLanNodeConfig latest;
        if (db->load_lan_node_config(latest)) rev = latest.catalog_revision;
        shared_cnt = db->count_shared_local_tracks();
    }

    JsonValue j = JsonValue::make_object();
    j.set_str("magic", "XCM1");
    j.set_str("uuid", uuid);
    j.set_str("name", name);
    j.set_int("port", https_port);
    j.set_str("fp", fp);
    j.set_int("tracks", static_cast<int64_t>(shared_cnt));
    j.set_int("rev", rev);
    if (is_reply) {
        j.set_bool("reply", true);
    }
    return j.dump();
}

void LanMeshService::send_discovery_beacon(bool refresh_multicast) {
    if (!udp_sock_.valid() || !enabled_.load()) return;

    uint16_t disc_port = 0;
    std::string payload = build_discovery_beacon_payload(false, &disc_port);
    if (payload.empty() || disc_port == 0) return;

    if (enable_multicast_) {
        if (refresh_multicast) {
            udp_join_multicast_all_interfaces(udp_sock_, kLanMulticastGroup);
        }
        udp_send_multicast_all_interfaces(udp_sock_, kLanMulticastGroup, disc_port,
                                          payload.data(), payload.size());
    }
    for (const auto& iface : list_local_ipv4_interfaces()) {
        if (!iface.is_loopback && !iface.broadcast_ip.empty()) {
            udp_send_to(udp_sock_, iface.broadcast_ip, disc_port, payload.data(), payload.size());
        }
    }
    // Limited IPv4 broadcast + loopback broadcast/unicast so multi-adapter Win7 & local instances discover reliably
    udp_send_to(udp_sock_, "255.255.255.255", disc_port, payload.data(), payload.size());
    udp_send_to(udp_sock_, "127.255.255.255", disc_port, payload.data(), payload.size());
    udp_send_to(udp_sock_, "127.0.0.1", disc_port, payload.data(), payload.size());
}

void LanMeshService::process_discovery_packet(const std::string& payload,
                                              const std::string& sender_ip,
                                              uint16_t sender_port) {
    if (payload.size() < 16 || payload.compare(0, 4, "WAKE") == 0) {
        return;
    }
    // Fast-path skip our own looped-back multicast/broadcast beacons before full JSON parsing
    {
        std::lock_guard<std::mutex> lk(state_mtx_);
        if (!identity_.node_uuid.empty() && payload.find(identity_.node_uuid) != std::string::npos) {
            return;
        }
    }
    JsonValue j;
    if (!JsonValue::parse(payload, j) || !j.is_object()) return;
    if (j.get_str("magic") != "XCM1") return;

    std::string peer_uuid = j.get_str("uuid");
    std::string peer_name = j.get_str("name");
    int64_t port_i64      = j.get_int64("port", 0);
    std::string fp        = j.get_str("fp");
    int tracks            = static_cast<int>(j.get_int64("tracks", 0));
    int64_t rev           = j.get_int64("rev", 1);
    bool is_reply         = j.get_bool("reply", false);

    if (peer_uuid.empty() || port_i64 <= 0 || port_i64 > 65535 || fp.size() != 64 || sender_ip.empty()) {
        return;
    }
    const uint16_t https_port = static_cast<uint16_t>(port_i64);
    const int64_t now         = now_unix_sec();

    bool need_ping       = false;
    bool should_echo_uni = false;
    DatabaseManager* db_ack = nullptr;
    DbLanNodeConfig cfg_snap;
    {
        std::lock_guard<std::mutex> lk(state_mtx_);
        if (peer_uuid == identity_.node_uuid) {
            return; // Ignore own beacon
        }

        if (sender_ip.rfind("127.", 0) != 0 && !firewall_status_.verified_working) {
            firewall_status_.verified_working = true;
            const std::string ack = make_firewall_port_sig(bound_discovery_port_.load(), server_.bound_port());
            if (!ack.empty() && cfg_.firewall_ack_sig != ack) {
                cfg_.firewall_ack_sig = ack;
                cfg_snap              = cfg_;
                db_ack                = db_;
            }
        }

        if (!is_reply) {
            const int64_t now_ms = now_steady_ms();
            const std::string echo_key = peer_uuid + "@" + sender_ip + ":" + std::to_string(sender_port);
            auto it = last_unicast_echo_ms_.find(echo_key);
            if (it == last_unicast_echo_ms_.end() || (now_ms - it->second) >= 1500) {
                last_unicast_echo_ms_[echo_key] = now_ms;
                should_echo_uni = true;
            }
            if (last_unicast_echo_ms_.size() > 128) {
                last_unicast_echo_ms_.clear();
            }
        }

        // Check if this UUID is already a paired peer (e.g. came online or changed DHCP IP/port)
        bool matched_paired = false;
        for (auto& rt : peers_) {
            if (rt.db_peer.peer_uuid == peer_uuid) {
                if (constant_time_equal(rt.db_peer.cert_fingerprint, fp)) {
                    if (!rt.online ||
                        rt.db_peer.last_host != sender_ip ||
                        rt.db_peer.https_port != https_port ||
                        rt.remote_catalog_rev != rev) {
                        rt.db_peer.last_host  = sender_ip;
                        rt.db_peer.https_port = https_port;
                        need_ping = true;
                    }
                }
                matched_paired = true;
                break;
            }
        }

        // Unpaired LAN peer: upsert into discovered_
        if (!matched_paired) {
            bool updated_disc = false;
            for (auto& d : discovered_) {
                if (d.peer_uuid == peer_uuid) {
                    d.display_name     = peer_name.empty() ? sender_ip : peer_name;
                    d.host             = sender_ip;
                    d.https_port       = https_port;
                    d.cert_fingerprint = fp;
                    d.shared_tracks    = tracks;
                    d.catalog_revision = rev;
                    d.last_seen_unix   = now;
                    updated_disc       = true;
                    break;
                }
            }
            if (!updated_disc) {
                DiscoveredLanPeer dp;
                dp.peer_uuid        = peer_uuid;
                dp.display_name     = peer_name.empty() ? sender_ip : peer_name;
                dp.host             = sender_ip;
                dp.https_port       = https_port;
                dp.cert_fingerprint = fp;
                dp.shared_tracks    = tracks;
                dp.catalog_revision = rev;
                dp.last_seen_unix   = now;
                discovered_.push_back(std::move(dp));
            }
        }
    }

    if (db_ack) {
        db_ack->save_lan_node_config(cfg_snap);
    }

    // Send a direct unicast UDP reply back to the sender so discovery works even when
    // Wi-Fi AP multicast filtering or multi-NIC routing is asymmetric!
    if (should_echo_uni && udp_sock_.valid()) {
        uint16_t disc_port = 0;
        std::string reply_payload = build_discovery_beacon_payload(true, &disc_port);
        if (!reply_payload.empty()) {
            if (sender_port > 0) {
                udp_send_to(udp_sock_, sender_ip, sender_port, reply_payload.data(), reply_payload.size());
            }
            if (disc_port > 0 && disc_port != sender_port) {
                udp_send_to(udp_sock_, sender_ip, disc_port, reply_payload.data(), reply_payload.size());
            }
        }
    }

    if (need_ping) {
        force_heartbeat_.store(true);
    }
}

bool LanMeshService::ping_single_peer(const DbNetworkPeer& peer,
                                      const std::string& host_override,
                                      uint16_t port_override) {
    std::string host = host_override.empty() ? peer.last_host : host_override;
    uint16_t port    = (port_override > 0) ? port_override : peer.https_port;
    if (host.empty() || port == 0) return false;

    NodeIdentityMaterial my_id;
    {
        std::lock_guard<std::mutex> lk(state_mtx_);
        my_id = identity_;
    }

    HttpsClientOptions opts;
    opts.host                    = host;
    opts.port                    = port;
    opts.connect_timeout_ms      = 1500;
    opts.io_timeout_ms           = 2000;
    opts.client_identity         = &my_id;
    opts.expected_server_cert_fp = peer.cert_fingerprint;

    std::vector<std::pair<std::string, std::string>> hdrs = {
        {"X-XCM-Peer-UUID", my_id.node_uuid},
        {"Authorization",   "Bearer " + peer.auth_token_hex}
    };

    const int64_t t0 = now_steady_ms();
    HttpsClientResult res;
    bool ok = https_request_oneshot(opts, "GET", "/xcmusic/v1/ping", hdrs, {}, res);
    const float rtt_ms = static_cast<float>(std::max<int64_t>(1, now_steady_ms() - t0));

    JsonValue j;
    if (ok && res.status == 200 && JsonValue::parse(res.body, j) && j.get_bool("ok")) {
        const int64_t now        = now_unix_sec();
        std::string remote_name  = j.get_str("display_name", peer.display_name.c_str());
        int remote_tracks        = static_cast<int>(j.get_int64("shared_tracks", peer.remote_track_cnt));
        int64_t remote_rev       = j.get_int64("catalog_revision", 1);
        DatabaseManager* db      = nullptr;

        bool became_online = false;
        {
            std::lock_guard<std::mutex> lk(state_mtx_);
            db = db_;
            for (auto& rt : peers_) {
                if (rt.db_peer.peer_uuid == peer.peer_uuid) {
                    became_online             = !rt.online;
                    rt.online                 = true;
                    rt.consecutive_failures   = 0;
                    rt.ewma_rtt_ms            = (rt.ewma_rtt_ms <= 0.0f)
                                                    ? rtt_ms
                                                    : (0.30f * rtt_ms + 0.70f * rt.ewma_rtt_ms);
                    float rtt_bonus           = std::clamp(1.0f - (rt.ewma_rtt_ms / 250.0f) * 0.25f, 0.75f, 1.0f);
                    rt.reliability_score      = (rt.reliability_score <= 0.01f)
                                                    ? (0.95f * rtt_bonus)
                                                    : std::min(1.0f, rt.reliability_score * 0.80f + 0.20f * rtt_bonus);
                    rt.db_peer.display_name     = remote_name;
                    rt.db_peer.last_host        = host;
                    rt.db_peer.https_port       = port;
                    rt.db_peer.last_seen_at     = now;
                    rt.db_peer.remote_track_cnt = remote_tracks;
                    rt.remote_catalog_rev       = remote_rev;
                    break;
                }
            }
        }
        if (db) {
            db->update_network_peer_seen(peer.peer_uuid, remote_name, host, port, now, remote_tracks);
        }
        if (became_online) {
            catalog_generation_.fetch_add(1, std::memory_order_release);
        }
        return true;
    }

    // If the remote peer explicitly returned 401/403 (e.g. unpaired while we were offline), mark offline immediately
    bool became_offline = false;
    {
        std::lock_guard<std::mutex> lk(state_mtx_);
        for (auto& rt : peers_) {
            if (rt.db_peer.peer_uuid == peer.peer_uuid) {
                rt.consecutive_failures++;
                rt.reliability_score *= 0.45f;
                if (res.status == 401 || res.status == 403 || rt.consecutive_failures >= 1) {
                    if (rt.online) became_offline = true;
                    rt.online = false;
                }
                break;
            }
        }
    }
    if (became_offline) {
        catalog_generation_.fetch_add(1, std::memory_order_release);
    }
    return false;
}

void LanMeshService::poll_paired_peers_once() {
    std::vector<DbNetworkPeer> snapshot;
    {
        std::lock_guard<std::mutex> lk(state_mtx_);
        for (const auto& rt : peers_) {
            if (!rt.db_peer.muted) {
                snapshot.push_back(rt.db_peer);
            }
        }
    }
    for (const auto& p : snapshot) {
        if (!bg_running_.load()) break;
        if (!ping_single_peer(p, p.last_host, p.https_port)) {
            continue;
        }
        bool need_sync = false;
        {
            std::lock_guard<std::mutex> lk(state_mtx_);
            for (const auto& rt : peers_) {
                if (rt.db_peer.peer_uuid == p.peer_uuid && rt.online && !rt.db_peer.muted) {
                    need_sync = (rt.db_peer.last_synced_rev == 0) ||
                                (rt.db_peer.last_synced_rev != rt.remote_catalog_rev);
                    break;
                }
            }
        }
        if (need_sync && bg_running_.load()) {
            sync_peer_catalog_now(p.peer_uuid, nullptr);
        }
    }
}

void LanMeshService::discovery_and_heartbeat_loop() {
    const int64_t start_ms        = now_steady_ms();
    int64_t last_beacon_ms        = 0;
    int64_t last_mcast_refresh_ms = start_ms;
    int64_t fast_beacon_until_ms  = start_ms + 15000;
    int64_t last_heartbeat_ms     = 0;

    while (bg_running_.load()) {
        const int64_t now_ms = now_steady_ms();

        const bool manual_beacon = force_beacon_.exchange(false);
        if (manual_beacon) {
            fast_beacon_until_ms = now_ms + 15000;
        }
        const int64_t beacon_interval_ms = (now_ms < fast_beacon_until_ms) ? 3000 : 10000;
        if (manual_beacon || last_beacon_ms == 0 || (now_ms - last_beacon_ms >= beacon_interval_ms)) {
            const bool refresh_mcast = manual_beacon || (now_ms - last_mcast_refresh_ms >= 60000);
            if (refresh_mcast) {
                invalidate_local_ipv4_cache();
                last_mcast_refresh_ms = now_ms;
            }
            send_discovery_beacon(refresh_mcast);
            last_beacon_ms = now_steady_ms();
        }

        const bool manual_hb = force_heartbeat_.exchange(false);
        // Steady-state heartbeat every 15s reduces idle TLS 1.3 handshake CPU by 3x on legacy hardware,
        // while manual triggers, discovery events, and stream failures still ping immediately.
        if (manual_hb || last_heartbeat_ms == 0 || (now_ms - last_heartbeat_ms >= 15000)) {
            poll_paired_peers_once();
            last_heartbeat_ms = now_steady_ms();
        }

        if (!bg_running_.load()) break;

        // Sleep up to 1000 ms in kernel poll (1 wakeup/sec idle); wake_background_loop() wakes in < 1 ms
        if (udp_sock_.valid()) {
            char buf[2048];
            std::string sender_ip;
            uint16_t sender_port = 0;
            int n = udp_recv_from(udp_sock_, 1000, buf, sizeof(buf), sender_ip, sender_port);
            while (n > 0 && bg_running_.load()) {
                process_discovery_packet(std::string(buf, static_cast<size_t>(n)), sender_ip, sender_port);
                n = udp_recv_from(udp_sock_, 0, buf, sizeof(buf), sender_ip, sender_port);
            }
        } else {
            std::unique_lock<std::mutex> ulk(bg_wake_mtx_);
            bg_wake_cv_.wait_for(ulk, std::chrono::milliseconds(500));
        }

        // Prune stale unpaired discovery entries (> 30 seconds without beacon)
        {
            const int64_t cutoff = now_unix_sec() - 30;
            std::lock_guard<std::mutex> lk(state_mtx_);
            discovered_.erase(std::remove_if(discovered_.begin(), discovered_.end(),
                                             [cutoff](const DiscoveredLanPeer& d) {
                                                 return d.last_seen_unix < cutoff;
                                             }),
                              discovered_.end());
            if (incoming_pair_.active && incoming_pair_.expires_at_unix <= now_unix_sec()) {
                incoming_pair_ = IncomingChallengeState{};
            }
        }
    }
}

} // namespace xcm::net
