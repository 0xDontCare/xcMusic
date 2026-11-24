#include "test_helpers.hpp"

#include "audio/audio_engine.hpp"
#include "autodj/autodj_types.h"
#include "autodj/indexer.hpp"
#include "autodj/mixer.hpp"
#include "autodj/planner.hpp"
#include "db/database.hpp"
#include "db/library_scanner.hpp"
#include "dsp/dsp_primitives.h"
#include "ui/ui_state.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <unordered_set>
#include <vector>

namespace xcm::test {

int run_suite_autodj() {
    namespace fs = std::filesystem;
    std::error_code ec;
    TempDirGuard tmp("autodj");
    const fs::path& tmp_dir = tmp.path();

    // 1. Phase 5.1: Offline MIR Indexer (STFT/ODF/Ellis DP/Foote SSM/Vocal/Krumhansl/Waveform/Mood + 48k->44.1k)
    xcm::DatabaseManager db;
    if (!db.open(":memory:")) return 1;

    const std::string wav1 = (tmp_dir / "01_Alpha.wav").string();
    const std::string wav2 = (tmp_dir / "02_Beta.wav").string();
    const std::string wav3 = (tmp_dir / "03_Gamma.wav").string();
    write_test_wav_file(wav1, 44100, 8000, 120.0f, true);
    write_test_wav_file(wav2, 44100, 8500, 124.0f, false);
    write_test_wav_file(wav3, 48000, 8000, 126.0f, true);

    db.add_library_folder(tmp_dir.string());
    xcm::LibraryScanner scanner;
    if (scanner.scan_directories_sync(db, {tmp_dir.string()}) != 3) {
        std::fprintf(stderr, "[FAIL] autodj LibraryScanner prerequisite failed.\n");
        return 1;
    }

    xcm::MirIndexer mir_indexer;
    size_t mir_analyzed = mir_indexer.analyze_pending_sync(db, true);
    auto mir_records = db.load_all_mir_analyses();
    if (mir_analyzed != 3 || mir_records.size() != 3 || mir_indexer.realtime_speed_factor() < 20.0) {
        std::fprintf(stderr, "[FAIL] Phase 5.1 MIR Indexer failed (analyzed=%zu, records=%zu, speed=%.1fx RT).\n",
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
            std::fprintf(stderr, "[FAIL] Phase 5.1 invalid MIR descriptor for track 0x%llx.\n",
                         static_cast<unsigned long long>(mrec.track_id));
            return 1;
        }
        bool any_wf_nonzero = false;
        for (uint8_t b : mrec.waveform_rgb) {
            if (b > 0) { any_wf_nonzero = true; break; }
        }
        if (!any_wf_nonzero) {
            std::fprintf(stderr, "[FAIL] Phase 9 MIR multi-band waveform_rgb is all zeros.\n");
            return 1;
        }
        for (const auto& cue : mrec.cues) {
            if (cue.beat_index >= mrec.is_downbeat.size() || mrec.is_downbeat[cue.beat_index] == 0) {
                std::fprintf(stderr, "[FAIL] Phase 5.1 cue at beat %u is not aligned to a downbeat.\n", cue.beat_index);
                return 1;
            }
        }
    }

    {
        std::vector<float> src_48k(48000 * 2, 0.25f);
        std::vector<float> dst_44k;
        xcm::MirIndexer::resample_stereo_to_44k1(src_48k.data(), 48000, 48000, dst_44k);
        if (dst_44k.size() != 44100 * 2) {
            std::fprintf(stderr, "[FAIL] Phase 5 48kHz -> 44.1kHz stereo resampler frame count mismatch.\n");
            return 1;
        }
    }
    std::printf("  [OK] Phase 5.1 AutoDJ Offline MIR Indexer (%zu tracks, %.0fx real-time/core)\n",
                mir_analyzed, mir_indexer.realtime_speed_factor());

    // 2. Phase 5.2: Camelot Torus, 500-Song 100-Step Beam Search, 90% Tabu FIFO Eviction & O(1) Async Snapshot Clone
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

        // Verify O(1) snapshot clone shares immutable node storage and computes identical deterministic plan
        xcm::AutoDjPlanner snap = sim_planner.clone_for_async_planning();
        if (snap.nodes().data() != sim_planner.nodes().data()) {
            std::fprintf(stderr, "[FAIL] Phase 14 AutoDjPlanner::clone_for_async_planning did not share O(1) graph snapshot.\n");
            return 1;
        }
        auto sync_res = sim_planner.plan_next_transition(10000ULL, false, true);
        auto snap_res = snap.plan_next_transition(10000ULL, false, true);
        if (!sync_res.valid || !snap_res.valid ||
            sync_res.command.incoming_track_id != snap_res.command.incoming_track_id) {
            std::fprintf(stderr, "[FAIL] Phase 14 cloned AutoDjPlanner snapshot diverged from primary planner.\n");
            return 1;
        }

        std::unordered_set<uint64_t> visited_100;
        uint64_t cur_tid = 10000ULL;
        visited_100.insert(cur_tid);
        for (int step = 0; step < 100; ++step) {
            auto plan_res = sim_planner.plan_next_transition(cur_tid, true, false);
            if (!plan_res.valid ||
                plan_res.command.incoming_track_id == 0 ||
                plan_res.selected_beam_path.size() < 4 ||
                visited_100.count(plan_res.command.incoming_track_id) > 0) {
                std::fprintf(stderr, "[FAIL] Phase 5.2 500-song Beam Search simulation failed at step %d.\n", step);
                return 1;
            }
            cur_tid = plan_res.command.incoming_track_id;
            visited_100.insert(cur_tid);
        }

        std::vector<xcm::PlannerTrackNode> small_pool(
            sim_planner.nodes().begin(), sim_planner.nodes().begin() + 10);
        sim_planner.set_track_pool(std::move(small_pool));
        sim_planner.reset_session();
        cur_tid = 10000ULL;
        for (int step = 0; step < 25; ++step) {
            auto plan_res = sim_planner.plan_next_transition(cur_tid, true, true);
            if (!plan_res.valid || plan_res.command.incoming_track_id == cur_tid || sim_planner.tabu_size() >= 10) {
                std::fprintf(stderr, "[FAIL] Phase 5.2 90%% Tabu FIFO eviction failed at step %d.\n", step);
                return 1;
            }
            cur_tid = plan_res.command.incoming_track_id;
        }
    }
    std::printf("  [OK] Phase 5.2 AutoDJ Graph Pathfinder (500-song 100-step zero-repeat, Tabu FIFO, O(1) Snapshot Clone)\n");

    // 3. Phase 6: BeatLooper 5ms Splice, Dub Echo Freeze-Out, T1-T4 Envelopes, Live T3 Promotion & Real FLAC Check
    {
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
        if (looper.iteration_count() < 2) return 1;
        size_t wrap_idx = looper.loop_frames();
        float wrap_step_l = std::fabs(looped_out[2 * wrap_idx] - looped_out[2 * (wrap_idx - 1)]);
        if (wrap_step_l > 0.12f) {
            std::fprintf(stderr, "[FAIL] Phase 6 BeatLooper wrap boundary discontinuity too large (%.4f).\n", wrap_step_l);
            return 1;
        }

        xcm_dub_echo_t dub_echo{};
        if (!xcm_dub_echo_init(&dub_echo, 44100.0f, 65536)) return 1;
        std::vector<float> echo_buf(4096 * 2, 0.0f);
        for (size_t i = 0; i < 2048; ++i) {
            echo_buf[2 * i]     = test_wave[2 * i];
            echo_buf[2 * i + 1] = test_wave[2 * i + 1];
        }
        xcm_dub_echo_process_stereo(&dub_echo, echo_buf.data(), 2048, 0.04f, 0.68f, 180.0f, 1.0f, 0.75f);
        xcm_dub_echo_process_stereo(&dub_echo, &echo_buf[2048 * 2], 2048, 0.04f, 0.68f, 950.0f, 0.0f, 0.85f);
        float tail_energy = 0.0f, max_peak = 0.0f;
        for (size_t i = 2048 * 2; i < 4096 * 2; ++i) {
            float v = std::fabs(echo_buf[i]);
            tail_energy += v * v;
            max_peak = std::max(max_peak, v);
        }
        xcm_dub_echo_free(&dub_echo);
        if (tail_energy < 1e-3f || max_peak > 1.05f) return 1;

        float ga_l = 0.0f, ga_m = 0.0f, ga_h = 0.0f;
        float gb_l = 0.0f, gb_m = 0.0f, gb_h = 0.0f;
        float hpf_fc = 0.0f, edry = 0.0f, ewet = 0.0f, efb = 0.0f;
        xcm::AutoDjMixer::compute_template_envelope(
            TRANS_T1_PHRASE_BLEND_BASS_SWAP, 0.50f, 32,
            ga_l, ga_m, ga_h, gb_l, gb_m, gb_h, hpf_fc, edry, ewet, efb);
        if (std::fabs(ga_l - 0.5f) > 0.05f || std::fabs(gb_l - 0.5f) > 0.05f ||
            std::fabs(ga_m - 0.7071f) > 0.02f || std::fabs(gb_m - 0.7071f) > 0.02f) return 1;

        xcm::AutoDjMixer::compute_template_envelope(
            TRANS_T2_INTRO_BEAT_LOOP_ROLL, 0.0f, 32,
            ga_l, ga_m, ga_h, gb_l, gb_m, gb_h, hpf_fc, edry, ewet, efb);
        if (std::fabs(hpf_fc - 800.0f) > 1.0f) return 1;

        xcm::AutoDjMixer::compute_template_envelope(
            TRANS_T4_DUB_ECHO_FREEZE_OUT, 0.75f, 8,
            ga_l, ga_m, ga_h, gb_l, gb_m, gb_h, hpf_fc, edry, ewet, efb);
        if (edry > 1e-4f || ewet <= 0.1f || gb_l < 0.95f) return 1;

        xcm::AudioEngine audio;
        if (!audio.init_dsp_buffers(44100.0f)) return 1;
        audio.load_track(wav2, 200.0f, 8, 1.5, true);
        audio.load_deck_b(wav1, 196.0f, 1, 1.2);
        TransitionCommand t3_cmd{};
        t3_cmd.template_id           = TRANS_T3_HARMONIC_PITCH_BRIDGE;
        t3_cmd.overlap_bars          = 1;
        t3_cmd.semitone_shift        = 1;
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
    }
    std::printf("  [OK] Phase 6 AutoDJ Mixing Engine (5ms BeatLooper, Dub Echo, T1-T4 Envelopes, T3 Promotion)\n");

    // 4. Phase 9: Strict Mix Pool Integrity, Legacy mir_version=3 Preservation, Subset MIR Gate, Music Squares 4-Quadrant Bias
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
            return 1;
        }

        xcm::DatabaseManager p9_db;
        if (!p9_db.open(":memory:")) return 1;
        p9_db.add_library_folder(p9_lib_dir.string());
        xcm::LibraryScanner p9_scan;
        if (p9_scan.scan_directories_sync(p9_db, {p9_lib_dir.string()}) != 4) return 1;

        auto p9_recs = p9_db.load_all_tracks();
        uint64_t stale_tid = p9_recs[2].track_id;
        {
            char sql[256];
            std::snprintf(sql, sizeof(sql),
                          "UPDATE autodj_analysis SET status = 1, mir_version = 3 WHERE track_id = %lld;",
                          static_cast<long long>(stale_tid));
            sqlite3_exec(p9_db.handle(), sql, nullptr, nullptr, nullptr);
            if (!p9_db.initialize_schema()) return 1;
            xcm::MirTrackAnalysis stale_check;
            if (!p9_db.load_mir_analysis(stale_tid, stale_check) ||
                stale_check.status != 1 || stale_check.mir_version != 3) {
                std::fprintf(stderr, "[FAIL] Phase 9 schema init wiped legacy mir_version=3 track.\n");
                return 1;
            }
        }

        xcm::UiState p9_ui;
        p9_ui.init_defaults(nullptr, &p9_db);
        if (p9_ui.mir_indexer.is_indexing()) return 1;

        p9_ui.set_autodj_source(1);
        if (p9_ui.autodj_pool_status.ready ||
            p9_ui.autodj_pool_status.pending_or_stale_cnt != 4 ||
            !p9_ui.autodj_planner.nodes().empty() ||
            p9_ui.set_autodj_enabled(true) ||
            p9_ui.autodj_enabled) return 1;

        p9_ui.set_autodj_source(0);
        if (p9_ui.autodj_pool_status.ready || !p9_ui.autodj_planner.nodes().empty() || p9_ui.set_autodj_enabled(true)) {
            return 1;
        }

        int idx_a1 = -1, idx_a2 = -1;
        for (int i = 0; i < static_cast<int>(p9_ui.all_tracks.size()); ++i) {
            if (p9_ui.all_tracks[i].title == "Solar Pulse")    idx_a1 = i;
            if (p9_ui.all_tracks[i].title == "Bright Horizon") idx_a2 = i;
        }
        if (idx_a1 < 0 || idx_a2 < 0) return 1;

        p9_ui.queue_play_tracks({idx_a1});
        p9_ui.enqueue_external_file(p9_ext, false);
        if (p9_ui.autodj_pool_status.tracked_count != 1 ||
            p9_ui.autodj_pool_status.untracked_count != 1 ||
            p9_ui.autodj_pool_status.ready ||
            !p9_ui.autodj_planner.nodes().empty() ||
            p9_ui.toggle_autodj_enabled()) return 1;

        p9_ui.queue_enqueue_tracks({idx_a2});
        if (p9_ui.autodj_pool_status.tracked_count != 2 ||
            p9_ui.autodj_pool_status.stale_or_pending_ids.size() != 2 ||
            p9_ui.autodj_pool_status.ready) return 1;

        xcm::MirIndexer p9_mir;
        size_t sub_done = p9_mir.analyze_tracks_sync(p9_db, p9_ui.autodj_pool_status.stale_or_pending_ids, false);
        p9_ui.reload_from_database();
        p9_ui.wait_for_async_tasks();
        if (sub_done != 2 || !p9_ui.autodj_pool_status.ready ||
            p9_ui.autodj_pool_status.ready_graph_nodes != 2 ||
            p9_ui.autodj_pool_status.untracked_count != 1 ||
            !p9_ui.toggle_autodj_enabled() || !p9_ui.autodj_enabled) return 1;

        for (const auto& pn : p9_ui.autodj_planner.nodes()) {
            if (pn.mir_version < xcm::kCurrentMirVersion ||
                pn.waveform_rgb.size() != xcm::kMirWaveformBins * 3 ||
                pn.cues.empty() || pn.arousal < 0.0f || pn.arousal > 1.0f ||
                pn.valence < 0.0f || pn.valence > 1.0f) return 1;
        }

        p9_ui.set_autodj_source(1);
        if (p9_ui.autodj_pool_status.ready || p9_ui.autodj_enabled || p9_ui.set_autodj_enabled(true)) return 1;

        p9_ui.set_autodj_source(2);
        std::snprintf(p9_ui.search_query, sizeof(p9_ui.search_query), "?title=\"Solar Pulse\"");
        p9_ui.rebuild_library_filters();
        if (p9_ui.autodj_pool_status.ready || p9_ui.autodj_planner.nodes().size() != 1 || p9_ui.set_autodj_enabled(true)) return 1;

        std::snprintf(p9_ui.search_query, sizeof(p9_ui.search_query), "?artist=\"PoolGroupA\"");
        p9_ui.rebuild_library_filters();
        if (!p9_ui.autodj_pool_status.ready || p9_ui.autodj_planner.nodes().size() != 2 || !p9_ui.set_autodj_enabled(true)) return 1;

        p9_ui.set_autodj_source(0);
        p9_ui.set_autodj_enabled(true);
        p9_ui.select_queue_pos(0, false, false);
        p9_ui.queue_remove_selected();
        if (p9_ui.autodj_enabled || p9_ui.autodj_pool_status.ready || p9_ui.autodj_planner.nodes().size() != 1) return 1;

        p9_ui.set_autodj_source(2);
        p9_ui.set_music_square_bias(true, 0.82f, 0.28f, 0.65f, true);
        p9_ui.wait_for_async_tasks();
        p9_ui.save_session_to_db(true);

        xcm::UiState p9_restored;
        p9_restored.init_defaults(nullptr, &p9_db);
        if (p9_restored.autodj_source_idx != 2 ||
            !p9_restored.music_square_bias.enabled ||
            std::fabs(p9_restored.music_square_bias.target_valence - 0.82f) > 1e-3f ||
            std::fabs(p9_restored.music_square_bias.target_arousal - 0.28f) > 1e-3f ||
            std::fabs(p9_restored.music_square_bias.sharpness      - 0.65f) > 1e-3f) return 1;

        // 4-quadrant Music Squares bias steering
        if (xcm::AutoDjPlanner::compute_mood_distance(0.1f, 0.9f, {0.9f, 0.1f, 0.0f, true}) != 0.0f ||
            xcm::AutoDjPlanner::compute_mood_distance(0.1f, 0.9f, {0.9f, 0.1f, 0.9f, false}) != 0.0f) return 1;

        std::vector<xcm::PlannerTrackNode> ms_pool;
        auto make_ms_node = [](uint64_t id, float val, float aro) {
            xcm::PlannerTrackNode n;
            n.track_id = id; n.title = "MS_" + std::to_string(id);
            n.artist = "Artist_" + std::to_string(id); n.album = "Album_" + std::to_string(id);
            n.artist_hash = static_cast<uint32_t>(id * 17U); n.album_hash = static_cast<uint32_t>(id * 31U);
            n.duration_sec = 200.0; n.nominal_bpm = 124.0f; n.global_camelot_key = 7;
            n.global_energy = aro; n.vocal_activity = 0.15f; n.valence = val; n.arousal = aro;
            n.mir_status = 1; n.mir_version = xcm::kCurrentMirVersion;
            CuePoint ci{}; ci.timestamp_sec = 20.0;  ci.type = SEC_INTRO; ci.phrase_length_bars = 8; ci.camelot_key = 7; ci.rms_low = 0.3f; ci.rms_mid = 0.3f;
            CuePoint co{}; co.timestamp_sec = 160.0; co.type = SEC_OUTRO; co.phrase_length_bars = 8; co.camelot_key = 7; co.rms_low = 0.3f; co.rms_mid = 0.3f;
            n.cues = {ci, co};
            return n;
        };
        ms_pool.push_back(make_ms_node(1, 0.50f, 0.50f));
        for (int k = 0; k < 4; ++k) {
            const float j = static_cast<float>(k) * 0.02f;
            ms_pool.push_back(make_ms_node(10 + k, 0.86f + j, 0.86f + j));
            ms_pool.push_back(make_ms_node(20 + k, 0.10f + j, 0.86f + j));
            ms_pool.push_back(make_ms_node(30 + k, 0.86f + j, 0.10f + j));
            ms_pool.push_back(make_ms_node(40 + k, 0.10f + j, 0.10f + j));
        }

        xcm::AutoDjPlanner ms_planner;
        ms_planner.set_track_pool(ms_pool);
        ms_planner.set_music_square_bias({0.90f, 0.90f, 0.85f, true});
        uint64_t cur = 1;
        int ej_hits = 0;
        for (int step = 0; step < 12; ++step) {
            auto pl = ms_planner.plan_next_transition(cur, true, true);
            if (!pl.valid || pl.command.incoming_track_id == 0 || pl.command.incoming_track_id == cur) return 1;
            const auto* chosen = ms_planner.find_node(pl.command.incoming_track_id);
            if (step < 4 && chosen && chosen->valence > 0.70f && chosen->arousal > 0.70f) ej_hits++;
            cur = pl.command.incoming_track_id;
        }
        if (ej_hits < 4) return 1;

        ms_planner.reset_session();
        ms_planner.set_music_square_bias({0.10f, 0.10f, 0.85f, true});
        cur = 1;
        int cp_hits = 0;
        for (int step = 0; step < 4; ++step) {
            auto pl = ms_planner.plan_next_transition(cur, true, true);
            const auto* chosen = ms_planner.find_node(pl.command.incoming_track_id);
            if (!pl.valid || !chosen) return 1;
            if (chosen->valence < 0.30f && chosen->arousal < 0.30f) cp_hits++;
            cur = pl.command.incoming_track_id;
        }
        if (cp_hits < 4) return 1;
    }
    std::printf("  [OK] Phase 9 AutoDJ Overhaul (Strict Pool Gate, Subset MIR, Music Squares 4-Quadrant Bias)\n");

    // 5. Phase 11 & Phase 14: Progressive Waypoints, Debounced Drag, Out-Cue Skip & Async Beam Search + Deck B Preload
    {
        auto make_p11_node = [](uint64_t id, float val, float aro) {
            xcm::PlannerTrackNode n;
            n.track_id = id; n.title = "P11_" + std::to_string(id);
            n.artist = "P11_Artist_" + std::to_string(id); n.album = "P11_Album_" + std::to_string(id);
            n.artist_hash = static_cast<uint32_t>(id * 29U); n.album_hash = static_cast<uint32_t>(id * 53U);
            n.duration_sec = 200.0; n.nominal_bpm = 124.0f; n.global_camelot_key = 7;
            n.global_energy = aro; n.vocal_activity = 0.12f; n.valence = val; n.arousal = aro;
            n.mir_status = 1; n.mir_version = xcm::kCurrentMirVersion;
            CuePoint ci{}; ci.timestamp_sec = 18.0;  ci.type = SEC_INTRO; ci.phrase_length_bars = 8; ci.camelot_key = 7; ci.rms_low = 0.3f; ci.rms_mid = 0.3f;
            CuePoint co{}; co.timestamp_sec = 162.0; co.type = SEC_OUTRO; co.phrase_length_bars = 8; co.camelot_key = 7; co.rms_low = 0.3f; co.rms_mid = 0.3f;
            n.cues = {ci, co};
            return n;
        };

        std::vector<xcm::PlannerTrackNode> wp_pool = {
            make_p11_node(100, 0.10f, 0.10f), make_p11_node(101, 0.32f, 0.32f),
            make_p11_node(102, 0.56f, 0.56f), make_p11_node(103, 0.74f, 0.74f),
            make_p11_node(104, 0.88f, 0.88f), make_p11_node(105, 0.91f, 0.89f),
            make_p11_node(106, 0.93f, 0.92f), make_p11_node(107, 0.89f, 0.94f),
            make_p11_node(108, 0.12f, 0.88f)
        };
        xcm::AutoDjPlanner wp_planner;
        wp_planner.set_track_pool(wp_pool);
        wp_planner.set_music_square_bias({0.92f, 0.92f, 0.85f, true});
        auto p_step0 = wp_planner.plan_next_transition(100, true, true);
        const auto* chosen0 = wp_planner.find_node(p_step0.command.incoming_track_id);
        if (!p_step0.valid || !p_step0.has_progressive_waypoint || p_step0.waypoint_steps_remaining < 2 ||
            !chosen0 || chosen0->valence > 0.70f || chosen0->valence < 0.20f) return 1;

        uint64_t wp_cur = p_step0.command.incoming_track_id;
        bool reached_zone = false;
        int  zone_orbit_hits = 0;
        for (int step = 1; step < 10; ++step) {
            auto pl = wp_planner.plan_next_transition(wp_cur, true, true);
            const auto* ch = wp_planner.find_node(pl.command.incoming_track_id);
            if (!pl.valid || !ch || ch->track_id == wp_cur) return 1;
            if (std::hypot(ch->valence - 0.92f, ch->arousal - 0.92f) <= 0.24f) {
                reached_zone = true;
                zone_orbit_hits++;
            }
            wp_cur = ch->track_id;
        }
        if (!reached_zone || zone_orbit_hits < 4) return 1;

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
        if (p11_scan.scan_directories_sync(p11_db, {p11_dir.string()}) != 2) return 1;
        xcm::MirIndexer p11_mir;
        if (p11_mir.analyze_pending_sync(p11_db, true) != 2) return 1;

        xcm::AudioEngine p11_audio;
        if (!p11_audio.init_dsp_buffers(44100.0f)) return 1;
        xcm::UiState p11_ui;
        p11_ui.init_defaults(&p11_audio, &p11_db);
        p11_ui.queue_play_tracks({0, 1});
        p11_ui.set_autodj_source(0);

        p11_ui.set_music_square_bias(true, 0.78f, 0.81f, 0.62f, false);
        if (!p11_ui.music_square_replan_pending) return 1;
        p11_ui.tick(0.25);
        if (p11_ui.music_square_replan_pending) return 1;
        p11_ui.wait_for_async_tasks();

        if (!p11_ui.set_autodj_enabled(true) || !p11_ui.autodj_enabled) return 1;

        // Verify Phase 14 async Beam Search + Deck B preload pipeline end-to-end
        p11_ui.autodj_loaded_deck_b_id   = 0;
        p11_ui.autodj_prefetch_triggered = false;
        p11_ui.request_autodj_next_plan_async(false, true);
        p11_ui.wait_for_async_tasks();
        if (!p11_ui.autodj_planner.last_plan().valid ||
            p11_ui.autodj_deck_b_track < 0 ||
            p11_ui.autodj_loaded_deck_b_id == 0 ||
            !p11_ui.autodj_prefetch_triggered) {
            std::fprintf(stderr, "[FAIL] Phase 14 async AutoDJ Beam Search + Deck B preload failed.\n");
            return 1;
        }

        // Verify AutoDJ Out-Cue Skip on transport_next()
        p11_audio.render_dsp_block(512);
        const int pos_before_next = p11_ui.active_queue_pos;
        const double scheduled_out = p11_ui.autodj_planner.last_plan().command.out_cue.timestamp_sec;
        p11_ui.transport_next();
        p11_audio.render_dsp_block(512);
        const auto tel_after_skip = p11_audio.autodj_telemetry();
        if (!tel_after_skip.transition_active ||
            p11_ui.active_queue_pos != pos_before_next ||
            (scheduled_out > 0.5 && tel_after_skip.deck_a_pos_sec < scheduled_out - 0.5)) {
            std::fprintf(stderr, "[FAIL] Phase 11 AutoDJ Out-Cue Skip failed.\n");
            return 1;
        }
        p11_ui.transport_next();
        p11_ui.tick(0.016);
        p11_ui.wait_for_async_tasks();
        if (p11_ui.active_queue_pos == pos_before_next) return 1;
        p11_ui.set_autodj_enabled(false);

        p11_ui.set_music_square_bias(true, 0.72f, 0.68f, 0.55f, true);
        p11_ui.wait_for_async_tasks();
        p11_ui.standard_crossfade_sec = 4.5f;
        p11_ui.save_session_to_db(true);
        xcm::UiState p11_restored;
        p11_restored.init_defaults(nullptr, &p11_db);
        if (!p11_restored.music_square_bias.enabled ||
            std::fabs(p11_restored.standard_crossfade_sec - 4.5f) > 1e-3f) return 1;
    }
    std::printf("  [OK] Phase 11 & 14 AutoDJ (Progressive Waypoints, Debounced Drag, Out-Cue Skip, Async Beam Search + Deck B Preload)\n");
    return 0;
}

} // namespace xcm::test
