#include "audio/audio_engine.hpp"
#include "audio/replaygain_scanner.hpp"
#include "autodj/autodj_types.h"
#include "autodj/indexer.hpp"
#include "autodj/planner.hpp"
#include "db/database.hpp"
#include "db/library_scanner.hpp"
#include "mpris/mpris_service.h"
#include "ui/app_window.hpp"

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sys/stat.h>
#include <thread>
#include <unordered_set>
#include <fftw3.h>
#include <rubberband/RubberBandStretcher.h>
#include <taglib/fileref.h>
#include <taglib/tag.h>

namespace {

bool write_test_wav_file(const std::string& path,
                         int sample_rate,
                         int duration_ms,
                         float target_bpm = 120.0f,
                         bool minor_key = true) {
    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    if (!ofs.is_open()) return false;

    const int channels = 2;
    const int bits_per_sample = 16;
    const int num_frames = (sample_rate * duration_ms) / 1000;
    const uint32_t data_bytes = static_cast<uint32_t>(num_frames * channels * (bits_per_sample / 8));
    const uint32_t riff_size  = 36 + data_bytes;
    const uint32_t byte_rate  = static_cast<uint32_t>(sample_rate * channels * (bits_per_sample / 8));
    const uint16_t block_align = static_cast<uint16_t>(channels * (bits_per_sample / 8));
    const uint32_t fmt_size   = 16;
    const uint16_t audio_fmt  = 1; // PCM
    const uint16_t ch16       = static_cast<uint16_t>(channels);
    const uint32_t sr32       = static_cast<uint32_t>(sample_rate);
    const uint16_t bps16      = static_cast<uint16_t>(bits_per_sample);

    ofs.write("RIFF", 4);
    ofs.write(reinterpret_cast<const char*>(&riff_size), 4);
    ofs.write("WAVEfmt ", 8);
    ofs.write(reinterpret_cast<const char*>(&fmt_size), 4);
    ofs.write(reinterpret_cast<const char*>(&audio_fmt), 2);
    ofs.write(reinterpret_cast<const char*>(&ch16), 2);
    ofs.write(reinterpret_cast<const char*>(&sr32), 4);
    ofs.write(reinterpret_cast<const char*>(&byte_rate), 4);
    ofs.write(reinterpret_cast<const char*>(&block_align), 2);
    ofs.write(reinterpret_cast<const char*>(&bps16), 2);
    ofs.write("data", 4);
    ofs.write(reinterpret_cast<const char*>(&data_bytes), 4);

    constexpr float kTwoPi = 6.2831853071795864769f;
    const float beat_period_sec = 60.0f / std::max(60.0f, target_bpm);
    const float total_sec       = static_cast<float>(duration_ms) / 1000.0f;

    // A minor (A3=220, C4=261.63, E4=329.63 -> 8A) vs C major (C4=261.63, E4=329.63, G4=392.00 -> 8B)
    const float f_root  = minor_key ? 220.00f : 261.63f;
    const float f_third = minor_key ? 261.63f : 329.63f;
    const float f_fifth = minor_key ? 329.63f : 392.00f;

    for (int i = 0; i < num_frames; ++i) {
        float t = static_cast<float>(i) / static_cast<float>(sample_rate);
        float rel_pos = t / std::max(0.1f, total_sec);

        int   beat_idx   = static_cast<int>(t / beat_period_sec);
        float beat_phase = std::fmod(t, beat_period_sec);
        bool  is_downbeat = ((beat_idx % 4) == 0);

        // Kick + percussive click at each beat onset (stronger on Bar Beat 1 for 4-phase downbeat lock)
        float kick_env = std::exp(-beat_phase * 28.0f) * (is_downbeat ? 1.0f : 0.65f);
        float kick_sig = std::sin(kTwoPi * (65.0f + 55.0f * kick_env) * beat_phase) * kick_env;
        float click_env = std::exp(-beat_phase * 140.0f) * (is_downbeat ? 0.55f : 0.35f);
        float click_sig = std::sin(kTwoPi * 2200.0f * beat_phase) * click_env;

        // Harmonic triad pad + structural envelope (Intro -> Body/Drop -> Outro)
        float sec_gain = (rel_pos < 0.25f) ? 0.45f : ((rel_pos < 0.72f) ? 1.0f : 0.40f);
        float harm = 0.50f * std::sin(kTwoPi * f_root * t) +
                     0.30f * std::sin(kTwoPi * f_third * t) +
                     0.25f * std::sin(kTwoPi * f_fifth * t) +
                     0.15f * std::sin(kTwoPi * (f_root * 2.0f) * t);

        // Center-panned harmonic vocal-band (520 Hz + 1040 Hz) during middle Body section
        float vocal_mid = 0.0f;
        float side_diff = 0.0f;
        if (rel_pos >= 0.28f && rel_pos <= 0.68f) {
            vocal_mid = 0.35f * std::sin(kTwoPi * (f_root * 2.0f) * t) +
                        0.20f * std::sin(kTwoPi * (f_fifth * 2.0f) * t);
        } else {
            side_diff = 0.20f * std::sin(kTwoPi * (f_third * 2.0f) * t);
        }

        float mid_val = (0.48f * kick_sig + 0.18f * click_sig + 0.34f * sec_gain * harm + vocal_mid);
        float l_val   = std::clamp(mid_val + side_diff, -0.98f, 0.98f);
        float r_val   = std::clamp(mid_val - side_diff, -0.98f, 0.98f);

        int16_t sample_l = static_cast<int16_t>(l_val * 24000.0f);
        int16_t sample_r = static_cast<int16_t>(r_val * 24000.0f);
        ofs.write(reinterpret_cast<const char*>(&sample_l), 2);
        ofs.write(reinterpret_cast<const char*>(&sample_r), 2);
    }
    return ofs.good();
}

int run_headless_verification() {
    std::printf("[xcMusic] Running subsystem & library verification...\n");

    // 1. Verify SQLite3 WAL schema, Multi-Threaded LibraryScanner, TagLib UTF-8, Playlists & .m3u8
    xcm::DatabaseManager db;
    if (!db.open(":memory:")) {
        std::fprintf(stderr, "[FAIL] SQLite3 in-memory database initialization failed.\n");
        return 1;
    }

    namespace fs = std::filesystem;
    std::error_code ec;
    fs::path tmp_dir = fs::temp_directory_path(ec) / "xcmusic_phase3_verify";
    fs::remove_all(tmp_dir, ec);
    fs::create_directories(tmp_dir, ec);
    std::string wav1 = (tmp_dir / "01_Test_Track_Alpha.wav").string();
    std::string wav2 = (tmp_dir / "02_Test_Track_Beta.wav").string();
    std::string wav3 = (tmp_dir / "03_Test_Track_Gamma.wav").string();
    std::string fake_mp3 = (tmp_dir / "99_Corrupted_Fake.mp3").string();
    write_test_wav_file(wav1, 44100, 8000, 120.0f, true);  // 8s, 120 BPM, A minor (8A)
    write_test_wav_file(wav2, 44100, 8500, 124.0f, false); // 8.5s, 124 BPM, C major (8B)
    write_test_wav_file(wav3, 48000, 8000, 126.0f, true);  // 8s @ 48 kHz (tests 44.1 kHz resampler), 126 BPM

    // Write a non-audio text file disguised with a .mp3 extension to verify magic-byte rejection
    {
        std::ofstream bad_ofs(fake_mp3, std::ios::binary | std::ios::trunc);
        bad_ofs << "NOT_AN_AUDIO_FILE_MAGIC_SIGNATURE_TEST_1234567890";
    }
    if (xcm::TrackDecoder::probe_magic_signature(fake_mp3).format != xcm::AudioCodecFormat::Unknown ||
        xcm::TrackDecoder::probe_magic_signature(wav1).format != xcm::AudioCodecFormat::Wav) {
        std::fprintf(stderr, "[FAIL] Phase 4.5 magic byte signature probing failed.\n");
        return 1;
    }

    {
        TagLib::FileRef f1(wav1.c_str());
        if (!f1.isNull() && f1.tag()) {
            f1.tag()->setTitle(TagLib::String("Čudna šuma (夜の曲)", TagLib::String::UTF8));
            f1.tag()->setArtist(TagLib::String("Кино & Đorđe", TagLib::String::UTF8));
            f1.tag()->setAlbum(TagLib::String("Discovery Phase 3", TagLib::String::UTF8));
            f1.tag()->setGenre(TagLib::String("Electronic", TagLib::String::UTF8));
            f1.tag()->setYear(2026);
            f1.tag()->setTrack(2);
            f1.save();
        }
        TagLib::FileRef f2(wav2.c_str());
        if (!f2.isNull() && f2.tag()) {
            f2.tag()->setTitle(TagLib::String("Aerodynamic", TagLib::String::UTF8));
            f2.tag()->setArtist(TagLib::String("Daft Punk", TagLib::String::UTF8));
            f2.tag()->setAlbum(TagLib::String("Homework", TagLib::String::UTF8));
            f2.tag()->setGenre(TagLib::String("House", TagLib::String::UTF8));
            f2.tag()->setYear(2001);
            f2.tag()->setTrack(1);
            f2.save();
        }
        TagLib::FileRef f3(wav3.c_str());
        if (!f3.isNull() && f3.tag()) {
            f3.tag()->setTitle(TagLib::String("Veridis Quo", TagLib::String::UTF8));
            f3.tag()->setArtist(TagLib::String("Daft Punk", TagLib::String::UTF8));
            f3.tag()->setAlbum(TagLib::String("Homework", TagLib::String::UTF8));
            f3.tag()->setGenre(TagLib::String("House", TagLib::String::UTF8));
            f3.tag()->setYear(2001);
            f3.tag()->setTrack(3);
            f3.save();
        }
    }

    db.add_library_folder(tmp_dir.string());
    xcm::LibraryScanner scanner;
    size_t scanned_count = scanner.scan_directories_sync(db, {tmp_dir.string()});
    auto db_tracks = db.load_all_tracks();
    if (scanned_count != 3 || db_tracks.size() != 3 || scanner.files_rejected() < 1) {
        std::fprintf(stderr, "[FAIL] Phase 3/4.5 LibraryScanner failed to index valid WAVs or reject fake MP3 (indexed=%zu, rejected=%zu).\n",
                     db_tracks.size(), scanner.files_rejected());
        return 1;
    }

    // Verify rating update, play history, SQLite playlists, and .m3u8 export/import
    db.update_track_rating(db_tracks[0].track_id, 5);
    db.record_play_history(db_tracks[0].track_id, false);
    int64_t pl_id = db.create_playlist("Phase 3 Verification Mix");
    db.save_playlist_tracks(pl_id, {db_tracks[0].track_id, db_tracks[1].track_id});
    std::string m3u_file = (tmp_dir / "verify.m3u8").string();
    bool m3u_exported = xcm::DatabaseManager::export_m3u8(m3u_file, db_tracks);
    auto m3u_imported = xcm::DatabaseManager::import_m3u8(m3u_file);
    if (!m3u_exported || m3u_imported.size() != db_tracks.size()) {
        std::fprintf(stderr, "[FAIL] Phase 3 .m3u8 export/import verification failed.\n");
        return 1;
    }

    std::printf("  [OK] Phase 3 SQLite3 WAL + TagLib Scanner (%zu valid tracks indexed, %zu fake file rejected, 1 playlist, .m3u8 I/O)\n",
                db_tracks.size(), scanner.files_rejected());

    // 1B. Verify Phase 5 (Milestone 5.1 — Offline MIR Indexer & Milestone 5.2 — Graph Pathfinder)
    xcm::MirIndexer mir_indexer;
    size_t mir_analyzed = mir_indexer.analyze_pending_sync(db, true);
    auto mir_records = db.load_all_mir_analyses();
    if (mir_analyzed != 3 || mir_records.size() != 3 || mir_indexer.realtime_speed_factor() < 20.0) {
        std::fprintf(stderr, "[FAIL] Phase 5 Milestone 5.1 MIR Indexer failed (analyzed=%zu, records=%zu, speed=%.1fx RT).\n",
                     mir_analyzed, mir_records.size(), mir_indexer.realtime_speed_factor());
        return 1;
    }

    for (const auto& mrec : mir_records) {
        if (mrec.status != 1 || mrec.mir_version < xcm::kCurrentMirVersion ||
            mrec.beat_timestamps.size() < 8 ||
            mrec.beat_timestamps.size() != mrec.is_downbeat.size() ||
            mrec.cues.size() < 2 || mrec.camelot_key >= 24 ||
            mrec.nominal_bpm < 85.0f || mrec.nominal_bpm > 176.0f ||
            mrec.waveform_rgb.size() != xcm::kMirWaveformBins * 3 ||
            mrec.arousal < 0.0f || mrec.arousal > 1.0f ||
            mrec.valence < 0.0f || mrec.valence > 1.0f) {
            std::fprintf(stderr, "[FAIL] Phase 5 Milestone 5.1 invalid MIR descriptor for track 0x%llx (ver=%d, bpm=%.1f, beats=%zu, cues=%zu, wf=%zu).\n",
                         static_cast<unsigned long long>(mrec.track_id), mrec.mir_version,
                         mrec.nominal_bpm, mrec.beat_timestamps.size(), mrec.cues.size(), mrec.waveform_rgb.size());
            return 1;
        }
        bool any_wf_nonzero = false;
        for (uint8_t b : mrec.waveform_rgb) {
            if (b > 0) { any_wf_nonzero = true; break; }
        }
        if (!any_wf_nonzero) {
            std::fprintf(stderr, "[FAIL] Phase 9 MIR multi-band waveform_rgb is all zeros for track 0x%llx.\n",
                         static_cast<unsigned long long>(mrec.track_id));
            return 1;
        }
        // Verify downbeat alignment on extracted cues
        for (const auto& cue : mrec.cues) {
            if (cue.beat_index >= mrec.is_downbeat.size() || mrec.is_downbeat[cue.beat_index] == 0) {
                std::fprintf(stderr, "[FAIL] Phase 5 Milestone 5.1 cue at beat %u is not aligned to a downbeat.\n",
                             cue.beat_index);
                return 1;
            }
        }
    }

    // Verify 48kHz -> 44.1kHz stereo resampler directly
    {
        std::vector<float> src_48k(48000 * 2, 0.25f);
        std::vector<float> dst_44k;
        xcm::MirIndexer::resample_stereo_to_44k1(src_48k.data(), 48000, 48000, dst_44k);
        if (dst_44k.size() != 44100 * 2) {
            std::fprintf(stderr, "[FAIL] Phase 5 48kHz -> 44.1kHz stereo resampler frame count mismatch (%zu).\n",
                         dst_44k.size() / 2);
            return 1;
        }
    }

    std::printf("  [OK] Phase 5.1 AutoDJ Offline MIR Indexer (%zu tracks, STFT/ODF/Ellis DP/Foote SSM/Vocal/Krumhansl, %.0fx real-time/core)\n",
                mir_analyzed, mir_indexer.realtime_speed_factor());

    // Milestone 5.2: Verify Pairwise Cost Matrix, Camelot Torus, Tabu FIFO Eviction & 500-Song / 100-Step Beam Search
    {
        int8_t shift = 0;
        if (std::fabs(xcm::AutoDjPlanner::compute_harmonic_distance(7, 7, 120.0f, 120.0f, &shift) - 0.0f) > 1e-4f ||
            std::fabs(xcm::AutoDjPlanner::compute_harmonic_distance(7, 8, 120.0f, 120.0f, &shift) - 0.15f) > 1e-4f ||
            std::fabs(xcm::AutoDjPlanner::compute_harmonic_distance(7, 19, 120.0f, 120.0f, &shift) - 0.15f) > 1e-4f ||
            std::fabs(xcm::AutoDjPlanner::compute_harmonic_distance(7, 2, 120.0f, 120.0f, &shift) - 0.35f) > 1e-4f ||
            shift == 0 ||
            std::fabs(xcm::AutoDjPlanner::compute_harmonic_distance(7, 1, 120.0f, 120.0f, &shift) - 1.5f) > 1e-4f) {
            std::fprintf(stderr, "[FAIL] Phase 5.2 Camelot torus harmonic distance verification failed.\n");
            return 1;
        }

        // Build a synthetic 500-song library in memory per _temp/AutoDJ_Spec.md Section 8 Milestone 3
        std::vector<xcm::PlannerTrackNode> sim_pool;
        sim_pool.reserve(500);
        for (uint64_t i = 0; i < 500; ++i) {
            xcm::PlannerTrackNode n;
            n.track_id           = 10000ULL + i;
            n.title              = "SimTrack_" + std::to_string(i);
            n.artist             = "SimArtist_" + std::to_string(i % 45);
            n.album              = "SimAlbum_" + std::to_string(i % 80);
            n.artist_hash        = static_cast<uint32_t>(100U + (i % 45));
            n.album_hash         = static_cast<uint32_t>(500U + (i % 80));
            n.duration_sec       = 210.0;
            n.nominal_bpm        = 118.0f + static_cast<float>(i % 16) * 0.8f;
            n.global_camelot_key = static_cast<uint8_t>(i % 24);
            n.global_energy      = 0.18f + 0.72f * static_cast<float>((i * 37) % 100) / 100.0f;
            n.vocal_activity     = 0.10f + 0.50f * static_cast<float>((i * 13) % 100) / 100.0f;
            n.arousal            = static_cast<float>((i * 29) % 100) / 100.0f;
            n.valence            = static_cast<float>((i * 43) % 100) / 100.0f;
            n.mir_status         = 1;
            n.mir_version        = xcm::kCurrentMirVersion;
            const double beat_sec = 60.0 / static_cast<double>(n.nominal_bpm);
            auto add_sim_cue = [&](SectionType role, double rel_t, uint8_t bars) {
                CuePoint c{};
                c.timestamp_sec      = n.duration_sec * rel_t;
                c.beat_index         = static_cast<uint32_t>(std::round(c.timestamp_sec / beat_sec)) & ~3U;
                c.type               = role;
                c.phrase_length_bars = bars;
                c.camelot_key        = n.global_camelot_key % 24;
                c.rms_low            = 0.35f * n.global_energy;
                c.rms_mid            = 0.45f * n.global_energy;
                c.rms_high           = 0.20f * n.global_energy;
                c.vocal_activity     = (role == SEC_INTRO || role == SEC_OUTRO) ? (n.vocal_activity * 0.5f) : n.vocal_activity;
                for (int m = 0; m < 13; ++m) {
                    c.mfcc_mean[m] = (m == 0) ? 2.5f : (0.1f * static_cast<float>(((i + m) % 7) - 3));
                }
                n.cues.push_back(c);
            };
            add_sim_cue(SEC_INTRO, 0.10, 8);
            add_sim_cue(SEC_BODY,  0.30, 16);
            add_sim_cue(SEC_DROP,  0.65, 16);
            add_sim_cue(SEC_OUTRO, 0.82, 8);
            sim_pool.push_back(std::move(n));
        }

        xcm::AutoDjPlanner sim_planner;
        sim_planner.set_track_pool(std::move(sim_pool));

        std::unordered_set<uint64_t> visited_100;
        uint64_t cur_tid = 10000ULL;
        visited_100.insert(cur_tid);

        for (int step = 0; step < 100; ++step) {
            auto plan_res = sim_planner.plan_next_transition(cur_tid, true, false);
            if (!plan_res.valid ||
                plan_res.command.incoming_track_id == 0 ||
                plan_res.selected_beam_path.size() < 4 ||
                visited_100.count(plan_res.command.incoming_track_id) > 0) {
                std::fprintf(stderr, "[FAIL] Phase 5.2 500-song Beam Search simulation failed or repeated track at step %d.\n",
                             step);
                return 1;
            }
            cur_tid = plan_res.command.incoming_track_id;
            visited_100.insert(cur_tid);
        }

        // Also verify 90% Tabu saturation FIFO eviction (25% oldest evicted) on a 10-track pool over 25 transitions
        std::vector<xcm::PlannerTrackNode> small_pool(
            sim_planner.nodes().begin(), sim_planner.nodes().begin() + 10);
        sim_planner.set_track_pool(std::move(small_pool));
        sim_planner.reset_session();
        cur_tid = 10000ULL;
        for (int step = 0; step < 25; ++step) {
            auto plan_res = sim_planner.plan_next_transition(cur_tid, true, true);
            if (!plan_res.valid || plan_res.command.incoming_track_id == cur_tid || sim_planner.tabu_size() >= 10) {
                std::fprintf(stderr, "[FAIL] Phase 5.2 90%% Tabu saturation FIFO eviction failed at step %d (tabu_size=%zu).\n",
                             step, sim_planner.tabu_size());
                return 1;
            }
            cur_tid = plan_res.command.incoming_track_id;
        }
    }
    std::printf("  [OK] Phase 5.2 AutoDJ Graph Pathfinder (Depth-3 Width-8 Beam Search, 500-song -> 100-track zero-repeat sim, Tabu FIFO)\n");

    // 2. Verify Audio Engine DSP SPSC ring buffers, Dual-Deck LR4 Crossovers, 10-band EQ, Micro Fade & FFTW3f Analyzer
    xcm::AudioEngine audio;
    if (!audio.init_dsp_buffers(44100.0f)) {
        std::fprintf(stderr, "[FAIL] AudioEngine DSP buffers initialization failed.\n");
        return 1;
    }
    if (!audio.load_track(wav1, 124.0f, 8, 1.2, true) ||
        !audio.load_deck_b(wav2, 126.0f, 8, 1.5)) {
        std::fprintf(stderr, "[FAIL] AudioEngine modular codec backend failed to open test WAV files.\n");
        return 1;
    }
    if (audio.load_track(fake_mp3, 120.0f, 8, 1.0, true)) {
        std::fprintf(stderr, "[FAIL] AudioEngine should reject unplayable fake MP3 without falling back to synth.\n");
        return 1;
    }
    // Reload wav1 after testing rejection
    audio.load_track(wav1, 124.0f, 8, 1.2, true);
    xcm_eq10_set_band_gain(&audio.master_eq(), 0, 3.5f);
    xcm_eq10_set_band_gain(&audio.master_eq(), 9, 2.5f);
    audio.set_volume_pan(85.0f, 0.0f);
    audio.set_crossfade(0.50f, true); // Test Dual-Deck LR4 Bass-Swap midpoint

    size_t total_rendered = 0;
    for (int b = 0; b < 8; ++b) {
        total_rendered += audio.render_dsp_block(512);
    }
    audio.set_crossfade(0.0f, false);

    float bars_64[64]    = {0.0f};
    float peaks_64[64]   = {0.0f};
    float scope_256[256] = {0.0f};
    bool fft_ok = audio.update_visualizer(bars_64, peaks_64, scope_256, 0.5f, 0.016);
    if (total_rendered != 4096 || !fft_ok) {
        std::fprintf(stderr, "[FAIL] AudioEngine DSP block rendering or FFT visualizer failed.\n");
        return 1;
    }
    std::printf("  [OK] Phase 2 AudioEngine (Modular ICodecBackend, Micro Fade-In/Out, LR4 Crossover, 10-Band EQ, %zu PCM frames)\n",
                total_rendered);

    // 2.5 Verify Phase 6 AutoDJ Real-Time Dual-Deck Mixing Engine (LR4, RubberBand, BeatLooper 5ms Splice, Dub Echo, T1-T4)
    {
        // (a) Verify Click-Free BeatLooper 5 ms (220-sample @ 44.1 kHz) raised-cosine splice continuity
        constexpr size_t kTestFrames = 22050;
        std::vector<float> test_wave(kTestFrames * 2, 0.0f);
        for (size_t i = 0; i < kTestFrames; ++i) {
            double t = static_cast<double>(i) / 44100.0;
            float s = static_cast<float>(0.6 * std::sin(2.0 * 3.14159265358979323846 * 220.0 * t) +
                                         0.25 * std::cos(2.0 * 3.14159265358979323846 * 550.0 * t));
            test_wave[2 * i]     = s;
            test_wave[2 * i + 1] = 0.85f * s;
        }
        xcm::BeatLooper looper;
        if (!looper.capture_from_stereo_buffer(test_wave.data(), kTestFrames, 44100.0f, 1000, 8192) ||
            looper.splice_frames() != 220) {
            std::fprintf(stderr, "[FAIL] Phase 6 BeatLooper 5ms (220-sample) capture failed.\n");
            return 1;
        }
        const size_t read_total = looper.loop_frames() * 2 + 512;
        std::vector<float> looped_out(read_total * 2, 0.0f);
        looper.read_loop_frames(looped_out.data(), read_total);
        if (looper.iteration_count() < 2) {
            std::fprintf(stderr, "[FAIL] Phase 6 BeatLooper did not advance iteration count across wrap.\n");
            return 1;
        }
        // Check sample-to-sample step across the wrap boundary (at index looper.loop_frames())
        size_t wrap_idx = looper.loop_frames();
        float wrap_step_l = std::fabs(looped_out[2 * wrap_idx] - looped_out[2 * (wrap_idx - 1)]);
        if (wrap_step_l > 0.12f) {
            std::fprintf(stderr, "[FAIL] Phase 6 BeatLooper wrap boundary discontinuity too large (%.4f).\n", wrap_step_l);
            return 1;
        }

        // (b) Verify Beat-Synced Dub Echo Freeze-Out (3/4 beat delay + sweeping HPF 60Hz -> 1.2kHz)
        xcm_dub_echo_t dub_echo{};
        if (!xcm_dub_echo_init(&dub_echo, 44100.0f, 65536)) {
            std::fprintf(stderr, "[FAIL] Phase 6 xcm_dub_echo_init failed.\n");
            return 1;
        }
        std::vector<float> echo_buf(4096 * 2, 0.0f);
        for (size_t i = 0; i < 2048; ++i) {
            echo_buf[2 * i]     = test_wave[2 * i];
            echo_buf[2 * i + 1] = test_wave[2 * i + 1];
        }
        // Feed dry signal for 2048 frames (delay = 0.04s = 1764 frames)
        xcm_dub_echo_process_stereo(&dub_echo, echo_buf.data(), 2048, 0.04f, 0.68f, 180.0f, 1.0f, 0.75f);
        // Mute dry signal (dry_gain = 0.0f) and verify wet feedback echo tail rings out cleanly
        xcm_dub_echo_process_stereo(&dub_echo, &echo_buf[2048 * 2], 2048, 0.04f, 0.68f, 950.0f, 0.0f, 0.85f);
        float tail_energy = 0.0f;
        float max_peak    = 0.0f;
        for (size_t i = 2048 * 2; i < 4096 * 2; ++i) {
            float v = std::fabs(echo_buf[i]);
            tail_energy += v * v;
            max_peak = std::max(max_peak, v);
        }
        xcm_dub_echo_free(&dub_echo);
        if (tail_energy < 1e-3f || max_peak > 1.05f) {
            std::fprintf(stderr, "[FAIL] Phase 6 Dub Echo Freeze-Out tail energy/saturation check failed (E=%.5f, peak=%.3f).\n",
                         tail_energy, max_peak);
            return 1;
        }

        // (c) Verify T1-T4 template envelopes & live Dual-Deck transition + promotion in AudioEngine
        float ga_l = 0.0f, ga_m = 0.0f, ga_h = 0.0f;
        float gb_l = 0.0f, gb_m = 0.0f, gb_h = 0.0f;
        float hpf_fc = 0.0f, edry = 0.0f, ewet = 0.0f, efb = 0.0f;
        xcm::AutoDjMixer::compute_template_envelope(
            TRANS_T1_PHRASE_BLEND_BASS_SWAP, 0.50f, 32,
            ga_l, ga_m, ga_h, gb_l, gb_m, gb_h, hpf_fc, edry, ewet, efb
        );
        if (std::fabs(ga_l - 0.5f) > 0.05f || std::fabs(gb_l - 0.5f) > 0.05f ||
            std::fabs(ga_m - 0.7071f) > 0.02f || std::fabs(gb_m - 0.7071f) > 0.02f) {
            std::fprintf(stderr, "[FAIL] Phase 6 T1 midpoint Bass-Swap & equal-power envelope check failed.\n");
            return 1;
        }

        xcm::AutoDjMixer::compute_template_envelope(
            TRANS_T2_INTRO_BEAT_LOOP_ROLL, 0.0f, 32,
            ga_l, ga_m, ga_h, gb_l, gb_m, gb_h, hpf_fc, edry, ewet, efb
        );
        if (std::fabs(hpf_fc - 800.0f) > 1.0f) {
            std::fprintf(stderr, "[FAIL] Phase 6 T2 initial HPF cutoff check failed (%.1f Hz).\n", hpf_fc);
            return 1;
        }

        xcm::AutoDjMixer::compute_template_envelope(
            TRANS_T4_DUB_ECHO_FREEZE_OUT, 0.75f, 8,
            ga_l, ga_m, ga_h, gb_l, gb_m, gb_h, hpf_fc, edry, ewet, efb
        );
        if (edry > 1e-4f || ewet <= 0.1f || gb_l < 0.95f) {
            std::fprintf(stderr, "[FAIL] Phase 6 T4 Dub Echo post-downbeat dry mute / drop check failed.\n");
            return 1;
        }

        // Run a live scheduled T3 Harmonic Pitch Bridge transition in AudioEngine and verify Deck B -> Deck A promotion
        audio.load_track(wav2, 200.0f, 8, 1.5, true);
        audio.load_deck_b(wav1, 196.0f, 1, 1.2);
        TransitionCommand t3_cmd{};
        t3_cmd.template_id        = TRANS_T3_HARMONIC_PITCH_BRIDGE;
        t3_cmd.overlap_bars       = 1;
        t3_cmd.semitone_shift     = 1; // +100 cents pitch bridge
        t3_cmd.out_cue.timestamp_sec = 0.05;
        t3_cmd.in_cue.timestamp_sec  = 0.0;
        audio.set_autodj_enabled(true);
        audio.schedule_autodj_transition(t3_cmd, true);

        bool promoted = false;
        for (int step = 0; step < 120; ++step) {
            audio.render_dsp_block(512);
            if (audio.consume_autodj_transition_completed()) {
                promoted = true;
                break;
            }
        }
        if (!promoted || !audio.autodj_telemetry().post_glide_active) {
            std::fprintf(stderr, "[FAIL] Phase 6 automated T3 transition promotion or 4-bar post-glide failed.\n");
            return 1;
        }
        audio.set_autodj_enabled(false);
        audio.load_track(wav1, 124.0f, 8, 1.2, true);

        // (d) Verify real lossless FLAC tracks from /home/extreme/Music (or scratch sample) if available
        std::vector<std::string> real_flac_files;
        const std::vector<std::string> real_music_dirs = {
            "/home/extreme/Music",
            "/home/extreme/.gemini/antigravity/brain/cdcd064d-1ddd-4ace-b45e-93cd58721234/scratch/music_sample"
        };
        for (const auto& mdir : real_music_dirs) {
            if (!fs::exists(mdir, ec) || !fs::is_directory(mdir, ec)) continue;
            for (const auto& entry : fs::recursive_directory_iterator(mdir, fs::directory_options::skip_permission_denied, ec)) {
                if (entry.is_regular_file(ec) && entry.path().extension() == ".flac") {
                    real_flac_files.push_back(entry.path().string());
                    if (real_flac_files.size() >= 4) break;
                }
            }
            if (real_flac_files.size() >= 4) break;
        }

        if (real_flac_files.size() >= 2) {
            xcm::DatabaseManager real_db;
            real_db.open(":memory:");
            for (const auto& fp : real_flac_files) {
                xcm::DbTrackRecord rec;
                if (xcm::LibraryScanner::scan_single_file(fp, rec)) {
                    real_db.upsert_track(rec);
                }
            }
            xcm::MirIndexer real_mir;
            size_t n_real = real_mir.analyze_pending_sync(real_db, true);
            xcm::AutoDjPlanner real_planner;
            real_planner.rebuild_graph_from_db(real_db);
            auto real_tracks = real_db.load_all_tracks();
            if (n_real < 2 || real_planner.nodes().size() < 2) {
                std::fprintf(stderr, "[FAIL] Real FLAC library MIR indexing or graph building failed.\n");
                return 1;
            }
            auto real_plan = real_planner.plan_next_transition(real_tracks[0].track_id, true, true);
            const auto* na = real_planner.find_node(real_plan.command.outgoing_track_id);
            const auto* nb = real_planner.find_node(real_plan.command.incoming_track_id);
            if (!real_plan.valid || !na || !nb ||
                (na->duration_sec - real_plan.command.out_cue.timestamp_sec) < 18.0 ||
                real_plan.command.in_cue.timestamp_sec > 45.0) {
                std::fprintf(stderr, "[FAIL] Real FLAC transition cue validation failed (rem_a=%.1fs, in_b=%.1fs).\n",
                             na ? (na->duration_sec - real_plan.command.out_cue.timestamp_sec) : 0.0,
                             real_plan.command.in_cue.timestamp_sec);
                return 1;
            }
            std::printf("  [OK] Real Lossless FLAC Verification (%zu tracks: %s [%.1f BPM, %s] -> %s [%.1f BPM, %s], %s %uB)\n",
                        n_real,
                        na->title.c_str(), na->nominal_bpm, xcm::UiState::camelot_key_name(na->global_camelot_key),
                        nb->title.c_str(), nb->nominal_bpm, xcm::UiState::camelot_key_name(nb->global_camelot_key),
                        xcm::AutoDjPlanner::template_short_name(real_plan.command.template_id),
                        real_plan.command.overlap_bars);
        }
    }
    std::printf("  [OK] Phase 6 AutoDJ Mixing Engine (LR4 Crossover, RubberBand Sync, 5ms BeatLooper, Dub Echo, T1-T4)\n");

    // 3. Verify FFTW3f STFT plan creation (N = 2048 per AutoDJ_Spec.md Section 4)
    constexpr int kStftSize = 2048;
    float* stft_in = fftwf_alloc_real(kStftSize);
    fftwf_complex* stft_out = fftwf_alloc_complex(kStftSize / 2 + 1);
    fftwf_plan plan = fftwf_plan_dft_r2c_1d(kStftSize, stft_in, stft_out, FFTW_ESTIMATE);
    if (!plan) {
        std::fprintf(stderr, "[FAIL] FFTW3f plan creation failed.\n");
        return 1;
    }
    fftwf_destroy_plan(plan);
    fftwf_free(stft_out);
    fftwf_free(stft_in);
    std::printf("  [OK] FFTW3f STFT pipeline (N=%d)\n", kStftSize);

    // 4. Verify RubberBand real-time time-stretcher (AutoDJ_Spec.md Section 6.2)
    RubberBand::RubberBandStretcher stretcher(
        44100, 2,
        RubberBand::RubberBandStretcher::OptionProcessRealTime |
        RubberBand::RubberBandStretcher::OptionPitchHighConsistency
    );
    stretcher.setTimeRatio(1.02);
    std::printf("  [OK] RubberBand real-time phase-vocoder stretcher (44.1 kHz Stereo)\n");

    // 5. Verify Phase 3 UI state bound to SQLite DatabaseManager + Multi-Select Filters + Session Persistence
    xcm::UiState ui;
    ui.init_defaults(&audio.master_eq(), &audio, &db);
    ui.apply_eq_preset(1);
    ui.tick(0.016);
    if (ui.all_tracks.size() < 2 || ui.playlists.size() != 1 || ui.history_records.size() != 1) {
        std::fprintf(stderr, "[FAIL] UiState SQLite synchronization failed.\n");
        return 1;
    }

    // Verify Ctrl+Click and Shift+Click multi-selection in Artist & Album filter panes
    // Artist 1 ("Daft Punk") has 2 tracks; Artist 2 ("Кино & Đorđe") has 1 track -> total 3 tracks
    ui.select_artist_item(1, false, false);
    if (ui.filtered_track_indices.size() != 2) {
        std::fprintf(stderr, "[FAIL] Single artist filter selection failed.\n");
        return 1;
    }
    ui.select_artist_item(2, true, false); // Ctrl+Click second artist
    if (ui.filtered_track_indices.size() != 3 || !ui.is_artist_selected(1) || !ui.is_artist_selected(2)) {
        std::fprintf(stderr, "[FAIL] Ctrl+Click multi-artist filter selection failed.\n");
        return 1;
    }
    ui.select_album_item(1, false, false);
    ui.select_album_item(2, false, true); // Shift+Click second album
    if (ui.filtered_track_indices.size() != 3 || !ui.is_album_selected(1) || !ui.is_album_selected(2)) {
        std::fprintf(stderr, "[FAIL] Shift+Click multi-album filter selection failed.\n");
        return 1;
    }
    ui.reset_library_filter_selections();
    ui.rebuild_library_filters();

    // Verify cumulative multi-level stable sorting (Track # ascending, then Disc # ascending)
    if (ui.all_tracks.size() >= 3) {
        ui.all_tracks[0].disc_num  = 2; ui.all_tracks[0].track_num = 1;
        ui.all_tracks[1].disc_num  = 1; ui.all_tracks[1].track_num = 2;
        ui.all_tracks[2].disc_num  = 1; ui.all_tracks[2].track_num = 1;
        ui.apply_column_sort(xcm::COL_TRACK_NUM, true);
        ui.apply_column_sort(xcm::COL_DISC_NUM, true);
        // Expected order: (Disc 1, Track 1) -> (Disc 1, Track 2) -> (Disc 2, Track 1)
        const auto& r0 = ui.all_tracks[ui.filtered_track_indices[0]];
        const auto& r1 = ui.all_tracks[ui.filtered_track_indices[1]];
        const auto& r2 = ui.all_tracks[ui.filtered_track_indices[2]];
        if (r0.disc_num != 1 || r0.track_num != 1 ||
            r1.disc_num != 1 || r1.track_num != 2 ||
            r2.disc_num != 2 || r2.track_num != 1) {
            std::fprintf(stderr, "[FAIL] Phase 4.5 cumulative stable_sort (Track # then Disc #) failed.\n");
            return 1;
        }
    }

    // Verify Shuffle History (transport_next then transport_prev returns to exact previous shuffled queue pos)
    ui.queue_track_indices = {0, 1, 2};
    ui.active_queue_pos    = 0;
    ui.shuffle_enabled     = true;
    ui.reset_shuffle_history();
    ui.transport_next();
    int second_pos = ui.active_queue_pos;
    ui.transport_next();
    ui.elapsed_sec = 0.0; // Within 3s so Prev steps back in shuffle history rather than rewinding track
    ui.transport_prev();
    if (ui.active_queue_pos != second_pos) {
        std::fprintf(stderr, "[FAIL] Phase 4.5 Shuffle History Prev navigation failed.\n");
        return 1;
    }
    ui.elapsed_sec = 0.0;
    ui.transport_prev();
    if (ui.active_queue_pos != 0) {
        std::fprintf(stderr, "[FAIL] Phase 4.5 Shuffle History initial track restoration failed.\n");
        return 1;
    }

    // Verify unified Play / Pause toggle (Stopped -> Playing -> Paused -> Playing)
    ui.transport_stop();
    ui.transport_play_pause_toggle();
    if (ui.playback_status != xcm::PlaybackStatus::Playing) {
        std::fprintf(stderr, "[FAIL] Unified Play/Pause toggle failed to start playback from Stopped.\n");
        return 1;
    }
    ui.transport_play_pause_toggle();
    if (ui.playback_status != xcm::PlaybackStatus::Paused) {
        std::fprintf(stderr, "[FAIL] Unified Play/Pause toggle failed to pause from Playing.\n");
        return 1;
    }
    ui.transport_play_pause_toggle();
    if (ui.playback_status != xcm::PlaybackStatus::Playing) {
        std::fprintf(stderr, "[FAIL] Unified Play/Pause toggle failed to resume from Paused.\n");
        return 1;
    }

    // Verify Session State Persistence (Volume, Pan, Seek, Queue, Repeat, EQ, Theme, Close-to-Tray, UI Scale, Column Mask)
    ui.volume_pct = 64.0f;
    ui.pan_balance = -0.25f;
    ui.repeat_mode = xcm::RepeatMode::Off;
    ui.shuffle_enabled = true;
    ui.close_to_tray = true;
    ui.ui_scale_mode = 2; // 125%
    ui.set_column_visible(xcm::COL_BITRATE, true);
    ui.set_column_visible(xcm::COL_COMPOSER, true);
    ui.set_column_visible(xcm::COL_DATE_ADDED, true);
    uint64_t expected_mask = ui.table_column_mask;
    ui.tracks_table_layout.column_order.resize(xcm::COL_COUNT);
    ui.tracks_table_layout.column_widths.resize(xcm::COL_COUNT, 90.0f);
    for (int c = 0; c < xcm::COL_COUNT; ++c) {
        ui.tracks_table_layout.column_order[c] = static_cast<int16_t>(c);
    }
    std::swap(ui.tracks_table_layout.column_order[xcm::COL_ARTIST],
              ui.tracks_table_layout.column_order[xcm::COL_ALBUM]);
    ui.tracks_table_layout.column_widths[xcm::COL_TITLE] = 275.0f;
    ui.apply_artist_column_sort(xcm::ART_COL_TRACKS, false);
    ui.apply_album_column_sort(xcm::ALB_COL_YEAR, false);
    ui.theme_id = xcm::ThemeId::WinampRetro;
    ui.queue_track_indices = {0, 1};
    ui.active_queue_pos = 1;
    ui.selected_queue_pos = 1;
    ui.elapsed_sec = 0.75;
    ui.save_session_to_db();

    xcm::UiState restored_ui;
    restored_ui.init_defaults(&audio.master_eq(), &audio, &db);
    if (std::fabs(restored_ui.volume_pct - 64.0f) > 0.01f ||
        std::fabs(restored_ui.pan_balance - (-0.25f)) > 0.01f ||
        restored_ui.repeat_mode != xcm::RepeatMode::Off ||
        !restored_ui.shuffle_enabled ||
        !restored_ui.close_to_tray ||
        restored_ui.ui_scale_mode != 2 ||
        restored_ui.table_column_mask != expected_mask ||
        restored_ui.tracks_table_layout.column_order.size() != xcm::COL_COUNT ||
        restored_ui.tracks_table_layout.column_order[xcm::COL_ARTIST] != xcm::COL_ALBUM ||
        std::fabs(restored_ui.tracks_table_layout.column_widths[xcm::COL_TITLE] - 275.0f) > 0.1f ||
        restored_ui.artist_sort_col != xcm::ART_COL_TRACKS ||
        restored_ui.artist_sort_ascending ||
        restored_ui.album_sort_col != xcm::ALB_COL_YEAR ||
        restored_ui.album_sort_ascending ||
        restored_ui.theme_id != xcm::ThemeId::WinampRetro ||
        restored_ui.queue_track_indices.size() != 2 ||
        restored_ui.active_queue_pos != 1 ||
        std::fabs(restored_ui.elapsed_sec - 0.75) > 0.05) {
        std::fprintf(stderr, "[FAIL] Session state & persistent table layout restoration failed.\n");
        return 1;
    }
    std::printf("  [OK] Phase 3 & 4.5 UI State (%zu SQLite tracks, Cumulative Sort, Shuffle History, 64-bit Column Layouts)\n",
                ui.all_tracks.size());

    // 5.5 Verify Phase 7 (Extended Metadata Engine, DB Overrides, Authoritative BPM, ReplayGain, Tag Writer, Structured Search)
    {
        // (a) Verify automatic ALTER TABLE migration from legacy pre-Phase-7 schema
        {
            xcm::DatabaseManager legacy_db;
            if (!legacy_db.open(":memory:")) {
                std::fprintf(stderr, "[FAIL] Phase 7 legacy DB open failed.\n");
                return 1;
            }
            sqlite3_exec(legacy_db.handle(), "DROP TABLE tracks;", nullptr, nullptr, nullptr);
            sqlite3_exec(legacy_db.handle(),
                         "CREATE TABLE tracks ("
                         "track_id INTEGER PRIMARY KEY, filepath TEXT NOT NULL UNIQUE, mtime INTEGER NOT NULL,"
                         "file_size INTEGER NOT NULL DEFAULT 0, title TEXT NOT NULL DEFAULT '',"
                         "artist TEXT NOT NULL DEFAULT '', artist_hash INTEGER NOT NULL DEFAULT 0,"
                         "album TEXT NOT NULL DEFAULT '', album_hash INTEGER NOT NULL DEFAULT 0,"
                         "genre TEXT NOT NULL DEFAULT '', year INTEGER NOT NULL DEFAULT 0,"
                         "track_num INTEGER NOT NULL DEFAULT 0, duration_sec REAL NOT NULL DEFAULT 0.0,"
                         "bitrate_kbps INTEGER NOT NULL DEFAULT 0, sample_rate INTEGER NOT NULL DEFAULT 0,"
                         "channels INTEGER NOT NULL DEFAULT 2, rating INTEGER NOT NULL DEFAULT 0,"
                         "play_count INTEGER NOT NULL DEFAULT 0, last_played_at INTEGER NOT NULL DEFAULT 0);",
                         nullptr, nullptr, nullptr);
            if (!legacy_db.initialize_schema()) {
                std::fprintf(stderr, "[FAIL] Phase 7 ALTER TABLE migration from legacy tracks schema failed.\n");
                return 1;
            }
        }

        // (b) Write extended tags to wav2 via TagLib, rescan, and verify PropertyMap extraction + date_added preservation
        xcm::TrackTagUpdate ext_upd{};
        ext_upd.field_mask     = xcm::OVR_ALBUM_ARTIST | xcm::OVR_COMPOSER | xcm::OVR_PUBLISHER |
                                 xcm::OVR_COMMENT | xcm::OVR_DISC_NUM | xcm::OVR_TAG_BPM |
                                 xcm::OVR_CAMELOT_KEY | xcm::OVR_TRACK_GAIN | xcm::OVR_ALBUM_GAIN;
        ext_upd.album_artist   = "Daft Punk (Album Artist)";
        ext_upd.composer       = "Thomas Bangalter";
        ext_upd.publisher      = "Virgin Records";
        ext_upd.comment        = "Phase 7 Extended Metadata Comment";
        ext_upd.disc_num       = 2;
        ext_upd.tag_bpm        = 128.0f; // Authoritative BPM tag overrides 124 BPM audio
        ext_upd.has_key_str    = true;
        ext_upd.key_str        = "9A";
        ext_upd.has_track_gain = true;
        ext_upd.track_gain_db  = -6.02f;
        ext_upd.has_album_gain = true;
        ext_upd.album_gain_db  = -5.50f;
        std::string write_err;
        if (!xcm::LibraryScanner::write_tags_to_file(wav2, ext_upd, &write_err)) {
            std::fprintf(stderr, "[FAIL] Phase 7 write_tags_to_file on wav2 failed: %s\n", write_err.c_str());
            return 1;
        }

        // Capture original date_added before rescan
        int64_t orig_date_added = 0;
        for (const auto& r : db.load_all_tracks()) {
            if (r.filepath == wav2) { orig_date_added = r.date_added; break; }
        }
        scanner.scan_directories_sync(db, {tmp_dir.string()});
        xcm::DbTrackRecord rec_wav2{};
        bool found_wav2 = false;
        for (const auto& r : db.load_all_tracks()) {
            if (r.filepath == wav2) { rec_wav2 = r; found_wav2 = true; break; }
        }
        if (!found_wav2 ||
            rec_wav2.album_artist != "Daft Punk (Album Artist)" ||
            rec_wav2.composer != "Thomas Bangalter" ||
            rec_wav2.publisher != "Virgin Records" ||
            rec_wav2.comment != "Phase 7 Extended Metadata Comment" ||
            rec_wav2.disc_num != 2 ||
            rec_wav2.codec_type != "WAV (PCM/IEEE)" ||
            !rec_wav2.has_track_gain || std::fabs(rec_wav2.track_gain_db - (-6.02f)) > 0.05f ||
            !rec_wav2.has_album_gain || std::fabs(rec_wav2.album_gain_db - (-5.50f)) > 0.05f ||
            std::fabs(rec_wav2.tag_bpm - 128.0f) > 0.05f ||
            std::fabs(rec_wav2.nominal_bpm - 128.0f) > 0.05f ||
            rec_wav2.date_added == 0 || (orig_date_added > 0 && rec_wav2.date_added != orig_date_added) ||
            rec_wav2.last_updated_at == 0) {
            std::fprintf(stderr, "[FAIL] Phase 7 extended PropertyMap extraction / date_added preservation failed (AA='%s', C='%s', P='%s', bpm=%.1f, rg=%.2f).\n",
                         rec_wav2.album_artist.c_str(), rec_wav2.composer.c_str(),
                         rec_wav2.publisher.c_str(), rec_wav2.nominal_bpm, rec_wav2.track_gain_db);
            return 1;
        }

        // Verify authoritative BPM precedence in AutoDjPlanner
        xcm::AutoDjPlanner p7_planner;
        p7_planner.rebuild_graph_from_db(db);
        const auto* pn2 = p7_planner.find_node(rec_wav2.track_id);
        if (!pn2 || std::fabs(pn2->nominal_bpm - 128.0f) > 0.05f) {
            std::fprintf(stderr, "[FAIL] Phase 7 authoritative tag_bpm precedence in AutoDjPlanner failed.\n");
            return 1;
        }

        // (c) Verify ReplayGain playback normalization in AudioEngine (-6.02 dB -> ~0.5x linear amplitude)
        audio.load_track(wav2, 128.0f, 8, 1.5, true);
        audio.set_volume_pan(100.0f, 0.0f);
        audio.set_replaygain_enabled(false);
        audio.set_deck_a_replaygain_db(-6.0206f);
        for (int b = 0; b < 6; ++b) audio.render_dsp_block(512);
        const float lin_off = audio.active_replaygain_linear();

        audio.load_track(wav2, 128.0f, 8, 1.5, true);
        audio.set_replaygain_enabled(true);
        audio.set_deck_a_replaygain_db(-6.0206f);
        for (int b = 0; b < 6; ++b) audio.render_dsp_block(512);
        const float lin_on = audio.active_replaygain_linear();
        if (std::fabs(lin_off - 1.0f) > 0.01f || std::fabs(lin_on - 0.50f) > 0.02f) {
            std::fprintf(stderr, "[FAIL] Phase 7 AudioEngine ReplayGain gain scaling failed (off=%.3f, on=%.3f).\n",
                         lin_off, lin_on);
            return 1;
        }

        // (d) Verify DB Metadata Override persistence across folder rescans & global priority
        xcm::UiState p7_ui;
        p7_ui.init_defaults(&audio.master_eq(), &audio, &db);
        int wav1_idx = -1, wav2_idx = -1;
        for (int i = 0; i < static_cast<int>(p7_ui.all_tracks.size()); ++i) {
            if (p7_ui.all_tracks[i].filepath == wav1) wav1_idx = i;
            if (p7_ui.all_tracks[i].filepath == wav2) wav2_idx = i;
        }
        if (wav1_idx < 0 || wav2_idx < 0) {
            std::fprintf(stderr, "[FAIL] Phase 7 could not locate test tracks in UiState.\n");
            return 1;
        }

        // Verify Copy MIR nominal_bpm to BPM Tag on wav1 (which has no BPM tag)
        p7_ui.open_metadata_editor_single(wav1_idx);
        p7_ui.metadata_editor_copy_mir_bpm();
        if (p7_ui.metadata_editor.bpm_str[0] == '\0' || !(p7_ui.metadata_editor.dirty_field_mask & xcm::OVR_TAG_BPM)) {
            std::fprintf(stderr, "[FAIL] Phase 7 Copy MIR nominal_bpm to BPM Tag failed.\n");
            return 1;
        }
        std::snprintf(p7_ui.metadata_editor.title, sizeof(p7_ui.metadata_editor.title), "Overridden DB Title");
        p7_ui.metadata_editor.dirty_field_mask |= xcm::OVR_TITLE;
        if (!p7_ui.metadata_editor_apply_save(xcm::MetadataSaveMode::DatabaseOnly)) {
            std::fprintf(stderr, "[FAIL] Phase 7 Save to Database override failed: %s\n", p7_ui.metadata_editor.error_msg.c_str());
            return 1;
        }

        // Rescan directory on disk and confirm DB override survived rescan AND appears in play_history!
        scanner.scan_directories_sync(db, {tmp_dir.string()});
        p7_ui.reload_from_database();
        bool override_survived = false;
        for (const auto& t : p7_ui.all_tracks) {
            if (t.filepath == wav1 && t.title == "Overridden DB Title" && t.tag_bpm > 0.0f && t.override_mask != 0) {
                override_survived = true;
                break;
            }
        }
        if (!override_survived) {
            std::fprintf(stderr, "[FAIL] Phase 7 DB metadata override was lost after folder rescan.\n");
            return 1;
        }

        // Clear DB override and verify clean revert to on-disk file tags
        for (int i = 0; i < static_cast<int>(p7_ui.all_tracks.size()); ++i) {
            if (p7_ui.all_tracks[i].filepath == wav1) wav1_idx = i;
            if (p7_ui.all_tracks[i].filepath == wav2) wav2_idx = i;
        }
        p7_ui.open_metadata_editor_single(wav1_idx);
        p7_ui.metadata_editor_clear_db_overrides();
        if (p7_ui.all_tracks[wav1_idx].title == "Overridden DB Title") {
            std::fprintf(stderr, "[FAIL] Phase 7 Clear DB overrides failed to revert to file tag.\n");
            return 1;
        }

        // (e) Verify batch multi-track editing + Save Both preserves individual track titles
        std::string orig_title_a = p7_ui.all_tracks[wav1_idx].title;
        std::string orig_title_b = p7_ui.all_tracks[wav2_idx].title;
        p7_ui.open_metadata_editor({wav1_idx, wav2_idx});
        std::snprintf(p7_ui.metadata_editor.publisher, sizeof(p7_ui.metadata_editor.publisher), "Batch Label 2026");
        p7_ui.metadata_editor.dirty_field_mask |= xcm::OVR_PUBLISHER;
        if (!p7_ui.metadata_editor_apply_save(xcm::MetadataSaveMode::Both) ||
            p7_ui.all_tracks[wav1_idx].publisher != "Batch Label 2026" ||
            p7_ui.all_tracks[wav2_idx].publisher != "Batch Label 2026" ||
            p7_ui.all_tracks[wav1_idx].title != orig_title_a ||
            p7_ui.all_tracks[wav2_idx].title != orig_title_b) {
            std::fprintf(stderr, "[FAIL] Phase 7 batch multi-track Save Both failed or clobbered untouched fields.\n");
            return 1;
        }

        // Verify Write to File on Key (9A -> Camelot index 8) updates DB & UI immediately
        p7_ui.open_metadata_editor_single(wav2_idx);
        std::snprintf(p7_ui.metadata_editor.key_str, sizeof(p7_ui.metadata_editor.key_str), "9A");
        p7_ui.metadata_editor.dirty_field_mask |= xcm::OVR_CAMELOT_KEY;
        if (!p7_ui.metadata_editor_apply_save(xcm::MetadataSaveMode::FileOnly) ||
            p7_ui.all_tracks[wav2_idx].camelot_key != 8) {
            std::fprintf(stderr, "[FAIL] Phase 7 Write to File Key (9A) sync failed.\n");
            return 1;
        }

        // (f) Verify read-only permission error handling on Write to File
        std::string ro_wav = (tmp_dir / "98_ReadOnly.wav").string();
        write_test_wav_file(ro_wav, 44100, 1500, 120.0f, true);
        ::chmod(ro_wav.c_str(), 0444);
        xcm::TrackTagUpdate ro_upd{};
        ro_upd.field_mask = xcm::OVR_TITLE;
        ro_upd.title = "Should Fail";
        std::string ro_err;
        bool ro_ok = xcm::LibraryScanner::write_tags_to_file(ro_wav, ro_upd, &ro_err);
        ::chmod(ro_wav.c_str(), 0644);
        fs::remove(ro_wav, ec);
        if (ro_ok || ro_err.empty()) {
            std::fprintf(stderr, "[FAIL] Phase 7 read-only file write should fail with descriptive error.\n");
            return 1;
        }

        // (g) Verify Untracked / External file rule (disallows Save to Database & Save Both, allows Write to File)
        fs::path ext_dir = fs::temp_directory_path(ec) / "xcmusic_phase7_ext";
        fs::remove_all(ext_dir, ec);
        fs::create_directories(ext_dir, ec);
        std::string ext_wav = (ext_dir / "external_untracked.wav").string();
        write_test_wav_file(ext_wav, 44100, 1500, 120.0f, true);
        p7_ui.play_external_file(ext_wav);
        int ext_idx = static_cast<int>(p7_ui.all_tracks.size()) - 1;
        if (ext_idx < 0 || p7_ui.all_tracks[ext_idx].in_library || db.has_track_by_filepath(ext_wav)) {
            std::fprintf(stderr, "[FAIL] Phase 7 external file outside watched folders was wrongly inserted into DB.\n");
            fs::remove_all(ext_dir, ec);
            return 1;
        }
        p7_ui.open_metadata_editor_single(ext_idx);
        std::snprintf(p7_ui.metadata_editor.title, sizeof(p7_ui.metadata_editor.title), "External Edited Title");
        p7_ui.metadata_editor.dirty_field_mask |= xcm::OVR_TITLE;
        if (p7_ui.metadata_editor.all_targets_tracked ||
            p7_ui.metadata_editor_apply_save(xcm::MetadataSaveMode::DatabaseOnly) ||
            p7_ui.metadata_editor_apply_save(xcm::MetadataSaveMode::Both) ||
            !p7_ui.metadata_editor_apply_save(xcm::MetadataSaveMode::FileOnly) ||
            p7_ui.all_tracks[ext_idx].title != "External Edited Title" ||
            db.has_track_by_filepath(ext_wav)) {
            std::fprintf(stderr, "[FAIL] Phase 7 untracked/external file Save Mode enforcement failed.\n");
            fs::remove_all(ext_dir, ec);
            return 1;
        }
        audio.stop();
        fs::remove_all(ext_dir, ec);

        // (h) Verify Structured Query Search Engine (?field="..." & combinator, embedded &, exact CI match, free-text)
        std::snprintf(p7_ui.search_query, sizeof(p7_ui.search_query), "?artist=\"daft punk\"&album=\"homework\"");
        p7_ui.rebuild_library_filters();
        if (p7_ui.filtered_track_indices.size() != 2) {
            std::fprintf(stderr, "[FAIL] Phase 7 structured query ?artist&album failed (got %zu).\n",
                         p7_ui.filtered_track_indices.size());
            return 1;
        }
        std::snprintf(p7_ui.search_query, sizeof(p7_ui.search_query), "?artist=\"daft punk\"&composer=\"thomas bangalter\"&bpm=\"128\"");
        p7_ui.rebuild_library_filters();
        if (p7_ui.filtered_track_indices.size() != 1 ||
            p7_ui.all_tracks[p7_ui.filtered_track_indices[0]].title != "Aerodynamic") {
            std::fprintf(stderr, "[FAIL] Phase 7 structured query ?artist&composer&bpm failed (got %zu).\n",
                         p7_ui.filtered_track_indices.size());
            return 1;
        }
        // Embedded '&' inside quoted value must NOT break splitting!
        std::snprintf(p7_ui.search_query, sizeof(p7_ui.search_query), "?artist=\"Кино & Đorđe\"&year=\"2026\"");
        p7_ui.rebuild_library_filters();
        if (p7_ui.filtered_track_indices.size() != 1) {
            std::fprintf(stderr, "[FAIL] Phase 7 structured query with embedded '&' inside quotes failed (got %zu).\n",
                         p7_ui.filtered_track_indices.size());
            return 1;
        }
        // Clear search and verify pinned "All Artists" / "All Albums" + Local Media double-click queues all filtered tracks
        p7_ui.search_query[0] = '\0';
        p7_ui.reset_library_filter_selections();
        p7_ui.rebuild_library_filters();
        p7_ui.apply_artist_column_sort(xcm::ART_COL_TRACKS, false);
        p7_ui.apply_album_column_sort(xcm::ALB_COL_YEAR, false);
        if (p7_ui.artist_filters.empty() || !p7_ui.artist_filters[0].is_all_row ||
            p7_ui.album_filters.empty()  || !p7_ui.album_filters[0].is_all_row) {
            std::fprintf(stderr, "[FAIL] Phase 7 All Artists / All Albums pinned row check failed after sorting.\n");
            return 1;
        }
        p7_ui.play_filtered_tracks_from_row(1);
        if (p7_ui.queue_track_indices.size() != p7_ui.filtered_track_indices.size() ||
            p7_ui.active_queue_pos != 1) {
            std::fprintf(stderr, "[FAIL] Phase 7 Local Media double-click filtered enqueue + jump failed.\n");
            return 1;
        }
    }
    std::printf("  [OK] Phase 7 Extended Metadata Engine (28 Cols, DB Overrides, TagLib Write/Batch/RO, ReplayGain, ?field Query)\n");

    // 5c. Verify Phase 8 (v0.5.0): Multi-Selection, Persistent Untracked Queue Items, Cached Active Playback,
    //     Expanded Queue Actions (-Rem/+Add/Sel/Misc Sort & Change Entry Path), Unified Context Menu Actions & Marquee
    {
        // 1. Legacy session_queue migration test (without filepath column -> ALTER TABLE adds filepath)
        xcm::DatabaseManager leg_qdb;
        if (!leg_qdb.open(":memory:")) {
            std::fprintf(stderr, "[FAIL] Phase 8 legacy session_queue DB open failed.\n");
            return 1;
        }
        sqlite3_exec(leg_qdb.handle(), "DROP TABLE IF EXISTS session_queue;", nullptr, nullptr, nullptr);
        sqlite3_exec(leg_qdb.handle(),
                     "CREATE TABLE session_queue (position INTEGER PRIMARY KEY, track_id INTEGER NOT NULL);",
                     nullptr, nullptr, nullptr);
        if (!leg_qdb.initialize_schema()) {
            std::fprintf(stderr, "[FAIL] Phase 8 legacy session_queue migration failed.\n");
            return 1;
        }

        // 2. Setup tracked library dir (watched) and separate external dir (untracked, outside watched_folders)
        fs::path p8_lib_dir = tmp_dir / "p8_library";
        fs::path p8_ext_dir = tmp_dir / "p8_external_dir";
        fs::create_directories(p8_lib_dir, ec);
        fs::create_directories(p8_ext_dir, ec);

        std::string p8_t1 = (p8_lib_dir / "02_B_Track.wav").string();
        std::string p8_t2 = (p8_lib_dir / "01_A_Track.wav").string();
        std::string p8_t3 = (p8_lib_dir / "03_C_Track.wav").string();
        std::string p8_ext1 = (p8_ext_dir / "z_ext_beta.wav").string();
        std::string p8_ext2 = (p8_ext_dir / "a_ext_alpha.wav").string();

        write_test_wav_file(p8_t1, 44100, 1200, 122.0f, true);
        write_test_wav_file(p8_t2, 44100, 1200, 126.0f, false);
        write_test_wav_file(p8_t3, 44100, 1200, 130.0f, true);
        write_test_wav_file(p8_ext1, 44100, 1200, 118.0f, true);
        write_test_wav_file(p8_ext2, 44100, 1200, 124.0f, false);

        auto tag_file = [](const std::string& fp, const char* title, const char* artist, const char* album) {
            xcm::TrackTagUpdate u{};
            u.field_mask = xcm::OVR_TITLE | xcm::OVR_ARTIST | xcm::OVR_ALBUM;
            u.title  = title;
            u.artist = artist;
            u.album  = album;
            return xcm::LibraryScanner::write_tags_to_file(fp, u);
        };
        if (!tag_file(p8_t1, "Zulu Song", "Artist One", "Album Alpha") ||
            !tag_file(p8_t2, "Alpha Song", "Artist One", "Album Beta") ||
            !tag_file(p8_t3, "Middle Song", "Artist Two", "Album Alpha") ||
            !tag_file(p8_ext1, "External Beta", "Guest DJ", "Guest Promo") ||
            !tag_file(p8_ext2, "External Alpha", "Guest DJ", "Guest Promo")) {
            std::fprintf(stderr, "[FAIL] Phase 8 test WAV tagging failed.\n");
            return 1;
        }

        xcm::DatabaseManager p8_db;
        if (!p8_db.open(":memory:")) return 1;
        p8_db.add_library_folder(p8_lib_dir.string());
        xcm::LibraryScanner p8_scan;
        if (p8_scan.scan_directories_sync(p8_db, {p8_lib_dir.string()}) != 3) {
            std::fprintf(stderr, "[FAIL] Phase 8 library scan did not find 3 tracked files.\n");
            return 1;
        }

        // Initialize UiState in no-audio-engine deterministic mode for exact EOF/cache testing
        xcm::UiState p8_ui;
        p8_ui.init_defaults(&audio.master_eq(), nullptr, &p8_db);
        p8_ui.queue_play_tracks({0, 1, 2});

        // 3. Test Active Queue Ctrl+Click / Shift+Click Multi-Selection, Select All, None, Invert
        p8_ui.select_queue_pos(0, false, false);
        p8_ui.select_queue_pos(2, true, false); // Ctrl+Click row 2 -> {0, 2}
        auto sel_pos = p8_ui.get_selected_queue_positions();
        if (sel_pos.size() != 2 || sel_pos[0] != 0 || sel_pos[1] != 2) {
            std::fprintf(stderr, "[FAIL] Phase 8 Queue Ctrl+Click multi-selection failed.\n");
            return 1;
        }
        p8_ui.queue_invert_selection(); // -> {1}
        sel_pos = p8_ui.get_selected_queue_positions();
        if (sel_pos.size() != 1 || sel_pos[0] != 1) {
            std::fprintf(stderr, "[FAIL] Phase 8 Queue Invert Selection failed.\n");
            return 1;
        }
        p8_ui.select_queue_pos(0, false, false);
        p8_ui.select_queue_pos(2, false, true); // Shift+Click 0..2 -> {0, 1, 2}
        if (p8_ui.get_selected_queue_positions().size() != 3) {
            std::fprintf(stderr, "[FAIL] Phase 8 Queue Shift+Click range selection failed.\n");
            return 1;
        }
        p8_ui.queue_select_none();
        if (!p8_ui.get_selected_queue_positions().empty()) {
            std::fprintf(stderr, "[FAIL] Phase 8 Queue Select None failed.\n");
            return 1;
        }
        p8_ui.queue_select_all();
        if (p8_ui.get_selected_queue_positions().size() != 3) {
            std::fprintf(stderr, "[FAIL] Phase 8 Queue Select All failed.\n");
            return 1;
        }

        // 4. Add external directory (+Add -> Add Directory...) outside watched_folders
        size_t ext_added = p8_ui.add_directory_to_queue(p8_ext_dir.string());
        if (ext_added != 2 || p8_ui.queue_track_indices.size() != 5) {
            std::fprintf(stderr, "[FAIL] Phase 8 add_directory_to_queue failed (added=%zu, qsize=%zu).\n",
                         ext_added, p8_ui.queue_track_indices.size());
            return 1;
        }
        int ext_tidx = p8_ui.queue_track_indices[3];
        if (p8_ui.all_tracks[ext_tidx].in_library || p8_ui.all_tracks[ext_tidx].track_id != 0) {
            std::fprintf(stderr, "[FAIL] Phase 8 external queue item was incorrectly marked as tracked.\n");
            return 1;
        }
        if (p8_db.load_all_tracks().size() != 3 || p8_db.has_track_by_filepath(p8_ext1) || p8_db.has_track_by_filepath(p8_ext2)) {
            std::fprintf(stderr, "[FAIL] Phase 8 untracked external files leaked into SQLite tracks table.\n");
            return 1;
        }
        // Verify untracked item is disallowed from DB rating & AutoDJ planner pool
        p8_ui.set_track_rating(ext_tidx, 5);
        if (p8_ui.all_tracks[ext_tidx].rating != 0) {
            std::fprintf(stderr, "[FAIL] Phase 8 untracked track allowed rating write.\n");
            return 1;
        }
        p8_ui.rebuild_autodj_planner_pool();
        for (const auto& node : p8_ui.autodj_planner.nodes()) {
            if (node.filepath == p8_ext1 || node.filepath == p8_ext2) {
                std::fprintf(stderr, "[FAIL] Phase 8 untracked file leaked into AutoDJ planner pool.\n");
                return 1;
            }
        }

        // 5. Verify session_queue persists untracked items BY FILEPATH ONLY & lazily parses on reload
        p8_ui.save_session_to_db();
        xcm::DbSessionState raw_sess;
        if (!p8_db.load_session_state(raw_sess) || raw_sess.queue_items.size() != 5 ||
            raw_sess.queue_items[3].track_id != 0 || raw_sess.queue_items[3].filepath.empty() ||
            raw_sess.queue_items[4].track_id != 0 || raw_sess.queue_items[4].filepath.empty()) {
            std::fprintf(stderr, "[FAIL] Phase 8 session_queue failed to persist untracked items by filepath only.\n");
            return 1;
        }
        xcm::UiState p8_reloaded;
        p8_reloaded.init_defaults(&audio.master_eq(), nullptr, &p8_db);
        if (p8_reloaded.queue_track_indices.size() != 5 || p8_db.load_all_tracks().size() != 3) {
            std::fprintf(stderr, "[FAIL] Phase 8 session restore failed for mixed tracked+untracked queue (q=%zu, db=%zu).\n",
                         p8_reloaded.queue_track_indices.size(), p8_db.load_all_tracks().size());
            return 1;
        }
        const auto& restored_ext = p8_reloaded.all_tracks[p8_reloaded.queue_track_indices[3]];
        if (restored_ext.in_library || restored_ext.track_id != 0 || restored_ext.artist != "Guest DJ") {
            std::fprintf(stderr, "[FAIL] Phase 8 lazy metadata parse on startup for untracked queue item failed.\n");
            return 1;
        }

        // 6. Verify Queue Sort (Title, Filename, Path+Filename, Reverse, Randomize) preserves active_queue_pos & selection!
        p8_ui.queue_jump_to(1);
        std::string active_fp_before_sort = p8_ui.current_track()->filepath;
        p8_ui.select_queue_pos(0, false, false);
        p8_ui.select_queue_pos(3, true, false);
        std::unordered_set<std::string> sel_fps_before;
        for (int sp : p8_ui.get_selected_queue_positions()) {
            sel_fps_before.insert(p8_ui.all_tracks[p8_ui.queue_track_indices[sp]].filepath);
        }
        const xcm::QueueSortMode sort_modes[] = {
            xcm::QueueSortMode::ByTitle,
            xcm::QueueSortMode::ByFilename,
            xcm::QueueSortMode::ByPathAndFilename,
            xcm::QueueSortMode::Reverse,
            xcm::QueueSortMode::Randomize
        };
        for (xcm::QueueSortMode sm : sort_modes) {
            p8_ui.queue_sort(sm);
            if (!p8_ui.current_track() || p8_ui.current_track()->filepath != active_fp_before_sort) {
                std::fprintf(stderr, "[FAIL] Phase 8 queue_sort(%d) lost active_queue_pos tracking.\n", static_cast<int>(sm));
                return 1;
            }
            std::unordered_set<std::string> sel_fps_after;
            for (int sp : p8_ui.get_selected_queue_positions()) {
                sel_fps_after.insert(p8_ui.all_tracks[p8_ui.queue_track_indices[sp]].filepath);
            }
            if (sel_fps_after != sel_fps_before) {
                std::fprintf(stderr, "[FAIL] Phase 8 queue_sort(%d) failed to keep selected_queue_mask synced.\n", static_cast<int>(sm));
                return 1;
            }
            if (sm == xcm::QueueSortMode::ByTitle) {
                if (p8_ui.all_tracks[p8_ui.queue_track_indices.front()].title != "Alpha Song" ||
                    p8_ui.all_tracks[p8_ui.queue_track_indices.back()].title != "Zulu Song") {
                    std::fprintf(stderr, "[FAIL] Phase 8 Sort by Title ordering mismatch.\n");
                    return 1;
                }
            }
        }

        // 7. Verify Remove Duplicate Entries & Remove Missing Items
        int active_tidx = p8_ui.queue_track_indices[p8_ui.active_queue_pos];
        p8_ui.queue_enqueue_tracks({active_tidx, p8_ui.queue_track_indices[0]});
        int dup_removed = p8_ui.queue_remove_duplicates();
        if (dup_removed != 2 || p8_ui.queue_track_indices.size() != 5 || p8_ui.has_cached_active_track) {
            std::fprintf(stderr, "[FAIL] Phase 8 queue_remove_duplicates failed (removed=%d, q=%zu).\n",
                         dup_removed, p8_ui.queue_track_indices.size());
            return 1;
        }
        // Add a missing-file placeholder via Change Entry Path on a duplicate slot, then test Remove Missing Items
        p8_ui.queue_enqueue_tracks({p8_ui.queue_track_indices[0]});
        int missing_qpos = static_cast<int>(p8_ui.queue_track_indices.size()) - 1;
        std::string cp_err;
        if (!p8_ui.queue_change_entry_path(missing_qpos, (tmp_dir / "does_not_exist_12345.wav").string(), &cp_err)) {
            std::fprintf(stderr, "[FAIL] Phase 8 queue_change_entry_path placeholder failed: %s\n", cp_err.c_str());
            return 1;
        }
        if (p8_ui.queue_remove_missing_items() != 1 || p8_ui.queue_track_indices.size() != 5) {
            std::fprintf(stderr, "[FAIL] Phase 8 queue_remove_missing_items failed.\n");
            return 1;
        }

        // 8. Verify Change Entry Path updates ONLY local queue entry without writing to SQLite DB!
        int tracked_qpos = -1;
        for (int q = 0; q < static_cast<int>(p8_ui.queue_track_indices.size()); ++q) {
            if (p8_ui.all_tracks[p8_ui.queue_track_indices[q]].in_library && q != p8_ui.active_queue_pos) {
                tracked_qpos = q;
                break;
            }
        }
        uint64_t orig_tid = p8_ui.all_tracks[p8_ui.queue_track_indices[tracked_qpos]].track_id;
        std::string orig_fp = p8_ui.all_tracks[p8_ui.queue_track_indices[tracked_qpos]].filepath;
        std::string p8_ext3 = (p8_ext_dir / "c_ext_changed.wav").string();
        write_test_wav_file(p8_ext3, 44100, 1200, 121.0f, true);
        tag_file(p8_ext3, "Changed Local Entry", "Local Override", "No DB Album");
        if (!p8_ui.queue_change_entry_path(tracked_qpos, p8_ext3, &cp_err) ||
            p8_ui.all_tracks[p8_ui.queue_track_indices[tracked_qpos]].title != "Changed Local Entry") {
            std::fprintf(stderr, "[FAIL] Phase 8 queue_change_entry_path failed to reload local entry metadata.\n");
            return 1;
        }
        xcm::DbTrackRecord check_orig_db;
        if (!p8_db.load_track_by_id(orig_tid, check_orig_db) || check_orig_db.filepath != orig_fp ||
            p8_db.has_track_by_filepath(p8_ext3) || p8_db.load_all_tracks().size() != 3) {
            std::fprintf(stderr, "[FAIL] Phase 8 Change Entry Path unexpectedly modified xcmusic.db.\n");
            return 1;
        }

        // 9. Verify Cached Active Playing/Paused Playback across Remove Selected, Crop Selection & Clear Playlist until EOF
        p8_ui.repeat_mode = xcm::RepeatMode::Off;
        p8_ui.queue_jump_to(0);
        std::string playing_title = p8_ui.current_track()->title;
        p8_ui.select_queue_pos(0, false, false);
        p8_ui.queue_remove_selected();
        if (!p8_ui.has_cached_active_track || p8_ui.active_queue_pos != -1 ||
            !p8_ui.current_track() || p8_ui.current_track()->title != playing_title ||
            p8_ui.playback_status != xcm::PlaybackStatus::Playing) {
            std::fprintf(stderr, "[FAIL] Phase 8 Remove Selected failed to cache active playing track.\n");
            return 1;
        }
        // Advance past EOF -> cached track must stop cleanly!
        p8_ui.tick(5.0);
        if (p8_ui.playback_status != xcm::PlaybackStatus::Stopped || p8_ui.has_cached_active_track) {
            std::fprintf(stderr, "[FAIL] Phase 8 cached playing track did not stop cleanly at EOF.\n");
            return 1;
        }

        // Test Crop Selection excluding active playing track -> keeps active cached!
        p8_ui.queue_jump_to(0);
        p8_ui.select_queue_pos(1, false, false);
        p8_ui.queue_crop_selection();
        if (!p8_ui.has_cached_active_track || p8_ui.queue_track_indices.size() != 1 ||
            p8_ui.playback_status != xcm::PlaybackStatus::Playing) {
            std::fprintf(stderr, "[FAIL] Phase 8 Crop Selection failed to cache active track.\n");
            return 1;
        }
        // Test Clear Playlist while Paused -> keeps active cached & resumable!
        p8_ui.queue_jump_to(0);
        p8_ui.transport_pause_toggle();
        p8_ui.queue_clear();
        if (!p8_ui.has_cached_active_track || !p8_ui.queue_track_indices.empty() ||
            p8_ui.playback_status != xcm::PlaybackStatus::Paused) {
            std::fprintf(stderr, "[FAIL] Phase 8 Clear Playlist failed to cache paused track.\n");
            return 1;
        }
        p8_ui.transport_play();
        if (p8_ui.playback_status != xcm::PlaybackStatus::Playing || !p8_ui.has_cached_active_track) {
            std::fprintf(stderr, "[FAIL] Phase 8 resuming cached paused track failed.\n");
            return 1;
        }
        p8_ui.tick(5.0);
        if (p8_ui.playback_status != xcm::PlaybackStatus::Stopped || p8_ui.has_cached_active_track) {
            std::fprintf(stderr, "[FAIL] Phase 8 cleared cached track did not stop cleanly at EOF.\n");
            return 1;
        }

        // 10. Verify Unified Context Menu Actions: Search Artist, Search Album, Remove from Library (DB-only)
        p8_ui.workspace_tab = xcm::WorkspaceTab::AutoDJ;
        p8_ui.search_library_artist("Artist One");
        if (p8_ui.workspace_tab != xcm::WorkspaceTab::MediaLibrary ||
            p8_ui.library_nav != xcm::LibraryNavNode::LocalMedia ||
            std::string(p8_ui.search_query) != "?artist=\"Artist One\"" ||
            p8_ui.filtered_track_indices.size() != 2) {
            std::fprintf(stderr, "[FAIL] Phase 8 Search Artist action failed.\n");
            return 1;
        }
        p8_ui.search_library_album("Album Alpha");
        if (std::string(p8_ui.search_query) != "?album=\"Album Alpha\"" ||
            p8_ui.filtered_track_indices.size() != 2) {
            std::fprintf(stderr, "[FAIL] Phase 8 Search Album action failed.\n");
            return 1;
        }

        // Remove from Library must delete from DB ONLY and NEVER delete audio file on disk!
        int rem_idx = p8_ui.filtered_track_indices[0];
        std::string rem_fp = p8_ui.all_tracks[rem_idx].filepath;
        if (p8_ui.remove_tracks_from_library({rem_idx}) != 1 ||
            p8_db.load_all_tracks().size() != 2 ||
            !fs::exists(rem_fp, ec)) {
            std::fprintf(stderr, "[FAIL] Phase 8 Remove from Library DB-only check failed.\n");
            return 1;
        }
    }
    std::printf("  [OK] Phase 8 Active Queue Expansion (Multi-Sel, Untracked Session Persist, Cached Active Playback, Sort/Crop/Path, Context Menu)\n");

    // 5d. Verify Phase 8.1 (v0.5.1) Patch: Submenu Alignment (4 quadrants), Ordinal '#' Removal + 29->28 Layout Migration, Full-Table Auto-Fit
    {
        const xcm::SubmenuRect outer{8.0f, 8.0f, 1272.0f, 712.0f};
        const float pad_y  = 6.0f;
        const float border = 1.0f;

        // Quadrant 1: plenty of space right & below -> opens right, first entry aligned with parent item top
        xcm::SubmenuPos p_rd = xcm::compute_aligned_submenu_pos(
            {100.0f, 100.0f, 260.0f, 240.0f}, {106.0f, 140.0f, 254.0f, 156.0f},
            180.0f, 100.0f, outer, pad_y, border);
        if (p_rd.opened_left || p_rd.opened_up ||
            std::fabs(p_rd.x - (260.0f - border)) > 0.5f ||
            std::fabs((p_rd.y + pad_y) - 140.0f) > 0.5f) {
            std::fprintf(stderr, "[FAIL] v0.5.1 submenu right+down alignment mismatch (x=%.1f, y=%.1f).\n", p_rd.x, p_rd.y);
            return 1;
        }

        // Quadrant 2: near right edge -> flips left flush to parent left edge, first entry still aligned
        xcm::SubmenuPos p_ld = xcm::compute_aligned_submenu_pos(
            {1120.0f, 100.0f, 1265.0f, 240.0f}, {1126.0f, 140.0f, 1259.0f, 156.0f},
            180.0f, 100.0f, outer, pad_y, border);
        if (!p_ld.opened_left || p_ld.opened_up ||
            std::fabs((p_ld.x + 180.0f) - (1120.0f + border)) > 0.5f ||
            std::fabs((p_ld.y + pad_y) - 140.0f) > 0.5f) {
            std::fprintf(stderr, "[FAIL] v0.5.1 submenu left+down alignment mismatch (x=%.1f, y=%.1f).\n", p_ld.x, p_ld.y);
            return 1;
        }

        // Quadrant 3: near bottom-left -> opens right, flips upward with LAST entry bottom aligned to parent bottom
        xcm::SubmenuPos p_ru = xcm::compute_aligned_submenu_pos(
            {100.0f, 590.0f, 260.0f, 700.0f}, {106.0f, 670.0f, 254.0f, 686.0f},
            180.0f, 120.0f, outer, pad_y, border);
        if (p_ru.opened_left || !p_ru.opened_up ||
            std::fabs(p_ru.x - (260.0f - border)) > 0.5f ||
            std::fabs((p_ru.y + 120.0f - pad_y) - 686.0f) > 0.5f) {
            std::fprintf(stderr, "[FAIL] v0.5.1 submenu right+up alignment mismatch (x=%.1f, y=%.1f).\n", p_ru.x, p_ru.y);
            return 1;
        }

        // Quadrant 4: near bottom-right (e.g. Queue Misc menu) -> flips left AND upward with last entry aligned!
        xcm::SubmenuPos p_lu = xcm::compute_aligned_submenu_pos(
            {1120.0f, 590.0f, 1265.0f, 700.0f}, {1126.0f, 670.0f, 1259.0f, 686.0f},
            180.0f, 120.0f, outer, pad_y, border);
        if (!p_lu.opened_left || !p_lu.opened_up ||
            std::fabs((p_lu.x + 180.0f) - (1120.0f + border)) > 0.5f ||
            std::fabs((p_lu.y + 120.0f - pad_y) - 686.0f) > 0.5f) {
            std::fprintf(stderr, "[FAIL] v0.5.1 submenu left+up alignment mismatch (x=%.1f, y=%.1f).\n", p_lu.x, p_lu.y);
            return 1;
        }

        // Verify legacy 29-column tracks_table_layout (with removed '#' at index 0) migrates cleanly to 28 columns
        xcm::DbTableLayout leg_layout;
        leg_layout.visibility_mask = (1ULL << 0) | (1ULL << 3) | (1ULL << 4); // old #, Title(3), Artist(4)
        leg_layout.sort_col_id     = 4; // old Artist(4) -> new COL_ARTIST(3)
        leg_layout.sort_ascending  = false;
        leg_layout.column_order.resize(29);
        leg_layout.column_widths.resize(29, 80.0f);
        for (int c = 0; c < 29; ++c) leg_layout.column_order[c] = static_cast<int16_t>(c);
        leg_layout.column_widths[3] = 245.0f; // old Title(3) -> new COL_TITLE(2)

        xcm::DatabaseManager mig_db;
        if (!mig_db.open(":memory:")) return 1;
        xcm::DbSessionState leg_s;
        leg_s.sort_column_idx     = 4;
        leg_s.sort_ascending      = false;
        leg_s.tracks_table_layout = leg_layout.serialize();
        mig_db.save_session_state(leg_s);

        xcm::UiState mig_ui;
        mig_ui.init_defaults(&audio.master_eq(), nullptr, &mig_db);
        if (xcm::COL_COUNT != 28 ||
            mig_ui.tracks_table_layout.column_order.size() != 28 ||
            mig_ui.tracks_table_layout.column_widths.size() != 28 ||
            std::fabs(mig_ui.tracks_table_layout.column_widths[xcm::COL_TITLE] - 245.0f) > 0.1f ||
            mig_ui.sort_column_idx != xcm::COL_ARTIST ||
            !mig_ui.is_column_visible(xcm::COL_TITLE) ||
            !mig_ui.is_column_visible(xcm::COL_ARTIST)) {
            std::fprintf(stderr, "[FAIL] v0.5.1 legacy 29->28 column layout migration failed.\n");
            return 1;
        }

        // Verify Full-Table Column Auto-Fit expands column to longest OFF-SCREEN entry in clipped ImGuiTable
        if (!xcm::AppWindow::verify_full_table_autofit_headless()) {
            std::fprintf(stderr, "[FAIL] v0.5.1 full-table column auto-fit verification failed.\n");
            return 1;
        }
    }
    std::printf("  [OK] Patch v0.5.1 Refinements (Aligned Submenus, 28-Col Track Table w/o '#', Full-Table Auto-Fit, Help Search Query Ref)\n");

    // 5e. Verify Phase 9 (v0.6.0): Mix Pool Integrity, Subset MIR Readiness Gate, No Auto-Reanalysis,
    //     Multi-Band Waveform + Continuous Arousal/Valence MIR, and Music Squares 2D Absolute Fuzzy Bias
    {
        fs::path p9_lib_dir = tmp_dir / "p9_library";
        fs::path p9_ext_dir = tmp_dir / "p9_external";
        fs::create_directories(p9_lib_dir, ec);
        fs::create_directories(p9_ext_dir, ec);

        std::string p9_w1  = (p9_lib_dir / "01_Exciting_Major.wav").string();
        std::string p9_w2  = (p9_lib_dir / "02_Energetic_Major.wav").string();
        std::string p9_w3  = (p9_lib_dir / "03_Calm_Minor.wav").string();
        std::string p9_w4  = (p9_lib_dir / "04_Deep_Minor.wav").string();
        std::string p9_ext = (p9_ext_dir / "99_External_Untracked.wav").string();

        write_test_wav_file(p9_w1,  44100, 6000, 134.0f, true);
        write_test_wav_file(p9_w2,  44100, 6000, 128.0f, true);
        write_test_wav_file(p9_w3,  44100, 6000,  96.0f, false);
        write_test_wav_file(p9_w4,  44100, 6000,  92.0f, false);
        write_test_wav_file(p9_ext, 44100, 6000, 124.0f, true);

        auto tag_p9 = [](const std::string& fp, const char* title, const char* artist) {
            xcm::TrackTagUpdate u{};
            u.field_mask = xcm::OVR_TITLE | xcm::OVR_ARTIST;
            u.title  = title;
            u.artist = artist;
            return xcm::LibraryScanner::write_tags_to_file(fp, u);
        };
        if (!tag_p9(p9_w1, "Solar Pulse", "PoolGroupA") ||
            !tag_p9(p9_w2, "Bright Horizon", "PoolGroupA") ||
            !tag_p9(p9_w3, "Midnight Drift", "PoolGroupB") ||
            !tag_p9(p9_w4, "Velvet Shadow", "PoolGroupB") ||
            !tag_p9(p9_ext, "Outside Track", "Guest")) {
            std::fprintf(stderr, "[FAIL] Phase 9 test WAV tagging failed.\n");
            return 1;
        }

        xcm::DatabaseManager p9_db;
        if (!p9_db.open(":memory:")) return 1;
        p9_db.add_library_folder(p9_lib_dir.string());
        xcm::LibraryScanner p9_scan;
        if (p9_scan.scan_directories_sync(p9_db, {p9_lib_dir.string()}) != 4) {
            std::fprintf(stderr, "[FAIL] Phase 9 scan did not index 4 tracked library files.\n");
            return 1;
        }

        // (a) Simulate legacy mir_version = 3 row and verify initialize_schema() does NOT wipe status to 0
        auto p9_recs = p9_db.load_all_tracks();
        uint64_t stale_tid = p9_recs[2].track_id;
        {
            char sql[256];
            std::snprintf(sql, sizeof(sql),
                          "UPDATE autodj_analysis SET status = 1, mir_version = 3 WHERE track_id = %lld;",
                          static_cast<long long>(stale_tid));
            sqlite3_exec(p9_db.handle(), sql, nullptr, nullptr, nullptr);
            if (!p9_db.initialize_schema()) {
                std::fprintf(stderr, "[FAIL] Phase 9 re-running initialize_schema failed.\n");
                return 1;
            }
            xcm::MirTrackAnalysis stale_check;
            if (!p9_db.load_mir_analysis(stale_tid, stale_check) ||
                stale_check.status != 1 || stale_check.mir_version != 3) {
                std::fprintf(stderr, "[FAIL] Phase 9 schema init forcibly wiped legacy mir_version=3 track (status=%d, ver=%d).\n",
                             stale_check.status, stale_check.mir_version);
                return 1;
            }
        }

        // (b) Initialize UiState: must NOT auto-start MIR indexing; Entire Library must be blocked
        xcm::UiState p9_ui;
        p9_ui.init_defaults(&audio.master_eq(), nullptr, &p9_db);
        if (p9_ui.mir_indexer.is_indexing()) {
            std::fprintf(stderr, "[FAIL] Phase 9 init_defaults unexpectedly auto-started MIR indexing.\n");
            return 1;
        }

        p9_ui.set_autodj_source(1); // Entire Library
        if (p9_ui.autodj_pool_status.ready ||
            p9_ui.autodj_pool_status.pending_or_stale_cnt != 4 ||
            !p9_ui.autodj_planner.nodes().empty() ||
            p9_ui.set_autodj_enabled(true) ||
            p9_ui.autodj_enabled) {
            std::fprintf(stderr, "[FAIL] Phase 9 Entire Library with pending/stale MIR was not blocked.\n");
            return 1;
        }

        // (c) Verify Current Queue with 0, 1 tracked, and 1 tracked + 1 untracked NEVER falls back to Entire Library
        p9_ui.set_autodj_source(0); // Current Queue
        if (p9_ui.autodj_pool_status.ready || !p9_ui.autodj_planner.nodes().empty() || p9_ui.set_autodj_enabled(true)) {
            std::fprintf(stderr, "[FAIL] Phase 9 empty Current Queue must not be ready or fall back to Entire Library.\n");
            return 1;
        }

        int idx_a1 = -1, idx_a2 = -1, idx_b1 = -1;
        for (int i = 0; i < static_cast<int>(p9_ui.all_tracks.size()); ++i) {
            if (p9_ui.all_tracks[i].title == "Solar Pulse")    idx_a1 = i;
            if (p9_ui.all_tracks[i].title == "Bright Horizon") idx_a2 = i;
            if (p9_ui.all_tracks[i].title == "Midnight Drift") idx_b1 = i;
        }
        if (idx_a1 < 0 || idx_a2 < 0 || idx_b1 < 0) {
            std::fprintf(stderr, "[FAIL] Phase 9 could not locate scanned test tracks.\n");
            return 1;
        }

        p9_ui.queue_play_tracks({idx_a1});
        p9_ui.enqueue_external_file(p9_ext, false); // 1 tracked + 1 untracked
        if (p9_ui.autodj_pool_status.tracked_count != 1 ||
            p9_ui.autodj_pool_status.untracked_count != 1 ||
            p9_ui.autodj_pool_status.ready ||
            !p9_ui.autodj_planner.nodes().empty() ||
            p9_ui.toggle_autodj_enabled()) {
            std::fprintf(stderr, "[FAIL] Phase 9 1-tracked + 1-untracked queue failed strict exclusion/gate.\n");
            return 1;
        }

        // (d) Add 2nd tracked queue item & run subset MIR analysis ONLY for Current Queue (2 of 4 library tracks!)
        p9_ui.queue_enqueue_tracks({idx_a2});
        if (p9_ui.autodj_pool_status.tracked_count != 2 ||
            p9_ui.autodj_pool_status.stale_or_pending_ids.size() != 2 ||
            p9_ui.autodj_pool_status.ready) {
            std::fprintf(stderr, "[FAIL] Phase 9 2-tracked unanalyzed queue did not report 2 pending tracks.\n");
            return 1;
        }

        xcm::MirIndexer p9_mir;
        size_t sub_done = p9_mir.analyze_tracks_sync(p9_db, p9_ui.autodj_pool_status.stale_or_pending_ids, false);
        p9_ui.reload_from_database();
        if (sub_done != 2 ||
            !p9_ui.autodj_pool_status.ready ||
            p9_ui.autodj_pool_status.ready_graph_nodes != 2 ||
            p9_ui.autodj_pool_status.untracked_count != 1 ||
            !p9_ui.toggle_autodj_enabled() ||
            !p9_ui.autodj_enabled) {
            std::fprintf(stderr, "[FAIL] Phase 9 subset MIR analysis failed to unlock Current Queue AutoDJ (done=%zu, ready=%d, nodes=%zu).\n",
                         sub_done, p9_ui.autodj_pool_status.ready ? 1 : 0, p9_ui.autodj_pool_status.ready_graph_nodes);
            return 1;
        }

        // Verify waveform_rgb & continuous arousal/valence loaded into planner nodes
        for (const auto& pn : p9_ui.autodj_planner.nodes()) {
            if (pn.mir_version < xcm::kCurrentMirVersion ||
                pn.waveform_rgb.size() != xcm::kMirWaveformBins * 3 ||
                pn.cues.empty() ||
                pn.arousal < 0.0f || pn.arousal > 1.0f ||
                pn.valence < 0.0f || pn.valence > 1.0f) {
                std::fprintf(stderr, "[FAIL] Phase 9 PlannerTrackNode missing fresh MIR waveform/mood/cues.\n");
                return 1;
            }
        }

        // Switching to Entire Library (which still has 2 unanalyzed/stale tracks) must auto-disengage AutoDJ!
        p9_ui.set_autodj_source(1);
        if (p9_ui.autodj_pool_status.ready || p9_ui.autodj_enabled || p9_ui.set_autodj_enabled(true)) {
            std::fprintf(stderr, "[FAIL] Phase 9 switching to unready Entire Library failed to auto-disengage AutoDJ.\n");
            return 1;
        }

        // Switching to Active Filter View: 1 matching track -> must NOT fall back; 2 analyzed tracks -> ready!
        p9_ui.set_autodj_source(2);
        std::snprintf(p9_ui.search_query, sizeof(p9_ui.search_query), "?title=\"Solar Pulse\"");
        p9_ui.rebuild_library_filters();
        if (p9_ui.autodj_pool_status.ready ||
            p9_ui.autodj_planner.nodes().size() != 1 ||
            p9_ui.set_autodj_enabled(true)) {
            std::fprintf(stderr, "[FAIL] Phase 9 Active Filter View with 1 track fell back or allowed AutoDJ (nodes=%zu).\n",
                         p9_ui.autodj_planner.nodes().size());
            return 1;
        }

        std::snprintf(p9_ui.search_query, sizeof(p9_ui.search_query), "?artist=\"PoolGroupA\"");
        p9_ui.rebuild_library_filters();
        if (!p9_ui.autodj_pool_status.ready ||
            p9_ui.autodj_planner.nodes().size() != 2 ||
            !p9_ui.set_autodj_enabled(true)) {
            std::fprintf(stderr, "[FAIL] Phase 9 Active Filter View with 2 analyzed tracks failed to enable AutoDJ.\n");
            return 1;
        }

        // Verify removing a queue track below 2 immediately disengages AutoDJ on Current Queue
        p9_ui.set_autodj_source(0);
        p9_ui.set_autodj_enabled(true);
        p9_ui.select_queue_pos(0, false, false);
        p9_ui.queue_remove_selected();
        if (p9_ui.autodj_enabled || p9_ui.autodj_pool_status.ready || p9_ui.autodj_planner.nodes().size() != 1) {
            std::fprintf(stderr, "[FAIL] Phase 9 shrinking Current Queue below 2 tracks did not disengage AutoDJ.\n");
            return 1;
        }

        // (e) Verify Session Persistence of autodj_source_idx & MusicSquareBias
        p9_ui.set_autodj_source(2);
        p9_ui.set_music_square_bias(true, 0.82f, 0.28f, 0.65f, true);
        p9_ui.save_session_to_db();
        xcm::UiState p9_restored;
        p9_restored.init_defaults(&audio.master_eq(), nullptr, &p9_db);
        if (p9_restored.autodj_source_idx != 2 ||
            !p9_restored.music_square_bias.enabled ||
            std::fabs(p9_restored.music_square_bias.target_valence - 0.82f) > 1e-3f ||
            std::fabs(p9_restored.music_square_bias.target_arousal - 0.28f) > 1e-3f ||
            std::fabs(p9_restored.music_square_bias.sharpness      - 0.65f) > 1e-3f) {
            std::fprintf(stderr, "[FAIL] Phase 9 session persistence of Mix Pool source & MusicSquareBias failed.\n");
            return 1;
        }

        // (f) Verify Music Squares 2D Absolute Fuzzy Bias steering & non-exhaustion across 4 quadrants
        {
            if (xcm::AutoDjPlanner::compute_mood_distance(0.1f, 0.9f, {0.9f, 0.1f, 0.0f, true}) != 0.0f ||
                xcm::AutoDjPlanner::compute_mood_distance(0.1f, 0.9f, {0.9f, 0.1f, 0.9f, false}) != 0.0f) {
                std::fprintf(stderr, "[FAIL] Phase 9 Music Square off/sharpness=0 must yield 0.0 mood penalty.\n");
                return 1;
            }

            std::vector<xcm::PlannerTrackNode> ms_pool;
            ms_pool.reserve(17);
            auto make_ms_node = [](uint64_t id, float val, float aro) {
                xcm::PlannerTrackNode n;
                n.track_id           = id;
                n.title              = "MS_" + std::to_string(id);
                n.artist             = "Artist_" + std::to_string(id);
                n.album              = "Album_" + std::to_string(id);
                n.artist_hash        = static_cast<uint32_t>(id * 17U);
                n.album_hash         = static_cast<uint32_t>(id * 31U);
                n.duration_sec       = 200.0;
                n.nominal_bpm        = 124.0f;
                n.global_camelot_key = 7; // Exact key match so Music Square mood bias drives selection cleanly
                n.global_energy      = aro;
                n.vocal_activity     = 0.15f;
                n.valence            = val;
                n.arousal            = aro;
                n.mir_status         = 1;
                n.mir_version        = xcm::kCurrentMirVersion;
                CuePoint ci{}; ci.timestamp_sec = 20.0;  ci.type = SEC_INTRO; ci.phrase_length_bars = 8; ci.camelot_key = 7; ci.rms_low = 0.3f; ci.rms_mid = 0.3f;
                CuePoint co{}; co.timestamp_sec = 160.0; co.type = SEC_OUTRO; co.phrase_length_bars = 8; co.camelot_key = 7; co.rms_low = 0.3f; co.rms_mid = 0.3f;
                n.cues = {ci, co};
                return n;
            };

            // Seed center track (id=1) + 4 tracks in each of the 4 mood quadrants
            ms_pool.push_back(make_ms_node(1, 0.50f, 0.50f));
            for (int k = 0; k < 4; ++k) {
                const float j = static_cast<float>(k) * 0.02f;
                ms_pool.push_back(make_ms_node(10 + k, 0.86f + j, 0.86f + j)); // Exciting · Joyful
                ms_pool.push_back(make_ms_node(20 + k, 0.10f + j, 0.86f + j)); // Exciting · Passionate
                ms_pool.push_back(make_ms_node(30 + k, 0.86f + j, 0.10f + j)); // Calm · Joyful
                ms_pool.push_back(make_ms_node(40 + k, 0.10f + j, 0.10f + j)); // Calm · Passionate
            }

            xcm::AutoDjPlanner ms_planner;
            ms_planner.set_track_pool(ms_pool);
            ms_planner.set_music_square_bias({0.90f, 0.90f, 0.85f, true}); // Exciting · Joyful, focused

            uint64_t cur = 1;
            int ej_hits_first_4 = 0;
            for (int step = 0; step < 12; ++step) {
                auto pl = ms_planner.plan_next_transition(cur, true, true);
                if (!pl.valid || pl.command.incoming_track_id == 0 || pl.command.incoming_track_id == cur) {
                    std::fprintf(stderr, "[FAIL] Phase 9 Music Square planner stalled/exhausted at step %d.\n", step);
                    return 1;
                }
                const auto* chosen = ms_planner.find_node(pl.command.incoming_track_id);
                if (step < 4 && chosen && chosen->valence > 0.70f && chosen->arousal > 0.70f) {
                    ej_hits_first_4++;
                }
                cur = pl.command.incoming_track_id;
            }
            if (ej_hits_first_4 < 4) {
                std::fprintf(stderr, "[FAIL] Phase 9 Music Square Exciting·Joyful bias only hit %d/4 target tracks.\n",
                             ej_hits_first_4);
                return 1;
            }

            // Now steer toward opposite quadrant (Calm · Passionate)
            ms_planner.reset_session();
            ms_planner.set_music_square_bias({0.10f, 0.10f, 0.85f, true});
            cur = 1;
            int cp_hits_first_4 = 0;
            for (int step = 0; step < 4; ++step) {
                auto pl = ms_planner.plan_next_transition(cur, true, true);
                const auto* chosen = ms_planner.find_node(pl.command.incoming_track_id);
                if (!pl.valid || !chosen) {
                    std::fprintf(stderr, "[FAIL] Phase 9 Music Square Calm·Passionate transition failed.\n");
                    return 1;
                }
                if (chosen->valence < 0.30f && chosen->arousal < 0.30f) {
                    cp_hits_first_4++;
                }
                cur = pl.command.incoming_track_id;
            }
            if (cp_hits_first_4 < 4) {
                std::fprintf(stderr, "[FAIL] Phase 9 Music Square Calm·Passionate bias only hit %d/4 target tracks.\n",
                             cp_hits_first_4);
                return 1;
            }
        }
    }
    std::printf("  [OK] Phase 9 AutoDJ Overhaul (Strict Pool Gate, Subset MIR, Multi-Band Waveform, Arousal/Valence, Music Squares Bias)\n");

    // 5f. Verify Phase 10 (v0.6.1): Stereo/Beat FftAnalyzer Tap, Decoupled MiniVisMode vs FullVisMode,
    //     6 Classical DSP Studio Modes, Legacy MiniVisMode::Both Migration & Windows 7 Aero Glass Theme
    {
        xcm::FftAnalyzer stereo_fft;
        if (!stereo_fft.init(44100.0f)) {
            std::fprintf(stderr, "[FAIL] Phase 10 FftAnalyzer init failed.\n");
            return 1;
        }
        xcm_spsc_ring_t vis_ring{};
        if (!xcm_spsc_init(&vis_ring, 4096, 2)) {
            std::fprintf(stderr, "[FAIL] Phase 10 SPSC ring init failed.\n");
            return 1;
        }

        auto push_stereo_sine = [&](float amp_l, float amp_r, float freq_hz, size_t frames) {
            std::vector<float> pcm(frames * 2, 0.0f);
            for (size_t i = 0; i < frames; ++i) {
                float ph = 2.0f * 3.14159265f * freq_hz * static_cast<float>(i) / 44100.0f;
                pcm[2 * i]     = amp_l * std::sin(ph);
                pcm[2 * i + 1] = amp_r * std::sin(ph);
            }
            xcm_spsc_push(&vis_ring, pcm.data(), frames);
            return stereo_fft.consume_and_compute(&vis_ring);
        };

        // (a) In-phase stereo bass signal (100 Hz): phase_correlation ~ +1.0, strong bass_energy & RMS
        if (push_stereo_sine(0.60f, 0.60f, 100.0f, 2048) < 2048) {
            std::fprintf(stderr, "[FAIL] Phase 10 FftAnalyzer failed to consume 2048 in-phase stereo frames.\n");
            xcm_spsc_free(&vis_ring);
            return 1;
        }
        const auto tel_inphase = stereo_fft.telemetry();
        if (tel_inphase.rms_left < 0.35f || tel_inphase.rms_right < 0.35f ||
            tel_inphase.peak_left < 0.55f || tel_inphase.phase_correlation < 0.98f ||
            tel_inphase.bass_energy < 0.10f) {
            std::fprintf(stderr, "[FAIL] Phase 10 in-phase stereo metrics invalid (rmsL=%.3f, corr=%.3f, bass=%.3f).\n",
                         tel_inphase.rms_left, tel_inphase.phase_correlation, tel_inphase.bass_energy);
            xcm_spsc_free(&vis_ring);
            return 1;
        }

        // (b) Out-of-phase inverted stereo signal: phase_correlation ~ -1.0
        push_stereo_sine(0.55f, -0.55f, 440.0f, 2048);
        const auto tel_outphase = stereo_fft.telemetry();
        if (tel_outphase.phase_correlation > -0.98f) {
            std::fprintf(stderr, "[FAIL] Phase 10 inverted-phase correlation expected <= -0.98 (got %.3f).\n",
                         tel_outphase.phase_correlation);
            xcm_spsc_free(&vis_ring);
            return 1;
        }

        // (c) Hard-panned Left-only signal: rms_left high, rms_right ~ 0, scope_left != scope_right
        push_stereo_sine(0.50f, 0.0f, 440.0f, 2048);
        const auto tel_left = stereo_fft.telemetry();
        float max_l_scope = 0.0f, max_r_scope = 0.0f;
        for (size_t i = 0; i < xcm::FftAnalyzer::kScopeSize; ++i) {
            max_l_scope = std::max(max_l_scope, std::fabs(stereo_fft.scope_left()[i]));
            max_r_scope = std::max(max_r_scope, std::fabs(stereo_fft.scope_right()[i]));
        }
        if (tel_left.rms_left < 0.30f || tel_left.rms_right > 0.01f ||
            max_l_scope < 0.40f || max_r_scope > 0.01f) {
            std::fprintf(stderr, "[FAIL] Phase 10 stereo channel separation failed (rmsL=%.3f, rmsR=%.3f).\n",
                         tel_left.rms_left, tel_left.rms_right);
            xcm_spsc_free(&vis_ring);
            return 1;
        }
        xcm_spsc_free(&vis_ring);

        // (d) Legacy MiniVisMode::Both (2) migration -> Spectrum (0), decoupled FullVisMode & Aero session persistence
        xcm::DatabaseManager p10_db;
        if (!p10_db.open(":memory:")) return 1;
        xcm::DbSessionState leg_vis{};
        leg_vis.mini_vis_mode      = 2; // Legacy Combined (Spectrum + Oscilloscope)
        leg_vis.full_vis_mode      = static_cast<int>(xcm::FullVisMode::Vectorscope);
        leg_vis.theme_id           = static_cast<int>(xcm::ThemeId::Windows7Aero);
        leg_vis.aero_tint_preset   = 2; // Cobalt
        leg_vis.aero_glass_opacity = 0.54f;
        p10_db.save_session_state(leg_vis);

        xcm::UiState p10_ui;
        p10_ui.init_defaults(&audio.master_eq(), nullptr, &p10_db);
        if (p10_ui.mini_vis_mode != xcm::MiniVisMode::Spectrum ||
            p10_ui.full_vis_mode != xcm::FullVisMode::Vectorscope ||
            p10_ui.theme_id != xcm::ThemeId::Windows7Aero ||
            p10_ui.aero_tint_preset != 2 ||
            std::fabs(p10_ui.aero_glass_opacity - 0.54f) > 1e-3f) {
            std::fprintf(stderr, "[FAIL] Phase 10 session restore/migration failed (mini=%d, full=%d, theme=%d, tint=%d, op=%.2f).\n",
                         static_cast<int>(p10_ui.mini_vis_mode),
                         static_cast<int>(p10_ui.full_vis_mode),
                         static_cast<int>(p10_ui.theme_id),
                         p10_ui.aero_tint_preset, p10_ui.aero_glass_opacity);
            return 1;
        }

        // Verify spectrogram rolling buffer advances while playing and VU/beat telemetry updates
        p10_ui.playback_status = xcm::PlaybackStatus::Playing;
        const int col_before = p10_ui.spectrogram_write_col;
        for (int f = 0; f < 5; ++f) {
            p10_ui.tick(1.0 / 30.0);
        }
        if (p10_ui.spectrogram_write_col == col_before ||
            p10_ui.vu_rms_left <= 0.0f || p10_ui.vu_peak_hold_left <= 0.0f) {
            std::fprintf(stderr, "[FAIL] Phase 10 visualization studio tick failed to advance spectrogram/VU meters.\n");
            return 1;
        }

        // (e) Verify Windows 7 Aero Glass palette emits translucent alpha while all 4 non-Aero themes stay 100% opaque
        const xcm::ThemePalette aero_pal = xcm::get_theme_palette(xcm::ThemeId::Windows7Aero, 0, 0.62f);
        const uint32_t aero_main_a  = (aero_pal.bg_main  >> 24) & 0xFFu;
        const uint32_t aero_panel_a = (aero_pal.bg_panel >> 24) & 0xFFu;
        if (aero_main_a >= 255u || aero_panel_a >= 255u || aero_main_a == 0u) {
            std::fprintf(stderr, "[FAIL] Phase 10 Windows 7 Aero palette alpha invalid (main_a=%u, panel_a=%u).\n",
                         aero_main_a, aero_panel_a);
            return 1;
        }
        for (int tid = 0; tid < 4; ++tid) {
            const xcm::ThemePalette opq = xcm::get_theme_palette(static_cast<xcm::ThemeId>(tid));
            if (((opq.bg_main >> 24) & 0xFFu) != 255u || ((opq.bg_panel >> 24) & 0xFFu) != 255u) {
                std::fprintf(stderr, "[FAIL] Phase 10 non-Aero theme %d is not 100%% opaque.\n", tid);
                return 1;
            }
        }

        // Verify WaylandBackdropBlur safely reports Kawase fallback when uninitialized
        xcm::WaylandBackdropBlur headless_blur;
        if (headless_blur.has_compositor_blur() ||
            std::string(headless_blur.backend_name()) != "In-App Kawase GL") {
            std::fprintf(stderr, "[FAIL] Phase 10 headless WaylandBackdropBlur fallback check failed.\n");
            return 1;
        }
    }
    std::printf("  [OK] Phase 10 Visualization Studio & Aero Glass (Stereo/Beat Tap, 6 Studio Modes, Aero Translucent Palette & Blur Fallback)\n");

    // 5g. Verify Phase 11 (v0.6.2): Progressive Music Squares Waypoint Pathfinding, On/Off + Debounced Drag,
    //     AutoDJ Out-Cue Skip on Next, Sample-Accurate Gapless Playback, Standard Queue Crossfade & EOF Continuity
    {
        // (a) Progressive Waypoint Pathfinding + Zone Orbiting (2-4 step smooth mood journey)
        auto make_p11_node = [](uint64_t id, float val, float aro) {
            xcm::PlannerTrackNode n;
            n.track_id           = id;
            n.title              = "P11_" + std::to_string(id);
            n.artist             = "P11_Artist_" + std::to_string(id);
            n.album              = "P11_Album_" + std::to_string(id);
            n.artist_hash        = static_cast<uint32_t>(id * 29U);
            n.album_hash         = static_cast<uint32_t>(id * 53U);
            n.duration_sec       = 200.0;
            n.nominal_bpm        = 124.0f;
            n.global_camelot_key = 7;
            n.global_energy      = aro;
            n.vocal_activity     = 0.12f;
            n.valence            = val;
            n.arousal            = aro;
            n.mir_status         = 1;
            n.mir_version        = xcm::kCurrentMirVersion;
            CuePoint ci{}; ci.timestamp_sec = 18.0;  ci.type = SEC_INTRO; ci.phrase_length_bars = 8; ci.camelot_key = 7; ci.rms_low = 0.3f; ci.rms_mid = 0.3f;
            CuePoint co{}; co.timestamp_sec = 162.0; co.type = SEC_OUTRO; co.phrase_length_bars = 8; co.camelot_key = 7; co.rms_low = 0.3f; co.rms_mid = 0.3f;
            n.cues = {ci, co};
            return n;
        };

        std::vector<xcm::PlannerTrackNode> wp_pool;
        wp_pool.push_back(make_p11_node(100, 0.10f, 0.10f)); // Start: Calm · Passionate
        wp_pool.push_back(make_p11_node(101, 0.32f, 0.32f)); // Stepping stone 1
        wp_pool.push_back(make_p11_node(102, 0.56f, 0.56f)); // Stepping stone 2
        wp_pool.push_back(make_p11_node(103, 0.74f, 0.74f)); // Stepping stone 3
        wp_pool.push_back(make_p11_node(104, 0.88f, 0.88f)); // Target zone 1
        wp_pool.push_back(make_p11_node(105, 0.91f, 0.89f)); // Target zone 2
        wp_pool.push_back(make_p11_node(106, 0.93f, 0.92f)); // Target zone 3
        wp_pool.push_back(make_p11_node(107, 0.89f, 0.94f)); // Target zone 4
        wp_pool.push_back(make_p11_node(108, 0.12f, 0.88f)); // Off-axis decoy

        xcm::AutoDjPlanner wp_planner;
        wp_planner.set_track_pool(wp_pool);
        wp_planner.set_music_square_bias({0.92f, 0.92f, 0.85f, true});

        auto p_step0 = wp_planner.plan_next_transition(100, true, true);
        const auto* chosen0 = wp_planner.find_node(p_step0.command.incoming_track_id);
        if (!p_step0.valid || !p_step0.has_progressive_waypoint || p_step0.waypoint_steps_remaining < 2 ||
            !chosen0 || chosen0->valence > 0.70f || chosen0->valence < 0.20f) {
            std::fprintf(stderr, "[FAIL] Phase 11 progressive step 0 failed to select intermediate stepping stone (id=%llu, val=%.2f).\n",
                         static_cast<unsigned long long>(p_step0.command.incoming_track_id),
                         chosen0 ? chosen0->valence : -1.0f);
            return 1;
        }

        // Advance until inside target zone (must arrive within 4 transitions and then hover/orbit cleanly!)
        uint64_t wp_cur = p_step0.command.incoming_track_id;
        bool reached_zone = false;
        int  zone_orbit_hits = 0;
        for (int step = 1; step < 10; ++step) {
            auto pl = wp_planner.plan_next_transition(wp_cur, true, true);
            const auto* ch = wp_planner.find_node(pl.command.incoming_track_id);
            if (!pl.valid || !ch || ch->track_id == wp_cur) {
                std::fprintf(stderr, "[FAIL] Phase 11 progressive waypoint planner stalled at step %d.\n", step);
                return 1;
            }
            const float d_tgt = std::hypot(ch->valence - 0.92f, ch->arousal - 0.92f);
            if (d_tgt <= 0.24f) {
                reached_zone = true;
                zone_orbit_hits++;
            }
            wp_cur = ch->track_id;
        }
        if (!reached_zone || zone_orbit_hits < 4) {
            std::fprintf(stderr, "[FAIL] Phase 11 progressive waypoint failed to reach & orbit target zone (reached=%d, orbit=%d).\n",
                         reached_zone ? 1 : 0, zone_orbit_hits);
            return 1;
        }

        // (b) AutoDJ Out-Cue Skip on Next + Debounced Drag + Session Persistence
        fs::path p11_dir = tmp_dir / "p11_audio";
        fs::create_directories(p11_dir, ec);
        std::string p11_w1 = (p11_dir / "p11_track1.wav").string();
        std::string p11_w2 = (p11_dir / "p11_track2.wav").string();
        write_test_wav_file(p11_w1, 44100, 6000, 124.0f, true);
        write_test_wav_file(p11_w2, 44100, 6000, 124.0f, true);

        xcm::DatabaseManager p11_db;
        if (!p11_db.open(":memory:")) return 1;
        p11_db.add_library_folder(p11_dir.string());
        xcm::LibraryScanner p11_scan;
        if (p11_scan.scan_directories_sync(p11_db, {p11_dir.string()}) != 2) {
            std::fprintf(stderr, "[FAIL] Phase 11 scan did not index 2 test tracks.\n");
            return 1;
        }
        xcm::MirIndexer p11_mir;
        if (p11_mir.analyze_pending_sync(p11_db, true) != 2) {
            std::fprintf(stderr, "[FAIL] Phase 11 MIR indexing failed.\n");
            return 1;
        }

        xcm::AudioEngine p11_audio;
        if (!p11_audio.init_dsp_buffers(44100.0f)) return 1;
        xcm::UiState p11_ui;
        p11_ui.init_defaults(&p11_audio.master_eq(), &p11_audio, &p11_db);
        p11_ui.queue_play_tracks({0, 1});
        p11_ui.set_autodj_source(0);

        // Verify debounced Music Squares drag defers Beam Search until timer/release
        p11_ui.set_music_square_bias(true, 0.78f, 0.81f, 0.62f, false);
        if (!p11_ui.music_square_replan_pending || !p11_ui.music_square_bias.enabled) {
            std::fprintf(stderr, "[FAIL] Phase 11 debounced drag did not mark replan pending.\n");
            return 1;
        }
        p11_ui.tick(0.25);
        if (p11_ui.music_square_replan_pending) {
            std::fprintf(stderr, "[FAIL] Phase 11 debounced drag timer did not flush on tick.\n");
            return 1;
        }

        // Verify AutoDJ Out-Cue Skip on transport_next()
        if (!p11_ui.set_autodj_enabled(true) || !p11_ui.autodj_enabled) {
            std::fprintf(stderr, "[FAIL] Phase 11 failed to enable AutoDJ on 2-track queue.\n");
            return 1;
        }
        p11_audio.render_dsp_block(512);
        const int pos_before_next = p11_ui.active_queue_pos;
        const double scheduled_out = p11_ui.autodj_planner.last_plan().command.out_cue.timestamp_sec;
        p11_ui.transport_next();
        p11_audio.render_dsp_block(512);
        const auto tel_after_skip = p11_audio.autodj_telemetry();
        if (!tel_after_skip.transition_active ||
            p11_ui.active_queue_pos != pos_before_next ||
            (scheduled_out > 0.5 && tel_after_skip.deck_a_pos_sec < scheduled_out - 0.5)) {
            std::fprintf(stderr, "[FAIL] Phase 11 AutoDJ Next did not jump to out_cue and engage transition (active=%d, pos=%.2f, out=%.2f).\n",
                         tel_after_skip.transition_active ? 1 : 0, tel_after_skip.deck_a_pos_sec, scheduled_out);
            return 1;
        }
        // Pressing Next a second time during active transition promotes Deck B cleanly
        p11_ui.transport_next();
        p11_ui.tick(0.016);
        if (p11_ui.active_queue_pos == pos_before_next) {
            std::fprintf(stderr, "[FAIL] Phase 11 second Next press during active AutoDJ transition failed to promote Deck B.\n");
            return 1;
        }
        p11_ui.set_autodj_enabled(false);

        // (c) Sample-Accurate Gapless Playback (non-512-aligned 44100-frame WAVs: 86*512 + 68 frames)
        std::string gap_w1 = (p11_dir / "gapless_a.wav").string();
        std::string gap_w2 = (p11_dir / "gapless_b.wav").string();
        write_test_wav_file(gap_w1, 44100, 1000, 120.0f, true);  // 44100 frames (mid-block EOF at +68!)
        write_test_wav_file(gap_w2, 44100, 1000, 128.0f, false); // 44100 frames

        xcm::AudioEngine gap_audio;
        if (!gap_audio.init_dsp_buffers(44100.0f)) return 1;
        gap_audio.set_autodj_enabled(false);
        gap_audio.set_gapless_enabled(true);
        gap_audio.set_standard_crossfade_sec(0.0f);
        if (!gap_audio.load_track(gap_w1, 120.0f, 7, 1.0, true) ||
            !gap_audio.preload_next_queue_track(gap_w2, 0.0f)) {
            std::fprintf(stderr, "[FAIL] Phase 11 Gapless test failed to load/preload WAV tracks.\n");
            return 1;
        }
        bool gap_promoted = false;
        for (int blk = 0; blk < 100; ++blk) {
            size_t got = gap_audio.render_dsp_block(512);
            if (got != 512) {
                std::fprintf(stderr, "[FAIL] Phase 11 Gapless splice returned partial/zero block %zu at block %d.\n", got, blk);
                return 1;
            }
            if (gap_audio.consume_queue_next_promoted()) {
                gap_promoted = true;
            }
        }
        if (!gap_promoted || gap_audio.consume_track_finished() || !gap_audio.is_playing()) {
            std::fprintf(stderr, "[FAIL] Phase 11 Gapless handover did not promote seamlessly (promoted=%d, playing=%d).\n",
                         gap_promoted ? 1 : 0, gap_audio.is_playing() ? 1 : 0);
            return 1;
        }
        // Verify continuous non-zero PCM energy across the gapless seam via visualizer tap
        float g_bars[64] = {0.0f}, g_peaks[64] = {0.0f}, g_scope[256] = {0.0f};
        xcm::VisAudioTelemetry g_tel{};
        gap_audio.update_visualizer(g_bars, g_peaks, g_scope, 0.5f, 0.016, nullptr, nullptr, &g_tel);
        if (g_tel.rms_left <= 0.02f || g_tel.rms_right <= 0.02f) {
            std::fprintf(stderr, "[FAIL] Phase 11 Gapless output audio energy dropped across track boundary.\n");
            return 1;
        }

        // (d) Standard Queue Equal-Power Crossfade (exclusively outside AutoDJ)
        std::string xf_w1 = (p11_dir / "xfade_a.wav").string();
        std::string xf_w2 = (p11_dir / "xfade_b.wav").string();
        write_test_wav_file(xf_w1, 44100, 1500, 120.0f, true);
        write_test_wav_file(xf_w2, 44100, 1500, 126.0f, false);

        xcm::AudioEngine xf_audio;
        if (!xf_audio.init_dsp_buffers(44100.0f)) return 1;
        xf_audio.set_autodj_enabled(false);
        xf_audio.set_gapless_enabled(true);
        xf_audio.set_standard_crossfade_sec(0.40f);
        if (!xf_audio.load_track(xf_w1, 120.0f, 7, 1.5, true) ||
            !xf_audio.preload_next_queue_track(xf_w2, 0.0f)) {
            std::fprintf(stderr, "[FAIL] Phase 11 Standard Crossfade test failed to load/preload WAV tracks.\n");
            return 1;
        }
        bool saw_std_xfade = false;
        bool xf_promoted   = false;
        for (int blk = 0; blk < 150; ++blk) {
            size_t got = xf_audio.render_dsp_block(512);
            if (got != 512) {
                std::fprintf(stderr, "[FAIL] Phase 11 Standard Crossfade returned partial block %zu at block %d.\n", got, blk);
                return 1;
            }
            if (xf_audio.is_standard_crossfade_active()) {
                saw_std_xfade = true;
            }
            if (xf_audio.consume_queue_next_promoted()) {
                xf_promoted = true;
                break;
            }
        }
        if (!saw_std_xfade || !xf_promoted || xf_audio.playback_pos_sec() < 0.25 || !xf_audio.is_playing()) {
            std::fprintf(stderr, "[FAIL] Phase 11 Standard Crossfade failed (active=%d, promoted=%d, pos=%.2f).\n",
                         saw_std_xfade ? 1 : 0, xf_promoted ? 1 : 0, xf_audio.playback_pos_sec());
            return 1;
        }

        // Verify standard crossfade NEVER engages while AutoDJ is active
        xf_audio.set_autodj_enabled(true);
        xf_audio.load_track(xf_w1, 120.0f, 7, 1.5, true);
        xf_audio.preload_next_queue_track(xf_w2, 0.0f);
        for (int blk = 0; blk < 110; ++blk) {
            xf_audio.render_dsp_block(512);
            if (xf_audio.is_standard_crossfade_active()) {
                std::fprintf(stderr, "[FAIL] Phase 11 Standard Crossfade engaged unexpectedly while AutoDJ was enabled.\n");
                return 1;
            }
        }

        // (e) Non-gapless EOF Playback Continuity + Session Persistence of new Phase 11 fields
        p11_ui.gapless_playback       = false;
        p11_ui.standard_crossfade_sec = 0.0f;
        p11_ui.repeat_mode            = xcm::RepeatMode::All;
        p11_ui.queue_play_tracks({0, 1});
        // Jump near EOF of Track 0 and drain until EOF fires
        p11_ui.transport_seek(5.90);
        for (int blk = 0; blk < 30; ++blk) {
            if (p11_audio.render_dsp_block(512) == 0) break;
        }
        p11_ui.tick(0.016);
        if (p11_ui.active_queue_pos != 1 ||
            p11_ui.playback_status != xcm::PlaybackStatus::Playing ||
            !p11_audio.is_playing()) {
            std::fprintf(stderr, "[FAIL] Phase 11 non-gapless EOF continuity stalled instead of advancing (pos=%d, status=%d, playing=%d).\n",
                         p11_ui.active_queue_pos, static_cast<int>(p11_ui.playback_status),
                         p11_audio.is_playing() ? 1 : 0);
            return 1;
        }

        p11_ui.set_music_square_bias(true, 0.72f, 0.68f, 0.55f, true);
        p11_ui.standard_crossfade_sec = 4.5f;
        p11_ui.save_session_to_db();
        xcm::UiState p11_restored;
        p11_restored.init_defaults(&p11_audio.master_eq(), nullptr, &p11_db);
        if (!p11_restored.music_square_bias.enabled ||
            std::fabs(p11_restored.standard_crossfade_sec - 4.5f) > 1e-3f) {
            std::fprintf(stderr, "[FAIL] Phase 11 session persistence of music_square_enabled & standard_crossfade_sec failed.\n");
            return 1;
        }
    }
    std::printf("  [OK] Phase 11 AutoDJ Music Squares Refinement & Playback Continuity (Progressive Waypoints, Debounced Drag, Out-Cue Skip, Gapless Splice, Std Crossfade)\n");

    // 5h. Verify Phase 12 (v0.7.0): Complete Button-Anchored Dropdown Alignment, External INI Custom Theme Engine,
    //     Windows 7 Explorer-Style Aero Glass Palette, Streamlined 2-Tab Col 2C & Session Persistence
    {
        // (a) Button-anchored dropdown alignment across all 4 viewport quadrants
        const xcm::SubmenuRect vp{0.0f, 0.0f, 1360.0f, 820.0f};
        // Normal top-left menu button (File / View / EQ Presets): opens flush below, left-aligned
        const xcm::SubmenuRect top_btn{12.0f, 2.0f, 64.0f, 24.0f};
        const auto dd_normal = xcm::compute_aligned_dropdown_pos(top_btn, 180.0f, 220.0f, vp, 1.0f, false);
        if (dd_normal.opened_up || dd_normal.opened_left ||
            std::fabs(dd_normal.x - top_btn.min_x) > 1.0f ||
            std::fabs(dd_normal.y - top_btn.max_y) > 1.0f) {
            std::fprintf(stderr, "[FAIL] Phase 12 top-bar dropdown alignment mismatch (x=%.1f, y=%.1f, up=%d, left=%d).\n",
                         dd_normal.x, dd_normal.y, dd_normal.opened_up ? 1 : 0, dd_normal.opened_left ? 1 : 0);
            return 1;
        }
        // Bottom queue button (+Add / -Rem / Sel / Misc) with prefer_up = true: opens flush above, left-aligned
        const xcm::SubmenuRect bot_btn{1020.0f, 792.0f, 1074.0f, 814.0f};
        const auto dd_bot = xcm::compute_aligned_dropdown_pos(bot_btn, 175.0f, 160.0f, vp, 1.0f, true);
        if (!dd_bot.opened_up || dd_bot.opened_left ||
            std::fabs(dd_bot.x - bot_btn.min_x) > 1.0f ||
            std::fabs((dd_bot.y + 160.0f) - bot_btn.min_y) > 1.0f) {
            std::fprintf(stderr, "[FAIL] Phase 12 bottom queue dropdown alignment mismatch (x=%.1f, y=%.1f, up=%d, left=%d).\n",
                         dd_bot.x, dd_bot.y, dd_bot.opened_up ? 1 : 0, dd_bot.opened_left ? 1 : 0);
            return 1;
        }
        // Bottom-right button (List Opts) constrained on right edge: opens flush above AND right-aligned
        const xcm::SubmenuRect bot_right_btn{1290.0f, 792.0f, 1352.0f, 814.0f};
        const auto dd_br = xcm::compute_aligned_dropdown_pos(bot_right_btn, 190.0f, 140.0f, vp, 1.0f, true);
        if (!dd_br.opened_up || !dd_br.opened_left ||
            std::fabs((dd_br.x + 190.0f) - bot_right_btn.max_x) > 1.0f ||
            std::fabs((dd_br.y + 140.0f) - bot_right_btn.min_y) > 1.0f) {
            std::fprintf(stderr, "[FAIL] Phase 12 bottom-right dropdown alignment mismatch (x=%.1f, y=%.1f, up=%d, left=%d).\n",
                         dd_br.x, dd_br.y, dd_br.opened_up ? 1 : 0, dd_br.opened_left ? 1 : 0);
            return 1;
        }
        // Top-right button constrained on right edge: opens flush below AND right-aligned
        const xcm::SubmenuRect top_right_btn{1295.0f, 40.0f, 1352.0f, 62.0f};
        const auto dd_tr = xcm::compute_aligned_dropdown_pos(top_right_btn, 180.0f, 120.0f, vp, 1.0f, false);
        if (dd_tr.opened_up || !dd_tr.opened_left ||
            std::fabs((dd_tr.x + 180.0f) - top_right_btn.max_x) > 1.0f ||
            std::fabs(dd_tr.y - top_right_btn.max_y) > 1.0f) {
            std::fprintf(stderr, "[FAIL] Phase 12 top-right dropdown alignment mismatch (x=%.1f, y=%.1f, up=%d, left=%d).\n",
                         dd_tr.x, dd_tr.y, dd_tr.opened_up ? 1 : 0, dd_tr.opened_left ? 1 : 0);
            return 1;
        }

        // (b) External INI .theme loader: verify all 5 bundled themes + dynamic user custom .theme loading
        auto& reg = xcm::ThemeRegistry::instance();
        reg.reload();
        if (reg.themes().size() < 5 ||
            !reg.find_by_id("classic_dark") || !reg.find_by_id("winamp_retro") ||
            !reg.find_by_id("amber_crt") || !reg.find_by_id("wireframe_light") ||
            !reg.find_by_id("windows7_aero")) {
            std::fprintf(stderr, "[FAIL] Phase 12 failed to load all 5 built-in .theme definitions (loaded=%zu).\n",
                         reg.themes().size());
            return 1;
        }

        fs::path p12_themes_dir = tmp_dir / "p12_themes";
        fs::create_directories(p12_themes_dir, ec);
        fs::path custom_theme_path = p12_themes_dir / "custom_neon_glass.theme";
        {
            std::ofstream tf(custom_theme_path, std::ios::binary | std::ios::trunc);
            tf << "[meta]\n"
               << "id = custom_neon_glass\n"
               << "name = Custom Neon Glass\n"
               << "author = VerifySuite\n"
               << "description = Phase 12 verification custom INI glass theme.\n"
               << "light_content = false\n"
               << "spectrogram_ramp = custom\n\n"
               << "[palette]\n"
               << "bg_main = #10142440\n"
               << "bg_panel = #18203448\n"
               << "bg_content = #141822F8\n"
               << "bg_content_alt = #1A202EF8\n"
               << "bg_recessed = #0E111AFF\n"
               << "bg_vis_canvas = #080A10FF\n"
               << "bg_header = #243052A0\n"
               << "bg_active_tab = #4466B8E0\n"
               << "bg_selection = #2E4880FF\n"
               << "bg_popup = #161C2AFC\n"
               << "text_primary = #F0F4FFFF\n"
               << "text_secondary = #9AA8C8FF\n"
               << "text_chrome = #FFFFFFFF\n"
               << "text_on_accent = #0A1018FF\n"
               << "accent_primary = #50C8FFFF\n"
               << "accent_secondary = #40E8A0FF\n"
               << "spec_stop_0 = #04060CFF\n"
               << "spec_stop_1 = #183080FF\n"
               << "spec_stop_2 = #8020C0FF\n"
               << "spec_stop_3 = #F04090FF\n"
               << "spec_stop_4 = #FFF4D0FF\n\n"
               << "[metrics]\n"
               << "window_rounding = 6.0\n"
               << "frame_rounding = 5.0\n\n"
               << "[glass]\n"
               << "translucent_window = true\n"
               << "compositor_blur = true\n"
               << "kawase_blur = true\n"
               << "allow_tint_presets = false\n"
               << "tint_color = #4488EE\n"
               << "glass_opacity = 0.72\n"
               << "ambient_cover_refraction = true\n\n"
               << "[chrome]\n"
               << "double_bevel = true\n"
               << "glossy_headers = true\n"
               << "diagonal_streaks = true\n"
               << "text_halo = true\n";
        }
        reg.reload(p12_themes_dir.string());
        const xcm::ThemeDefinition* custom_def = reg.find_by_id("custom_neon_glass");
        if (!custom_def || custom_def->is_builtin ||
            custom_def->name != "Custom Neon Glass" ||
            !custom_def->glass.translucent_window || !custom_def->glass.kawase_blur ||
            !custom_def->chrome.double_bevel || !custom_def->chrome.glossy_headers ||
            custom_def->spectrogram_ramp != xcm::SpectrogramRampId::Custom ||
            std::fabs(custom_def->metrics.window_rounding - 6.0f) > 1e-3f) {
            std::fprintf(stderr, "[FAIL] Phase 12 custom .theme INI parsing failed.\n");
            return 1;
        }
        const xcm::ThemePalette custom_pal = xcm::resolve_theme_palette(*custom_def, 0, 0.62f);
        const ImU32 spec_lo = xcm::spectrogram_heatmap_color(0.0f, custom_pal);
        const ImU32 spec_hi = xcm::spectrogram_heatmap_color(1.0f, custom_pal);
        if (spec_lo != custom_pal.spec_stops[0] || spec_hi != custom_pal.spec_stops[4]) {
            std::fprintf(stderr, "[FAIL] Phase 12 custom 5-stop spectrogram ramp interpolation failed.\n");
            return 1;
        }

        // (c) Windows 7 Explorer-Style Aero Glass contrast & translucency invariants
        auto calc_luma = [](ImU32 col) -> float {
            const float r = static_cast<float>((col >> 0)  & 0xFFu) / 255.0f;
            const float g = static_cast<float>((col >> 8)  & 0xFFu) / 255.0f;
            const float b = static_cast<float>((col >> 16) & 0xFFu) / 255.0f;
            return 0.2126f * r + 0.7152f * g + 0.0722f * b;
        };
        const xcm::ThemePalette win7_pal = xcm::get_theme_palette("windows7_aero", xcm::ThemeId::Windows7Aero, 0, 0.62f);
        const uint32_t win7_chrome_a  = (win7_pal.bg_panel   >> 24) & 0xFFu;
        const uint32_t win7_content_a = (win7_pal.bg_content >> 24) & 0xFFu;
        if (!win7_pal.translucent_window || !win7_pal.light_content ||
            win7_chrome_a == 0u || win7_chrome_a >= 255u ||
            win7_content_a < 240u ||
            calc_luma(win7_pal.bg_content) < 0.85f ||
            calc_luma(win7_pal.text_primary) > 0.25f ||
            calc_luma(win7_pal.text_chrome) < 0.85f ||
            calc_luma(win7_pal.bg_vis_canvas) > 0.20f) {
            std::fprintf(stderr, "[FAIL] Phase 12 Windows 7 Explorer Aero contrast/translucency invariants failed.\n");
            return 1;
        }

        // (d) Persist custom active_theme_key and verify legacy top_deck_tab=2 (ColorThemes) migrates safely to Equalizer (0)
        xcm::DatabaseManager p12_db;
        if (!p12_db.open(":memory:")) return 1;
        xcm::DbSessionState p12_sess{};
        p12_sess.top_deck_tab     = 2; // Legacy ColorThemes tab removed in v0.7.0
        p12_sess.active_theme_key = "custom_neon_glass";
        if (!p12_db.save_session_state(p12_sess)) {
            std::fprintf(stderr, "[FAIL] Phase 12 save_session_state failed.\n");
            return 1;
        }
        xcm::UiState p12_ui;
        p12_ui.init_defaults(&audio.master_eq(), nullptr, &p12_db);
        if (p12_ui.active_theme_key != "custom_neon_glass" ||
            p12_ui.top_deck_tab != xcm::TopDeckRightTab::Equalizer) {
            std::fprintf(stderr, "[FAIL] Phase 12 session restore/migration failed (theme=%s, tab=%d).\n",
                         p12_ui.active_theme_key.c_str(), static_cast<int>(p12_ui.top_deck_tab));
            return 1;
        }

        // Restore standard ThemeRegistry state for subsequent tests
        reg.reload();
    }
    std::printf("  [OK] Phase 12 UI Modularization, Complete Dropdown Alignment & External INI Theme Engine (Explorer Aero + Custom .theme)\n");

    // 5i. Verify Phase 13 (v0.7.1): Standards-Compliant ReplayGain 2.0 (EBU R128 / ITU-R BS.1770-4) Scanner
    {
        auto write_calibrated_sine_wav = [](const std::string& path, int sr, int duration_ms,
                                            double freq_hz, double peak_amp) -> bool {
            std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
            if (!ofs.is_open()) return false;
            const uint32_t num_frames = static_cast<uint32_t>((static_cast<uint64_t>(sr) * duration_ms) / 1000ULL);
            const uint16_t channels = 2;
            const uint16_t bits_per_sample = 16;
            const uint32_t data_bytes = num_frames * channels * (bits_per_sample / 8);
            const uint32_t riff_size = 36 + data_bytes;
            const uint32_t byte_rate = static_cast<uint32_t>(sr) * channels * (bits_per_sample / 8);
            const uint16_t block_align = channels * (bits_per_sample / 8);
            const uint32_t fmt_chunk_sz = 16;
            const uint16_t audio_fmt = 1;

            ofs.write("RIFF", 4);
            ofs.write(reinterpret_cast<const char*>(&riff_size), 4);
            ofs.write("WAVE", 4);
            ofs.write("fmt ", 4);
            ofs.write(reinterpret_cast<const char*>(&fmt_chunk_sz), 4);
            ofs.write(reinterpret_cast<const char*>(&audio_fmt), 2);
            ofs.write(reinterpret_cast<const char*>(&channels), 2);
            uint32_t sr_u32 = static_cast<uint32_t>(sr);
            ofs.write(reinterpret_cast<const char*>(&sr_u32), 4);
            ofs.write(reinterpret_cast<const char*>(&byte_rate), 4);
            ofs.write(reinterpret_cast<const char*>(&block_align), 2);
            ofs.write(reinterpret_cast<const char*>(&bits_per_sample), 2);
            ofs.write("data", 4);
            ofs.write(reinterpret_cast<const char*>(&data_bytes), 4);

            constexpr double kTwoPi = 6.28318530717958647692;
            for (uint32_t i = 0; i < num_frames; ++i) {
                const double t = static_cast<double>(i) / static_cast<double>(sr);
                const double v = std::clamp(peak_amp * std::sin(kTwoPi * freq_hz * t), -1.0, 1.0);
                const int16_t s = static_cast<int16_t>(std::llround(v * 32767.0));
                ofs.write(reinterpret_cast<const char*>(&s), 2);
                ofs.write(reinterpret_cast<const char*>(&s), 2);
            }
            return ofs.good();
        };

        // (a) EBU Tech 3341 Test #1: 997 Hz stereo sine across 44.1 kHz, 48 kHz & 96 kHz
        constexpr double kTwoPi = 6.28318530717958647692;
        const int test_srs[] = {44100, 48000, 96000};
        for (int sr : test_srs) {
            const size_t n_frames = static_cast<size_t>(sr) * 2U;
            std::vector<float> buf(n_frames * 2U, 0.0f);

            // -23.0 dBFS peak stereo sine -> -23.00 LUFS -> ReplayGain 2.0 = +5.00 dB
            const double amp_23 = std::pow(10.0, -23.0 / 20.0);
            for (size_t i = 0; i < n_frames; ++i) {
                const float v = static_cast<float>(amp_23 * std::sin(kTwoPi * 997.0 * static_cast<double>(i) / sr));
                buf[2 * i] = v;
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
                buf[2 * i] = v;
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
                gated_buf[2 * i] = v;
                gated_buf[2 * i + 1] = v;
            }
            for (size_t i = 0; i < quiet_frames; ++i) {
                const float v = static_cast<float>(amp_35 * std::sin(kTwoPi * 997.0 * static_cast<double>(i) / sr));
                gated_buf[2 * (loud_frames + i)] = v;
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
                tp_buf[2 * i] = v;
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

        // Verify synchronous pooled Album Loudness: Track 0 (-10 LUFS) + Track 1 (-28 LUFS, 3x longer)
        // Pooled EBU R128 relative gate (-10 LU, Gamma_r = -26.16 LUFS) rejects Track 1's -28 LUFS blocks,
        // keeping pooled Album Loudness right at -10 LUFS (-8.0 dB), unlike naive gain averaging (+1..+5.5 dB)!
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

        // End-to-end Metadata Editor batch scan -> Save Both -> immediate AudioEngine sync -> TagLib file readback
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
        p13_ui.init_defaults(&p13_audio.master_eq(), &p13_audio, &p13_db);
        p13_ui.replaygain_enabled = true;
        p13_ui.shuffle_enabled    = true; // Prefer track_gain_db on active playback check
        p13_ui.queue_play_tracks({0, 1});

        // Find index of loud vs quiet track deterministically by filepath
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

        // Verify per-track distinct gains + unified pooled album gain in UiState & AudioEngine live linear gain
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

        // Verify on-disk TagLib persistence via fresh scan_single_file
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

        // Verify untracked file enforces DatabaseOnly/Both rejection while allowing Calculate + Write to File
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

        // Verify RFC 7845 Opus R128_*_GAIN Q7.8 (-23 LUFS) <-> ReplayGain 2.0 (-18 LUFS) round-trip
        const std::string q78_str = xcm::LibraryScanner::format_r128_q78_gain(-6.42f);
        float parsed_opus_rg = 0.0f;
        if (!xcm::LibraryScanner::parse_r128_q78_gain(q78_str, parsed_opus_rg) ||
            std::fabs(parsed_opus_rg - (-6.42f)) > 0.01f) {
            std::fprintf(stderr, "[FAIL] Phase 13 Opus R128 Q7.8 round-trip failed (q78=%s, parsed=%.4f).\n",
                         q78_str.c_str(), parsed_opus_rg);
            return 1;
        }

        // (e) Patch v0.7.2: Per-Album Grouping when selecting tracks across multiple albums or partial albums
        //     Album Alpha: alpha_01 (-10 LUFS, 2s, UNSELECTED sibling) + alpha_02 (-28 LUFS, 6s, SELECTED) => Album Gain = -8.00 dB
        //     Album Beta:  beta_01  (-22 LUFS, 2s, SELECTED)           + beta_02  (-22 LUFS, 2s, UNSELECTED) => Album Gain = +4.00 dB
        //     Selecting {alpha_02, beta_01} and clicking [Calculate Album Gain] MUST pool each track strictly
        //     with its own album's tracks (never merging Alpha + Beta) and store distinct per-album gains!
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
        ma_ui.init_defaults(&audio.master_eq(), nullptr, &ma_db);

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

        // Select ONLY alpha_02 (Album Alpha) and beta_01 (Album Beta) — two distinct albums, partial selections!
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

        // alpha_02 must have Album Alpha's pooled gain (-8.0 dB, NOT +10 dB solo),
        // beta_01 must have Album Beta's independent gain (+4.0 dB, NOT contaminated by Alpha),
        // and unselected siblings alpha_01 / beta_02 must remain untouched!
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

        // Also verify two tracks with no album ("Unknown Album") are NEVER pooled into one combined album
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
    }
    std::printf("  [OK] Phase 13 ReplayGain 2.0 Scanner (BS.1770-4 K-Weighting, -70/-10 Gates, 4x True Peak, Per-Album Pooling, TagLib/R128 & Live Audio Sync)\n");

    // 6. Verify Phase 4 & 4.5 MPRIS2 D-Bus (including mpris:artUrl & xesam:discNumber) + System Tray
    xcm_mpris_service_t* mpris_test = xcm_mpris_create();
    if (!mpris_test) {
        std::fprintf(stderr, "[FAIL] Phase 4 xcm_mpris_create failed.\n");
        return 1;
    }
    xcm_mpris_state_t mstate{};
    mstate.playback_status = 1;
    mstate.loop_status     = 1;
    mstate.shuffle         = true;
    mstate.autodj_enabled  = true;
    mstate.window_visible  = true;
    mstate.volume          = 0.82;
    mstate.position_us     = 45000000;
    mstate.length_us       = 180000000;
    mstate.track_id        = ui.all_tracks[0].track_id;
    mstate.track_num       = 1;
    mstate.disc_num        = 1;
    mstate.bpm_int         = 124;
    std::snprintf(mstate.title,   sizeof(mstate.title),   "%s", ui.all_tracks[0].title.c_str());
    std::snprintf(mstate.artist,  sizeof(mstate.artist),  "%s", ui.all_tracks[0].artist.c_str());
    std::snprintf(mstate.album,   sizeof(mstate.album),   "%s", ui.all_tracks[0].album.c_str());
    std::snprintf(mstate.art_url, sizeof(mstate.art_url), "file:///tmp/xcmusic_verify_cover.jpg");
    xcm_mpris_update_state(mpris_test, &mstate);
    xcm_mpris_emit_seeked(mpris_test, 50000000);
    xcm_mpris_poll(mpris_test);
    if (!xcm_mpris_verify_loopback(mpris_test)) {
        std::fprintf(stderr, "[FAIL] Phase 4 MPRIS2 & System Tray D-Bus loopback verification failed.\n");
        xcm_mpris_destroy(mpris_test);
        return 1;
    }
    xcm_mpris_destroy(mpris_test);

    // 7. Verify full Dear ImGui layout pass across all 4 Workspace Tabs, 4 Library Views & 4 Color Themes
    xcm::AppWindow test_win;
    if (!test_win.verify_headless_ui_pass(&audio.master_eq(), &audio, &db)) {
        std::fprintf(stderr, "[FAIL] Headless UI layout verification failed.\n");
        return 1;
    }

    // Verify Close-to-Tray minimization & window restore state transitions
    test_win.state().close_to_tray = true;
    test_win.request_window_close_or_tray();
    if (!test_win.is_hidden_to_tray()) {
        std::fprintf(stderr, "[FAIL] Close-to-tray failed to hide window state.\n");
        return 1;
    }
    test_win.restore_from_tray();
    if (test_win.is_hidden_to_tray()) {
        std::fprintf(stderr, "[FAIL] Restore-from-tray failed to restore window state.\n");
        return 1;
    }
    std::printf("  [OK] Phase 4 Desktop Integration (MPRIS2 D-Bus, StatusNotifierItem + DBusMenu System Tray, Close-to-Tray)\n");

    // Also verify empty library state (0 tracks) renders cleanly without assertions
    xcm::DatabaseManager empty_db;
    if (!empty_db.open(":memory:") || !test_win.verify_headless_ui_pass(&audio.master_eq(), &audio, &empty_db)) {
        std::fprintf(stderr, "[FAIL] Empty-library headless UI layout verification failed.\n");
        return 1;
    }
    std::printf("  [OK] Dear ImGui full layout pass (4 Workspace Tabs, 4 Library Views, 5 Color Themes incl. Aero Glass, 6 Studio Vis Modes)\n");

    fs::remove_all(tmp_dir, ec);
    std::printf("[xcMusic] All core subsystems verified successfully.\n");
    return 0;
}

int run_library_diagnostics(const std::string& folder_path) {
    xcm::DatabaseManager db;
    if (!db.open(":memory:")) return 1;
    xcm::LibraryScanner scanner;
    scanner.scan_directories_sync(db, {folder_path});
    xcm::MirIndexer indexer;
    indexer.analyze_pending_sync(db, true);

    auto tracks = db.load_all_tracks();
    auto analyses = db.load_all_mir_analyses();
    std::printf("=== MIR Diagnostics for %zu tracks ===\n", tracks.size());
    for (const auto& t : tracks) {
        const xcm::MirTrackAnalysis* ma = nullptr;
        for (const auto& a : analyses) {
            if (a.track_id == t.track_id) { ma = &a; break; }
        }
        std::printf("Track: [%s] %s - %s (%.1fs)\n",
                    t.album.c_str(), t.artist.c_str(), t.title.c_str(), t.duration_sec);
        std::printf("  BPM: %.1f | Key: %s (%u) | Energy: %.3f | Vocal: %.3f | Beats: %u | Cues: %zu\n",
                    t.nominal_bpm, xcm::UiState::camelot_key_name(t.camelot_key), t.camelot_key,
                    t.global_energy, t.vocal_activity, t.num_beats, ma ? ma->cues.size() : 0);
        if (ma) {
            for (size_t c = 0; c < ma->cues.size(); ++c) {
                const auto& cue = ma->cues[c];
                std::printf("    Cue %2zu: %-5s @ %6.2fs (rel=%.2f, rem=%.1fs) | %2uB | Key=%s | Voc=%.2f | RMS(L/M/H)=%.3f/%.3f/%.3f\n",
                            c, xcm::AutoDjPlanner::section_type_name(cue.type),
                            cue.timestamp_sec,
                            cue.timestamp_sec / std::max(1.0, t.duration_sec),
                            t.duration_sec - cue.timestamp_sec,
                            cue.phrase_length_bars,
                            xcm::UiState::camelot_key_name(cue.camelot_key),
                            cue.vocal_activity,
                            cue.rms_low, cue.rms_mid, cue.rms_high);
            }
        }
    }

    xcm::AutoDjPlanner planner;
    planner.rebuild_graph_from_db(db);
    if (!tracks.empty()) {
        std::printf("\n=== Sample Transition Sequence ===\n");
        uint64_t cur_id = tracks[0].track_id;
        for (size_t step = 0; step < std::min<size_t>(10, tracks.size()); ++step) {
            auto plan = planner.plan_next_transition(cur_id, true, true);
            if (!plan.valid) break;
            const auto* na = planner.find_node(plan.command.outgoing_track_id);
            const auto* nb = planner.find_node(plan.command.incoming_track_id);
            std::printf("Step %zu: %s (%.1f BPM, out=%.1fs / %.1fs, rem=%.1fs) -> %s (%.1f BPM, in=%.1fs) | %s (%uB, shift=%+d, J=%.3f)\n",
                        step + 1,
                        na ? na->title.c_str() : "?", na ? na->nominal_bpm : 0.0f,
                        plan.command.out_cue.timestamp_sec, na ? na->duration_sec : 0.0,
                        (na ? na->duration_sec : 0.0) - plan.command.out_cue.timestamp_sec,
                        nb ? nb->title.c_str() : "?", nb ? nb->nominal_bpm : 0.0f,
                        plan.command.in_cue.timestamp_sec,
                        xcm::AutoDjPlanner::template_short_name(plan.command.template_id),
                        plan.command.overlap_bars, plan.command.semitone_shift, plan.command.edge_cost);
            cur_id = plan.command.incoming_track_id;
        }
    }
    return 0;
}

} // namespace

int main(int argc, char* argv[]) {
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--verify-init") == 0) {
            return run_headless_verification();
        }
        if (std::strcmp(argv[i], "--diagnose-library") == 0 && i + 1 < argc) {
            return run_library_diagnostics(argv[i + 1]);
        }
    }

    xcm::DatabaseManager db;
    if (!db.open("xcmusic.db")) {
        return 1;
    }

    xcm::AudioEngine audio;
    if (!audio.init_dsp_buffers(44100.0f) || !audio.start_device()) {
        return 1;
    }

    xcm_mpris_service_t* mpris = xcm_mpris_create();

    xcm::AppWindow window;
    if (!window.init("xcMusic", 1360, 820, &audio.master_eq(), &audio, &db, mpris)) {
        xcm_mpris_destroy(mpris);
        return 1;
    }

    int rc = window.run_loop();
    xcm_mpris_destroy(mpris);
    return rc;
}
