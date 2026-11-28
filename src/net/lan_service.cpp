#include "net/lan_service.hpp"
#include "net/mini_json.hpp"
#include "platform/platform_fs.hpp"

#include <algorithm>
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

    enabled_.store(true);
    bg_running_.store(true);
    force_beacon_.store(true);
    force_heartbeat_.store(true);

    bg_thread_ = std::thread([this]() {
        discovery_and_heartbeat_loop();
    });
    return true;
}

void LanMeshService::stop_network_lifecycle() {
    enabled_.store(false);
    bg_running_.store(false);
    bg_wake_cv_.notify_all();

    udp_sock_.close();
    bound_discovery_port_.store(0);

    // Join background threads WITHOUT holding state_mtx_ so in-flight callbacks never deadlock
    if (bg_thread_.joinable()) {
        bg_thread_.join();
    }
    server_.stop();

    std::lock_guard<std::mutex> lk(state_mtx_);
    discovered_.clear();
    incoming_pair_ = IncomingChallengeState{};
    for (auto& p : peers_) {
        p.online               = false;
        p.reliability_score    = 0.0f;
        p.consecutive_failures = 0;
    }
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
        bg_wake_cv_.notify_all();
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
    std::vector<std::string> ips;
    for (const auto& iface : list_local_ipv4_interfaces()) {
        if (!iface.is_loopback && !iface.ip.empty()) {
            ips.push_back(iface.ip);
        }
    }
    if (ips.empty()) {
        ips.push_back("127.0.0.1");
    }
    return ips;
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
    bg_wake_cv_.notify_all();
}

void LanMeshService::trigger_immediate_heartbeat() {
    force_heartbeat_.store(true);
    bg_wake_cv_.notify_all();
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

void LanMeshService::handle_https_request(const HttpRequest& req, HttpResponse& resp) {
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

    // 7. Extensible custom handler hook (Milestone N1.2 catalog/artwork routes)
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
    opts.connect_timeout_ms = 1500;
    opts.io_timeout_ms      = 3000;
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
    opts.connect_timeout_ms      = 1500;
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
    opts.connect_timeout_ms      = 1500;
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

    return db ? db->remove_network_peer(peer_uuid) : found;
}

void LanMeshService::unpair_peer_async(const std::string& peer_uuid) {
    if (async_ui_op_thread_.joinable()) {
        async_ui_op_thread_.join();
    }
    async_ui_op_thread_ = std::thread([this, peer_uuid]() {
        unpair_peer(peer_uuid, true);
    });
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
    opts.connect_timeout_ms      = 1500;
    opts.io_timeout_ms           = 8000;
    opts.client_identity         = &my_id;
    opts.expected_server_cert_fp = peer.cert_fingerprint;

    std::vector<std::pair<std::string, std::string>> hdrs = extra_headers;
    hdrs.emplace_back("X-XCM-Peer-UUID", my_id.node_uuid);
    hdrs.emplace_back("Authorization",   "Bearer " + peer.auth_token_hex);

    return https_request_oneshot(opts, method, target, hdrs, body, out_res, sink);
}

// =============================================================================
// Background UDP Discovery + Heartbeat RTT/Reliability Worker
// =============================================================================
void LanMeshService::send_discovery_beacon() {
    if (!udp_sock_.valid() || !enabled_.load()) return;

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
    if (uuid.empty() || https_port == 0 || disc_port == 0) return;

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
    std::string payload = j.dump();

    if (enable_multicast_) {
        udp_send_to(udp_sock_, kLanMulticastGroup, disc_port, payload.data(), payload.size());
    }
    for (const auto& iface : list_local_ipv4_interfaces()) {
        if (!iface.is_loopback && !iface.broadcast_ip.empty()) {
            udp_send_to(udp_sock_, iface.broadcast_ip, disc_port, payload.data(), payload.size());
        }
    }
    // Also send to loopback broadcast + unicast so multiple local instances discover each other cleanly
    udp_send_to(udp_sock_, "127.255.255.255", disc_port, payload.data(), payload.size());
    udp_send_to(udp_sock_, "127.0.0.1", disc_port, payload.data(), payload.size());
}

void LanMeshService::process_discovery_packet(const std::string& payload,
                                              const std::string& sender_ip) {
    JsonValue j;
    if (!JsonValue::parse(payload, j) || !j.is_object()) return;
    if (j.get_str("magic") != "XCM1") return;

    std::string peer_uuid = j.get_str("uuid");
    std::string peer_name = j.get_str("name");
    int64_t port_i64      = j.get_int64("port", 0);
    std::string fp        = j.get_str("fp");
    int tracks            = static_cast<int>(j.get_int64("tracks", 0));
    int64_t rev           = j.get_int64("rev", 1);

    if (peer_uuid.empty() || port_i64 <= 0 || port_i64 > 65535 || fp.size() != 64 || sender_ip.empty()) {
        return;
    }
    const uint16_t https_port = static_cast<uint16_t>(port_i64);
    const int64_t now         = now_unix_sec();

    bool need_ping = false;
    {
        std::lock_guard<std::mutex> lk(state_mtx_);
        if (peer_uuid == identity_.node_uuid) {
            return; // Ignore own beacon
        }

        // Check if this UUID is already a paired peer (e.g. came online or changed DHCP IP/port)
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
                return;
            }
        }

        // Unpaired LAN peer: upsert into discovered_
        for (auto& d : discovered_) {
            if (d.peer_uuid == peer_uuid) {
                d.display_name     = peer_name.empty() ? sender_ip : peer_name;
                d.host             = sender_ip;
                d.https_port       = https_port;
                d.cert_fingerprint = fp;
                d.shared_tracks    = tracks;
                d.catalog_revision = rev;
                d.last_seen_unix   = now;
                return;
            }
        }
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
    opts.connect_timeout_ms      = 800;
    opts.io_timeout_ms           = 1500;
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

        {
            std::lock_guard<std::mutex> lk(state_mtx_);
            db = db_;
            for (auto& rt : peers_) {
                if (rt.db_peer.peer_uuid == peer.peer_uuid) {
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
        return true;
    }

    // If the remote peer explicitly returned 401/403 (e.g. unpaired while we were offline), mark offline immediately
    {
        std::lock_guard<std::mutex> lk(state_mtx_);
        for (auto& rt : peers_) {
            if (rt.db_peer.peer_uuid == peer.peer_uuid) {
                rt.consecutive_failures++;
                rt.reliability_score *= 0.45f;
                if (res.status == 401 || res.status == 403 || rt.consecutive_failures >= 1) {
                    rt.online = false;
                }
                break;
            }
        }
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
        ping_single_peer(p, p.last_host, p.https_port);
    }
}

void LanMeshService::discovery_and_heartbeat_loop() {
    int64_t last_beacon_ms    = 0;
    int64_t last_heartbeat_ms = 0;

    while (bg_running_.load()) {
        const int64_t now_ms = now_steady_ms();

        if (force_beacon_.exchange(false) || (now_ms - last_beacon_ms >= 3000)) {
            send_discovery_beacon();
            last_beacon_ms = now_steady_ms();
        }

        if (force_heartbeat_.exchange(false) || (now_ms - last_heartbeat_ms >= 5000)) {
            poll_paired_peers_once();
            last_heartbeat_ms = now_steady_ms();
        }

        // Drain incoming UDP beacons with short non-blocking/100ms poll so shutdown is instant
        if (udp_sock_.valid()) {
            char buf[2048];
            std::string sender_ip;
            uint16_t sender_port = 0;
            int n = udp_recv_from(udp_sock_, 100, buf, sizeof(buf), sender_ip, sender_port);
            while (n > 0 && bg_running_.load()) {
                process_discovery_packet(std::string(buf, static_cast<size_t>(n)), sender_ip);
                n = udp_recv_from(udp_sock_, 0, buf, sizeof(buf), sender_ip, sender_port);
            }
        } else {
            std::unique_lock<std::mutex> ulk(bg_wake_mtx_);
            bg_wake_cv_.wait_for(ulk, std::chrono::milliseconds(100));
        }

        // Prune stale unpaired discovery entries (> 15 seconds without beacon)
        {
            const int64_t cutoff = now_unix_sec() - 15;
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
