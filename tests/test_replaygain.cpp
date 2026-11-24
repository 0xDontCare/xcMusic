#include "test_helpers.hpp"

#include "audio/audio_engine.hpp"
#include "audio/replaygain_scanner.hpp"
#include "db/database.hpp"
#include "db/library_scanner.hpp"
#include "ui/ui_state.hpp"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <thread>
#include <vector>

namespace xcm::test {

int run_suite_replaygain() {
    namespace fs = std::filesystem;
    std::error_code ec;
    TempDirGuard tmp("replaygain");
    const fs::path& tmp_dir = tmp.path();

    constexpr double kTwoPi = 6.28318530717958647692;

    // (a) EBU Tech 3341 Test #1: 997 Hz stereo sine across 44.1 kHz, 48 kHz & 96 kHz
    const int test_srs[] = {44100, 48000, 96000};
    for (int sr : test_srs) {
        const size_t n_frames = static_cast<size_t>(sr) * 2U;
        std::vector<float> buf(n_frames * 2U, 0.0f);

        // -23.0 dBFS peak stereo sine -> -23.00 LUFS -> ReplayGain 2.0 = +5.00 dB
        const double amp_23 = std::pow(10.0, -23.0 / 20.0);
        for (size_t i = 0; i < n_frames; ++i) {
            const float v = static_cast<float>(amp_23 * std::sin(kTwoPi * 997.0 * static_cast<double>(i) / sr));
            buf[2 * i]     = v;
            buf[2 * i + 1] = v;
        }
        xcm::ReplayGainTrackResult r23{};
        if (!xcm::ReplayGainScanner::analyze_pcm_buffer(buf.data(), n_frames, sr, r23) ||
            !r23.valid_loudness ||
            std::fabs(r23.integrated_lufs - (-23.0)) > 0.12 ||
            std::fabs(r23.track_gain_db - 5.0f) > 0.12f) {
            std::fprintf(stderr, "[FAIL] Phase 13 BS.1770-4 -23 LUFS calibration failed @ %d Hz (lufs=%.3f, gain=%.3f).\n",
                         sr, r23.integrated_lufs, r23.track_gain_db);
            return 1;
        }

        // -18.0 dBFS peak stereo sine -> -18.00 LUFS -> ReplayGain 2.0 = 0.00 dB
        const double amp_18 = std::pow(10.0, -18.0 / 20.0);
        for (size_t i = 0; i < n_frames; ++i) {
            const float v = static_cast<float>(amp_18 * std::sin(kTwoPi * 997.0 * static_cast<double>(i) / sr));
            buf[2 * i]     = v;
            buf[2 * i + 1] = v;
        }
        xcm::ReplayGainTrackResult r18{};
        if (!xcm::ReplayGainScanner::analyze_pcm_buffer(buf.data(), n_frames, sr, r18) ||
            !r18.valid_loudness ||
            std::fabs(r18.integrated_lufs - (-18.0)) > 0.12 ||
            std::fabs(r18.track_gain_db) > 0.12f) {
            std::fprintf(stderr, "[FAIL] Phase 13 BS.1770-4 -18 LUFS reference failed @ %d Hz (lufs=%.3f, gain=%.3f).\n",
                         sr, r18.integrated_lufs, r18.track_gain_db);
            return 1;
        }
    }

    // (b) Dual-Stage Gating (-70 LKFS absolute & -10 LU relative) + Digital Silence Safety
    {
        const int sr = 48000;
        const size_t loud_frames  = static_cast<size_t>(sr) * 2U;
        const size_t quiet_frames = static_cast<size_t>(sr) * 6U;
        std::vector<float> gated_buf((loud_frames + quiet_frames) * 2U, 0.0f);
        const double amp_14 = std::pow(10.0, -14.0 / 20.0);
        const double amp_35 = std::pow(10.0, -35.0 / 20.0);
        for (size_t i = 0; i < loud_frames; ++i) {
            const float v = static_cast<float>(amp_14 * std::sin(kTwoPi * 997.0 * static_cast<double>(i) / sr));
            gated_buf[2 * i]     = v;
            gated_buf[2 * i + 1] = v;
        }
        for (size_t i = 0; i < quiet_frames; ++i) {
            const float v = static_cast<float>(amp_35 * std::sin(kTwoPi * 997.0 * static_cast<double>(i) / sr));
            gated_buf[2 * (loud_frames + i)]     = v;
            gated_buf[2 * (loud_frames + i) + 1] = v;
        }
        xcm::ReplayGainTrackResult rg{};
        if (!xcm::ReplayGainScanner::analyze_pcm_buffer(gated_buf.data(), loud_frames + quiet_frames, sr, rg) ||
            !rg.valid_loudness ||
            rg.integrated_lufs < -14.5 || rg.integrated_lufs > -13.5) {
            std::fprintf(stderr, "[FAIL] Phase 13 -10 LU relative gate failed (expected ~ -14.0 LUFS, got %.3f LUFS).\n",
                         rg.integrated_lufs);
            return 1;
        }

        std::vector<float> silent_buf(48000U * 2U, 0.0f);
        xcm::ReplayGainTrackResult rsil{};
        if (!xcm::ReplayGainScanner::analyze_pcm_buffer(silent_buf.data(), 48000U, 48000, rsil) ||
            rsil.valid_loudness || std::fabs(rsil.track_gain_db) > 1e-4f) {
            std::fprintf(stderr, "[FAIL] Phase 13 digital silence -70 LKFS gate check failed.\n");
            return 1;
        }
    }

    // (c) 4x Oversampled Polyphase FIR True-Peak Detection (+3.0 dB inter-sample peak on Fs/4 @ pi/4)
    {
        const int sr = 48000;
        const size_t n_frames = 4096U;
        std::vector<float> tp_buf(n_frames * 2U, 0.0f);
        for (size_t i = 0; i < n_frames; ++i) {
            const float v = static_cast<float>(std::sin((kTwoPi * 0.25) * static_cast<double>(i) + (kTwoPi / 8.0)));
            tp_buf[2 * i]     = v;
            tp_buf[2 * i + 1] = v;
        }
        xcm::ReplayGainTrackResult rtp{};
        if (!xcm::ReplayGainScanner::analyze_pcm_buffer(tp_buf.data(), n_frames, sr, rtp) ||
            std::fabs(rtp.sample_peak - 0.7071f) > 0.01f ||
            rtp.true_peak < 0.985f) {
            std::fprintf(stderr, "[FAIL] Phase 13 4x True-Peak detection failed (sample=%.4f, true=%.4f).\n",
                         rtp.sample_peak, rtp.true_peak);
            return 1;
        }
    }

    // (d) True EBU R128 Multi-Track Album Pooling + Metadata Editor Async Flow + AudioEngine Sync + TagLib Persistence
    fs::path p13_dir = tmp_dir / "p13_rg";
    fs::create_directories(p13_dir, ec);
    std::string rg_loud_wav  = (p13_dir / "01_loud.wav").string();
    std::string rg_quiet_wav = (p13_dir / "02_quiet.wav").string();
    std::string rg_ext_wav   = (tmp_dir / "p13_untracked.wav").string();
    if (!write_calibrated_sine_wav(rg_loud_wav,  48000, 2000, 997.0, std::pow(10.0, -10.0 / 20.0)) ||
        !write_calibrated_sine_wav(rg_quiet_wav, 48000, 6000, 997.0, std::pow(10.0, -28.0 / 20.0)) ||
        !write_calibrated_sine_wav(rg_ext_wav,   44100, 1500, 997.0, std::pow(10.0, -12.0 / 20.0))) {
        std::fprintf(stderr, "[FAIL] Phase 13 failed to write calibrated test WAV files.\n");
        return 1;
    }

    const auto sync_batch = xcm::ReplayGainScanner::analyze_files_sync(
        {rg_loud_wav, rg_quiet_wav}, xcm::ReplayGainScanMode::TrackAndAlbum);
    if (sync_batch.succeeded_count != 2 || !sync_batch.album.valid ||
        std::fabs(sync_batch.tracks[0].track_gain_db - (-8.0f)) > 0.25f ||
        std::fabs(sync_batch.tracks[1].track_gain_db - (+10.0f)) > 0.25f ||
        std::fabs(sync_batch.album.album_gain_db - (-8.0f)) > 0.25f) {
        std::fprintf(stderr, "[FAIL] Phase 13 pooled EBU R128 Album Loudness check failed (t0=%.2f, t1=%.2f, alb=%.2f).\n",
                     sync_batch.tracks[0].track_gain_db, sync_batch.tracks[1].track_gain_db,
                     sync_batch.album.album_gain_db);
        return 1;
    }

    xcm::DatabaseManager p13_db;
    if (!p13_db.open(":memory:")) return 1;
    p13_db.add_library_folder(p13_dir.string());
    xcm::LibraryScanner p13_scan;
    if (p13_scan.scan_directories_sync(p13_db, {p13_dir.string()}) != 2) {
        std::fprintf(stderr, "[FAIL] Phase 13 DB scan did not index 2 calibrated WAV tracks.\n");
        return 1;
    }
    xcm::AudioEngine p13_audio;
    if (!p13_audio.init_dsp_buffers(44100.0f)) return 1;
    xcm::UiState p13_ui;
    p13_ui.init_defaults(&p13_audio, &p13_db);
    p13_ui.replaygain_enabled = true;
    p13_ui.shuffle_enabled    = true;

    int loud_idx = -1, quiet_idx = -1;
    for (int i = 0; i < static_cast<int>(p13_ui.all_tracks.size()); ++i) {
        if (p13_ui.all_tracks[i].filepath == fs::weakly_canonical(rg_loud_wav, ec).string()) loud_idx = i;
        if (p13_ui.all_tracks[i].filepath == fs::weakly_canonical(rg_quiet_wav, ec).string()) quiet_idx = i;
    }
    if (loud_idx < 0 || quiet_idx < 0) {
        std::fprintf(stderr, "[FAIL] Phase 13 could not locate calibrated tracks in UiState.\n");
        return 1;
    }
    p13_ui.queue_play_tracks({loud_idx, quiet_idx});

    auto wait_rg_done = [&](xcm::UiState& st) -> bool {
        for (int w = 0; w < 200; ++w) {
            st.poll_replaygain_scanner();
            if (!st.replaygain_scanner.is_scanning()) {
                st.poll_replaygain_scanner();
                return true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        return false;
    };

    p13_ui.open_metadata_editor({loud_idx, quiet_idx});
    p13_ui.metadata_editor_calculate_replaygain(xcm::ReplayGainScanMode::TrackOnly);
    if (!wait_rg_done(p13_ui) || !p13_ui.metadata_editor.batch_track_gains_pending) {
        std::fprintf(stderr, "[FAIL] Phase 13 async batch Calculate Track Gain failed.\n");
        return 1;
    }
    p13_ui.metadata_editor_calculate_replaygain(xcm::ReplayGainScanMode::AlbumOnly);
    if (!wait_rg_done(p13_ui) || !p13_ui.metadata_editor.has_calculated_album_peak) {
        std::fprintf(stderr, "[FAIL] Phase 13 async batch Calculate Album Gain failed.\n");
        return 1;
    }
    if (!p13_ui.metadata_editor_apply_save(xcm::MetadataSaveMode::Both)) {
        std::fprintf(stderr, "[FAIL] Phase 13 Save Both failed: %s\n", p13_ui.metadata_editor.error_msg.c_str());
        return 1;
    }

    const auto& trk_loud  = p13_ui.all_tracks[loud_idx];
    const auto& trk_quiet = p13_ui.all_tracks[quiet_idx];
    if (!trk_loud.has_track_gain || !trk_quiet.has_track_gain ||
        !trk_loud.has_album_gain || !trk_quiet.has_album_gain ||
        std::fabs(trk_loud.track_gain_db - (-8.0f)) > 0.30f ||
        std::fabs(trk_quiet.track_gain_db - (+10.0f)) > 0.30f ||
        std::fabs(trk_loud.album_gain_db - trk_quiet.album_gain_db) > 0.02f ||
        std::fabs(trk_loud.album_gain_db - (-8.0f)) > 0.30f) {
        std::fprintf(stderr, "[FAIL] Phase 13 saved batch gains mismatch (loud=%.2f/%.2f, quiet=%.2f/%.2f).\n",
                     trk_loud.track_gain_db, trk_loud.album_gain_db,
                     trk_quiet.track_gain_db, trk_quiet.album_gain_db);
        return 1;
    }
    p13_audio.render_dsp_block(512);
    const float expected_lin = std::pow(10.0f, trk_loud.track_gain_db / 20.0f);
    if (std::fabs(p13_audio.active_replaygain_linear() - expected_lin) > 0.04f) {
        std::fprintf(stderr, "[FAIL] Phase 13 AudioEngine immediate ReplayGain sync mismatch (got=%.4f, exp=%.4f).\n",
                     p13_audio.active_replaygain_linear(), expected_lin);
        return 1;
    }

    xcm::DbTrackRecord disk_loud{}, disk_quiet{};
    if (!xcm::LibraryScanner::scan_single_file(rg_loud_wav, disk_loud) ||
        !xcm::LibraryScanner::scan_single_file(rg_quiet_wav, disk_quiet) ||
        !disk_loud.has_track_gain || !disk_loud.has_album_gain ||
        !disk_quiet.has_track_gain || !disk_quiet.has_album_gain ||
        std::fabs(disk_loud.track_gain_db - (-8.0f)) > 0.30f ||
        std::fabs(disk_quiet.track_gain_db - (+10.0f)) > 0.30f) {
        std::fprintf(stderr, "[FAIL] Phase 13 TagLib REPLAYGAIN_* file persistence readback failed.\n");
        return 1;
    }

    // Untracked file rules
    const int ext_idx = p13_ui.enqueue_external_file(rg_ext_wav, false);
    if (ext_idx < 0) return 1;
    p13_ui.open_metadata_editor_single(ext_idx);
    p13_ui.metadata_editor_calculate_replaygain(xcm::ReplayGainScanMode::TrackOnly);
    if (!wait_rg_done(p13_ui) ||
        p13_ui.metadata_editor_apply_save(xcm::MetadataSaveMode::DatabaseOnly) ||
        p13_ui.metadata_editor_apply_save(xcm::MetadataSaveMode::Both) ||
        !p13_ui.metadata_editor_apply_save(xcm::MetadataSaveMode::FileOnly)) {
        std::fprintf(stderr, "[FAIL] Phase 13 untracked file ReplayGain save rules check failed.\n");
        return 1;
    }
    xcm::DbTrackRecord disk_ext{};
    if (!xcm::LibraryScanner::scan_single_file(rg_ext_wav, disk_ext) ||
        !disk_ext.has_track_gain || std::fabs(disk_ext.track_gain_db - (-6.0f)) > 0.30f) {
        std::fprintf(stderr, "[FAIL] Phase 13 untracked file ReplayGain writeback failed (gain=%.2f).\n",
                     disk_ext.track_gain_db);
        return 1;
    }

    // RFC 7845 Opus R128_*_GAIN Q7.8 round-trip
    const std::string q78_str = xcm::LibraryScanner::format_r128_q78_gain(-6.42f);
    float parsed_opus_rg = 0.0f;
    if (!xcm::LibraryScanner::parse_r128_q78_gain(q78_str, parsed_opus_rg) ||
        std::fabs(parsed_opus_rg - (-6.42f)) > 0.01f) {
        std::fprintf(stderr, "[FAIL] Phase 13 Opus R128 Q7.8 round-trip failed (q78=%s, parsed=%.4f).\n",
                     q78_str.c_str(), parsed_opus_rg);
        return 1;
    }

    // (e) Patch v0.7.2: Per-Album Grouping when selecting tracks across multiple albums or partial albums
    fs::path p13_multi_dir = tmp_dir / "p13_multi_albums";
    fs::path alpha_dir     = p13_multi_dir / "Album_Alpha";
    fs::path beta_dir      = p13_multi_dir / "Album_Beta";
    fs::create_directories(alpha_dir, ec);
    fs::create_directories(beta_dir, ec);

    std::string a1_wav = (alpha_dir / "alpha_01.wav").string();
    std::string a2_wav = (alpha_dir / "alpha_02.wav").string();
    std::string b1_wav = (beta_dir  / "beta_01.wav").string();
    std::string b2_wav = (beta_dir  / "beta_02.wav").string();

    if (!write_calibrated_sine_wav(a1_wav, 48000, 2000, 997.0, std::pow(10.0, -10.0 / 20.0)) ||
        !write_calibrated_sine_wav(a2_wav, 48000, 6000, 997.0, std::pow(10.0, -28.0 / 20.0)) ||
        !write_calibrated_sine_wav(b1_wav, 48000, 2000, 997.0, std::pow(10.0, -22.0 / 20.0)) ||
        !write_calibrated_sine_wav(b2_wav, 48000, 2000, 997.0, std::pow(10.0, -22.0 / 20.0))) {
        std::fprintf(stderr, "[FAIL] Phase 13 multi-album test WAV creation failed.\n");
        return 1;
    }

    xcm::DatabaseManager ma_db;
    if (!ma_db.open(":memory:")) return 1;
    ma_db.add_library_folder(p13_multi_dir.string());
    xcm::LibraryScanner ma_scan;
    if (ma_scan.scan_directories_sync(ma_db, {p13_multi_dir.string()}) != 4) {
        std::fprintf(stderr, "[FAIL] Phase 13 multi-album scan did not index 4 tracks.\n");
        return 1;
    }

    xcm::UiState ma_ui;
    ma_ui.init_defaults(nullptr, &ma_db);

    int idx_a1 = -1, idx_a2 = -1, idx_b1 = -1, idx_b2 = -1;
    for (int i = 0; i < static_cast<int>(ma_ui.all_tracks.size()); ++i) {
        const auto& fp = ma_ui.all_tracks[i].filepath;
        if (fp == fs::weakly_canonical(a1_wav, ec).string()) idx_a1 = i;
        if (fp == fs::weakly_canonical(a2_wav, ec).string()) idx_a2 = i;
        if (fp == fs::weakly_canonical(b1_wav, ec).string()) idx_b1 = i;
        if (fp == fs::weakly_canonical(b2_wav, ec).string()) idx_b2 = i;
    }
    if (idx_a1 < 0 || idx_a2 < 0 || idx_b1 < 0 || idx_b2 < 0) {
        std::fprintf(stderr, "[FAIL] Phase 13 multi-album track indices missing.\n");
        return 1;
    }

    ma_ui.open_metadata_editor({idx_a2, idx_b1});
    ma_ui.metadata_editor_calculate_replaygain(xcm::ReplayGainScanMode::AlbumOnly);
    if (!wait_rg_done(ma_ui) ||
        !ma_ui.metadata_editor.batch_album_gains_pending ||
        ma_ui.metadata_editor.album_gain_str[0] != '\0') {
        std::fprintf(stderr, "[FAIL] Phase 13 multi-album Calculate Album Gain did not enter per-album batch mode.\n");
        return 1;
    }
    if (!ma_ui.metadata_editor_apply_save(xcm::MetadataSaveMode::Both)) {
        std::fprintf(stderr, "[FAIL] Phase 13 multi-album Save Both failed: %s\n",
                     ma_ui.metadata_editor.error_msg.c_str());
        return 1;
    }

    const auto& ta1 = ma_ui.all_tracks[idx_a1];
    const auto& ta2 = ma_ui.all_tracks[idx_a2];
    const auto& tb1 = ma_ui.all_tracks[idx_b1];
    const auto& tb2 = ma_ui.all_tracks[idx_b2];
    if (!ta2.has_album_gain || !tb1.has_album_gain ||
        std::fabs(ta2.album_gain_db - (-8.0f)) > 0.30f ||
        std::fabs(tb1.album_gain_db - (+4.0f)) > 0.30f ||
        ta1.has_album_gain || tb2.has_album_gain) {
        std::fprintf(stderr, "[FAIL] Phase 13 multi-album independent gain check failed (a2=%.2f, b1=%.2f, a1_set=%d, b2_set=%d).\n",
                     ta2.album_gain_db, tb1.album_gain_db, ta1.has_album_gain ? 1 : 0, tb2.has_album_gain ? 1 : 0);
        return 1;
    }

    xcm::DbTrackRecord disk_a2{}, disk_b1{};
    if (!xcm::LibraryScanner::scan_single_file(a2_wav, disk_a2) ||
        !xcm::LibraryScanner::scan_single_file(b1_wav, disk_b1) ||
        !disk_a2.has_album_gain || !disk_b1.has_album_gain ||
        std::fabs(disk_a2.album_gain_db - (-8.0f)) > 0.30f ||
        std::fabs(disk_b1.album_gain_db - (+4.0f)) > 0.30f) {
        std::fprintf(stderr, "[FAIL] Phase 13 multi-album TagLib disk readback failed (a2=%.2f, b1=%.2f).\n",
                     disk_a2.album_gain_db, disk_b1.album_gain_db);
        return 1;
    }

    // Two tracks with "Unknown Album" must NEVER be pooled into one combined album
    ma_ui.all_tracks[idx_a1].album = "Unknown Album";
    ma_ui.all_tracks[idx_b2].album = "Unknown Album";
    ma_ui.open_metadata_editor({idx_a1, idx_b2});
    ma_ui.metadata_editor_calculate_replaygain(xcm::ReplayGainScanMode::AlbumOnly);
    if (!wait_rg_done(ma_ui) ||
        !ma_ui.metadata_editor.batch_album_gains_pending ||
        std::fabs(ma_ui.metadata_editor.calculated_album_gains[idx_a1] - (-8.0f)) > 0.30f ||
        std::fabs(ma_ui.metadata_editor.calculated_album_gains[idx_b2] - (+4.0f)) > 0.30f) {
        std::fprintf(stderr, "[FAIL] Phase 13 untagged/Unknown-Album tracks were erroneously pooled together.\n");
        return 1;
    }

    std::printf("  [OK] Phase 13 ReplayGain 2.0 Scanner (BS.1770-4 K-Weighting, -70/-10 Gates, 4x True Peak, Per-Album Pooling, TagLib/R128 & Live Audio Sync)\n");
    return 0;
}

} // namespace xcm::test
