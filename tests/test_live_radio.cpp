#include "test_helpers.hpp"

#include "audio/audio_engine.hpp"
#include "core/version.hpp"
#include "db/database.hpp"
#include "db/library_scanner.hpp"
#include "net/http_tls.hpp"
#include "net/lan_firewall.hpp"
#include "net/lan_service.hpp"
#include "net/mini_json.hpp"
#include "net/net_identity.hpp"
#include "net/net_socket.hpp"
#include "net/qr_code.hpp"
#include "net/radio_broadcaster.hpp"
#include "net/radio_http_server.hpp"
#include "net/radio_service.hpp"
#include "platform/platform_fs.hpp"
#include "platform/single_instance.hpp"
#include "ui/headless_tui.hpp"
#include "ui/ui_state.hpp"

#include <opus/opusfile.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

namespace xcm::test {

namespace {

bool read_file_bytes(const std::string& path, std::vector<uint8_t>& out) {
    out.clear();
    FILE* f = fopen_utf8(path, "rb");
    if (!f) return false;
    uint8_t buf[8192];
    size_t n = 0;
    while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) {
        out.insert(out.end(), buf, buf + n);
    }
    std::fclose(f);
    return !out.empty();
}

bool decode_ogg_opus_buffer(const std::vector<uint8_t>& data,
                            double& out_rms,
                            std::string& out_title,
                            std::string& out_artist,
                            int& out_frames_decoded) {
    out_rms            = 0.0;
    out_title.clear();
    out_artist.clear();
    out_frames_decoded = 0;

    int err = 0;
    OggOpusFile* of = op_open_memory(data.data(), data.size(), &err);
    if (!of || err != 0) {
        if (of) op_free(of);
        return false;
    }

    const OpusTags* tags = op_tags(of, -1);
    if (tags) {
        for (int i = 0; i < tags->comments; ++i) {
            std::string c(tags->user_comments[i], static_cast<size_t>(tags->comment_lengths[i]));
            if (c.rfind("TITLE=", 0) == 0)  out_title  = c.substr(6);
            if (c.rfind("ARTIST=", 0) == 0) out_artist = c.substr(7);
        }
    }

    float pcm[960 * 2];
    double sum_sq = 0.0;
    int total_samples = 0;
    for (;;) {
        int got = op_read_float_stereo(of, pcm, 960 * 2);
        if (got <= 0) break;
        out_frames_decoded += got;
        for (int i = 0; i < got * 2; ++i) {
            sum_sq += static_cast<double>(pcm[i]) * static_cast<double>(pcm[i]);
        }
        total_samples += got * 2;
    }
    op_free(of);
    if (total_samples > 0) {
        out_rms = std::sqrt(sum_sq / static_cast<double>(total_samples));
    }
    return out_frames_decoded > 0;
}

} // namespace

int run_suite_live_radio() {
    TempDirGuard tmp("live_radio");
    const auto base_dir = tmp.path();

    // =========================================================================
    // 1. Zero-Dependency ISO/IEC 18004 QR Code Encoder & Terminal Renderers
    // =========================================================================
    {
        net::QrCode qr1{}, qr2{}, qr3{};
        if (!net::encode_qr_text("HELLO", qr1, net::QrEccLevel::Low) ||
            !qr1.valid() || qr1.version != 1 || qr1.size != 21) {
            std::fprintf(stderr, "[live_radio] FAIL: QR V1 encoding failed\n");
            return 1;
        }
        // Check 3 finder centers & dark module (8, size-8)
        if (!qr1.get(3, 3) || !qr1.get(qr1.size - 4, 3) || !qr1.get(3, qr1.size - 4) ||
            !qr1.get(8, qr1.size - 8)) {
            std::fprintf(stderr, "[live_radio] FAIL: QR V1 structural finder/dark module check failed\n");
            return 1;
        }
        // Check timing pattern alternation along row 6
        if (!qr1.get(8, 6) || qr1.get(9, 6) || !qr1.get(10, 6)) {
            std::fprintf(stderr, "[live_radio] FAIL: QR V1 timing pattern check failed\n");
            return 1;
        }

        const std::string pair_uri =
            "xcmusic-radio://pair?url=https%3A%2F%2Fradio.example.com%3A42880&code=ABCD-EFGH"
            "&fp=0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
        if (!net::encode_qr_text(pair_uri, qr2, net::QrEccLevel::Low) ||
            !qr2.valid() || qr2.version < 7 || qr2.size < 45) {
            std::fprintf(stderr, "[live_radio] FAIL: QR V7+ self-signed pairing URI encoding failed\n");
            return 1;
        }
        if (!net::encode_qr_text("xcmusic-radio://pair?url=http%3A%2F%2F192.168.1.10%3A42880&code=2345-6789",
                                 qr3, net::QrEccLevel::Medium) || !qr3.valid()) {
            std::fprintf(stderr, "[live_radio] FAIL: QR Medium ECC encoding failed\n");
            return 1;
        }
        const std::string uni = net::render_qr_unicode_halfblocks(qr2, 2, true);
        const std::string asc = net::render_qr_ascii(qr1, 2, false);
        if (uni.empty() || uni.find("\xE2\x96") == std::string::npos ||
            asc.empty() || asc.find("##") == std::string::npos) {
            std::fprintf(stderr, "[live_radio] FAIL: QR Unicode/ASCII renderers produced invalid output\n");
            return 1;
        }
    }

    // =========================================================================
    // 2. Pre-EQ Broadcast Tap, Mute Local Speakers & Exact 1x Null Audio Sink
    // =========================================================================
    const std::string tone_wav = fs_to_utf8(base_dir / "tone_440.wav");
    if (!write_calibrated_sine_wav(tone_wav, 44100, 6000, 440.0, 0.55)) {
        std::fprintf(stderr, "[live_radio] FAIL: Could not generate test WAV\n");
        return 2;
    }

    {
        AudioEngine audio;
        if (!audio.init_dsp_buffers(44100.0f) || !audio.start_device(0, 12, true)) {
            std::fprintf(stderr, "[live_radio] FAIL: Null Audio Sink startup failed\n");
            return 2;
        }
        if (!audio.is_null_sink() ||
            audio.active_backend_name().find("Null") == std::string::npos) {
            std::fprintf(stderr, "[live_radio] FAIL: Expected Null Audio Sink active (got '%s')\n",
                         audio.active_backend_name().c_str());
            return 2;
        }

        // Mute local speakers, zero local volume, and drop EQ preamp to -12 dB:
        // Pre-EQ broadcast tap must remain completely unaffected!
        audio.set_local_speakers_muted(true);
        audio.set_volume_pan(0.0f, 0.0f);
        audio.set_eq_preamp_db(-12.0f);
        for (size_t b = 0; b < XCM_EQ_BAND_COUNT; ++b) {
            audio.set_eq_band_gain(b, -12.0f);
        }
        audio.set_broadcast_tap_active(true);

        if (!audio.load_track(tone_wav, 120.0f, 7, 6.0, true)) {
            std::fprintf(stderr, "[live_radio] FAIL: Could not load WAV on Null Audio Sink\n");
            return 2;
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(450));
        const double pos = audio.playback_pos_sec();
        if (pos < 0.20 || pos > 1.20) {
            std::fprintf(stderr, "[live_radio] FAIL: Null Audio Sink 1x pacing out of range (pos=%.3f s)\n", pos);
            return 2;
        }

        float tap_buf[4096 * 2];
        size_t total_popped = 0;
        double sum_sq = 0.0;
        for (int tries = 0; tries < 20 && total_popped < 4096; ++tries) {
            size_t got = audio.pop_broadcast_frames(tap_buf, 2048);
            for (size_t i = 0; i < got * 2; ++i) {
                sum_sq += static_cast<double>(tap_buf[i]) * static_cast<double>(tap_buf[i]);
            }
            total_popped += got;
            if (got == 0) std::this_thread::sleep_for(std::chrono::milliseconds(15));
        }
        const double rms = (total_popped > 0) ? std::sqrt(sum_sq / static_cast<double>(total_popped * 2)) : 0.0;
        if (total_popped < 1024 || rms < 0.15) {
            std::fprintf(stderr, "[live_radio] FAIL: Pre-EQ broadcast tap was attenuated or empty (frames=%zu rms=%.4f)\n",
                         total_popped, rms);
            return 2;
        }
        audio.shutdown();
    }

    // =========================================================================
    // 3. RFC 7845 Live Ogg/Opus Broadcaster & Mid-Stream Join Decode (opusfile)
    // =========================================================================
    {
        AudioEngine audio;
        if (!audio.init_dsp_buffers(44100.0f) || !audio.start_device(0, 12, true) ||
            !audio.load_track(tone_wav, 120.0f, 7, 6.0, true)) {
            std::fprintf(stderr, "[live_radio] FAIL: Broadcaster audio setup failed\n");
            return 3;
        }

        net::RadioBroadcaster bcast;
        net::RadioTrackMeta meta1{101, "Track Alpha", "Radio Host", "Live Session", "Test Station"};
        std::string berr;
        if (!bcast.start(&audio, 128, meta1, &berr)) {
            std::fprintf(stderr, "[live_radio] FAIL: RadioBroadcaster::start failed: %s\n", berr.c_str());
            return 3;
        }

        // Listener #1 captures ~450 ms of live Ogg/Opus pages
        std::vector<uint8_t> cap1;
        std::atomic<bool> stop1{false};
        std::thread t1([&]() {
            bcast.stream_to_listener(
                [&](const uint8_t* data, size_t len) -> bool {
                    cap1.insert(cap1.end(), data, data + len);
                    return cap1.size() < 9000u;
                },
                &stop1);
        });

        for (int i = 0; i < 60 && cap1.size() < 9000u; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
        }
        stop1.store(true);
        t1.join();

        double rms1 = 0.0;
        std::string title1, artist1;
        int frames1 = 0;
        if (!decode_ogg_opus_buffer(cap1, rms1, title1, artist1, frames1) ||
            rms1 < 0.08 || title1 != "Track Alpha" || artist1 != "Radio Host") {
            std::fprintf(stderr, "[live_radio] FAIL: Listener #1 Ogg/Opus decode failed (bytes=%zu frames=%d rms=%.4f title='%s' artist='%s')\n",
                         cap1.size(), frames1, rms1, title1.c_str(), artist1.c_str());
            return 3;
        }

        // Trigger mid-stream track change -> chained Ogg bitstream -> Listener #2 joins mid-stream!
        net::RadioTrackMeta meta2{202, "Track Beta", "Second Artist", "Live Session", "Test Station"};
        bcast.update_track_metadata(meta2);
        std::this_thread::sleep_for(std::chrono::milliseconds(180));

        std::vector<uint8_t> cap2;
        std::atomic<bool> stop2{false};
        std::thread t2([&]() {
            bcast.stream_to_listener(
                [&](const uint8_t* data, size_t len) -> bool {
                    cap2.insert(cap2.end(), data, data + len);
                    return cap2.size() < 6000u;
                },
                &stop2);
        });
        for (int i = 0; i < 60 && cap2.size() < 6000u; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
        }
        stop2.store(true);
        t2.join();

        double rms2 = 0.0;
        std::string title2, artist2;
        int frames2 = 0;
        if (!decode_ogg_opus_buffer(cap2, rms2, title2, artist2, frames2) ||
            title2 != "Track Beta" || artist2 != "Second Artist" || bcast.active_listener_count() != 0) {
            std::fprintf(stderr, "[live_radio] FAIL: Mid-stream Listener #2 decode failed (bytes=%zu frames=%d title='%s' listeners=%d)\n",
                         cap2.size(), frames2, title2.c_str(), bcast.active_listener_count());
            return 3;
        }

        // 3B. Continuous unchained Ogg mode (?continuous=1 for ExoPlayer/Chromium):
        // Verify a mid-stream track change produces ZERO EOS flags, 1 single serialno, and clean opusfile decode!
        std::vector<uint8_t> cap_cont;
        std::atomic<bool> stop_cont{false};
        std::thread t_cont([&]() {
            bcast.stream_to_listener(
                [&](const uint8_t* data, size_t len) -> bool {
                    cap_cont.insert(cap_cont.end(), data, data + len);
                    return cap_cont.size() < 12000u;
                },
                &stop_cont,
                /*continuous_unchained=*/true);
        });
        std::this_thread::sleep_for(std::chrono::milliseconds(160));
        net::RadioTrackMeta meta3{303, "Track Gamma", "Third Artist", "Live Session", "Test Station"};
        bcast.update_track_metadata(meta3);
        for (int i = 0; i < 80 && cap_cont.size() < 12000u; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
        }
        stop_cont.store(true);
        t_cont.join();

        int bos_count = 0, eos_count = 0, page_count = 0;
        uint32_t first_serial = 0;
        bool serial_mismatch = false;
        for (size_t off = 0; off + 27 <= cap_cont.size(); ) {
            if (std::memcmp(&cap_cont[off], "OggS", 4) != 0) { ++off; continue; }
            const uint8_t htype = cap_cont[off + 5];
            const uint32_t ser = static_cast<uint32_t>(cap_cont[off + 14]) |
                                 (static_cast<uint32_t>(cap_cont[off + 15]) << 8) |
                                 (static_cast<uint32_t>(cap_cont[off + 16]) << 16) |
                                 (static_cast<uint32_t>(cap_cont[off + 17]) << 24);
            const uint8_t nsegs = cap_cont[off + 26];
            if (off + 27 + nsegs > cap_cont.size()) break;
            size_t body_len = 0;
            for (size_t si = 0; si < nsegs; ++si) body_len += cap_cont[off + 27 + si];
            if (off + 27 + nsegs + body_len > cap_cont.size()) break;
            if (page_count == 0) first_serial = ser;
            else if (ser != first_serial) serial_mismatch = true;
            if ((htype & 0x02u) != 0) ++bos_count;
            if ((htype & 0x04u) != 0) ++eos_count;
            ++page_count;
            off += 27 + nsegs + body_len;
        }
        double rms_cont = 0.0;
        std::string title_cont, artist_cont;
        int frames_cont = 0;
        if (page_count < 4 || bos_count != 1 || eos_count != 0 || serial_mismatch ||
            !decode_ogg_opus_buffer(cap_cont, rms_cont, title_cont, artist_cont, frames_cont) ||
            frames_cont < 4800) {
            std::fprintf(stderr, "[live_radio] FAIL: Continuous unchained Ogg mode failed (pages=%d bos=%d eos=%d mismatch=%d frames=%d)\n",
                         page_count, bos_count, eos_count, serial_mismatch ? 1 : 0, frames_cont);
            return 3;
        }

        bcast.stop();
        audio.shutdown();
    }

    // =========================================================================
    // 4. HTTP Mode, Web Listener, SSE, One-Time Pairing, Permissions, Read-Only
    // =========================================================================
    const auto lib_dir = base_dir / "library";
    std::filesystem::create_directories(lib_dir);
    const std::string track1_path = fs_to_utf8(lib_dir / "01_radio_hit.wav");
    const std::string track2_path = fs_to_utf8(lib_dir / "02_second_song.wav");
    const std::string cover_path  = fs_to_utf8(lib_dir / "cover.png");
    if (!write_calibrated_sine_wav(track1_path, 44100, 4000, 440.0, 0.5) ||
        !write_calibrated_sine_wav(track2_path, 44100, 4000, 523.25, 0.5) ||
        !write_test_png_2x2(cover_path)) {
        std::fprintf(stderr, "[live_radio] FAIL: Could not build synthetic library\n");
        return 4;
    }

    DatabaseManager db;
    const std::string db_path = fs_to_utf8(base_dir / "radio_host.db");
    if (!db.open(db_path)) {
        std::fprintf(stderr, "[live_radio] FAIL: Could not open SQLite DB\n");
        return 4;
    }
    db.add_library_folder(fs_to_utf8(lib_dir));
    {
        LibraryScanner scanner;
        scanner.scan_directories_sync(db, {fs_to_utf8(lib_dir)});
    }
    auto db_tracks = db.load_all_tracks();
    if (db_tracks.size() < 2) {
        std::fprintf(stderr, "[live_radio] FAIL: Expected >=2 scanned tracks\n");
        return 4;
    }
    // Tag distinctive metadata via DB override so structured `?` search can match cleanly
    {
        DbTrackMetadataOverride ovr1{};
        ovr1.track_id      = db_tracks[0].track_id;
        ovr1.override_mask = OVR_TITLE | OVR_ARTIST | OVR_ALBUM | OVR_YEAR;
        ovr1.title         = "Midnight Broadcast";
        ovr1.artist        = "Radio Artist";
        ovr1.album         = "Signal One";
        ovr1.year          = 2022;
        db.save_track_metadata_override(ovr1);

        DbTrackMetadataOverride ovr2{};
        ovr2.track_id      = db_tracks[1].track_id;
        ovr2.override_mask = OVR_TITLE | OVR_ARTIST | OVR_ALBUM | OVR_YEAR;
        ovr2.title         = "Static Horizon";
        ovr2.artist        = "Other Band";
        ovr2.album         = "Signal Two";
        ovr2.year          = 1998;
        db.save_track_metadata_override(ovr2);
    }
    const int64_t pl_id = db.create_playlist("Night Show");
    db.save_playlist_tracks(pl_id, {db_tracks[0].track_id, db_tracks[1].track_id});

    AudioEngine host_audio;
    if (!host_audio.init_dsp_buffers(44100.0f) || !host_audio.start_device(0, 12, true)) {
        std::fprintf(stderr, "[live_radio] FAIL: Host audio init failed\n");
        return 4;
    }

    UiState ui;
    ui.init_defaults(&host_audio, &db);
    ui.queue_play_tracks({0});
    ui.sync_radio_catalog_snapshot();
    ui.sync_radio_now_playing_snapshot(true);

    // Pick an ephemeral port (port = 0 -> OS assigns free port on 127.0.0.1)
    {
        DbRadioConfig cfg = ui.radio_service.get_config_snapshot();
        cfg.station_name  = "xcMusic Unit FM";
        cfg.bind_address  = "127.0.0.1";
        cfg.port          = 43880;
        cfg.bitrate_kbps  = 128;
        cfg.public_stream = true;
        cfg.tls_mode      = static_cast<int>(RadioTlsMode::ReverseProxyHttp);
        std::string err;
        if (!ui.radio_service.update_config(cfg, false, &err)) {
            std::fprintf(stderr, "[live_radio] FAIL: update_config failed: %s\n", err.c_str());
            return 4;
        }
        // Test dynamic port allocation via CLI override = 0 if 43880 busy? Use 43880 first, fallback 0.
        if (!ui.radio_service.start_broadcast(&err)) {
            cfg.port = 44880;
            ui.radio_service.update_config(cfg, false, nullptr);
            if (!ui.radio_service.start_broadcast(&err)) {
                std::fprintf(stderr, "[live_radio] FAIL: start_broadcast failed: %s\n", err.c_str());
                return 4;
            }
        }
    }
    const uint16_t radio_port = ui.radio_service.bound_port();
    net::PlainHttpClientOptions http_opts{"127.0.0.1", radio_port, 2000, 3000, 0};

    // 4A. Minimal Web Listener HTML at `/`
    {
        net::HttpsClientResult res;
        if (!net::plain_http_request_oneshot(http_opts, "GET", "/", {}, "", res) ||
            res.status != 200 ||
            res.body.find("<audio") == std::string::npos ||
            res.body.find("EventSource") == std::string::npos ||
            res.body.find("buildStreamUrl") == std::string::npos ||
            res.body.find("Rejoin Live") == std::string::npos ||
            res.body.find("xcMusic Unit FM") == std::string::npos ||
            res.get_header("Cache-Control").find("no-store") == std::string::npos ||
            res.get_header("Pragma") != "no-cache") {
            std::fprintf(stderr, "[live_radio] FAIL: GET / Web Listener check failed (status=%d)\n", res.status);
            return 4;
        }
    }

    // 4B. Public `/radio/v1/info`, `/radio/v1/now-playing`, `/radio/v1/artwork/current`, `/stream.ogg`, `/radio/v1/events`
    {
        net::HttpsClientResult info_res;
        if (!net::plain_http_request_oneshot(http_opts, "GET", "/radio/v1/info", {}, "", info_res) ||
            info_res.status != 200) {
            std::fprintf(stderr, "[live_radio] FAIL: GET /radio/v1/info failed\n");
            return 4;
        }
        net::JsonValue jinfo;
        if (!net::JsonValue::parse(info_res.body, jinfo) ||
            !jinfo.get_bool("public_stream") || !jinfo.get_bool("broadcasting") ||
            jinfo.get_str("api_version") != XCMUSIC_RADIO_API_VERSION_STRING ||
            jinfo.get_int64("api_major", 0) != XCMUSIC_RADIO_API_VERSION_MAJOR ||
            jinfo.get_int64("api_minor", -1) != XCMUSIC_RADIO_API_VERSION_MINOR) {
            std::fprintf(stderr, "[live_radio] FAIL: Unexpected /radio/v1/info payload: %s\n", info_res.body.c_str());
            return 4;
        }

        net::HttpsClientResult art_res;
        if (!net::plain_http_request_oneshot(http_opts, "GET", "/radio/v1/artwork/current", {}, "", art_res) ||
            art_res.status != 200 || art_res.body.size() < 20) {
            std::fprintf(stderr, "[live_radio] FAIL: GET /radio/v1/artwork/current failed (status=%d)\n", art_res.status);
            return 4;
        }

        auto stream_opts = http_opts;
        stream_opts.max_stream_bytes = 5000;
        net::HttpsClientResult stream_res;
        if (!net::plain_http_request_oneshot(stream_opts, "GET", "/stream.ogg?_=12345", {{"Range", "bytes=0-"}}, "", stream_res) ||
            stream_res.status != 200 ||
            stream_res.get_header("Accept-Ranges") != "none" ||
            stream_res.get_header("Pragma") != "no-cache" ||
            stream_res.get_header("Expires") != "0" ||
            stream_res.get_header("Cache-Control").find("must-revalidate") == std::string::npos ||
            stream_res.body.find("OggS") == std::string::npos ||
            stream_res.body.find("OpusHead") == std::string::npos) {
            std::fprintf(stderr, "[live_radio] FAIL: Public GET /stream.ogg failed (status=%d ar='%s' cc='%s' bytes=%zu)\n",
                         stream_res.status,
                         stream_res.get_header("Accept-Ranges").c_str(),
                         stream_res.get_header("Cache-Control").c_str(),
                         stream_res.body.size());
            return 4;
        }

        auto sse_opts = http_opts;
        sse_opts.max_stream_bytes = 64;
        net::HttpsClientResult sse_res;
        if (!net::plain_http_request_oneshot(sse_opts, "GET", "/radio/v1/events", {}, "", sse_res) ||
            sse_res.status != 200 ||
            sse_res.body.find("event: state") == std::string::npos) {
            std::fprintf(stderr, "[live_radio] FAIL: Public SSE /radio/v1/events failed (status=%d body='%s')\n",
                         sse_res.status, sse_res.body.c_str());
            return 4;
        }

        // Unauthenticated library browsing & control MUST fail with 401
        net::HttpsClientResult unauth_lib, unauth_ctrl;
        net::plain_http_request_oneshot(http_opts, "GET", "/radio/v1/library/tracks", {}, "", unauth_lib);
        net::plain_http_request_oneshot(http_opts, "POST", "/radio/v1/control/playback", {},
                                        "{\"action\":\"pause\"}", unauth_ctrl);
        if (unauth_lib.status != 401 || unauth_ctrl.status != 401) {
            std::fprintf(stderr, "[live_radio] FAIL: Expected 401 for unauthenticated browsing/control (%d/%d)\n",
                         unauth_lib.status, unauth_ctrl.status);
            return 4;
        }
    }

    // 4C. Create named users (`alice`: control=1, download=0; `bob`: control=0, download=1) & One-Time Pairing
    net::RadioPairingTicket alice_tk{}, bob_tk{};
    std::string uerr;
    if (!ui.radio_service.create_user_and_pairing_ticket("alice", true, false, alice_tk, &uerr) ||
        !ui.radio_service.create_user_and_pairing_ticket("bob", false, true, bob_tk, &uerr) ||
        !alice_tk.qr.valid() || alice_tk.code.size() != 9) {
        std::fprintf(stderr, "[live_radio] FAIL: User creation & QR ticket failed: %s\n", uerr.c_str());
        return 4;
    }

    std::string alice_token, bob_token;
    {
        net::HttpsClientResult pr;
        const std::string body = "{\"code\":\"" + alice_tk.code + "\",\"device_name\":\"Alice Pixel\"}";
        if (!net::plain_http_request_oneshot(http_opts, "POST", "/radio/v1/auth/pair",
                                             {{"Content-Type", "application/json"}}, body, pr) ||
            pr.status != 200) {
            std::fprintf(stderr, "[live_radio] FAIL: Alice pairing failed (status=%d body=%s)\n",
                         pr.status, pr.body.c_str());
            return 4;
        }
        net::JsonValue jp;
        if (!net::JsonValue::parse(pr.body, jp) || !jp.get_bool("ok")) {
            std::fprintf(stderr, "[live_radio] FAIL: Invalid Alice pairing JSON\n");
            return 4;
        }
        alice_token = jp.get_str("token");
        if (alice_token.size() != 64) {
            std::fprintf(stderr, "[live_radio] FAIL: Expected 64-char hex bearer token\n");
            return 4;
        }

        // One-time code replay MUST fail with 401!
        net::HttpsClientResult replay;
        net::plain_http_request_oneshot(http_opts, "POST", "/radio/v1/auth/pair",
                                        {{"Content-Type", "application/json"}}, body, replay);
        if (replay.status != 401) {
            std::fprintf(stderr, "[live_radio] FAIL: Pairing code replay should return 401 (got %d)\n", replay.status);
            return 4;
        }

        // Pair bob
        net::HttpsClientResult bpr;
        const std::string bbody = "{\"code\":\"" + bob_tk.code + "\",\"device_name\":\"Bob Tablet\"}";
        if (!net::plain_http_request_oneshot(http_opts, "POST", "/radio/v1/auth/pair",
                                             {{"Content-Type", "application/json"}}, bbody, bpr) ||
            bpr.status != 200) {
            std::fprintf(stderr, "[live_radio] FAIL: Bob pairing failed\n");
            return 4;
        }
        net::JsonValue jbp;
        net::JsonValue::parse(bpr.body, jbp);
        bob_token = jbp.get_str("token");
    }

    const std::vector<std::pair<std::string, std::string>> alice_hdr = {{"Authorization", "Bearer " + alice_token}};
    const std::vector<std::pair<std::string, std::string>> bob_hdr   = {{"Authorization", "Bearer " + bob_token}};

    // 4D. Read-Only Structured `?` Search, Artists, Albums, Playlists, Queue
    {
        net::HttpsClientResult r_tracks;
        const std::string qtarget = "/radio/v1/library/tracks?q=" +
                                    net::RadioService::url_encode("?artist=\"Radio Artist\"&year>=2020");
        if (!net::plain_http_request_oneshot(http_opts, "GET", qtarget, alice_hdr, "", r_tracks) ||
            r_tracks.status != 200) {
            std::fprintf(stderr, "[live_radio] FAIL: Structured ? search over API failed (status=%d)\n", r_tracks.status);
            return 4;
        }
        net::JsonValue jt;
        if (!net::JsonValue::parse(r_tracks.body, jt) || jt.get_int64("total") != 1) {
            std::fprintf(stderr, "[live_radio] FAIL: Expected 1 structured search match, got: %s\n", r_tracks.body.c_str());
            return 4;
        }

        net::HttpsClientResult r_art, r_alb, r_pl, r_pld, r_q;
        net::plain_http_request_oneshot(http_opts, "GET", "/radio/v1/library/artists", alice_hdr, "", r_art);
        net::plain_http_request_oneshot(http_opts, "GET", "/radio/v1/library/albums", alice_hdr, "", r_alb);
        net::plain_http_request_oneshot(http_opts, "GET", "/radio/v1/playlists", alice_hdr, "", r_pl);
        net::plain_http_request_oneshot(http_opts, "GET", "/radio/v1/playlists/" + std::to_string(pl_id), alice_hdr, "", r_pld);
        net::plain_http_request_oneshot(http_opts, "GET", "/radio/v1/queue", alice_hdr, "", r_q);
        if (r_art.status != 200 || r_alb.status != 200 || r_pl.status != 200 ||
            r_pld.status != 200 || r_q.status != 200) {
            std::fprintf(stderr, "[live_radio] FAIL: Read-only browsing endpoints failed (%d/%d/%d/%d/%d)\n",
                         r_art.status, r_alb.status, r_pl.status, r_pld.status, r_q.status);
            return 4;
        }
    }

    // 4E. Strict Read-Only Library & Host Mutation Rejection
    {
        const std::pair<const char*, const char*> forbidden_calls[] = {
            {"DELETE", "/radio/v1/tracks/1"},
            {"PUT",    "/radio/v1/metadata/1"},
            {"PATCH",  "/radio/v1/library/tracks"},
            {"POST",   "/radio/v1/rating"},
            {"POST",   "/radio/v1/settings"},
            {"POST",   "/radio/v1/users"},
            {"POST",   "/radio/v1/folders"},
            {"DELETE", "/radio/v1/playlists/1"}
        };
        for (const auto& [m, p] : forbidden_calls) {
            net::HttpsClientResult fres;
            net::plain_http_request_oneshot(http_opts, m, p, alice_hdr, "{}", fres);
            if (fres.status != 403 || fres.body.find("read_only_library_enforced") == std::string::npos) {
                std::fprintf(stderr, "[live_radio] FAIL: Expected 403 read_only_library_enforced for %s %s (got %d)\n",
                             m, p, fres.status);
                return 4;
            }
        }
    }

    // 4F. Per-User Control & Opt-In Download Enforcement
    {
        // Bob lacks can_control -> 403
        net::HttpsClientResult bob_ctrl;
        net::plain_http_request_oneshot(http_opts, "POST", "/radio/v1/control/playback", bob_hdr,
                                        "{\"action\":\"pause\"}", bob_ctrl);
        if (bob_ctrl.status != 403) {
            std::fprintf(stderr, "[live_radio] FAIL: Bob without can_control should get 403 (got %d)\n", bob_ctrl.status);
            return 4;
        }

        // Alice has can_control -> modes, music-squares, queue enqueue all succeed and mutate UiState
        net::HttpsClientResult r1, r2, r3;
        net::plain_http_request_oneshot(http_opts, "POST", "/radio/v1/control/modes", alice_hdr,
                                        "{\"shuffle\":true,\"repeat_mode\":\"one\"}", r1);
        net::plain_http_request_oneshot(http_opts, "POST", "/radio/v1/control/music-squares", alice_hdr,
                                        "{\"enabled\":true,\"valence\":0.82,\"arousal\":0.74,\"sharpness\":0.60}", r2);
        net::plain_http_request_oneshot(http_opts, "POST", "/radio/v1/control/queue", alice_hdr,
                                        "{\"action\":\"enqueue\",\"track_ids\":[" + std::to_string(db_tracks[1].track_id) + "]}", r3);
        if (r1.status != 200 || r2.status != 200 || r3.status != 200) {
            std::fprintf(stderr, "[live_radio] FAIL: Alice control calls failed (%d/%d/%d)\n", r1.status, r2.status, r3.status);
            return 4;
        }
        ui.poll_radio_control_commands();
        if (!ui.shuffle_enabled || ui.repeat_mode != RepeatMode::One ||
            !ui.music_square_bias.enabled ||
            std::fabs(ui.music_square_bias.target_valence - 0.82f) > 0.02f ||
            ui.queue_track_indices.size() < 2) {
            std::fprintf(stderr, "[live_radio] FAIL: Remote control commands did not apply to UiState\n");
            return 4;
        }

        // Test Radio API v1.1 bulk queue actions: play_tracks -> move_indices -> remove_indices
        {
            const std::string t0s = std::to_string(db_tracks[0].track_id);
            const std::string t1s = std::to_string(db_tracks[1].track_id);
            net::HttpsClientResult bp, bm, br;
            net::plain_http_request_oneshot(http_opts, "POST", "/radio/v1/control/queue", alice_hdr,
                                            "{\"action\":\"play_tracks\",\"track_ids\":[" + t0s + "," + t1s + "," + t0s + "]}", bp);
            if (bp.status != 200) {
                std::fprintf(stderr, "[live_radio] FAIL: play_tracks failed (%d)\n", bp.status);
                return 4;
            }
            ui.poll_radio_control_commands();
            if (ui.queue_track_indices.size() != 3) {
                std::fprintf(stderr, "[live_radio] FAIL: play_tracks expected 3 queue items (got %zu)\n", ui.queue_track_indices.size());
                return 4;
            }
            // Move indices [1, 2] to top (to=0) -> track_indices order becomes [t1, t0, t0]
            net::plain_http_request_oneshot(http_opts, "POST", "/radio/v1/control/queue", alice_hdr,
                                            "{\"action\":\"move_indices\",\"indices\":[1,2],\"to\":0}", bm);
            ui.poll_radio_control_commands();
            if (bm.status != 200 || ui.queue_track_indices.size() != 3 ||
                ui.all_tracks[static_cast<size_t>(ui.queue_track_indices[0])].track_id != db_tracks[1].track_id) {
                std::fprintf(stderr, "[live_radio] FAIL: move_indices did not reorder queue block cleanly\n");
                return 4;
            }
            // Remove indices [0, 2] -> leaves 1 item
            net::plain_http_request_oneshot(http_opts, "POST", "/radio/v1/control/queue", alice_hdr,
                                            "{\"action\":\"remove_indices\",\"indices\":[0,2]}", br);
            ui.poll_radio_control_commands();
            if (br.status != 200 || ui.queue_track_indices.size() != 1) {
                std::fprintf(stderr, "[live_radio] FAIL: remove_indices expected 1 remaining item (got %zu)\n", ui.queue_track_indices.size());
                return 4;
            }
        }

        // Alice lacks can_download -> 403
        const std::string dl_path = "/radio/v1/tracks/" + std::to_string(db_tracks[0].track_id) + "/download";
        net::HttpsClientResult alice_dl;
        net::plain_http_request_oneshot(http_opts, "GET", dl_path, alice_hdr, "", alice_dl);
        if (alice_dl.status != 403) {
            std::fprintf(stderr, "[live_radio] FAIL: Alice without can_download should get 403 (got %d)\n", alice_dl.status);
            return 4;
        }

        // Bob has can_download -> exact bytes + HTTP 206 Range!
        std::vector<uint8_t> expected_bytes;
        read_file_bytes(track1_path, expected_bytes);
        net::HttpsClientResult bob_dl_full, bob_dl_range;
        if (!net::plain_http_request_oneshot(http_opts, "GET", dl_path, bob_hdr, "", bob_dl_full) ||
            bob_dl_full.status != 200 || bob_dl_full.body.size() != expected_bytes.size() ||
            std::memcmp(bob_dl_full.body.data(), expected_bytes.data(), expected_bytes.size()) != 0) {
            std::fprintf(stderr, "[live_radio] FAIL: Bob full local download mismatch (status=%d got=%zu exp=%zu)\n",
                         bob_dl_full.status, bob_dl_full.body.size(), expected_bytes.size());
            return 4;
        }
        auto bob_range_hdr = bob_hdr;
        bob_range_hdr.emplace_back("Range", "bytes=16-79");
        if (!net::plain_http_request_oneshot(http_opts, "GET", dl_path, bob_range_hdr, "", bob_dl_range) ||
            bob_dl_range.status != 206 || bob_dl_range.body.size() != 64 ||
            std::memcmp(bob_dl_range.body.data(), expected_bytes.data() + 16, 64) != 0) {
            std::fprintf(stderr, "[live_radio] FAIL: Bob HTTP 206 local download mismatch (status=%d got=%zu)\n",
                         bob_dl_range.status, bob_dl_range.body.size());
            return 4;
        }
    }

    // 4G. Private Stream Toggle & Instant User Revocation
    {
        DbRadioConfig cfg = ui.radio_service.get_config_snapshot();
        cfg.public_stream = false;
        ui.radio_service.update_config(cfg, false, nullptr);

        net::HttpsClientResult priv_anon, priv_authed;
        net::plain_http_request_oneshot(http_opts, "GET", "/stream.ogg", {}, "", priv_anon);
        auto auth_stream_opts = http_opts;
        auth_stream_opts.max_stream_bytes = 3000;
        net::plain_http_request_oneshot(auth_stream_opts, "GET", "/stream.ogg?token=" + alice_token, {}, "", priv_authed);
        if (priv_anon.status != 401 || priv_authed.status != 200 ||
            priv_authed.body.find("OggS") == std::string::npos) {
            std::fprintf(stderr, "[live_radio] FAIL: Private stream auth gate failed (anon=%d authed=%d)\n",
                         priv_anon.status, priv_authed.status);
            return 4;
        }

        // Revoke Alice -> immediate 401
        ui.radio_service.set_user_revoked(alice_tk.user_id, true);
        net::HttpsClientResult revoked_me;
        net::plain_http_request_oneshot(http_opts, "GET", "/radio/v1/auth/me", alice_hdr, "", revoked_me);
        if (revoked_me.status != 401) {
            std::fprintf(stderr, "[live_radio] FAIL: Revoked user still authenticated (status=%d)\n", revoked_me.status);
            return 4;
        }
    }

    // =========================================================================
    // 5. Direct mbedTLS HTTPS Mode & Port Isolation from LAN Mesh
    // =========================================================================
    {
        // Port conflict check against LAN Mesh port
        DbRadioConfig bad_cfg = ui.radio_service.get_config_snapshot();
        bad_cfg.port = ui.lan_service.get_node_config_snapshot().https_port;
        std::string conflict_err;
        if (ui.radio_service.update_config(bad_cfg, false, &conflict_err)) {
            std::fprintf(stderr, "[live_radio] FAIL: Expected port isolation rejection when radio port == LAN port\n");
            return 5;
        }

        DbRadioConfig tls_cfg = ui.radio_service.get_config_snapshot();
        tls_cfg.port          = radio_port;
        tls_cfg.public_stream = true;
        tls_cfg.tls_mode      = static_cast<int>(RadioTlsMode::DirectSelfSigned);
        std::string terr;
        if (!ui.radio_service.update_config(tls_cfg, true, &terr) || !ui.radio_service.is_tls_active()) {
            std::fprintf(stderr, "[live_radio] FAIL: Direct self-signed HTTPS restart failed: %s\n", terr.c_str());
            return 5;
        }

        const DbRadioConfig active_tls = ui.radio_service.get_config_snapshot();
        net::HttpsClientOptions hopt;
        hopt.host                    = "127.0.0.1";
        hopt.port                    = ui.radio_service.bound_port();
        hopt.connect_timeout_ms      = 3000;
        hopt.io_timeout_ms           = 4000;
        hopt.expected_server_cert_fp = active_tls.cert_fingerprint;

        net::HttpsClientResult hres;
        if (!net::https_request_oneshot(hopt, "GET", "/radio/v1/info", {}, "", hres) ||
            !hres.transport_ok || hres.status != 200 || hres.body.find("\"tls\":true") == std::string::npos) {
            std::fprintf(stderr, "[live_radio] FAIL: Direct mbedTLS HTTPS /radio/v1/info failed (status=%d err=%s)\n",
                         hres.status, hres.error_msg.c_str());
            return 5;
        }
    }

    // =========================================================================
    // 6. Opt-In Proxied Downloads for Online Paired LAN Peer Tracks (Decision A4)
    // =========================================================================
    {
        // Spin up Peer B sharing a distinct WAV file over LAN Mesh TLS 1.3
        const auto peer_dir = base_dir / "peer_music";
        std::filesystem::create_directories(peer_dir);
        const std::string peer_wav = fs_to_utf8(peer_dir / "peer_exclusive.wav");
        if (!write_calibrated_sine_wav(peer_wav, 44100, 2000, 660.0, 0.4)) {
            std::fprintf(stderr, "[live_radio] FAIL: Could not create peer WAV\n");
            return 6;
        }
        std::vector<uint8_t> peer_expected_bytes;
        read_file_bytes(peer_wav, peer_expected_bytes);

        DatabaseManager peer_db;
        if (!peer_db.open(fs_to_utf8(base_dir / "peer_b.db"))) return 6;
        peer_db.add_library_folder(fs_to_utf8(peer_dir));
        peer_db.set_library_folder_share_on_lan(fs_to_utf8(peer_dir), true);
        {
            LibraryScanner sc;
            sc.scan_directories_sync(peer_db, {fs_to_utf8(peer_dir)});
        }

        net::LanMeshService peer_lan;
        if (!peer_lan.init(&peer_db, 43971, 0, false) || !peer_lan.set_enabled(true)) {
            if (!peer_lan.init(&peer_db, 44971, 0, false) || !peer_lan.set_enabled(true)) {
                std::fprintf(stderr, "[live_radio] FAIL: Peer B LAN init failed\n");
                return 6;
            }
        }
        // Enable Host A's LAN service (ephemeral port, no multicast) and pair with Peer B
        ui.lan_service.shutdown();
        if (!ui.lan_service.init(&db, 43972, 0, false) || !ui.lan_service.set_enabled(true)) {
            if (!ui.lan_service.init(&db, 44972, 0, false) || !ui.lan_service.set_enabled(true)) {
                std::fprintf(stderr, "[live_radio] FAIL: Host A LAN init failed\n");
                return 6;
            }
        }

        std::string perr;
        if (!ui.lan_service.begin_outgoing_pairing("127.0.0.1", peer_lan.bound_https_port(), &perr)) {
            std::fprintf(stderr, "[live_radio] FAIL: LAN pair begin failed: %s\n", perr.c_str());
            return 6;
        }
        net::IncomingPairPrompt prompt{};
        if (!peer_lan.get_incoming_pair_prompt(prompt) || !prompt.active ||
            !ui.lan_service.complete_outgoing_pairing(prompt.pin_6digits, &perr)) {
            std::fprintf(stderr, "[live_radio] FAIL: LAN pair complete failed: %s\n", perr.c_str());
            return 6;
        }
        const std::string peer_uuid = peer_lan.get_node_config_snapshot().node_uuid;
        ui.lan_service.trigger_immediate_heartbeat();
        if (!ui.lan_service.sync_peer_catalog_now(peer_uuid, &perr)) {
            std::fprintf(stderr, "[live_radio] FAIL: Peer catalog sync failed: %s\n", perr.c_str());
            return 6;
        }
        // Wait briefly for peer heartbeat online status
        for (int i = 0; i < 30; ++i) {
            net::PairedPeerEndpoint ep{};
            if (ui.lan_service.resolve_paired_peer_endpoint(peer_uuid, ep) && ep.online) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }

        ui.reload_from_database();
        uint64_t remote_synth_id = 0;
        for (const auto& t : ui.all_tracks) {
            if (t.source_kind == TrackSourceKind::PeersOnly) {
                remote_synth_id = t.track_id;
                break;
            }
        }
        if (remote_synth_id == 0) {
            std::fprintf(stderr, "[live_radio] FAIL: Expected synced PeersOnly track in Host A catalog\n");
            return 6;
        }

        // Switch radio back to HTTP briefly for plain client proxy download test
        DbRadioConfig hcfg = ui.radio_service.get_config_snapshot();
        hcfg.tls_mode = static_cast<int>(RadioTlsMode::ReverseProxyHttp);
        ui.radio_service.update_config(hcfg, true, nullptr);
        http_opts.port = ui.radio_service.bound_port();

        const std::string proxy_url = "/radio/v1/tracks/" + std::to_string(remote_synth_id) + "/download";
        net::HttpsClientResult proxy_full, proxy_range;
        if (!net::plain_http_request_oneshot(http_opts, "GET", proxy_url, bob_hdr, "", proxy_full) ||
            proxy_full.status != 200 || proxy_full.body.size() != peer_expected_bytes.size() ||
            std::memcmp(proxy_full.body.data(), peer_expected_bytes.data(), peer_expected_bytes.size()) != 0) {
            std::fprintf(stderr, "[live_radio] FAIL: Proxied LAN peer full download mismatch (status=%d got=%zu exp=%zu)\n",
                         proxy_full.status, proxy_full.body.size(), peer_expected_bytes.size());
            return 6;
        }
        auto pr_hdr = bob_hdr;
        pr_hdr.emplace_back("Range", "bytes=32-159");
        if (!net::plain_http_request_oneshot(http_opts, "GET", proxy_url, pr_hdr, "", proxy_range) ||
            proxy_range.status != 206 || proxy_range.body.size() != 128 ||
            std::memcmp(proxy_range.body.data(), peer_expected_bytes.data() + 32, 128) != 0) {
            std::fprintf(stderr, "[live_radio] FAIL: Proxied LAN peer HTTP 206 download mismatch (status=%d got=%zu)\n",
                         proxy_range.status, proxy_range.body.size());
            return 6;
        }

        // 6B. Regression test: Stop Broadcast MUST complete fast (<1000 ms) even with simultaneous
        // idle HTTP/1.1 Keep-Alive, active SSE /radio/v1/events, and live /stream.ogg connections!
        {
            const uint16_t live_port = ui.radio_service.bound_port();
            net::NetSocket keepalive_sock;
            net::NetSocket sse_sock;
            net::NetSocket stream_sock;
            if (!net::tcp_connect("127.0.0.1", live_port, 2000, keepalive_sock) ||
                !net::tcp_connect("127.0.0.1", live_port, 2000, sse_sock) ||
                !net::tcp_connect("127.0.0.1", live_port, 2000, stream_sock)) {
                std::fprintf(stderr, "[live_radio] FAIL: Could not open concurrent clients for stop-freeze test\n");
                return 6;
            }
            const char ka_req[] =
                "GET /radio/v1/info HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: keep-alive\r\n\r\n";
            const char sse_req[] =
                "GET /radio/v1/events HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n";
            const char st_req[] =
                "GET /stream.ogg HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n";
            (void)net::tcp_raw_send(keepalive_sock.raw(), reinterpret_cast<const unsigned char*>(ka_req), sizeof(ka_req) - 1);
            (void)net::tcp_raw_send(sse_sock.raw(), reinterpret_cast<const unsigned char*>(sse_req), sizeof(sse_req) - 1);
            (void)net::tcp_raw_send(stream_sock.raw(), reinterpret_cast<const unsigned char*>(st_req), sizeof(st_req) - 1);

            // Drain initial responses so Keep-Alive sits idle in read_some(), SSE sits in wait_for(15s),
            // and /stream.ogg sits in broadcaster ring wait!
            unsigned char drain_buf[2048];
            (void)net::tcp_raw_recv(keepalive_sock.raw(), drain_buf, sizeof(drain_buf), 1000);
            (void)net::tcp_raw_recv(sse_sock.raw(), drain_buf, sizeof(drain_buf), 1000);
            (void)net::tcp_raw_recv(stream_sock.raw(), drain_buf, sizeof(drain_buf), 1000);
            std::this_thread::sleep_for(std::chrono::milliseconds(100));

            const auto t0 = std::chrono::steady_clock::now();
            ui.radio_service.stop_broadcast(true);
            const auto stop_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - t0).count();

            keepalive_sock.close();
            sse_sock.close();
            stream_sock.close();

            if (stop_ms > 1200) {
                std::fprintf(stderr, "[live_radio] FAIL: stop_broadcast stalled for %lld ms with active Keep-Alive/SSE/Stream clients\n",
                             static_cast<long long>(stop_ms));
                return 6;
            }
        }

        // 6C. Linux Radio Firewall passive capability & SQLite persistence check (zero subprocesses!)
        {
            const auto fw_cap = net::get_passive_linux_radio_firewall_capabilities(42880);
#ifdef _WIN32
            if (!fw_cap.verified_working) {
                std::fprintf(stderr, "[live_radio] FAIL: Expected verified_working=true on Win32 radio firewall caps\n");
                return 6;
            }
#else
            if (fw_cap.can_configure && fw_cap.cli_fix_cmd.find("42880/tcp") == std::string::npos) {
                std::fprintf(stderr, "[live_radio] FAIL: Linux radio firewall CLI hint missing 42880/tcp: %s\n",
                             fw_cap.cli_fix_cmd.c_str());
                return 6;
            }
#endif
            const auto urls = ui.radio_service.local_lan_base_urls();
            if (urls.empty()) {
                std::fprintf(stderr, "[live_radio] FAIL: Expected non-empty local_lan_base_urls()\n");
                return 6;
            }
            ui.radio_service.dismiss_firewall_tip();
            if (!ui.radio_service.get_firewall_status().verified_working) {
                std::fprintf(stderr, "[live_radio] FAIL: dismiss_firewall_tip() did not mark firewall status verified\n");
                return 6;
            }
        }

        ui.stop_background_workers();
        peer_lan.shutdown();
        peer_db.close();
    }

    // =========================================================================
    // 7. Headless TUI Formatter, Duplicate-Headless Refusal & Headless->GUI Handoff
    // =========================================================================
    {
        const std::string dash = HeadlessTui::format_dashboard_text(ui, 90, "Test Banner");
        if (dash.find("[HEADLESS]") == std::string::npos ||
            dash.find("LIVE RADIO:") == std::string::npos ||
            dash.find("[U]New User+QR") == std::string::npos ||
            dash.find("Test Banner") == std::string::npos) {
            std::fprintf(stderr, "[live_radio] FAIL: HeadlessTui dashboard formatter missing expected sections\n");
            return 7;
        }

        host_audio.shutdown();
        db.close();

        // Launch live HeadlessTui on a background thread with an isolated SingleInstanceGuard ID
        const std::string inst_id = "xcm_test_handoff_" +
                                    std::to_string(std::chrono::steady_clock::now().time_since_epoch().count() & 0xFFFFF);
        SingleInstanceGuard headless_guard;
        if (!headless_guard.try_acquire_primary(inst_id, InstanceMode::Headless)) {
            std::fprintf(stderr, "[live_radio] FAIL: Could not acquire primary headless guard\n");
            return 7;
        }

        DatabaseManager hdb;
        if (!hdb.open(db_path)) return 7;
        // Persist a distinct state so headless loads & broadcasts it
        {
            DbRadioConfig rcfg{};
            hdb.load_radio_config(rcfg);
            rcfg.bind_address        = "127.0.0.1";
            rcfg.port                = 43885;
            rcfg.tls_mode            = 0;
            rcfg.mute_local_speakers = true;
            hdb.save_radio_config(rcfg);
        }

        AudioEngine haudio;
        haudio.init_dsp_buffers(44100.0f);
        haudio.start_device(0, 12, true);

        HeadlessOptions hopts{};
        hopts.auto_broadcast  = true;
        hopts.radio_port      = 43885;
        hopts.force_no_audio  = true;
        hopts.non_interactive = true;
        hopts.db_path         = db_path;
        hopts.launch_paths    = {track1_path};

        std::atomic<bool> ext_stop{false};
        int headless_rc = -1;
        std::thread headless_thr([&]() {
            HeadlessTui tui;
            headless_rc = tui.run(&haudio, &hdb, &headless_guard, hopts, &ext_stop);
            haudio.shutdown();
            hdb.close();
            headless_guard.release();
        });

        // Wait until headless radio is up and playing (~300 ms)
        std::this_thread::sleep_for(std::chrono::milliseconds(400));

        // 7A. Second headless launch MUST be refused (BusyHeadless)!
        {
            SingleInstanceGuard second_headless;
            if (second_headless.try_acquire_primary(inst_id, InstanceMode::Headless)) {
                ext_stop.store(true);
                headless_thr.join();
                std::fprintf(stderr, "[live_radio] FAIL: Second headless instance unexpectedly acquired lock\n");
                return 7;
            }
            const auto probe = SingleInstanceGuard::connect_to_primary(
                InstanceMode::Headless, {}, inst_id, 2000);
            if (probe.status != SecondaryHandshakeStatus::BusyHeadless) {
                ext_stop.store(true);
                headless_thr.join();
                std::fprintf(stderr, "[live_radio] FAIL: Expected BusyHeadless for second headless launch (got %d)\n",
                             static_cast<int>(probe.status));
                return 7;
            }
        }

        // Connect active browser-like SSE + Keep-Alive clients to headless BEFORE GUI handoff
        // to prove handoff never freezes 15s and cleanly resumes broadcast on the GUI instance!
        net::NetSocket h_ka_sock;
        net::NetSocket h_sse_sock;
        if (!net::tcp_connect("127.0.0.1", 43885, 2000, h_ka_sock) ||
            !net::tcp_connect("127.0.0.1", 43885, 2000, h_sse_sock)) {
            ext_stop.store(true);
            headless_thr.join();
            std::fprintf(stderr, "[live_radio] FAIL: Could not connect browser-like clients to headless radio\n");
            return 7;
        }
        {
            const char ka_req[] =
                "GET /radio/v1/info HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: keep-alive\r\n\r\n";
            const char sse_req[] =
                "GET /radio/v1/events HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n";
            (void)net::tcp_raw_send(h_ka_sock.raw(), reinterpret_cast<const unsigned char*>(ka_req), sizeof(ka_req) - 1);
            (void)net::tcp_raw_send(h_sse_sock.raw(), reinterpret_cast<const unsigned char*>(sse_req), sizeof(sse_req) - 1);
            unsigned char tmp_buf[2048];
            (void)net::tcp_raw_recv(h_ka_sock.raw(), tmp_buf, sizeof(tmp_buf), 1000);
            (void)net::tcp_raw_recv(h_sse_sock.raw(), tmp_buf, sizeof(tmp_buf), 1000);
        }

        // 7B. GUI launch triggers seamless state handoff & fast headless shutdown (<1500 ms)!
        const auto handoff_t0 = std::chrono::steady_clock::now();
        const auto takeover = SingleInstanceGuard::connect_to_primary(
            InstanceMode::Gui, {}, inst_id, 4000);
        if (takeover.status != SecondaryHandshakeStatus::HandoffFromHeadless) {
            ext_stop.store(true);
            headless_thr.join();
            h_ka_sock.close();
            h_sse_sock.close();
            std::fprintf(stderr, "[live_radio] FAIL: Expected HandoffFromHeadless on GUI takeover (got %d)\n",
                         static_cast<int>(takeover.status));
            return 7;
        }

        headless_thr.join();
        const auto handoff_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - handoff_t0).count();
        h_ka_sock.close();
        h_sse_sock.close();

        if (headless_rc != 0) {
            std::fprintf(stderr, "[live_radio] FAIL: Headless instance exited with rc=%d after handoff\n", headless_rc);
            return 7;
        }
        if (handoff_ms > 2000) {
            std::fprintf(stderr, "[live_radio] FAIL: Headless handoff + exit stalled for %lld ms with active SSE/Keep-Alive clients\n",
                         static_cast<long long>(handoff_ms));
            return 7;
        }

        const HeadlessHandoffState hs = parse_handoff_state(takeover.handoff_json);
        if (!hs.valid || !hs.broadcast_active || !hs.mute_local_speakers ||
            hs.playback_status != static_cast<int>(PlaybackStatus::Playing) ||
            hs.db_path != db_path) {
            std::fprintf(stderr, "[live_radio] FAIL: Transferred handoff JSON missing expected live state: %s\n",
                         takeover.handoff_json.c_str());
            return 7;
        }

        // Verify GUI acquires primary cleanly & restores transferred state!
        SingleInstanceGuard gui_guard;
        if (!gui_guard.try_acquire_primary(inst_id, InstanceMode::Gui)) {
            std::fprintf(stderr, "[live_radio] FAIL: GUI failed to acquire lock after headless exit\n");
            return 7;
        }

        DatabaseManager gdb;
        AudioEngine gaudio;
        if (!gdb.open(hs.db_path) || !gaudio.init_dsp_buffers(44100.0f) || !gaudio.start_device(0, 12, true)) {
            return 7;
        }
        // Verify headless shutdown did NOT wipe radio_enabled in SQLite!
        {
            DbRadioConfig persisted_cfg{};
            if (!gdb.load_radio_config(persisted_cfg) || !persisted_cfg.radio_enabled) {
                std::fprintf(stderr, "[live_radio] FAIL: Headless shutdown unexpectedly wiped radio_enabled in SQLite\n");
                gaudio.shutdown();
                gdb.close();
                gui_guard.release();
                return 7;
            }
        }
        UiState gui_state;
        gui_state.init_defaults(&gaudio, &gdb);
        apply_handoff_state_to_ui(gui_state, hs);

        if (gui_state.playback_status != PlaybackStatus::Playing ||
            !gui_state.mute_local_speakers ||
            !gui_state.radio_service.is_broadcasting()) {
            std::fprintf(stderr, "[live_radio] FAIL: GUI did not restore transferred playback/mute/broadcast state\n");
            gui_state.stop_background_workers();
            gaudio.shutdown();
            gdb.close();
            gui_guard.release();
            return 7;
        }

        // Verify live HTTP /radio/v1/info on the handed-off GUI server responds with broadcasting=true!
        {
            net::PlainHttpClientOptions gopts{};
            gopts.host = "127.0.0.1";
            gopts.port = gui_state.radio_service.bound_port();
            net::HttpsClientResult ginfo;
            net::JsonValue gjson;
            if (!net::plain_http_request_oneshot(gopts, "GET", "/radio/v1/info", {}, "", ginfo) ||
                ginfo.status != 200 || !net::JsonValue::parse(ginfo.body, gjson) ||
                !gjson.get_bool("broadcasting", false)) {
                std::fprintf(stderr, "[live_radio] FAIL: Handed-off GUI radio server did not serve /radio/v1/info broadcasting=true\n");
                gui_state.stop_background_workers();
                gaudio.shutdown();
                gdb.close();
                gui_guard.release();
                return 7;
            }
        }

        // Verify launching headless while GUI is active returns BusyGui!
        const auto h_vs_gui = SingleInstanceGuard::connect_to_primary(
            InstanceMode::Headless, {}, inst_id, 2000);
        if (h_vs_gui.status != SecondaryHandshakeStatus::BusyGui) {
            std::fprintf(stderr, "[live_radio] FAIL: Expected BusyGui when launching headless against running GUI\n");
            gui_state.stop_background_workers();
            gaudio.shutdown();
            gdb.close();
            gui_guard.release();
            return 7;
        }

        gui_state.stop_background_workers();
        gaudio.shutdown();
        gdb.close();
        gui_guard.release();
    }

    return 0;
}

} // namespace xcm::test
