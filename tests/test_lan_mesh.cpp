#include "test_helpers.hpp"

#include "db/database.hpp"
#include "db/library_scanner.hpp"
#include "net/http_tls.hpp"
#include "net/lan_service.hpp"
#include "net/mini_json.hpp"
#include "net/net_identity.hpp"
#include "net/net_socket.hpp"
#include "platform/platform_fs.hpp"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

namespace xcm::test {

namespace {

bool read_entire_file(const std::string& path, std::vector<uint8_t>& out) {
    out.clear();
    std::FILE* f = fopen_utf8(path, "rb");
    if (!f) return false;
    std::fseek(f, 0, SEEK_END);
    long sz = std::ftell(f);
    if (sz < 0) {
        std::fclose(f);
        return false;
    }
    std::fseek(f, 0, SEEK_SET);
    out.resize(static_cast<size_t>(sz));
    if (sz > 0 && std::fread(out.data(), 1, out.size(), f) != out.size()) {
        std::fclose(f);
        return false;
    }
    std::fclose(f);
    return true;
}

} // namespace

int run_suite_lan_mesh() {
    TempDirGuard tmp("lan_mesh");
    const auto base_dir = tmp.path();

    // -------------------------------------------------------------------------
    // 1. MiniJson RFC 8259 round-trip, UTF-16 surrogate pairs & 64-bit IDs
    // -------------------------------------------------------------------------
    {
        net::JsonValue root = net::JsonValue::make_object();
        root.set_str("title", "Café \xE6\x9D\xB1\xE4\xBA\xAC \"Mix\"");
        root.set_uint("track_id", 15849203948571928374ULL);
        root.set_int("rev", 42);
        root.set_bool("online", true);

        net::JsonValue arr = net::JsonValue::make_array();
        arr.push_back(net::JsonValue::make_int(-7));
        arr.push_back(net::JsonValue::make_double(128.5));
        root.set("items", std::move(arr));

        std::string dumped = root.dump();
        net::JsonValue parsed;
        std::string jerr;
        if (!net::JsonValue::parse(dumped, parsed, &jerr)) {
            std::fprintf(stderr, "[test_lan_mesh] FAIL: MiniJson parse failed: %s\n", jerr.c_str());
            return 1;
        }
        if (parsed.get_str("title") != "Café \xE6\x9D\xB1\xE4\xBA\xAC \"Mix\"" ||
            parsed.get_uint64("track_id") != 15849203948571928374ULL ||
            parsed.get_int64("rev") != 42 ||
            !parsed.get_bool("online")) {
            std::fprintf(stderr, "[test_lan_mesh] FAIL: MiniJson value round-trip mismatch\n");
            return 1;
        }

        // Surrogate pair \uD834\uDD1E -> U+1D11E (Musical Symbol G Clef: F0 9D 84 9E)
        net::JsonValue clef;
        if (!net::JsonValue::parse("{\"sym\":\"\\uD834\\uDD1E\"}", clef) ||
            clef.get_str("sym") != "\xF0\x9D\x84\x9E") {
            std::fprintf(stderr, "[test_lan_mesh] FAIL: MiniJson surrogate pair decode failed\n");
            return 1;
        }
    }

    // -------------------------------------------------------------------------
    // 2. NetIdentity ECDSA P-256 X.509 generation, SHA-256 DER pin & HMAC proofs
    // -------------------------------------------------------------------------
    {
        net::NodeIdentityMaterial id_a, id_b;
        std::string err;
        if (!net::generate_node_identity("Studio-Desktop", id_a, &err) ||
            !net::generate_node_identity("ThinkPad-X220", id_b, &err)) {
            std::fprintf(stderr, "[test_lan_mesh] FAIL: generate_node_identity failed: %s\n", err.c_str());
            return 1;
        }
        std::string vfp_a;
        if (!net::validate_node_identity(id_a, vfp_a, &err) || vfp_a != id_a.cert_fingerprint ||
            id_a.cert_fingerprint.size() != 64 || id_a.cert_fingerprint == id_b.cert_fingerprint) {
            std::fprintf(stderr, "[test_lan_mesh] FAIL: validate_node_identity / fingerprint check failed\n");
            return 1;
        }

        std::string pin   = net::generate_six_digit_pin();
        std::string nonce = net::generate_random_hex(24);
        if (net::normalize_six_digit_pin(pin).size() != 6) {
            std::fprintf(stderr, "[test_lan_mesh] FAIL: invalid 6-digit PIN generated: %s\n", pin.c_str());
            return 1;
        }
        std::string p_ok  = net::compute_pairing_client_proof(pin, id_a.cert_fingerprint, id_b.cert_fingerprint, nonce);
        std::string p_mitm = net::compute_pairing_client_proof(pin, id_a.cert_fingerprint, id_a.cert_fingerprint, nonce);
        if (p_ok.size() != 64 || net::constant_time_equal(p_ok, p_mitm)) {
            std::fprintf(stderr, "[test_lan_mesh] FAIL: pairing HMAC proof did not bind server cert fingerprint\n");
            return 1;
        }
    }

    // -------------------------------------------------------------------------
    // 3. Per-Folder Share on LAN Opt-In Boundary & Dual-Node TLS 1.3 Mesh
    // -------------------------------------------------------------------------
    const auto dir_b_shared  = base_dir / "peer_b_shared";
    const auto dir_b_private = base_dir / "peer_b_private";
    std::filesystem::create_directories(dir_b_shared);
    std::filesystem::create_directories(dir_b_private);

    const std::string wav_shared  = fs_to_utf8(dir_b_shared / "shared_track.wav");
    const std::string wav_private = fs_to_utf8(dir_b_private / "private_track.wav");
    if (!write_test_wav_file(wav_shared, 44100, 1200, 124.0f, true) ||
        !write_test_wav_file(wav_private, 44100, 1000, 128.0f, false)) {
        std::fprintf(stderr, "[test_lan_mesh] FAIL: failed to create synthetic WAV files\n");
        return 1;
    }

    DatabaseManager db_a, db_b;
    if (!db_a.open(fs_to_utf8(base_dir / "node_a.db")) ||
        !db_b.open(fs_to_utf8(base_dir / "node_b.db"))) {
        std::fprintf(stderr, "[test_lan_mesh] FAIL: failed to open node SQLite databases\n");
        return 1;
    }

    const std::string str_dir_shared  = fs_to_utf8(dir_b_shared);
    const std::string str_dir_private = fs_to_utf8(dir_b_private);
    db_b.add_library_folder(str_dir_shared);
    db_b.add_library_folder(str_dir_private);

    LibraryScanner scanner;
    scanner.scan_directories_sync(db_b, {str_dir_shared, str_dir_private});
    const auto b_tracks = db_b.load_all_tracks();
    if (b_tracks.size() != 2) {
        std::fprintf(stderr, "[test_lan_mesh] FAIL: expected 2 scanned tracks on Node B, got %zu\n", b_tracks.size());
        return 1;
    }

    // Default opt-in check: BOTH watched folders must default to share_on_lan == false (0 shared tracks)
    if (db_b.count_shared_local_tracks() != 0) {
        std::fprintf(stderr, "[test_lan_mesh] FAIL: watched folders must default to share_on_lan=false!\n");
        return 1;
    }

    const int64_t rev_before = [&]() {
        DbLanNodeConfig c;
        db_b.load_lan_node_config(c);
        return c.catalog_revision;
    }();

    // Opt-in ONLY dir_b_shared (keep dir_b_private local-only)
    if (!db_b.set_library_folder_share_on_lan(str_dir_shared, true)) {
        std::fprintf(stderr, "[test_lan_mesh] FAIL: set_library_folder_share_on_lan failed\n");
        return 1;
    }
    DbLanNodeConfig cfg_after;
    db_b.load_lan_node_config(cfg_after);
    if (db_b.count_shared_local_tracks() != 1 || cfg_after.catalog_revision <= rev_before) {
        std::fprintf(stderr, "[test_lan_mesh] FAIL: expected 1 shared track and bumped catalog_revision\n");
        return 1;
    }

    uint64_t shared_tid  = 0;
    uint64_t private_tid = 0;
    for (const auto& t : b_tracks) {
        if (path_is_within_directory(t.filepath, str_dir_shared))  shared_tid  = t.track_id;
        if (path_is_within_directory(t.filepath, str_dir_private)) private_tid = t.track_id;
    }
    if (shared_tid == 0 || private_tid == 0) {
        std::fprintf(stderr, "[test_lan_mesh] FAIL: missing shared/private track_ids\n");
        return 1;
    }

    // Initialize Node A & Node B LanMeshService instances (verify default Off)
    const uint16_t kTestDiscPort = 45870;
    net::LanMeshService node_a, node_b;
    if (!node_a.init(&db_a, 0, kTestDiscPort, false) ||
        !node_b.init(&db_b, 0, kTestDiscPort, false)) {
        std::fprintf(stderr, "[test_lan_mesh] FAIL: LanMeshService::init failed\n");
        return 1;
    }
    if (node_a.is_enabled() || node_b.is_enabled() || node_a.is_running() || node_b.is_running()) {
        std::fprintf(stderr, "[test_lan_mesh] FAIL: LanMeshService must default to disabled (Off)\n");
        return 1;
    }

    node_a.set_display_name("Alice-Workstation");
    node_b.set_display_name("Bob-Win7Box");

    std::string start_err;
    if (!node_a.set_enabled(true, &start_err) || !node_b.set_enabled(true, &start_err)) {
        std::fprintf(stderr, "[test_lan_mesh] FAIL: set_enabled(true) failed: %s\n", start_err.c_str());
        return 1;
    }
    const uint16_t port_b = node_b.bound_https_port();
    if (port_b == 0 || node_a.bound_https_port() == 0) {
        std::fprintf(stderr, "[test_lan_mesh] FAIL: bound HTTPS port is 0\n");
        return 1;
    }

    // Verify UDP discovery beacon reception between Node A and Node B
    node_b.broadcast_discovery_beacon_now();
    node_a.broadcast_discovery_beacon_now();
    {
        bool udp_discovered = false;
        for (int i = 0; i < 20; ++i) {
            auto disc_a = node_a.list_discovered_unpaired_peers();
            auto disc_b = node_b.list_discovered_unpaired_peers();
            if (!disc_a.empty() || !disc_b.empty()) {
                udp_discovered = true;
                break;
            }
            if (i == 5) {
                node_b.broadcast_discovery_beacon_now();
                node_a.broadcast_discovery_beacon_now();
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(40));
        }
        if (!udp_discovered) {
            std::fprintf(stderr, "[test_lan_mesh] FAIL: UDP discovery beacon was not received on loopback\n");
            return 1;
        }
    }

    // Verify /xcmusic/v1/hello over TLS 1.3
    net::PeerHelloInfo hello_b;
    if (!node_a.probe_peer_hello("127.0.0.1", port_b, hello_b, &start_err) ||
        hello_b.display_name != "Bob-Win7Box" ||
        hello_b.shared_tracks != 1) {
        std::fprintf(stderr, "[test_lan_mesh] FAIL: probe_peer_hello mismatch (%s)\n", start_err.c_str());
        return 1;
    }

    // Verify TLS 1.3 negotiation + simulated MITM fingerprint mismatch rejection
    {
        net::HttpsClientOptions mitm_opts;
        mitm_opts.host                    = "127.0.0.1";
        mitm_opts.port                    = port_b;
        mitm_opts.expected_server_cert_fp = std::string(64, '0'); // Bogus pinned cert
        net::HttpsClientResult mitm_res;
        if (net::https_request_oneshot(mitm_opts, "GET", "/xcmusic/v1/hello", {}, {}, mitm_res) ||
            !mitm_res.cert_pin_mismatch) {
            std::fprintf(stderr, "[test_lan_mesh] FAIL: MITM wrong cert fingerprint was not rejected!\n");
            return 1;
        }
    }

    // Verify unauthenticated /xcmusic/v1/ping is rejected with 401
    {
        net::HttpsClientOptions unauth_opts;
        unauth_opts.host = "127.0.0.1";
        unauth_opts.port = port_b;
        net::HttpsClientResult unauth_res;
        if (!net::https_request_oneshot(unauth_opts, "GET", "/xcmusic/v1/ping", {}, {}, unauth_res) ||
            unauth_res.status != 401 ||
            unauth_res.tls_version != "TLSv1.3") {
            std::fprintf(stderr, "[test_lan_mesh] FAIL: expected TLSv1.3 401 on unauth ping (got status=%d tls=%s)\n",
                         unauth_res.status, unauth_res.tls_version.c_str());
            return 1;
        }
    }

    // -------------------------------------------------------------------------
    // 4. 6-Digit PIN Pairing: Brute-force Lockout + Successful Mutual TOFU Pair
    // -------------------------------------------------------------------------
    if (!node_a.begin_outgoing_pairing("127.0.0.1", port_b, &start_err)) {
        std::fprintf(stderr, "[test_lan_mesh] FAIL: begin_outgoing_pairing failed: %s\n", start_err.c_str());
        return 1;
    }

    net::IncomingPairPrompt prompt_b;
    if (!node_b.get_incoming_pair_prompt(prompt_b) || prompt_b.pin_6digits.size() != 6) {
        std::fprintf(stderr, "[test_lan_mesh] FAIL: Node B did not surface incoming 6-digit PIN prompt\n");
        return 1;
    }

    // Wrong PIN x3 must invalidate the active challenge on Node B
    std::string bad_pin = (prompt_b.pin_6digits == "999999") ? "000000" : "999999";
    for (int attempt = 0; attempt < 3; ++attempt) {
        if (node_a.complete_outgoing_pairing(bad_pin)) {
            std::fprintf(stderr, "[test_lan_mesh] FAIL: wrong 6-digit PIN was accepted!\n");
            return 1;
        }
    }
    if (node_b.get_incoming_pair_prompt(prompt_b)) {
        std::fprintf(stderr, "[test_lan_mesh] FAIL: challenge was not locked out after 3 bad PIN attempts\n");
        return 1;
    }

    // Request a fresh challenge and complete pairing with the authentic 6-digit PIN
    if (!node_a.begin_outgoing_pairing("127.0.0.1", port_b, &start_err) ||
        !node_b.get_incoming_pair_prompt(prompt_b)) {
        std::fprintf(stderr, "[test_lan_mesh] FAIL: fresh begin_outgoing_pairing failed\n");
        return 1;
    }
    if (!node_a.complete_outgoing_pairing(prompt_b.pin_6digits, &start_err)) {
        std::fprintf(stderr, "[test_lan_mesh] FAIL: complete_outgoing_pairing failed: %s\n", start_err.c_str());
        return 1;
    }

    // Both nodes must now persist each other in SQLite network_peers
    if (db_a.list_network_peers().size() != 1 || db_b.list_network_peers().size() != 1) {
        std::fprintf(stderr, "[test_lan_mesh] FAIL: mutual network_peers persistence failed\n");
        return 1;
    }

    // Wait briefly for immediate heartbeat RTT measurement
    bool saw_online_rtt = false;
    for (int i = 0; i < 30; ++i) {
        auto st = node_a.list_paired_peers_status();
        if (!st.empty() && st[0].online && st[0].ewma_rtt_ms > 0.0f && st[0].reliability_score >= 0.7f) {
            saw_online_rtt = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    if (!saw_online_rtt) {
        std::fprintf(stderr, "[test_lan_mesh] FAIL: paired peer did not report Online + RTT/Reliability\n");
        return 1;
    }

    // -------------------------------------------------------------------------
    // 5. Authenticated HTTP 206 Byte-Range Streaming & Folder Share Boundary
    // -------------------------------------------------------------------------
    std::vector<uint8_t> disk_bytes;
    if (!read_entire_file(wav_shared, disk_bytes) || disk_bytes.size() < 1024) {
        std::fprintf(stderr, "[test_lan_mesh] FAIL: could not read reference WAV bytes\n");
        return 1;
    }

    // Private folder track MUST be rejected with 403 Forbidden even to a paired peer!
    {
        net::HttpsClientResult priv_res;
        if (!node_a.request_paired_peer(hello_b.peer_uuid, "GET",
                                        "/xcmusic/v1/stream/" + std::to_string(private_tid),
                                        {{"Range", "bytes=0-127"}}, {}, priv_res) ||
            priv_res.status != 403) {
            std::fprintf(stderr, "[test_lan_mesh] FAIL: unshared folder track was not blocked with 403 (got %d)\n",
                         priv_res.status);
            return 1;
        }
    }

    // Shared folder track: verify Range: bytes=44-555 (512 bytes) matches disk byte-for-byte
    {
        std::vector<uint8_t> streamed;
        net::HttpsClientResult range_res;
        bool ok = node_a.request_paired_peer(
            hello_b.peer_uuid, "GET",
            "/xcmusic/v1/stream/" + std::to_string(shared_tid),
            {{"Range", "bytes=44-555"}}, {}, range_res,
            [&](const uint8_t* ptr, size_t len) {
                streamed.insert(streamed.end(), ptr, ptr + len);
                return true;
            });
        if (!ok || range_res.status != 206 || streamed.size() != 512 ||
            std::memcmp(streamed.data(), disk_bytes.data() + 44, 512) != 0) {
            std::fprintf(stderr, "[test_lan_mesh] FAIL: HTTP 206 Range bytes=44-555 mismatch (status=%d len=%zu)\n",
                         range_res.status, streamed.size());
            return 1;
        }
    }

    // Suffix Range: bytes=-128 (last 128 bytes) + unsatisfiable 416 Range check over Keep-Alive connection
    {
        DbNetworkPeer peer_b_row;
        db_a.get_network_peer(hello_b.peer_uuid, peer_b_row);
        DbLanNodeConfig cfg_a = node_a.get_node_config_snapshot();
        net::NodeIdentityMaterial id_a_mat{
            cfg_a.node_uuid, cfg_a.display_name, cfg_a.cert_pem, cfg_a.privkey_pem, cfg_a.cert_fingerprint
        };

        net::HttpsClientOptions ka_opts;
        ka_opts.host                    = "127.0.0.1";
        ka_opts.port                    = port_b;
        ka_opts.client_identity         = &id_a_mat;
        ka_opts.expected_server_cert_fp = peer_b_row.cert_fingerprint;

        net::HttpsClientConnection ka_conn;
        if (!ka_conn.connect(ka_opts) || ka_conn.tls_version() != "TLSv1.3") {
            std::fprintf(stderr, "[test_lan_mesh] FAIL: Keep-Alive TLS 1.3 connect failed\n");
            return 1;
        }

        const std::vector<std::pair<std::string, std::string>> auth_hdrs = {
            {"X-XCM-Peer-UUID", id_a_mat.node_uuid},
            {"Authorization",   "Bearer " + peer_b_row.auth_token_hex},
            {"Range",           "bytes=-128"}
        };
        net::HttpsClientResult r1;
        if (!ka_conn.request("GET", "/xcmusic/v1/stream/" + std::to_string(shared_tid), auth_hdrs, {}, r1) ||
            r1.status != 206 || r1.body.size() != 128 ||
            std::memcmp(r1.body.data(), disk_bytes.data() + (disk_bytes.size() - 128), 128) != 0) {
            std::fprintf(stderr, "[test_lan_mesh] FAIL: Keep-Alive suffix Range -128 failed\n");
            return 1;
        }

        // Second request on the exact same TLS 1.3 Keep-Alive socket: unsatisfiable Range -> 416
        const std::vector<std::pair<std::string, std::string>> bad_range_hdrs = {
            {"X-XCM-Peer-UUID", id_a_mat.node_uuid},
            {"Authorization",   "Bearer " + peer_b_row.auth_token_hex},
            {"Range",           "bytes=999999999-"}
        };
        net::HttpsClientResult r2;
        if (!ka_conn.request("GET", "/xcmusic/v1/stream/" + std::to_string(shared_tid), bad_range_hdrs, {}, r2) ||
            r2.status != 416) {
            std::fprintf(stderr, "[test_lan_mesh] FAIL: expected 416 Range Not Satisfiable (got %d)\n", r2.status);
            return 1;
        }
    }

    // -------------------------------------------------------------------------
    // 6. Offline Transition, Mute & Mutual Unpair Cleanup
    // -------------------------------------------------------------------------
    node_b.set_enabled(false);
    node_a.trigger_immediate_heartbeat();
    bool saw_offline = false;
    for (int i = 0; i < 30; ++i) {
        auto st = node_a.list_paired_peers_status();
        if (!st.empty() && !st[0].online) {
            saw_offline = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    if (!saw_offline) {
        std::fprintf(stderr, "[test_lan_mesh] FAIL: Node A did not mark stopped Node B as Offline\n");
        return 1;
    }

    // Bring Node B back online and verify silent automatic reconnect (zero re-pairing!) + clean unpair
    if (!node_b.set_enabled(true, &start_err)) {
        std::fprintf(stderr, "[test_lan_mesh] FAIL: Node B restart failed: %s\n", start_err.c_str());
        return 1;
    }
    // Update port in case ephemeral port changed on restart
    db_a.update_network_peer_seen(hello_b.peer_uuid, "Bob-Win7Box", "127.0.0.1",
                                  node_b.bound_https_port(), 1, 1);
    node_a.init(&db_a, 0, kTestDiscPort, false);
    bool saw_reconnected = false;
    for (int i = 0; i < 30; ++i) {
        auto st = node_a.list_paired_peers_status();
        if (!st.empty() && st[0].online) {
            saw_reconnected = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    if (!saw_reconnected) {
        std::fprintf(stderr, "[test_lan_mesh] FAIL: Node A did not silently reconnect to restarted Node B\n");
        return 1;
    }

    if (!node_a.unpair_peer(hello_b.peer_uuid, true)) {
        std::fprintf(stderr, "[test_lan_mesh] FAIL: unpair_peer failed\n");
        return 1;
    }
    if (!db_a.list_network_peers().empty() || !db_b.list_network_peers().empty()) {
        std::fprintf(stderr, "[test_lan_mesh] FAIL: unpair_peer did not remove peer rows on both nodes\n");
        return 1;
    }

    node_a.shutdown();
    node_b.shutdown();
    return 0;
}

} // namespace xcm::test
