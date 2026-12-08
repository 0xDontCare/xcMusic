#include "test_helpers.hpp"

#include "audio/audio_engine.hpp"
#include "audio/decoder.hpp"
#include "audio/remote_track_cache.hpp"
#include "autodj/indexer.hpp"
#include "autodj/planner.hpp"
#include "db/database.hpp"
#include "db/library_scanner.hpp"
#include "net/http_tls.hpp"
#include "net/lan_service.hpp"
#include "net/mini_json.hpp"
#include "net/net_identity.hpp"
#include "net/net_socket.hpp"
#include "platform/platform_fs.hpp"
#include "ui/ui_state.hpp"

#include <atomic>
#include <chrono>
#include <cmath>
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

        if (net::firewalld_port_list_covers("", 42870, "udp") ||
            net::firewalld_port_list_covers("22/tcp 5353/udp", 42871, "tcp") ||
            !net::firewalld_port_list_covers("1025-65535/udp 1025-65535/tcp", 42870, "udp") ||
            !net::firewalld_port_list_covers("1025-65535/udp 1025-65535/tcp", 42871, "tcp") ||
            net::firewalld_port_list_covers("1025-65535/udp 1025-65535/tcp", 443, "tcp") ||
            !net::firewalld_port_list_covers("42870/udp 42871/tcp", 42870, "udp") ||
            !net::firewalld_port_list_covers("42870/udp 42871/tcp", 42871, "tcp")) {
            std::fprintf(stderr, "[test_lan_mesh] FAIL: firewalld_port_list_covers range/exact check failed\n");
            return 1;
        }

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

        // Verify direct unicast UDP echo reply back to an ephemeral probe socket
        net::NetSocket probe_udp;
        uint16_t probe_port = 0;
        if (net::udp_open_discovery(0, "", probe_udp, &probe_port, nullptr) && probe_port > 0) {
            net::JsonValue pj = net::JsonValue::make_object();
            pj.set_str("magic", "XCM1");
            pj.set_str("uuid", "probe-ephemeral-uuid-1234");
            pj.set_str("name", "EphemeralProbe");
            pj.set_int("port", 49999);
            pj.set_str("fp", std::string(64, 'a'));
            pj.set_int("tracks", 0);
            pj.set_int("rev", 1);
            std::string p_str = pj.dump();
            net::udp_send_to(probe_udp, "127.0.0.1", node_b.bound_discovery_port(), p_str.data(), p_str.size());

            char rbuf[2048];
            std::string rip;
            uint16_t rport = 0;
            int rn = net::udp_recv_from(probe_udp, 800, rbuf, sizeof(rbuf), rip, rport);
            net::JsonValue rj;
            std::string rname = (rn > 0 && net::JsonValue::parse(std::string(rbuf, static_cast<size_t>(rn)), rj))
                                    ? rj.get_str("name")
                                    : std::string();
            if (!rj.get_bool("reply") || (rname != "Alice-Workstation" && rname != "Bob-Win7Box")) {
                std::fprintf(stderr, "[test_lan_mesh] FAIL: did not receive unicast UDP discovery reply!\n");
                return 1;
            }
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
    // 6. Milestone N1.2: Catalog & Owner-MIR v5 Delta Sync, Artwork, COL_SOURCE
    //    Deduplication ("Local"/"Both"/"Peer(s)"), Isolated Stats, Read-Only
    //    Inspector & Offline Peer Non-Interference
    // -------------------------------------------------------------------------
    {
        // Prepare folder artwork + a 2nd shared track (bob_exclusive.wav) on Node B
        const std::string cover_png_b = fs_to_utf8(dir_b_shared / "cover.png");
        const std::string wav_bob_exc = fs_to_utf8(dir_b_shared / "bob_exclusive.wav");
        if (!write_test_checkerboard_png(cover_png_b, 96, 96) ||
            !write_test_wav_file(wav_bob_exc, 44100, 8500, 126.0f, true)) {
            std::fprintf(stderr, "[test_lan_mesh] FAIL: failed to create Node B artwork/exclusive WAV\n");
            return 1;
        }
        // Rewrite shared_track.wav to 8.5s so MIR v5 extracts structural cues cleanly
        if (!write_test_wav_file(wav_shared, 44100, 8500, 124.0f, true)) {
            std::fprintf(stderr, "[test_lan_mesh] FAIL: failed to update shared_track.wav\n");
            return 1;
        }
        scanner.scan_directories_sync(db_b, {str_dir_shared, str_dir_private});

        uint64_t bob_exc_tid = 0;
        shared_tid = 0;
        for (const auto& t : db_b.load_all_tracks()) {
            if (t.filepath == wav_shared)  shared_tid  = t.track_id;
            if (t.filepath == wav_bob_exc) bob_exc_tid = t.track_id;
        }
        if (shared_tid == 0 || bob_exc_tid == 0) {
            std::fprintf(stderr, "[test_lan_mesh] FAIL: missing rescanned Node B track_ids\n");
            return 1;
        }

        // Tag metadata overrides on Node B so recording_key & title/artist/album are populated,
        // AND set personal stats on Node B (rating=5, play_count=1) to verify they NEVER leak!
        {
            DbTrackMetadataOverride ovr1{};
            ovr1.track_id      = shared_tid;
            ovr1.override_mask = OVR_TITLE | OVR_ARTIST | OVR_ALBUM;
            ovr1.title         = "Horizon Pulse";
            ovr1.artist        = "Solar Drift";
            ovr1.album         = "Night Relay";
            db_b.save_track_metadata_override(ovr1);
            db_b.update_track_rating(shared_tid, 5);
            db_b.record_play_history(shared_tid, false);

            DbTrackMetadataOverride ovr2{};
            ovr2.track_id      = bob_exc_tid;
            ovr2.override_mask = OVR_TITLE | OVR_ARTIST | OVR_ALBUM;
            ovr2.title         = "Remote Skyline";
            ovr2.artist        = "Bob Synth";
            ovr2.album         = "LAN Waves";
            db_b.save_track_metadata_override(ovr2);
        }

        // Analyze MIR v5 ONLY on shared_track.wav on Node B (leaving bob_exclusive.wav unanalyzed initially)
        {
            MirTrackAnalysis mir_sh;
            if (!MirIndexer::analyze_single_file(shared_tid, wav_shared, mir_sh) ||
                mir_sh.status != 1 || mir_sh.cues.empty() || mir_sh.waveform_rgb.empty() ||
                !db_b.save_mir_analysis(mir_sh)) {
                std::fprintf(stderr, "[test_lan_mesh] FAIL: Node B MIR v5 analysis on shared_track failed\n");
                return 1;
            }
        }

        // Prepare Node A's local library: exact audio copy of shared_track.wav + alice_local.wav
        const auto dir_a_local = base_dir / "alice_local";
        std::filesystem::create_directories(dir_a_local);
        const std::string wav_a_dup   = fs_to_utf8(dir_a_local / "alice_copy_shared.wav");
        const std::string wav_a_local = fs_to_utf8(dir_a_local / "alice_local.wav");
        std::filesystem::copy_file(fs_from_utf8(wav_shared), fs_from_utf8(wav_a_dup),
                                   std::filesystem::copy_options::overwrite_existing);
        if (!write_test_wav_file(wav_a_local, 44100, 8500, 122.0f, false)) {
            std::fprintf(stderr, "[test_lan_mesh] FAIL: failed to create alice_local.wav\n");
            return 1;
        }
        const std::string str_dir_a = fs_to_utf8(dir_a_local);
        db_a.add_library_folder(str_dir_a);
        scanner.scan_directories_sync(db_a, {str_dir_a});

        uint64_t alice_local_tid = 0;
        uint64_t alice_dup_tid   = 0;
        for (const auto& t : db_a.load_all_tracks()) {
            if (t.filepath == wav_a_local) alice_local_tid = t.track_id;
            if (t.filepath == wav_a_dup)   alice_dup_tid   = t.track_id;
        }
        {
            DbTrackMetadataOverride ovr_loc{};
            ovr_loc.track_id      = alice_local_tid;
            ovr_loc.override_mask = OVR_TITLE | OVR_ARTIST | OVR_ALBUM;
            ovr_loc.title         = "Local Dawn";
            ovr_loc.artist        = "Alice Studio";
            ovr_loc.album         = "Home Base";
            db_a.save_track_metadata_override(ovr_loc);

            DbTrackMetadataOverride ovr_dup{};
            ovr_dup.track_id      = alice_dup_tid;
            ovr_dup.override_mask = OVR_TITLE | OVR_ARTIST | OVR_ALBUM;
            ovr_dup.title         = "Horizon Pulse";
            ovr_dup.artist        = "Solar Drift";
            ovr_dup.album         = "Night Relay";
            db_a.save_track_metadata_override(ovr_dup);

            MirTrackAnalysis mir_loc, mir_dup;
            if (!MirIndexer::analyze_single_file(alice_local_tid, wav_a_local, mir_loc) ||
                !MirIndexer::analyze_single_file(alice_dup_tid, wav_a_dup, mir_dup) ||
                !db_a.save_mir_analysis_batch({mir_loc, mir_dup})) {
                std::fprintf(stderr, "[test_lan_mesh] FAIL: Node A local MIR analysis failed\n");
                return 1;
            }
        }

        // Verify /xcmusic/v1/artwork/<id>: 200 OK on shared track, 403 Forbidden on private track!
        {
            std::vector<uint8_t> art_raw;
            std::string art_mime;
            if (!node_a.fetch_peer_artwork(hello_b.peer_uuid, shared_tid, art_raw, &art_mime) ||
                art_raw.empty()) {
                std::fprintf(stderr, "[test_lan_mesh] FAIL: fetch_peer_artwork on shared track failed\n");
                return 1;
            }
            CoverArtDecoded dec_art{};
            if (!LibraryScanner::decode_cover_art_from_memory(
                    art_raw.data(), art_raw.size(), 256,
                    CoverArtSource::Folder, "LAN Artwork", dec_art, false) ||
                dec_art.width != 96 || dec_art.height != 96) {
                std::fprintf(stderr, "[test_lan_mesh] FAIL: decode_cover_art_from_memory mismatch\n");
                return 1;
            }
            net::HttpsClientResult priv_art;
            if (!node_a.request_paired_peer(hello_b.peer_uuid, "GET",
                                            "/xcmusic/v1/artwork/" + std::to_string(private_tid),
                                            {}, {}, priv_art) ||
                priv_art.status != 403) {
                std::fprintf(stderr, "[test_lan_mesh] FAIL: private artwork was not blocked with 403\n");
                return 1;
            }
        }

        // Sync Node B's catalog onto Node A and verify strict stats isolation & MIR v5 sync
        std::string sync_err;
        if (!node_a.sync_peer_catalog_now(hello_b.peer_uuid, &sync_err)) {
            std::fprintf(stderr, "[test_lan_mesh] FAIL: sync_peer_catalog_now failed: %s\n", sync_err.c_str());
            return 1;
        }
        const auto synced_rem = db_a.load_remote_tracks(hello_b.peer_uuid);
        if (synced_rem.size() != 2) {
            std::fprintf(stderr, "[test_lan_mesh] FAIL: expected 2 synced remote tracks, got %zu\n",
                         synced_rem.size());
            return 1;
        }
        for (const auto& rt : synced_rem) {
            if (rt.remote_track_id == private_tid) {
                std::fprintf(stderr, "[test_lan_mesh] FAIL: private folder track leaked into catalog sync!\n");
                return 1;
            }
            if (rt.local_rating != 0 || rt.local_play_count != 0 || rt.local_last_played != 0) {
                std::fprintf(stderr, "[test_lan_mesh] FAIL: remote owner personal stats leaked to client!\n");
                return 1;
            }
            if (rt.remote_track_id == shared_tid) {
                MirTrackAnalysis loaded_rem_mir;
                if (rt.mir_status != 1 || !rt.has_artwork ||
                    !db_a.load_mir_analysis(rt.synthetic_track_id, loaded_rem_mir) ||
                    loaded_rem_mir.cues.empty() || loaded_rem_mir.waveform_rgb.empty()) {
                    std::fprintf(stderr, "[test_lan_mesh] FAIL: owner MIR v5 cues/waveform not synced\n");
                    return 1;
                }
            }
        }

        // Shut down standalone node_a temporarily so UiState ui_a owns db_a's LanMeshService cleanly
        node_a.shutdown();
        db_a.update_network_peer_seen(hello_b.peer_uuid, "Bob-Win7Box", "127.0.0.1",
                                      node_b.bound_https_port(), 1, 2);

        {
            UiState ui_a;
            ui_a.init_defaults(nullptr, &db_a);
            if (!ui_a.lan_service.set_enabled(true, &start_err)) {
                std::fprintf(stderr, "[test_lan_mesh] FAIL: ui_a.lan_service.set_enabled failed: %s\n",
                             start_err.c_str());
                return 1;
            }
            ui_a.lan_service.trigger_immediate_heartbeat();
            bool ui_online = false;
            for (int i = 0; i < 30; ++i) {
                auto st = ui_a.lan_service.list_paired_peers_status();
                if (!st.empty() && st[0].online) {
                    ui_online = true;
                    break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
            }
            if (!ui_online) {
                std::fprintf(stderr, "[test_lan_mesh] FAIL: ui_a did not connect to Node B\n");
                return 1;
            }
            ui_a.reload_from_database();

            // Verify 4 total tracks (2 local + 2 remote, 1 duplicate) collapse into 3 rows:
            // "Local" (Local Dawn), "Both" (Horizon Pulse -> Self wins!), and "Peer(s)" (Remote Skyline)
            if (ui_a.filtered_track_indices.size() != 3) {
                std::fprintf(stderr, "[test_lan_mesh] FAIL: expected 3 deduplicated tracks, got %zu\n",
                             ui_a.filtered_track_indices.size());
                return 1;
            }
            int idx_local = -1, idx_both = -1, idx_peers = -1;
            for (int idx : ui_a.filtered_track_indices) {
                const std::string lbl = ui_a.all_tracks[idx].source_label();
                if (lbl == "Local")   idx_local = idx;
                if (lbl == "Both")    idx_both  = idx;
                if (lbl == "Peer(s)") idx_peers = idx;
            }
            if (idx_local < 0 || idx_both < 0 || idx_peers < 0) {
                std::fprintf(stderr, "[test_lan_mesh] FAIL: missing Local / Both / Peer(s) source rows\n");
                return 1;
            }
            if (ui_a.all_tracks[idx_both].filepath != wav_a_dup ||
                ui_a.all_tracks[idx_both].remote_sources.size() != 1) {
                std::fprintf(stderr, "[test_lan_mesh] FAIL: 'Both' track did not elect Self (local disk) primary!\n");
                return 1;
            }

            // Verify ?source=... structured search clauses
            std::snprintf(ui_a.search_query, sizeof(ui_a.search_query), "?source=\"Both\"");
            ui_a.rebuild_library_filters();
            if (ui_a.filtered_track_indices.size() != 1 || ui_a.filtered_track_indices[0] != idx_both) {
                std::fprintf(stderr, "[test_lan_mesh] FAIL: ?source=\"Both\" search failed\n");
                return 1;
            }
            std::snprintf(ui_a.search_query, sizeof(ui_a.search_query), "?source=\"LAN\"");
            ui_a.rebuild_library_filters();
            if (ui_a.filtered_track_indices.size() != 1 || ui_a.filtered_track_indices[0] != idx_peers) {
                std::fprintf(stderr, "[test_lan_mesh] FAIL: ?source=\"LAN\" search failed\n");
                return 1;
            }
            ui_a.search_query[0] = '\0';
            ui_a.rebuild_library_filters();

            // Verify Play From Source override ("Both": Local -> Peer -> Local)
            ui_a.play_track_from_source(idx_both, hello_b.peer_uuid);
            if (ui_a.all_tracks[idx_both].filepath.rfind("xcm://peer/", 0) != 0) {
                std::fprintf(stderr, "[test_lan_mesh] FAIL: play_track_from_source did not switch to peer URI\n");
                return 1;
            }
            ui_a.play_track_from_source(idx_both, "");
            if (ui_a.all_tracks[idx_both].filepath != wav_a_dup) {
                std::fprintf(stderr, "[test_lan_mesh] FAIL: play_track_from_source did not switch back to local\n");
                return 1;
            }

            // Verify Owner-Only MIR Rule: unanalyzed Peer(s) track must NOT enter stale_or_pending_ids,
            // AND must NOT block AutoDJ since Alice already has >= 2 analyzed local tracks!
            ui_a.set_autodj_source(1); // Entire Library
            for (uint64_t pending_id : ui_a.autodj_pool_status.stale_or_pending_ids) {
                if (pending_id == ui_a.all_tracks[idx_peers].track_id) {
                    std::fprintf(stderr, "[test_lan_mesh] FAIL: remote track entered local stale_or_pending_ids!\n");
                    return 1;
                }
            }
            if (!ui_a.autodj_pool_status.ready || ui_a.autodj_pool_status.ready_graph_nodes != 2) {
                std::fprintf(stderr, "[test_lan_mesh] FAIL: unanalyzed remote track blocked AutoDJ pool\n");
                return 1;
            }

            // Owner analyzes bob_exclusive.wav on Node B -> delta sync adds 3rd AutoDJ graph node on Node A!
            {
                MirTrackAnalysis mir_bob;
                if (!MirIndexer::analyze_single_file(bob_exc_tid, wav_bob_exc, mir_bob) ||
                    !db_b.save_mir_analysis(mir_bob) ||
                    !ui_a.lan_service.sync_peer_catalog_now(hello_b.peer_uuid, &sync_err)) {
                    std::fprintf(stderr, "[test_lan_mesh] FAIL: delta MIR sync for bob_exclusive failed\n");
                    return 1;
                }
                ui_a.reload_from_database();
                idx_peers = -1;
                idx_local = -1;
                for (int i = 0; i < static_cast<int>(ui_a.all_tracks.size()); ++i) {
                    if (ui_a.all_tracks[i].in_library && ui_a.all_tracks[i].source_kind == TrackSourceKind::PeersOnly)
                        idx_peers = i;
                    if (ui_a.all_tracks[i].in_library && ui_a.all_tracks[i].source_kind == TrackSourceKind::LocalOnly)
                        idx_local = i;
                }
                if (idx_peers < 0 || idx_local < 0 || ui_a.autodj_pool_status.ready_graph_nodes != 3) {
                    std::fprintf(stderr, "[test_lan_mesh] FAIL: synced remote MIR v5 did not join AutoDJ graph (got %zu)\n",
                                 ui_a.autodj_pool_status.ready_graph_nodes);
                    return 1;
                }
            }

            // Verify Read-Only Metadata Inspector & Isolated Local Personal Stats on Peer(s) track
            ui_a.open_metadata_editor_single(idx_peers);
            if (!ui_a.metadata_editor.is_read_only_remote) {
                std::fprintf(stderr, "[test_lan_mesh] FAIL: Peer(s) track did not open in Read-Only Inspector mode\n");
                return 1;
            }
            ui_a.metadata_editor.dirty_field_mask = OVR_TITLE;
            if (ui_a.metadata_editor_apply_save(MetadataSaveMode::DatabaseOnly) ||
                ui_a.metadata_editor_apply_save(MetadataSaveMode::FileOnly)) {
                std::fprintf(stderr, "[test_lan_mesh] FAIL: Read-Only Inspector allowed tag modification on Peer(s) track!\n");
                return 1;
            }
            ui_a.metadata_editor.dirty_field_mask = 0;
            ui_a.metadata_editor.rating           = 4;
            ui_a.metadata_editor.rating_dirty     = true;
            if (!ui_a.metadata_editor_apply_save(MetadataSaveMode::DatabaseOnly) ||
                ui_a.all_tracks[idx_peers].rating != 4) {
                std::fprintf(stderr, "[test_lan_mesh] FAIL: local personal rating save failed on Peer(s) track\n");
                return 1;
            }
            ui_a.record_track_play_stats(ui_a.all_tracks[idx_peers], false);
            DbTrackRecord b_check;
            if (!db_b.load_track_by_id(bob_exc_tid, b_check) ||
                b_check.rating != 0 || b_check.play_count != 0 ||
                ui_a.history_records.empty() ||
                ui_a.history_records.front().title != "Remote Skyline") {
                std::fprintf(stderr, "[test_lan_mesh] FAIL: personal stats isolation or remote play_history failed\n");
                return 1;
            }

            // Save mixed local + remote playlist and verify round-trip
            ui_a.queue_clear();
            ui_a.queue_enqueue_tracks({idx_peers, idx_local});
            ui_a.create_new_playlist("Hybrid LAN Mix", true);
            if (ui_a.playlists.size() != 1 || ui_a.playlists[0].track_count != 2 ||
                ui_a.selected_playlist_track_indices.size() != 2) {
                std::fprintf(stderr, "[test_lan_mesh] FAIL: mixed local+remote playlist persistence failed\n");
                return 1;
            }

            // Put [Peer(s) track, Local track] in Active Queue, then take Node B OFFLINE:
            // Verify: (a) SQLite cache kept (2 tracks), (b) Peer(s) track strictly excluded from
            // Local Media / Search / AutoDJ, (c) Queue keeps [Offline: Bob-Win7Box] and skips it cleanly!
            ui_a.queue_clear();
            ui_a.queue_enqueue_tracks({idx_peers, idx_local});
            node_b.set_enabled(false);
            ui_a.lan_service.trigger_immediate_heartbeat();
            for (int i = 0; i < 30; ++i) {
                auto st = ui_a.lan_service.list_paired_peers_status();
                if (!st.empty() && !st[0].online) break;
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
            }
            ui_a.tick(0.05);

            if (db_a.count_cached_remote_tracks(hello_b.peer_uuid) != 2) {
                std::fprintf(stderr, "[test_lan_mesh] FAIL: offline peer catalog was not retained in SQLite!\n");
                return 1;
            }
            if (ui_a.filtered_track_indices.size() != 2 ||
                ui_a.autodj_pool_status.ready_graph_nodes != 2) {
                std::fprintf(stderr, "[test_lan_mesh] FAIL: offline peer tracks leaked into Local Media or AutoDJ!\n");
                return 1;
            }
            const int q0_idx = ui_a.queue_track_indices[0];
            if (!ui_a.all_tracks[q0_idx].is_offline_remote || ui_a.all_tracks[q0_idx].in_library) {
                std::fprintf(stderr, "[test_lan_mesh] FAIL: queued offline peer item not marked is_offline_remote\n");
                return 1;
            }
            ui_a.active_queue_pos = 0;
            ui_a.show_playback_error_modal = false;
            ui_a.load_active_queue_track(true);
            if (ui_a.active_queue_pos != 1 || ui_a.show_playback_error_modal) {
                std::fprintf(stderr, "[test_lan_mesh] FAIL: playback did not cleanly skip offline peer queue item!\n");
                return 1;
            }

            ui_a.stop_background_workers();
        }

        // Re-start node_b & node_a, verify unchecking Share on LAN emits deletion tombstones
        if (!node_b.set_enabled(true, &start_err)) {
            std::fprintf(stderr, "[test_lan_mesh] FAIL: Node B restart before tombstone check failed\n");
            return 1;
        }
        db_a.update_network_peer_seen(hello_b.peer_uuid, "Bob-Win7Box", "127.0.0.1",
                                      node_b.bound_https_port(), 1, 2);
        if (!node_a.init(&db_a, 0, kTestDiscPort, false)) {
            std::fprintf(stderr, "[test_lan_mesh] FAIL: Node A re-init failed\n");
            return 1;
        }
        db_b.set_library_folder_share_on_lan(str_dir_shared, false);
        if (!node_a.sync_peer_catalog_now(hello_b.peer_uuid, &sync_err) ||
            db_a.count_cached_remote_tracks(hello_b.peer_uuid) != 0) {
            std::fprintf(stderr, "[test_lan_mesh] FAIL: unsharing folder did not tombstone-prune remote_tracks!\n");
            return 1;
        }
    }

    // -------------------------------------------------------------------------
    // 7. Milestone N1.3: RT-Safe RemoteTrackCache (256 KB Sparse LRU + Non-Blocking DSP),
    //    All 6 Codecs over TLS 1.3 Keep-Alive HTTP 206, Hybrid Gapless / Crossfade,
    //    Hybrid Local<->LAN AutoDJ T1-T10 Mixing & Automatic Multi-Source Failover
    // -------------------------------------------------------------------------
    {
        // 7A. RemoteTrackCache Unit Test: 256 KB sparse chunking, strict bounded LRU cap,
        //     non-blocking DSP guard under simulated network latency, and hard error propagation
        {
            constexpr size_t kChunkSz    = 256u * 1024u;
            constexpr size_t kTotalBytes = kChunkSz * 6u + 137u; // ~1.5 MB across 7 chunks
            std::vector<uint8_t> synth(kTotalBytes);
            for (size_t i = 0; i < kTotalBytes; ++i) {
                synth[i] = static_cast<uint8_t>((i * 131u + 17u) & 0xFFu);
            }

            std::atomic<int>  sim_delay_ms{0};
            std::atomic<bool> fail_next{false};
            RemoteTrackCache cache;
            RemoteTrackCacheConfig cfg{};
            cfg.chunk_size_bytes  = kChunkSz;
            cfg.max_cached_chunks = 3u; // Strict 768 KB LRU cap
            cfg.lookahead_chunks  = 1u;
            cfg.read_timeout_ms   = 3000;

            bool opened = cache.open_custom(
                kTotalBytes,
                [&](uint64_t first, uint64_t last) -> RemoteRangeFetchResult {
                    const int d = sim_delay_ms.load();
                    if (d > 0) std::this_thread::sleep_for(std::chrono::milliseconds(d));
                    RemoteRangeFetchResult r{};
                    if (fail_next.load()) {
                        r.fatal_error = true;
                        r.error_msg   = "Injected synthetic stream error";
                        return r;
                    }
                    if (first >= synth.size()) {
                        r.fatal_error = true;
                        return r;
                    }
                    const uint64_t clamped_last = std::min<uint64_t>(last, synth.size() - 1u);
                    r.ok         = true;
                    r.total_size = synth.size();
                    r.data.assign(synth.begin() + static_cast<std::ptrdiff_t>(first),
                                  synth.begin() + static_cast<std::ptrdiff_t>(clamped_last + 1u));
                    return r;
                },
                cfg);
            if (!opened || cache.total_size() != kTotalBytes) {
                std::fprintf(stderr, "[test_lan_mesh] FAIL: RemoteTrackCache::open_custom failed\n");
                return 1;
            }

            // Read across all 7 chunks in 16 KB steps and verify exact bytes + strict LRU memory bound
            std::vector<uint8_t> rd(16384u);
            for (uint64_t off = 0; off < kTotalBytes; off += rd.size()) {
                const size_t want = static_cast<size_t>(std::min<uint64_t>(rd.size(), kTotalBytes - off));
                const size_t got  = cache.read_at(off, rd.data(), want);
                if (got != want || std::memcmp(rd.data(), synth.data() + off, want) != 0) {
                    std::fprintf(stderr, "[test_lan_mesh] FAIL: RemoteTrackCache byte mismatch at off=%llu\n",
                                 static_cast<unsigned long long>(off));
                    return 1;
                }
                const RemoteCacheStats st = cache.stats();
                if (st.cached_chunks > cfg.max_cached_chunks ||
                    st.cached_bytes > cfg.max_cached_chunks * kChunkSz) {
                    std::fprintf(stderr, "[test_lan_mesh] FAIL: LRU cap exceeded (%zu chunks / %zu bytes)\n",
                                 st.cached_chunks, st.cached_bytes);
                    return 1;
                }
            }
            if (cache.stats().evictions == 0) {
                std::fprintf(stderr, "[test_lan_mesh] FAIL: expected LRU evictions on 7-chunk / 3-slot cache\n");
                return 1;
            }

            // Verify non-blocking DSP mode NEVER blocks on an uncached chunk even with 120 ms network latency
            sim_delay_ms.store(120);
            cache.set_dsp_nonblocking(true);
            const uint64_t uncached_off = kChunkSz * 2u + 512u; // Evicted by reading chunk 6
            auto t0 = std::chrono::steady_clock::now();
            const bool ready_before = cache.has_bytes_cached(uncached_off, 4096u);
            const size_t nb_got     = cache.read_at(uncached_off, rd.data(), 4096u);
            const auto elapsed_ms   = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - t0).count();
            if (ready_before || nb_got != 0 || elapsed_ms >= 40 || cache.stats().nonblocking_underruns == 0) {
                std::fprintf(stderr, "[test_lan_mesh] FAIL: non-blocking DSP read blocked or missed guard (ms=%lld)\n",
                             static_cast<long long>(elapsed_ms));
                return 1;
            }

            // Wait briefly for the background prefetcher woken by has_bytes_cached -> RAM hit!
            sim_delay_ms.store(0);
            bool became_ready = false;
            for (int i = 0; i < 40; ++i) {
                if (cache.has_bytes_cached(uncached_off, 4096u)) {
                    became_ready = true;
                    break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
            }
            if (!became_ready || cache.read_at(uncached_off, rd.data(), 4096u) != 4096u ||
                std::memcmp(rd.data(), synth.data() + uncached_off, 4096u) != 0) {
                std::fprintf(stderr, "[test_lan_mesh] FAIL: woken background prefetcher did not populate chunk\n");
                return 1;
            }

            // Inject fatal error on a missing chunk and verify has_failed() surfaces cleanly
            fail_next.store(true);
            cache.set_dsp_nonblocking(false);
            cache.read_at(kChunkSz * 4u, rd.data(), 1024u);
            if (!cache.has_failed()) {
                std::fprintf(stderr, "[test_lan_mesh] FAIL: injected fetch failure did not set has_failed()\n");
                return 1;
            }
            cache.close();
            std::printf("  [OK] Milestone N1.3 RemoteTrackCache (256 KB Sparse LRU, Non-Blocking DSP Guard, Error Propagation)\n");
        }

        // 7B. Multi-Codec Live TLS 1.3 Keep-Alive HTTP 206 Streaming (WAV, AIFF, FLAC, MP3, Opus, Vorbis)
        db_b.set_library_folder_share_on_lan(str_dir_shared, true);
        const std::string f_wav_big = fs_to_utf8(dir_b_shared / "n13_stream.wav");
        const std::string f_aiff    = fs_to_utf8(dir_b_shared / "n13_stream.aiff");
        const std::string f_flac    = fs_to_utf8(dir_b_shared / "n13_stream.flac");
        const std::string f_mp3     = fs_to_utf8(dir_b_shared / "n13_stream.mp3");
        const std::string f_opus    = fs_to_utf8(dir_b_shared / "n13_stream.opus");
        const std::string f_vorbis  = fs_to_utf8(dir_b_shared / "n13_stream.ogg");

        // 4.0s @ 44.1 kHz stereo WAV/AIFF/FLAC is ~705 KB (> 2 x 256 KB chunks -> exercises Keep-Alive reuse!)
        if (!write_test_wav_file(f_wav_big, 44100, 4000, 124.0f, true) ||
            !write_test_aiff_file(f_aiff, 44100, 4000, 330.0) ||
            !write_test_flac_file(f_flac, 44100, 4000, 440.0) ||
            !write_test_mp3_file(f_mp3, 2500) ||
            !write_test_opus_file(f_opus, 2500, 520.0)) {
            std::fprintf(stderr, "[test_lan_mesh] FAIL: failed to generate multi-codec test fixtures\n");
            return 1;
        }
#ifdef XCMUSIC_HAS_VORBISENC
        const bool have_vorbis = write_test_vorbis_file(f_vorbis, 44100, 2500, 610.0);
        if (!have_vorbis) {
            std::fprintf(stderr, "[test_lan_mesh] FAIL: failed to generate Ogg Vorbis test fixture\n");
            return 1;
        }
#else
        const bool have_vorbis = false;
#endif
        scanner.scan_directories_sync(db_b, {str_dir_shared, str_dir_private});

        struct CodecStreamCase {
            std::string      path;
            AudioCodecFormat expected_fmt;
            bool             expect_energy;
            bool             expect_keepalive_reuse;
            uint64_t         tid = 0;
            double           dur_hint = 0.0;
        };
        std::vector<CodecStreamCase> cases = {
            {f_wav_big, AudioCodecFormat::Wav,       true,  true},
            {f_aiff,    AudioCodecFormat::Aiff,      true,  true},
            {f_flac,    AudioCodecFormat::Flac,      true,  true},
            {f_mp3,     AudioCodecFormat::MpegAudio, false, false},
            {f_opus,    AudioCodecFormat::OggOpus,   true,  false}
        };
        if (have_vorbis) {
            cases.push_back({f_vorbis, AudioCodecFormat::OggVorbis, true, false});
        }

        const auto b_all = db_b.load_all_tracks();
        for (auto& c : cases) {
            for (const auto& t : b_all) {
                if (t.filepath == c.path) {
                    c.tid      = t.track_id;
                    c.dur_hint = t.duration_sec;
                    break;
                }
            }
            if (c.tid == 0) {
                std::fprintf(stderr, "[test_lan_mesh] FAIL: Node B did not scan codec fixture: %s\n", c.path.c_str());
                return 1;
            }
        }

        for (const auto& c : cases) {
            const std::string uri = DatabaseManager::make_remote_stream_uri(
                hello_b.peer_uuid, c.tid, fs_to_utf8(fs_from_utf8(c.path).filename()));
            TrackDecoder rem_dec;
            if (!rem_dec.open_uri(uri, &node_a, 44100, c.dur_hint) ||
                !rem_dec.is_remote() ||
                rem_dec.stream_info().format != c.expected_fmt) {
                std::fprintf(stderr, "[test_lan_mesh] FAIL: remote TrackDecoder open_uri failed for %s (%s)\n",
                             c.path.c_str(), rem_dec.last_error().c_str());
                return 1;
            }

            // Pre-stage and decode entire stream + compare against local disk decoder
            rem_dec.prestage_for_second(0.0, 5.0, 5000);

            TrackDecoder loc_dec;
            if (!loc_dec.open(c.path, 44100)) {
                std::fprintf(stderr, "[test_lan_mesh] FAIL: local reference decoder failed for %s\n", c.path.c_str());
                return 1;
            }

            float rbuf[1024];
            float lbuf[1024];
            size_t total_rem_frames = 0;
            double energy_sum       = 0.0;
            double max_abs_diff     = 0.0;
            const bool lossless_cmp = (c.expected_fmt == AudioCodecFormat::Wav ||
                                       c.expected_fmt == AudioCodecFormat::Aiff ||
                                       c.expected_fmt == AudioCodecFormat::Flac);

            for (int iter = 0; iter < 600; ++iter) {
                // Ensure chunk is cached before DSP-style read
                for (int w = 0; w < 50 && !rem_dec.is_remote_ready_for_dsp(); ++w) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(5));
                }
                const size_t got_r = rem_dec.read_stereo_frames(rbuf, 512);
                if (got_r == 0) break;
                total_rem_frames += got_r;
                for (size_t i = 0; i < got_r * 2; ++i) {
                    energy_sum += static_cast<double>(rbuf[i]) * static_cast<double>(rbuf[i]);
                }
                if (lossless_cmp) {
                    const size_t got_l = loc_dec.read_stereo_frames(lbuf, got_r);
                    if (got_l != got_r) {
                        std::fprintf(stderr, "[test_lan_mesh] FAIL: frame count mismatch vs local for %s\n", c.path.c_str());
                        return 1;
                    }
                    for (size_t i = 0; i < got_r * 2; ++i) {
                        max_abs_diff = std::max(max_abs_diff, std::fabs(static_cast<double>(rbuf[i] - lbuf[i])));
                    }
                }
            }

            if (total_rem_frames < 20000 || (c.expect_energy && energy_sum < 10.0) ||
                (lossless_cmp && max_abs_diff > 1e-4)) {
                std::fprintf(stderr, "[test_lan_mesh] FAIL: remote decode mismatch for %s (frames=%zu energy=%.2f diff=%.5f)\n",
                             c.path.c_str(), total_rem_frames, energy_sum, max_abs_diff);
                return 1;
            }

            // Mid-track seek verification over HTTP 206
            if (!rem_dec.seek_to_second(1.25)) {
                std::fprintf(stderr, "[test_lan_mesh] FAIL: remote mid-track seek failed for %s\n", c.path.c_str());
                return 1;
            }
            const size_t post_seek = rem_dec.read_stereo_frames(rbuf, 512);
            if (post_seek == 0) {
                std::fprintf(stderr, "[test_lan_mesh] FAIL: post-seek read returned 0 for %s\n", c.path.c_str());
                return 1;
            }

            const RemoteCacheStats st = rem_dec.remote_cache()->stats();
            if (c.expect_keepalive_reuse && st.keepalive_reuses == 0) {
                std::fprintf(stderr, "[test_lan_mesh] FAIL: expected TLS 1.3 Keep-Alive reuse on multi-chunk %s\n",
                             c.path.c_str());
                return 1;
            }
            rem_dec.close();
        }
        std::printf("  [OK] Milestone N1.3 Multi-Codec TLS 1.3 Keep-Alive HTTP 206 Streaming (%zu codecs verified)\n",
                    cases.size());

        // 7C. Re-sync full catalog (including MIR v5 on shared_track & bob_exclusive) for Hybrid
        //     Gapless / Crossfade, Hybrid AutoDJ T1-T10 Mixing, and Multi-Source Failover Tests!
        std::string sync_err;
        if (!node_a.sync_peer_catalog_now(hello_b.peer_uuid, &sync_err)) {
            std::fprintf(stderr, "[test_lan_mesh] FAIL: N1.3 catalog re-sync failed: %s\n", sync_err.c_str());
            return 1;
        }
        node_a.shutdown();
        db_a.update_network_peer_seen(hello_b.peer_uuid, "Bob-Win7Box", "127.0.0.1",
                                      node_b.bound_https_port(), 1, static_cast<int>(db_b.count_shared_local_tracks()));

        {
            AudioEngine engine_a;
            if (!engine_a.init_dsp_buffers(44100.0f)) {
                std::fprintf(stderr, "[test_lan_mesh] FAIL: AudioEngine init failed\n");
                return 1;
            }

            UiState ui_a;
            ui_a.init_defaults(&engine_a, &db_a);
            if (!ui_a.lan_service.set_enabled(true, &start_err)) {
                std::fprintf(stderr, "[test_lan_mesh] FAIL: ui_a lan enable failed: %s\n", start_err.c_str());
                return 1;
            }
            ui_a.lan_service.trigger_immediate_heartbeat();
            bool ui_online = false;
            for (int i = 0; i < 30; ++i) {
                auto st = ui_a.lan_service.list_paired_peers_status();
                if (!st.empty() && st[0].online) {
                    ui_online = true;
                    break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
            }
            if (!ui_online) {
                std::fprintf(stderr, "[test_lan_mesh] FAIL: ui_a did not reconnect for N1.3 tests\n");
                return 1;
            }
            ui_a.reload_from_database();

            int idx_local = -1, idx_both = -1, idx_bob_mir = -1;
            for (int i = 0; i < static_cast<int>(ui_a.all_tracks.size()); ++i) {
                const UiTrack& t = ui_a.all_tracks[i];
                if (!t.in_library) continue;
                if (t.title == "Local Dawn" && t.source_kind == TrackSourceKind::LocalOnly) idx_local = i;
                if (t.title == "Horizon Pulse" && t.source_kind == TrackSourceKind::Both) idx_both = i;
                if (t.title == "Remote Skyline" && t.source_kind == TrackSourceKind::PeersOnly) idx_bob_mir = i;
            }
            if (idx_local < 0 || idx_both < 0 || idx_bob_mir < 0) {
                std::fprintf(stderr, "[test_lan_mesh] FAIL: missing Local/Both/Remote-MIR tracks in N1.3 UI\n");
                return 1;
            }

            const std::string local_path_a = ui_a.all_tracks[idx_local].filepath;
            const std::string remote_uri_b = ui_a.all_tracks[idx_bob_mir].filepath;

            // --- 7C-1: Standard Queue Sample-Accurate Gapless (Local -> Remote LAN) ---
            {
                const std::string short_loc = fs_to_utf8(base_dir / "n13_short_local.wav");
                write_test_wav_file(short_loc, 44100, 1000, 124.0f, true);
                engine_a.set_autodj_enabled(false);
                engine_a.set_gapless_enabled(true);
                engine_a.set_standard_crossfade_sec(0.0f);
                if (!engine_a.load_track(short_loc, 124.0f, 7, 1.0, true) ||
                    !engine_a.preload_next_queue_track(remote_uri_b, 0.0f, 8.5)) {
                    std::fprintf(stderr, "[test_lan_mesh] FAIL: Gapless Local->LAN preload failed\n");
                    return 1;
                }
                bool gap_promoted = false;
                for (int blk = 0; blk < 110; ++blk) {
                    size_t got = 0;
                    for (int w = 0; w < 50 && got == 0; ++w) {
                        got = engine_a.render_dsp_block(512);
                        if (got == 0 && engine_a.is_remote_buffering()) {
                            std::this_thread::sleep_for(std::chrono::milliseconds(5));
                        } else {
                            break;
                        }
                    }
                    if (got != 512) {
                        std::fprintf(stderr, "[test_lan_mesh] FAIL: Gapless Local->LAN returned partial/0 block %zu at %d\n",
                                     got, blk);
                        return 1;
                    }
                    if (engine_a.consume_queue_next_promoted()) gap_promoted = true;
                }
                if (!gap_promoted || engine_a.consume_track_finished() || !engine_a.is_playing() ||
                    !engine_a.remote_stream_telemetry().deck_a_remote) {
                    std::fprintf(stderr, "[test_lan_mesh] FAIL: Gapless Local->LAN did not promote seamlessly to remote Deck A\n");
                    return 1;
                }
            }

            // --- 7C-2: Standard Queue Equal-Power Crossfade (Remote LAN -> Local) ---
            {
                const std::string short_loc2 = fs_to_utf8(base_dir / "n13_short_local2.wav");
                write_test_wav_file(short_loc2, 44100, 1500, 126.0f, false);
                engine_a.set_autodj_enabled(false);
                engine_a.set_gapless_enabled(true);
                engine_a.set_standard_crossfade_sec(0.40f);
                if (!engine_a.load_track(remote_uri_b, 126.0f, 7, 8.5, true) ||
                    !engine_a.preload_next_queue_track(short_loc2, 0.0f, 1.5)) {
                    std::fprintf(stderr, "[test_lan_mesh] FAIL: Crossfade LAN->Local preload failed\n");
                    return 1;
                }
                engine_a.seek(7.6);
                bool saw_xf   = false;
                bool promoted = false;
                for (int blk = 0; blk < 140 && !promoted; ++blk) {
                    size_t got = engine_a.render_dsp_block(512);
                    if (got == 0 && engine_a.is_remote_buffering()) {
                        std::this_thread::sleep_for(std::chrono::milliseconds(5));
                        continue;
                    }
                    if (engine_a.is_standard_crossfade_active()) saw_xf = true;
                    if (engine_a.consume_queue_next_promoted()) promoted = true;
                }
                if (!saw_xf || !promoted || engine_a.remote_stream_telemetry().deck_a_remote) {
                    std::fprintf(stderr, "[test_lan_mesh] FAIL: Equal-power Crossfade LAN->Local failed (xf=%d prom=%d)\n",
                                 saw_xf ? 1 : 0, promoted ? 1 : 0);
                    return 1;
                }
            }
            std::printf("  [OK] Milestone N1.3 Standard Queue Continuity (Sample-Accurate Gapless Local->LAN & Crossfade LAN->Local)\n");

            // --- 7D: End-to-End Hybrid Local<->LAN AutoDJ T1-T10 Mixing & UiAsyncWorker in_cue Pre-Staging ---
            {
                // First verify UiAsyncWorker end-to-end planning + remote Deck B in_cue pre-staging
                ui_a.set_autodj_source(1); // Entire Library (Local Dawn, Horizon Pulse, Remote Skyline)
                ui_a.queue_clear();
                ui_a.queue_enqueue_tracks({idx_local, idx_bob_mir});
                ui_a.active_queue_pos = 0;
                ui_a.load_active_queue_track(true);
                ui_a.wait_for_async_tasks();

                if (!ui_a.set_autodj_enabled(true)) {
                    std::fprintf(stderr, "[test_lan_mesh] FAIL: set_autodj_enabled(true) failed on hybrid LAN pool\n");
                    return 1;
                }
                ui_a.request_autodj_next_plan_async(false, false);
                ui_a.wait_for_async_tasks();
                if (ui_a.autodj_deck_b_track < 0 || ui_a.autodj_loaded_deck_b_id == 0) {
                    std::fprintf(stderr, "[test_lan_mesh] FAIL: UiAsyncWorker did not pre-stage hybrid AutoDJ Deck B\n");
                    return 1;
                }

                // Now verify ALL TEN Classical DSP Transition Templates T1-T10 across live Hybrid
                // Local Deck A <-> Remote LAN Deck B (including T2 BeatLooper capture & T7/T8/T9/T10 FX!)
                MirTrackAnalysis mir_a{}, mir_b{};
                if (!db_a.load_mir_analysis(ui_a.all_tracks[idx_local].track_id, mir_a) ||
                    !db_a.load_mir_analysis(ui_a.all_tracks[idx_bob_mir].track_id, mir_b)) {
                    std::fprintf(stderr, "[test_lan_mesh] FAIL: failed to load MIR v5 for hybrid T1-T10 test\n");
                    return 1;
                }

                const TransitionTemplateId all_templates[10] = {
                    TRANS_T1_PHRASE_BLEND_BASS_SWAP,
                    TRANS_T2_INTRO_BEAT_LOOP_ROLL,
                    TRANS_T3_HARMONIC_PITCH_BRIDGE,
                    TRANS_T4_DUB_ECHO_FREEZE_OUT,
                    TRANS_T5_MS_CENTER_CARVE,
                    TRANS_T6_WASHOUT_REVERB_DROP,
                    TRANS_T7_VINYL_BRAKE_CUT,
                    TRANS_T8_BACKSPIN_CUT,
                    TRANS_T9_MICRO_LOOP_RISER,
                    TRANS_T10_TRANSIENT_CHOP
                };

                for (int ti = 0; ti < 10; ++ti) {
                    const TransitionTemplateId tpl = all_templates[ti];
                    // Alternate direction: even templates Local A -> Remote LAN B; odd templates Remote LAN A -> Local B
                    const bool remote_on_b = ((ti % 2) == 0);
                    const std::string& path_a = remote_on_b ? local_path_a : remote_uri_b;
                    const std::string& path_b = remote_on_b ? remote_uri_b : local_path_a;
                    const MirTrackAnalysis& ma = remote_on_b ? mir_a : mir_b;
                    const MirTrackAnalysis& mb = remote_on_b ? mir_b : mir_a;

                    engine_a.set_autodj_enabled(true);
                    if (!engine_a.load_track(path_a, ma.nominal_bpm, ma.camelot_key, 8.5, true)) {
                        std::fprintf(stderr, "[test_lan_mesh] FAIL: Hybrid T%d load Deck A failed\n", ti + 1);
                        return 1;
                    }
                    engine_a.set_deck_a_beat_grid(ma.nominal_bpm, ma.beat_timestamps, ma.is_downbeat);

                    const double in_cue_sec = 1.0;
                    const double stage_win  = (tpl == TRANS_T2_INTRO_BEAT_LOOP_ROLL) ? 8.0 : 5.0;
                    if (!engine_a.load_deck_b(path_b, mb.nominal_bpm, mb.camelot_key, 8.5, in_cue_sec, stage_win)) {
                        std::fprintf(stderr, "[test_lan_mesh] FAIL: Hybrid T%d load/pre-stage Deck B failed\n", ti + 1);
                        return 1;
                    }
                    engine_a.set_deck_b_beat_grid(mb.nominal_bpm, mb.beat_timestamps, mb.is_downbeat);

                    if (remote_on_b && !engine_a.remote_stream_telemetry().deck_b_ready) {
                        std::fprintf(stderr, "[test_lan_mesh] FAIL: Hybrid T%d remote Deck B was not pre-staged in RAM\n", ti + 1);
                        return 1;
                    }

                    TransitionCommand cmd{};
                    cmd.outgoing_track_id         = ma.track_id;
                    cmd.incoming_track_id         = mb.track_id;
                    cmd.template_id               = tpl;
                    cmd.overlap_bars              = (tpl == TRANS_T7_VINYL_BRAKE_CUT || tpl == TRANS_T8_BACKSPIN_CUT) ? 1 : 2;
                    cmd.semitone_shift            = (tpl == TRANS_T3_HARMONIC_PITCH_BRIDGE) ? 1 : 0;
                    cmd.out_cue.timestamp_sec     = 2.2;
                    cmd.in_cue.timestamp_sec      = in_cue_sec;
                    cmd.in_cue.phrase_length_bars = 2;

                    engine_a.schedule_autodj_transition(cmd, false);

                    // Render a brief 0.6s history lead-in (for T8 Backspin) then engage via Out-Cue Skip
                    engine_a.seek(1.5);
                    for (int pre = 0; pre < 55; ++pre) {
                        size_t g = engine_a.render_dsp_block(512);
                        if (g == 0 && engine_a.is_remote_buffering()) {
                            std::this_thread::sleep_for(std::chrono::milliseconds(5));
                            --pre;
                        }
                    }
                    if (!engine_a.skip_to_autodj_out_cue()) {
                        std::fprintf(stderr, "[test_lan_mesh] FAIL: Hybrid T%d skip_to_autodj_out_cue failed\n", ti + 1);
                        return 1;
                    }

                    bool promoted  = false;
                    size_t blocks  = 0;
                    for (int step = 0; step < 900 && !promoted; ++step) {
                        size_t got = engine_a.render_dsp_block(512);
                        if (got == 0 && engine_a.is_remote_buffering()) {
                            std::this_thread::sleep_for(std::chrono::milliseconds(5));
                            continue;
                        }
                        if (got > 0) ++blocks;
                        if (engine_a.consume_autodj_transition_completed()) {
                            promoted = true;
                        }
                    }
                    if (!promoted || blocks < 10) {
                        std::fprintf(stderr, "[test_lan_mesh] FAIL: Hybrid T%d transition did not complete/promote (blocks=%zu)\n",
                                     ti + 1, blocks);
                        return 1;
                    }

                    // Render 8 post-promotion blocks and verify finite non-silent audio
                    for (int post = 0; post < 8; ++post) {
                        engine_a.render_dsp_block(512);
                    }
                    float b64[64] = {0}, p64[64] = {0}, sc[256] = {0};
                    VisAudioTelemetry vtel{};
                    engine_a.update_visualizer(b64, p64, sc, 0.5f, 0.016, nullptr, nullptr, &vtel);
                    if (!std::isfinite(vtel.rms_left) || !std::isfinite(vtel.rms_right) ||
                        (vtel.rms_left < 0.01f && vtel.rms_right < 0.01f)) {
                        std::fprintf(stderr, "[test_lan_mesh] FAIL: Hybrid T%d produced silent/NaN audio post-promotion\n", ti + 1);
                        return 1;
                    }
                }
                ui_a.set_autodj_enabled(false);
                std::printf("  [OK] Milestone N1.3 Hybrid Local<->LAN AutoDJ Mixing (All 10 Templates T1-T10 Promoted Cleanly)\n");
            }

            // --- 7E: Automatic Multi-Source Failover (Initial Load, Mid-Stream Drop, AutoDJ Deck B) ---
            {
                // 1. Mid-stream sequential failover: create a 14 s (~2.47 MB, 10 chunks > 4-chunk lookahead)
                //    "Both" track on both Node A and Node B, stream from Node B, drop Node B mid-song,
                //    continue rendering DSP blocks past the 1 MB prefetched lookahead -> triggers
                //    consume_deck_a_stream_failed -> seamlessly fails over to Local Disk at exact timestamp!
                const std::string wav_b_long = fs_to_utf8(dir_b_shared / "n13_failover_long.wav");
                const std::string wav_a_long = fs_to_utf8(base_dir / "alice_local" / "n13_failover_long.wav");
                if (!write_test_wav_file(wav_b_long, 44100, 14000, 124.0f, true)) {
                    std::fprintf(stderr, "[test_lan_mesh] FAIL: failed to write 14s failover WAV\n");
                    return 1;
                }
                std::filesystem::copy_file(fs_from_utf8(wav_b_long), fs_from_utf8(wav_a_long),
                                           std::filesystem::copy_options::overwrite_existing);
                scanner.scan_directories_sync(db_b, {str_dir_shared, str_dir_private});
                scanner.scan_directories_sync(db_a, {fs_to_utf8(base_dir / "alice_local")});
                if (!ui_a.lan_service.sync_peer_catalog_now(hello_b.peer_uuid, &sync_err)) {
                    std::fprintf(stderr, "[test_lan_mesh] FAIL: failover track catalog sync failed\n");
                    return 1;
                }
                ui_a.reload_from_database();

                int idx_failover_both = -1;
                for (int i = 0; i < static_cast<int>(ui_a.all_tracks.size()); ++i) {
                    if (ui_a.all_tracks[i].in_library &&
                        ui_a.all_tracks[i].local_filepath == wav_a_long &&
                        ui_a.all_tracks[i].source_kind == TrackSourceKind::Both) {
                        idx_failover_both = i;
                        break;
                    }
                }
                if (idx_failover_both < 0) {
                    std::fprintf(stderr, "[test_lan_mesh] FAIL: 14s failover track did not deduplicate as Both\n");
                    return 1;
                }

                // Capture the remote URI before Node B drops (reload_from_database() may prune remote_sources when offline)
                const std::string dead_peer_uri = ui_a.all_tracks[idx_failover_both].remote_sources.front().stream_uri;
                const uint64_t    failover_tid  = ui_a.all_tracks[idx_failover_both].track_id;

                ui_a.play_track_from_source(idx_failover_both, hello_b.peer_uuid);
                if (!engine_a.remote_stream_telemetry().deck_a_remote ||
                    ui_a.playback_status != PlaybackStatus::Playing) {
                    std::fprintf(stderr, "[test_lan_mesh] FAIL: Play From Source (Peer) did not start remote Deck A\n");
                    return 1;
                }

                // Render ~0.5 s from remote Node B, then abruptly shut down Node B mid-song!
                for (int b = 0; b < 45; ++b) {
                    engine_a.render_dsp_block(512);
                }
                node_b.set_enabled(false);

                // Continue sequential playback past the already-prefetched 1 MB lookahead (~5.9 s)
                // until RemoteTrackCache hits connection refused on chunk 5 -> ui_a.tick() fails over!
                ui_a.show_playback_error_modal = false;
                bool failed_over_mid_stream = false;
                for (int step = 0; step < 1200; ++step) {
                    size_t got = engine_a.render_dsp_block(512);
                    ui_a.tick(0.01);
                    const UiTrack* cur_after = ui_a.current_track();
                    if (!engine_a.remote_stream_telemetry().deck_a_remote &&
                        ui_a.playback_status == PlaybackStatus::Playing &&
                        cur_after && cur_after->filepath == wav_a_long) {
                        failed_over_mid_stream = true;
                        break;
                    }
                    if (got == 0) {
                        std::this_thread::sleep_for(std::chrono::milliseconds(5));
                    }
                }
                if (!failed_over_mid_stream ||
                    engine_a.playback_pos_sec() < 0.45 ||
                    ui_a.show_playback_error_modal) {
                    std::fprintf(stderr, "[test_lan_mesh] FAIL: mid-stream Deck A failover to Local Disk failed (pos=%.2f, rem=%d)\n",
                                 engine_a.playback_pos_sec(),
                                 engine_a.remote_stream_telemetry().deck_a_remote ? 1 : 0);
                    return 1;
                }

                // Re-lookup indices after reload_from_database() may have refreshed all_tracks
                idx_failover_both = ui_a.find_track_index_by_id_or_path(failover_tid, wav_a_long);
                idx_local         = ui_a.find_track_index_by_id_or_path(0, local_path_a);
                idx_both          = -1;
                for (int i = 0; i < static_cast<int>(ui_a.all_tracks.size()); ++i) {
                    if (ui_a.all_tracks[i].in_library && ui_a.all_tracks[i].title == "Horizon Pulse") {
                        idx_both = i;
                        break;
                    }
                }
                if (idx_failover_both < 0 || idx_local < 0 || idx_both < 0) {
                    std::fprintf(stderr, "[test_lan_mesh] FAIL: could not re-locate local tracks after peer offline\n");
                    return 1;
                }

                // 2. Initial-load failover: Force track filepath to dead peer URI, load -> seamlessly falls back to Local Disk!
                ui_a.all_tracks[idx_failover_both].filepath                = dead_peer_uri;
                ui_a.all_tracks[idx_failover_both].active_source_peer_uuid = hello_b.peer_uuid;
                ui_a.show_playback_error_modal = false;
                ui_a.queue_play_tracks({idx_failover_both});
                if (ui_a.playback_status != PlaybackStatus::Playing ||
                    ui_a.show_playback_error_modal ||
                    ui_a.all_tracks[idx_failover_both].filepath != wav_a_long) {
                    std::fprintf(stderr, "[test_lan_mesh] FAIL: initial-load failover from offline Peer to Local Disk failed\n");
                    return 1;
                }

                // 3. UiAsyncWorker Standard Next Failover: offline peer primary -> Local Disk fallback
                ui_a.async_worker.enqueue_preload_next(&engine_a, 0, dead_peer_uri, 0.0f, 14.0, {wav_a_long});
                ui_a.async_worker.wait_idle();
                auto pre_res = ui_a.async_worker.take_preload_next_result();
                if (!pre_res.has_value() || !pre_res->ok || !pre_res->failed_over ||
                    pre_res->filepath != wav_a_long) {
                    std::fprintf(stderr, "[test_lan_mesh] FAIL: UiAsyncWorker next-track preload failover failed\n");
                    return 1;
                }

                // 4. UiAsyncWorker AutoDJ Deck B Failover: offline peer primary -> Local Disk fallback
                {
                    AsyncAutoDjPlanRequest adj_req{};
                    adj_req.planner_snapshot      = ui_a.autodj_planner.clone_for_async_planning();
                    adj_req.deck_a_tid            = ui_a.all_tracks[idx_local].track_id;
                    adj_req.commit_step           = false;
                    adj_req.deterministic_preview = true;
                    adj_req.preload_deck_b        = true;
                    adj_req.engine                = &engine_a;
                    // Force a known planner node's primary path to dead peer URI with live local fallback!
                    for (const auto& t : ui_a.all_tracks) {
                        if (t.in_library && t.track_id != 0 && !t.local_filepath.empty()) {
                            adj_req.track_rg_db_map[t.track_id]     = 0.0f;
                            adj_req.track_fallback_uris[t.track_id] = {t.local_filepath};
                        }
                    }
                    // Verify direct load_deck_b failover path via UiAsyncWorker with custom node snapshot
                    std::vector<PlannerTrackNode> fb_nodes;
                    if (const auto* n_a = ui_a.autodj_planner.find_node(ui_a.all_tracks[idx_local].track_id)) {
                        fb_nodes.push_back(*n_a);
                    }
                    if (const auto* n_b = ui_a.autodj_planner.find_node(ui_a.all_tracks[idx_both].track_id)) {
                        PlannerTrackNode dead_b = *n_b;
                        dead_b.filepath         = dead_peer_uri; // Primary points to dead peer!
                        fb_nodes.push_back(std::move(dead_b));
                        adj_req.track_fallback_uris[n_b->track_id] = {ui_a.all_tracks[idx_both].local_filepath};
                    }
                    if (fb_nodes.size() == 2) {
                        AutoDjPlanner fb_planner;
                        fb_planner.set_track_pool(std::move(fb_nodes));
                        adj_req.planner_snapshot = fb_planner.clone_for_async_planning();
                        ui_a.async_worker.enqueue_autodj_plan(std::move(adj_req));
                        ui_a.async_worker.wait_idle();
                        auto adj_res = ui_a.async_worker.take_autodj_plan_result();
                        if (!adj_res.has_value() || !adj_res->deck_b_loaded || !adj_res->deck_b_failed_over ||
                            adj_res->loaded_deck_b_uri != ui_a.all_tracks[idx_both].local_filepath) {
                            std::fprintf(stderr, "[test_lan_mesh] FAIL: UiAsyncWorker AutoDJ Deck B failover failed\n");
                            return 1;
                        }
                    }
                }
                std::printf("  [OK] Milestone N1.3 Automatic Multi-Source Failover (Initial Load, Mid-Stream Deck A, Async Next & AutoDJ Deck B)\n");
            }

            ui_a.stop_background_workers();
            engine_a.shutdown();
        }

        // Restore node_b & node_a cleanly before Section 8 reconnect/unpair checks
        if (!node_b.set_enabled(true, &start_err)) {
            std::fprintf(stderr, "[test_lan_mesh] FAIL: Node B restart after N1.3 failed\n");
            return 1;
        }
        db_a.update_network_peer_seen(hello_b.peer_uuid, "Bob-Win7Box", "127.0.0.1",
                                      node_b.bound_https_port(), 1, static_cast<int>(db_b.count_shared_local_tracks()));
        if (!node_a.init(&db_a, 0, kTestDiscPort, false)) {
            std::fprintf(stderr, "[test_lan_mesh] FAIL: Node A re-init after N1.3 failed\n");
            return 1;
        }
    }

    // -------------------------------------------------------------------------
    // 7F. Phase 19: AutoDJ Strict audio_hash Dynamic Peer MIR Fallback
    //     (Online + Offline Cached Fallback, Zero Local Blob Duplication,
    //      Strict audio_hash vs recording_key Rejection, Muted Exclusion,
    //      Local Authoritative Tag Precedence, v4->v5 Upgrade & ?mir=peer/local)
    // -------------------------------------------------------------------------
    {
        // Create two tracks on Node B (both MIR v5 analyzed):
        //  - fb_exact_b.wav: exact audio payload copied to Node A (identical audio_hash)
        //  - fb_diff_b.wav : different audio payload (different BPM/waveform) with IDENTICAL tags
        //                    (same recording_key) to fb_diff_a.wav on Node A — MUST NOT borrow MIR!
        const std::string fb_exact_b = fs_to_utf8(dir_b_shared / "p19_fb_exact.wav");
        const std::string fb_exact_a = fs_to_utf8(base_dir / "alice_local" / "p19_fb_exact.wav");
        const std::string fb_diff_b  = fs_to_utf8(dir_b_shared / "p19_fb_diff.wav");
        const std::string fb_diff_a  = fs_to_utf8(base_dir / "alice_local" / "p19_fb_diff.wav");

        if (!write_test_wav_file(fb_exact_b, 44100, 8500, 126.0f, true) ||
            !write_test_wav_file(fb_diff_b,  44100, 8500, 124.0f, true) ||
            !write_test_wav_file(fb_diff_a,  44100, 8500, 134.0f, false)) {
            std::fprintf(stderr, "[test_lan_mesh] FAIL: Phase 19 failed to create peer MIR fallback fixtures\n");
            return 1;
        }
        std::filesystem::copy_file(fs_from_utf8(fb_exact_b), fs_from_utf8(fb_exact_a),
                                   std::filesystem::copy_options::overwrite_existing);

        auto tag_fb = [](const std::string& path, const char* title, const char* artist, const char* album, int track_no) {
            TrackTagUpdate upd{};
            upd.field_mask = OVR_TITLE | OVR_ARTIST | OVR_ALBUM | OVR_TRACK_NUM;
            upd.title      = title;
            upd.artist     = artist;
            upd.album      = album;
            upd.track_num  = track_no;
            std::string err;
            return LibraryScanner::write_tags_to_file(path, upd, &err);
        };
        if (!tag_fb(fb_exact_b, "Exact Payload Track", "Fallback Artist", "Fallback Album", 1) ||
            !tag_fb(fb_exact_a, "Exact Payload Track", "Fallback Artist", "Fallback Album", 1) ||
            !tag_fb(fb_diff_b,  "Different Payload Track", "Fallback Artist", "Fallback Album", 2) ||
            !tag_fb(fb_diff_a,  "Different Payload Track", "Fallback Artist", "Fallback Album", 2)) {
            std::fprintf(stderr, "[test_lan_mesh] FAIL: Phase 19 failed to write fallback fixture tags\n");
            return 1;
        }

        // Scan on both nodes; analyze MIR v5 ONLY on Node B (Node A deliberately stays unanalyzed!)
        scanner.scan_directories_sync(db_b, {str_dir_shared, str_dir_private});
        scanner.scan_directories_sync(db_a, {fs_to_utf8(base_dir / "alice_local")});

        uint64_t tid_b_exact = 0, tid_b_diff = 0, tid_a_exact = 0, tid_a_diff = 0, tid_a_local_mir = 0;
        for (const auto& t : db_b.load_all_tracks()) {
            if (t.filepath == fb_exact_b) tid_b_exact = t.track_id;
            if (t.filepath == fb_diff_b)  tid_b_diff  = t.track_id;
        }
        for (const auto& t : db_a.load_all_tracks()) {
            if (t.filepath == fb_exact_a) tid_a_exact = t.track_id;
            if (t.filepath == fb_diff_a)  tid_a_diff  = t.track_id;
            if (t.title == "Local Dawn")  tid_a_local_mir = t.track_id;
        }
        if (tid_b_exact == 0 || tid_b_diff == 0 || tid_a_exact == 0 || tid_a_diff == 0 || tid_a_local_mir == 0) {
            std::fprintf(stderr, "[test_lan_mesh] FAIL: Phase 19 missing scanned fixture IDs\n");
            return 1;
        }

        MirIndexer mir_b_fb;
        mir_b_fb.start_async_indexing_subset(db_b, {tid_b_exact, tid_b_diff}, true);
        while (mir_b_fb.is_indexing()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(15));
        }

        std::string sync_err;
        if (!node_a.sync_peer_catalog_now(hello_b.peer_uuid, &sync_err)) {
            std::fprintf(stderr, "[test_lan_mesh] FAIL: Phase 19 peer catalog sync failed: %s\n", sync_err.c_str());
            return 1;
        }
        node_a.shutdown();

        {
            UiState ui_fb;
            ui_fb.init_defaults(nullptr, &db_a);
            if (!ui_fb.lan_service.set_enabled(true, &start_err)) {
                std::fprintf(stderr, "[test_lan_mesh] FAIL: Phase 19 ui_fb LAN enable failed\n");
                return 1;
            }
            ui_fb.lan_service.trigger_immediate_heartbeat();
            for (int i = 0; i < 30; ++i) {
                auto st = ui_fb.lan_service.list_paired_peers_status();
                if (!st.empty() && st[0].online) break;
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
            }
            ui_fb.reload_from_database();

            auto find_idx = [&](uint64_t tid) -> int {
                for (int i = 0; i < static_cast<int>(ui_fb.all_tracks.size()); ++i) {
                    if (ui_fb.all_tracks[i].in_library && ui_fb.all_tracks[i].track_id == tid) return i;
                }
                return -1;
            };
            const int i_exact = find_idx(tid_a_exact);
            const int i_diff  = find_idx(tid_a_diff);
            const int i_loc   = find_idx(tid_a_local_mir);
            if (i_exact < 0 || i_diff < 0 || i_loc < 0) {
                std::fprintf(stderr, "[test_lan_mesh] FAIL: Phase 19 could not locate local tracks in UiState\n");
                return 1;
            }

            // (a) Strict audio_hash match borrows v5 peer MIR; recording_key-only match does NOT!
            const UiTrack& te = ui_fb.all_tracks[i_exact];
            const UiTrack& td = ui_fb.all_tracks[i_diff];
            const UiTrack& tl = ui_fb.all_tracks[i_loc];
            if (te.mir_status != 1 || te.mir_version < kCurrentMirVersion ||
                te.mir_origin != TrackMirOrigin::Peer || te.mir_fallback_synthetic_id == 0 ||
                te.num_beats == 0 ||
                td.mir_status != 0 || td.mir_origin != TrackMirOrigin::None || td.mir_fallback_synthetic_id != 0 ||
                tl.mir_origin != TrackMirOrigin::Local || tl.mir_fallback_synthetic_id != 0) {
                std::fprintf(stderr, "[test_lan_mesh] FAIL: Phase 19 strict audio_hash fallback mismatch (exact st=%d orig=%d syn=%llu | diff st=%d orig=%d)\n",
                             te.mir_status, static_cast<int>(te.mir_origin),
                             static_cast<unsigned long long>(te.mir_fallback_synthetic_id),
                             td.mir_status, static_cast<int>(td.mir_origin));
                return 1;
            }

            // (b) Zero DB blob duplication: local autodj_analysis must remain unanalyzed for tid_a_exact
            MirTrackAnalysis raw_local_mir{};
            if (db_a.load_mir_analysis(tid_a_exact, raw_local_mir) && raw_local_mir.status == 1) {
                std::fprintf(stderr, "[test_lan_mesh] FAIL: Phase 19 unexpectedly duplicated peer MIR into local autodj_analysis\n");
                return 1;
            }

            // (c) ?mir=peer / ?mir=local / ?mir=true / ?mir=false query semantics
            if (!UiState::matches_search_query(te, "?mir=true") ||
                !UiState::matches_search_query(te, "?mir=peer") ||
                UiState::matches_search_query(te, "?mir=local") ||
                !UiState::matches_search_query(tl, "?mir=local") ||
                UiState::matches_search_query(tl, "?mir=peer") ||
                !UiState::matches_search_query(td, "?mir=false")) {
                std::fprintf(stderr, "[test_lan_mesh] FAIL: Phase 19 ?mir=peer/local/true/false checks failed on live tracks\n");
                return 1;
            }

            // (d) AutoDJ Mix Pool readiness (Current Queue = {exact_a, local_dawn}):
            //     immediately ready, peer_mir_fallback_count == 1, stale_or_pending_ids empty,
            //     planner node uses local filepath & plans transition cleanly!
            ui_fb.set_autodj_source(0); // Current Queue
            ui_fb.queue_clear();
            ui_fb.queue_enqueue_tracks({i_exact, i_loc});
            ui_fb.rebuild_autodj_planner_pool();
            const PlannerTrackNode* pnode_exact = ui_fb.autodj_planner.find_node(tid_a_exact);
            if (!ui_fb.autodj_pool_status.ready ||
                ui_fb.autodj_pool_status.ready_graph_nodes != 2 ||
                ui_fb.autodj_pool_status.peer_mir_fallback_count != 1 ||
                !ui_fb.autodj_pool_status.stale_or_pending_ids.empty() ||
                !pnode_exact || pnode_exact->filepath != fb_exact_a || pnode_exact->cues.empty()) {
                std::fprintf(stderr, "[test_lan_mesh] FAIL: Phase 19 AutoDJ pool/planner did not accept peer MIR fallback cleanly\n");
                return 1;
            }
            const TransitionPlanResult fb_plan = ui_fb.autodj_planner.plan_next_transition(tid_a_exact, false, true);
            if (!fb_plan.valid || fb_plan.command.incoming_track_id != tid_a_local_mir) {
                std::fprintf(stderr, "[test_lan_mesh] FAIL: Phase 19 AutoDJ planner failed to plan transition from peer-MIR-fallback track\n");
                return 1;
            }

            // (e) Offline cached peer fallback: stop Node B -> reload -> exact_a becomes LocalOnly
            //     yet STILL keeps Peer MIR Fallback from synced SQLite remote_autodj_*!
            node_b.set_enabled(false);
            ui_fb.lan_service.trigger_immediate_heartbeat();
            for (int i = 0; i < 30; ++i) {
                auto st = ui_fb.lan_service.list_paired_peers_status();
                if (!st.empty() && !st[0].online) break;
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
            }
            ui_fb.reload_from_database();
            const int i_exact_off = find_idx(tid_a_exact);
            if (i_exact_off < 0 ||
                ui_fb.all_tracks[i_exact_off].source_kind != TrackSourceKind::LocalOnly ||
                ui_fb.all_tracks[i_exact_off].mir_origin != TrackMirOrigin::Peer ||
                !ui_fb.autodj_pool_status.ready ||
                ui_fb.autodj_pool_status.ready_graph_nodes != 2) {
                std::fprintf(stderr, "[test_lan_mesh] FAIL: Phase 19 offline cached peer MIR fallback failed\n");
                return 1;
            }

            // (f) Local authoritative tag/DB override precedence over borrowed peer MIR
            DbTrackMetadataOverride ovr{};
            ovr.track_id      = tid_a_exact;
            ovr.override_mask = OVR_TAG_BPM | OVR_CAMELOT_KEY;
            ovr.tag_bpm       = 131.5f;
            ovr.camelot_key   = 4;
            db_a.save_track_metadata_override(ovr);
            ui_fb.reload_from_database();
            const int i_exact_ovr = find_idx(tid_a_exact);
            const PlannerTrackNode* pnode_ovr = ui_fb.autodj_planner.find_node(tid_a_exact);
            if (i_exact_ovr < 0 ||
                std::fabs(ui_fb.all_tracks[i_exact_ovr].bpm - 131.5f) > 0.05f ||
                ui_fb.all_tracks[i_exact_ovr].camelot_key != 4 ||
                !pnode_ovr || std::fabs(pnode_ovr->nominal_bpm - 131.5f) > 0.05f ||
                pnode_ovr->global_camelot_key != 4) {
                std::fprintf(stderr, "[test_lan_mesh] FAIL: Phase 19 local tag/DB overrides did not take precedence over borrowed peer MIR\n");
                return 1;
            }
            db_a.clear_track_metadata_override(tid_a_exact);

            // (g) Muted peer strictly suppresses Peer MIR Fallback; unmuting restores it
            db_a.set_network_peer_muted(hello_b.peer_uuid, true);
            ui_fb.reload_from_database();
            const int i_exact_muted = find_idx(tid_a_exact);
            if (i_exact_muted < 0 ||
                ui_fb.all_tracks[i_exact_muted].mir_status != 0 ||
                ui_fb.all_tracks[i_exact_muted].mir_origin != TrackMirOrigin::None ||
                ui_fb.autodj_pool_status.ready) {
                std::fprintf(stderr, "[test_lan_mesh] FAIL: Phase 19 muted peer leaked MIR fallback\n");
                return 1;
            }
            db_a.set_network_peer_muted(hello_b.peer_uuid, false);
            ui_fb.reload_from_database();
            const int i_exact_unmuted = find_idx(tid_a_exact);
            if (i_exact_unmuted < 0 ||
                ui_fb.all_tracks[i_exact_unmuted].mir_origin != TrackMirOrigin::Peer ||
                !ui_fb.autodj_pool_status.ready) {
                std::fprintf(stderr, "[test_lan_mesh] FAIL: Phase 19 unmuting peer did not restore MIR fallback\n");
                return 1;
            }

            // (h) Direct AutoDjPlanner::rebuild_graph_from_db() automatic audio_hash fallback (no UiState map)
            {
                AutoDjPlanner direct_planner;
                const std::vector<uint64_t> ids = {tid_a_exact, tid_a_local_mir};
                direct_planner.rebuild_graph_from_db(db_a, &ids);
                if (direct_planner.nodes().size() != 2 || !direct_planner.find_node(tid_a_exact)) {
                    std::fprintf(stderr, "[test_lan_mesh] FAIL: Phase 19 direct AutoDjPlanner audio_hash fallback failed\n");
                    return 1;
                }
            }

            // (i) Legacy local v4 upgrades to peer v5; native local v5 supersedes peer fallback
            {
                MirTrackAnalysis v4_loc{};
                v4_loc.track_id        = tid_a_exact;
                v4_loc.status          = 1;
                v4_loc.mir_version     = 4;
                v4_loc.nominal_bpm     = 126.0f;
                v4_loc.camelot_key     = 7;
                v4_loc.beat_timestamps = {0.0, 0.476, 0.952, 1.428};
                v4_loc.is_downbeat     = {1, 0, 0, 0};
                CuePoint c{};
                c.type = SEC_INTRO;
                c.timestamp_sec = 0.0;
                c.phrase_length_bars = 4;
                v4_loc.cues.push_back(c);
                db_a.save_mir_analysis(v4_loc);

                ui_fb.reload_from_database();
                const int i_v4_up = find_idx(tid_a_exact);
                if (i_v4_up < 0 ||
                    ui_fb.all_tracks[i_v4_up].mir_version != kCurrentMirVersion ||
                    ui_fb.all_tracks[i_v4_up].mir_origin != TrackMirOrigin::Peer) {
                    std::fprintf(stderr, "[test_lan_mesh] FAIL: Phase 19 local v4 track did not upgrade via peer v5 fallback\n");
                    return 1;
                }

                v4_loc.mir_version = kCurrentMirVersion;
                db_a.save_mir_analysis(v4_loc);
                ui_fb.reload_from_database();
                const int i_v5_loc = find_idx(tid_a_exact);
                if (i_v5_loc < 0 ||
                    ui_fb.all_tracks[i_v5_loc].mir_origin != TrackMirOrigin::Local ||
                    ui_fb.all_tracks[i_v5_loc].mir_fallback_synthetic_id != 0) {
                    std::fprintf(stderr, "[test_lan_mesh] FAIL: Phase 19 native local v5 MIR did not supersede peer fallback\n");
                    return 1;
                }
            }

            ui_fb.stop_background_workers();
        }

        // Bring node_b & node_a back up cleanly for Section 7/8 reconnect & unpair checks
        if (!node_b.set_enabled(true, &start_err)) {
            std::fprintf(stderr, "[test_lan_mesh] FAIL: Node B restart after Phase 19 check failed\n");
            return 1;
        }
        db_a.update_network_peer_seen(hello_b.peer_uuid, "Bob-Win7Box", "127.0.0.1",
                                      node_b.bound_https_port(), 1, static_cast<int>(db_b.count_shared_local_tracks()));
        if (!node_a.init(&db_a, 0, kTestDiscPort, false)) {
            std::fprintf(stderr, "[test_lan_mesh] FAIL: Node A re-init after Phase 19 check failed\n");
            return 1;
        }
        std::printf("  [OK] Phase 19 AutoDJ Strict audio_hash Dynamic Peer MIR Fallback (Online/Offline/Muted/Overrides/v4->v5)\n");
    }

    // -------------------------------------------------------------------------
    // 7. Offline Transition, Silent Restart Reconnection & Mutual Unpair Cleanup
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

    // Phase 18: Verify cached shared track count coherence across folder toggles and DB mutations
    {
        const size_t before_cnt = db_b.count_shared_local_tracks();
        if (before_cnt < 1 || db_b.count_shared_local_tracks() != before_cnt) {
            std::fprintf(stderr, "[test_lan_mesh] FAIL: cached count_shared_local_tracks mismatch (%zu)\n", before_cnt);
            return 1;
        }
        db_b.set_library_folder_share_on_lan(str_dir_shared, false);
        if (db_b.count_shared_local_tracks() != 0) {
            std::fprintf(stderr, "[test_lan_mesh] FAIL: cached count_shared_local_tracks did not invalidate on unshare\n");
            return 1;
        }
        db_b.set_library_folder_share_on_lan(str_dir_shared, true);
        if (db_b.count_shared_local_tracks() != before_cnt) {
            std::fprintf(stderr, "[test_lan_mesh] FAIL: cached count_shared_local_tracks did not update on reshare\n");
            return 1;
        }
        const auto ifaces_cached = xcm::net::list_local_ipv4_interfaces(false);
        xcm::net::invalidate_local_ipv4_cache();
        const auto ifaces_fresh  = xcm::net::list_local_ipv4_interfaces(true);
        if (ifaces_cached.empty() || ifaces_fresh.empty()) {
            std::fprintf(stderr, "[test_lan_mesh] FAIL: cached/fresh IPv4 interface enumeration returned empty\n");
            return 1;
        }
    }

    node_a.shutdown();
    node_b.shutdown();
    return 0;
}

} // namespace xcm::test
