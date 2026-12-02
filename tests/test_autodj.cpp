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

    // 6. Phase 16: MIR v5 (side_mid_ratio, onset_density), Legacy v4 Compatibility,
    //    New Classical DSP Primitives, Refined T1 & T5-T10 Mixing, Decision Matrix & FX Gating
    {
        constexpr double kTwoPi = 2.0 * 3.14159265358979323846;
        constexpr size_t kMirFrames = 44100 * 8; // 8 seconds @ 44.1 kHz

        // 6a. MIR v5 stereo width (side_mid_ratio) & percussive transient density (onset_density)
        std::vector<float> pcm_mono_pad(kMirFrames * 2, 0.0f);
        std::vector<float> pcm_wide_stereo(kMirFrames * 2, 0.0f);
        std::vector<float> pcm_busy_perc(kMirFrames * 2, 0.0f);

        uint32_t rng = 0x13579BDFu;
        auto next_noise = [&]() -> float {
            rng = rng * 1664525u + 1013904223u;
            return (static_cast<float>(rng & 0xFFFFu) / 32767.5f) - 1.0f;
        };

        const double beat_sec_128 = 60.0 / 128.0;
        for (size_t i = 0; i < kMirFrames; ++i) {
            const double t = static_cast<double>(i) / 44100.0;

            // Smooth sustained mono pad (L == R, zero transients)
            float pad = static_cast<float>(0.35 * std::sin(kTwoPi * 220.0 * t) +
                                           0.22 * std::sin(kTwoPi * 330.0 * t) +
                                           0.15 * std::sin(kTwoPi * 440.0 * t));
            pcm_mono_pad[2 * i]     = pad;
            pcm_mono_pad[2 * i + 1] = pad;

            // Wide stereo harmonic intro (decorrelated / out-of-phase L/R -> high RMS(S)/RMS(M))
            float wl = static_cast<float>(0.45 * std::sin(kTwoPi * 330.0 * t) +
                                          0.25 * std::sin(kTwoPi * 660.0 * t));
            float wr = static_cast<float>(-0.42 * std::sin(kTwoPi * 330.0 * t) +
                                          0.28 * std::cos(kTwoPi * 880.0 * t));
            pcm_wide_stereo[2 * i]     = wl;
            pcm_wide_stereo[2 * i + 1] = wr;

            // Busy percussive 8th-note kick + 2.2 kHz snare bursts at 128 BPM
            const double eighth_phase = std::fmod(t, beat_sec_128 * 0.5);
            float hit = 0.0f;
            if (eighth_phase < 0.045) {
                float env = static_cast<float>(std::exp(-eighth_phase * 75.0));
                float kick = static_cast<float>(std::sin(kTwoPi * (140.0 - 950.0 * eighth_phase) * eighth_phase));
                float snare = static_cast<float>(std::sin(kTwoPi * 2200.0 * t)) * 0.55f + next_noise() * 0.45f;
                hit = env * (0.55f * kick + 0.50f * snare);
            }
            float base = static_cast<float>(0.10 * std::sin(kTwoPi * 110.0 * t));
            pcm_busy_perc[2 * i]     = std::clamp(base + hit, -0.95f, 0.95f);
            pcm_busy_perc[2 * i + 1] = std::clamp(base + hit * 0.92f, -0.95f, 0.95f);
        }

        xcm::MirTrackAnalysis ana_pad, ana_wide, ana_busy;
        if (!xcm::MirIndexer::analyze_stereo_pcm_44k1(9001, pcm_mono_pad.data(), kMirFrames, ana_pad, 120.0f) ||
            !xcm::MirIndexer::analyze_stereo_pcm_44k1(9002, pcm_wide_stereo.data(), kMirFrames, ana_wide, 120.0f) ||
            !xcm::MirIndexer::analyze_stereo_pcm_44k1(9003, pcm_busy_perc.data(), kMirFrames, ana_busy, 128.0f)) {
            std::fprintf(stderr, "[FAIL] Phase 16 MIR v5 synthetic analysis failed.\n");
            return 1;
        }
        if (ana_pad.mir_version != 5 || ana_wide.mir_version != 5 || ana_busy.mir_version != 5 ||
            ana_pad.cues.empty() || ana_wide.cues.empty() || ana_busy.cues.empty()) {
            std::fprintf(stderr, "[FAIL] Phase 16 MIR v5 version or cues missing.\n");
            return 1;
        }

        auto avg_cue_smr = [](const xcm::MirTrackAnalysis& a) {
            float s = 0.0f;
            for (const auto& c : a.cues) s += c.side_mid_ratio;
            return s / static_cast<float>(std::max<size_t>(1, a.cues.size()));
        };
        auto avg_cue_onset = [](const xcm::MirTrackAnalysis& a) {
            float s = 0.0f;
            for (const auto& c : a.cues) s += c.onset_density;
            return s / static_cast<float>(std::max<size_t>(1, a.cues.size()));
        };

        const float pad_smr   = avg_cue_smr(ana_pad);
        const float wide_smr  = avg_cue_smr(ana_wide);
        const float pad_onset = avg_cue_onset(ana_pad);
        const float busy_onset = avg_cue_onset(ana_busy);

        if (pad_smr > 0.02f || wide_smr < 0.70f || pad_onset > 0.15f ||
            busy_onset < 0.45f || busy_onset < pad_onset + 0.35f) {
            std::fprintf(stderr,
                         "[FAIL] Phase 16 MIR v5 feature separation failed (pad_smr=%.3f wide_smr=%.3f pad_onset=%.3f busy_onset=%.3f).\n",
                         pad_smr, wide_smr, pad_onset, busy_onset);
            return 1;
        }

        // Verify SQLite round-trip of MIR v5 side_mid_ratio and onset_density
        {
            xcm::DatabaseManager v5_db;
            if (!v5_db.open(":memory:")) return 1;
            xcm::DbTrackRecord r_wide{};
            r_wide.track_id = 9002;
            r_wide.filepath = "/tmp/p16_wide.wav";
            r_wide.title    = "Wide Stereo";
            r_wide.duration_sec = 8.0;
            if (!v5_db.upsert_track(r_wide) || !v5_db.save_mir_analysis(ana_wide)) return 1;

            xcm::MirTrackAnalysis loaded_wide{};
            if (!v5_db.load_mir_analysis(9002, loaded_wide) ||
                loaded_wide.mir_version != 5 ||
                loaded_wide.cues.size() != ana_wide.cues.size() ||
                std::fabs(loaded_wide.cues[0].side_mid_ratio - ana_wide.cues[0].side_mid_ratio) > 1e-4f ||
                std::fabs(loaded_wide.cues[0].onset_density  - ana_wide.cues[0].onset_density)  > 1e-4f) {
                std::fprintf(stderr, "[FAIL] Phase 16 SQLite round-trip of MIR v5 cues failed.\n");
                return 1;
            }
        }

        // 6b. Legacy MIR v4 non-forcing compatibility + [Analyze MIR] upgrade to v5
        {
            fs::path v4_dir = tmp_dir / "p16_v4_compat";
            fs::create_directories(v4_dir, ec);
            std::string v4_w1 = (v4_dir / "v4_track1.wav").string();
            std::string v4_w2 = (v4_dir / "v4_track2.wav").string();
            write_test_wav_file(v4_w1, 44100, 6000, 124.0f, true);
            write_test_wav_file(v4_w2, 44100, 6000, 124.0f, false);

            xcm::DatabaseManager v4_db;
            if (!v4_db.open(":memory:")) return 1;
            v4_db.add_library_folder(v4_dir.string());
            xcm::LibraryScanner v4_scan;
            if (v4_scan.scan_directories_sync(v4_db, {v4_dir.string()}) != 2) return 1;
            xcm::MirIndexer v4_mir;
            if (v4_mir.analyze_pending_sync(v4_db, true) != 2) return 1;

            // Simulate an existing v0.8.1 database whose tracks are at MIR v4 (side_mid_ratio=0, onset_density=0)
            sqlite3_exec(v4_db.handle(), "UPDATE autodj_analysis SET mir_version = 4;", nullptr, nullptr, nullptr);
            sqlite3_exec(v4_db.handle(), "UPDATE autodj_cues SET side_mid_ratio = 0.0, onset_density = 0.0;", nullptr, nullptr, nullptr);
            if (!v4_db.initialize_schema()) return 1;

            xcm::UiState v4_ui;
            v4_ui.init_defaults(nullptr, &v4_db);
            v4_ui.set_autodj_source(1); // Entire Library
            v4_ui.wait_for_async_tasks();

            // v4 tracks MUST stay playable in AutoDJ without forcing re-analysis, while staying queued for upgrade
            if (!v4_ui.autodj_pool_status.ready ||
                v4_ui.autodj_pool_status.analyzed_compat_count != 2 ||
                v4_ui.autodj_pool_status.pending_or_stale_cnt != 0 ||
                v4_ui.autodj_pool_status.stale_or_pending_ids.size() != 2 ||
                !v4_ui.set_autodj_enabled(true) ||
                !v4_ui.autodj_enabled) {
                std::fprintf(stderr, "[FAIL] Phase 16 legacy MIR v4 pool compatibility failed.\n");
                return 1;
            }

            // Explicit [Analyze MIR] upgrades selected Mix Pool from v4 -> v5
            size_t upgraded = v4_mir.analyze_tracks_sync(v4_db, v4_ui.autodj_pool_status.stale_or_pending_ids, false);
            v4_ui.reload_from_database();
            v4_ui.wait_for_async_tasks();
            if (upgraded != 2 ||
                v4_ui.autodj_pool_status.analyzed_fresh_count != 2 ||
                v4_ui.autodj_pool_status.analyzed_compat_count != 0 ||
                !v4_ui.autodj_pool_status.stale_or_pending_ids.empty()) {
                std::fprintf(stderr, "[FAIL] Phase 16 MIR v4 -> v5 pool upgrade failed.\n");
                return 1;
            }
        }

        // 6c. Direct Unit Verification of Refined T1 & All 5 New Classical DSP Primitives
        {
            // Refined T1 sharp downbeat low-end hand-off
            auto t1_pre  = xcm::AutoDjMixer::compute_template_dsp_params(TRANS_T1_PHRASE_BLEND_BASS_SWAP, 0.45f, 32);
            auto t1_mid  = xcm::AutoDjMixer::compute_template_dsp_params(TRANS_T1_PHRASE_BLEND_BASS_SWAP, 0.50f, 32);
            auto t1_post = xcm::AutoDjMixer::compute_template_dsp_params(TRANS_T1_PHRASE_BLEND_BASS_SWAP, 0.55f, 32);
            if (t1_pre.gain_b_low > 1e-5f || t1_pre.gain_a_low < 0.999f ||
                std::fabs(t1_mid.gain_a_low - 0.5f) > 0.02f || std::fabs(t1_mid.gain_b_low - 0.5f) > 0.02f ||
                t1_post.gain_a_low > 1e-5f || t1_post.gain_b_low < 0.999f) {
                std::fprintf(stderr, "[FAIL] Phase 16 refined T1 sharp bass-swap envelope failed.\n");
                return 1;
            }

            // xcm_ms_carve_t: transparent passthrough + aggressive Mid HPF preserving Side
            xcm_ms_carve_t ms{};
            xcm_ms_carve_init(&ms, 44100.0f);
            constexpr size_t kMsN = 4096;
            std::vector<float> ms_mono(kMsN * 2), ms_side(kMsN * 2), ms_thru(kMsN * 2);
            for (size_t i = 0; i < kMsN; ++i) {
                float s = static_cast<float>(0.6 * std::sin(kTwoPi * 440.0 * static_cast<double>(i) / 44100.0));
                ms_mono[2 * i] = s;  ms_mono[2 * i + 1] = s;
                ms_side[2 * i] = s;  ms_side[2 * i + 1] = -s;
                ms_thru[2 * i] = s;  ms_thru[2 * i + 1] = 0.4f * s;
            }
            std::vector<float> ms_thru_ref = ms_thru;
            xcm_ms_carve_process_stereo(&ms, ms_thru.data(), kMsN, 20.0f, 1.0f, 1.0f);
            for (size_t i = 0; i < kMsN * 2; ++i) {
                if (std::fabs(ms_thru[i] - ms_thru_ref[i]) > 1e-5f) {
                    std::fprintf(stderr, "[FAIL] Phase 16 xcm_ms_carve_t 20Hz passthrough not transparent.\n");
                    return 1;
                }
            }
            xcm_ms_carve_reset(&ms);
            xcm_ms_carve_process_stereo(&ms, ms_mono.data(), kMsN, 2800.0f, 0.25f, 1.0f);
            xcm_ms_carve_reset(&ms);
            xcm_ms_carve_process_stereo(&ms, ms_side.data(), kMsN, 2800.0f, 0.25f, 1.0f);
            double mono_e = 0.0, side_e = 0.0;
            for (size_t i = kMsN / 2; i < kMsN; ++i) {
                mono_e += ms_mono[2 * i] * ms_mono[2 * i];
                side_e += ms_side[2 * i] * ms_side[2 * i];
            }
            if (mono_e > side_e * 0.01 || side_e < 100.0) {
                std::fprintf(stderr, "[FAIL] Phase 16 xcm_ms_carve_t center carve vs side preservation failed (mono_e=%.4f side_e=%.4f).\n",
                             mono_e, side_e);
                return 1;
            }

            // xcm_freeverb_t: 4s reverb wash tail persists after dry cut & produces stereo decorrelation
            xcm_freeverb_t rv{};
            if (!xcm_freeverb_init(&rv, 44100.0f)) return 1;
            std::vector<float> rv_in(22050 * 2, 0.0f);
            for (size_t i = 0; i < 22050; ++i) {
                float s = static_cast<float>(0.5 * std::sin(kTwoPi * 880.0 * static_cast<double>(i) / 44100.0) +
                                             0.3 * std::sin(kTwoPi * 1760.0 * static_cast<double>(i) / 44100.0));
                rv_in[2 * i] = s; rv_in[2 * i + 1] = s;
            }
            xcm_freeverb_process_stereo(&rv, rv_in.data(), 22050, 600.0f, 4.0f, 0.25f, 1.75f, 0.7f, 0.85f, 0.85f);
            std::vector<float> rv_tail(22050 * 2, 0.0f);
            xcm_freeverb_process_stereo(&rv, rv_tail.data(), 22050, 2000.0f, 4.0f, 0.25f, 1.85f, 0.0f, 0.0f, 0.90f);
            double tail_sq = 0.0, diff_sq = 0.0;
            float rv_max = 0.0f;
            for (size_t i = 0; i < 22050; ++i) {
                float l = rv_tail[2 * i], r = rv_tail[2 * i + 1];
                if (!std::isfinite(l) || !std::isfinite(r)) { xcm_freeverb_free(&rv); return 1; }
                tail_sq += 0.5 * (l * l + r * r);
                diff_sq += (l - r) * (l - r);
                rv_max = std::max(rv_max, std::max(std::fabs(l), std::fabs(r)));
            }
            xcm_freeverb_free(&rv);
            if (std::sqrt(tail_sq / 22050.0) < 0.02 || std::sqrt(diff_sq / 22050.0) < 0.01 || rv_max > 1.25f) {
                std::fprintf(stderr, "[FAIL] Phase 16 xcm_freeverb_t tail/decorrelation verification failed.\n");
                return 1;
            }

            // xcm_varispeed_t: T7 forward brake deceleration (1 -> 0) & T8 reverse backspin (-1 -> -4)
            xcm_varispeed_t vs{};
            if (!xcm_varispeed_init(&vs, 44100.0f, 88200)) return 1;
            std::vector<float> vs_src(66150 * 2, 0.0f);
            for (size_t i = 0; i < 66150; ++i) {
                float s = static_cast<float>(0.6 * std::sin(kTwoPi * 440.0 * static_cast<double>(i) / 44100.0));
                vs_src[2 * i] = s; vs_src[2 * i + 1] = 0.9f * s;
            }
            if (!xcm_varispeed_load(&vs, vs_src.data(), 66150, 0.0)) { xcm_varispeed_free(&vs); return 1; }
            std::vector<float> vs_out(22050 * 2, 0.0f);
            xcm_varispeed_render_stereo(&vs, vs_out.data(), 22050, 1.0f, 0.0f, 600.0f, 1.0f, 0.5f);
            double brake_pos = vs.read_pos;
            double brake_e = 0.0;
            for (float v : vs_out) {
                if (!std::isfinite(v)) { xcm_varispeed_free(&vs); return 1; }
                brake_e += v * v;
            }
            if (brake_pos < 9000.0 || brake_pos > 13000.0 || brake_e < 10.0) {
                xcm_varispeed_free(&vs);
                std::fprintf(stderr, "[FAIL] Phase 16 xcm_varispeed_t Vinyl Brake verification failed (pos=%.1f).\n", brake_pos);
                return 1;
            }
            // Backspin reverse acceleration (-1.0 -> -4.0)
            if (!xcm_varispeed_load(&vs, vs_src.data(), 66150, 66149.0)) { xcm_varispeed_free(&vs); return 1; }
            xcm_varispeed_render_stereo(&vs, vs_out.data(), 13230, -1.0f, -4.0f, 18000.0f, 1.0f, 0.2f);
            double spin_pos = vs.read_pos;
            xcm_varispeed_free(&vs);
            if (spin_pos > 40000.0 || spin_pos < 25000.0) {
                std::fprintf(stderr, "[FAIL] Phase 16 xcm_varispeed_t Backspin verification failed (pos=%.1f).\n", spin_pos);
                return 1;
            }

            // MicroLoopRiser: 1-beat capture, 2-5 ms Hann splice, halving 1 -> 1/16 + pitch rise
            xcm::MicroLoopRiser riser;
            if (!riser.capture_from_stereo_buffer(vs_src.data(), 66150, 44100.0f, 1000, 21338) ||
                riser.splice_frames() < 88 || riser.splice_frames() > 220) {
                std::fprintf(stderr, "[FAIL] Phase 16 MicroLoopRiser capture failed.\n");
                return 1;
            }
            const uint8_t divs[5] = {1, 2, 4, 8, 16};
            std::vector<float> riser_blk(4096 * 2, 0.0f);
            for (int d = 0; d < 5; ++d) {
                riser.render_frames(riser_blk.data(), 4096, divs[d], static_cast<float>(d) * 0.85f);
                if (riser.current_subdivision() != divs[d]) return 1;
                double blk_e = 0.0;
                for (float v : riser_blk) {
                    if (!std::isfinite(v)) return 1;
                    blk_e += v * v;
                }
                if (blk_e < 1.0) return 1;
            }

            // xcm_transient_gate_t: quiet Deck A keeps gate closed; 2.2 kHz snare burst opens Deck B & ducks Deck A
            xcm_transient_gate_t tg{};
            xcm_transient_gate_init(&tg, 44100.0f);
            std::vector<float> tg_a(2048 * 2, 0.0f), tg_b(2048 * 2, 0.5f);
            float quiet_gate = xcm_transient_gate_process_stereo(&tg, tg_a.data(), tg_b.data(), 2048, 1.0f, 0.75f, 0.05f);
            double quiet_b_rms = 0.0;
            for (size_t i = 0; i < 2048; ++i) quiet_b_rms += tg_b[2 * i] * tg_b[2 * i];
            quiet_b_rms = std::sqrt(quiet_b_rms / 2048.0);

            for (size_t i = 0; i < 2048; ++i) {
                float s = static_cast<float>(0.85 * std::sin(kTwoPi * 2200.0 * static_cast<double>(i) / 44100.0));
                tg_a[2 * i] = s; tg_a[2 * i + 1] = s;
                tg_b[2 * i] = 0.5f; tg_b[2 * i + 1] = 0.5f;
            }
            float hit_gate = xcm_transient_gate_process_stereo(&tg, tg_a.data(), tg_b.data(), 2048, 1.0f, 0.75f, 0.05f);
            double hit_b_rms = 0.0, hit_a_rms = 0.0;
            for (size_t i = 256; i < 2048; ++i) {
                hit_b_rms += tg_b[2 * i] * tg_b[2 * i];
                hit_a_rms += tg_a[2 * i] * tg_a[2 * i];
            }
            hit_b_rms = std::sqrt(hit_b_rms / 1792.0);
            hit_a_rms = std::sqrt(hit_a_rms / 1792.0);
            if (quiet_gate > 0.05f || quiet_b_rms > 0.05f ||
                hit_gate < 0.55f || hit_b_rms < 0.25f || hit_a_rms > 0.45f) {
                std::fprintf(stderr,
                             "[FAIL] Phase 16 xcm_transient_gate_t failed (q_gate=%.3f h_gate=%.3f q_b=%.3f h_b=%.3f h_a=%.3f).\n",
                             quiet_gate, hit_gate, quiet_b_rms, hit_b_rms, hit_a_rms);
                return 1;
            }
        }

        // 6d. End-to-End Live AudioEngine / AutoDjMixer Execution & Promotion for All T5-T10 Templates
        {
            const TransitionTemplateId new_tpls[6] = {
                TRANS_T5_MS_CENTER_CARVE,
                TRANS_T6_WASHOUT_REVERB_DROP,
                TRANS_T7_VINYL_BRAKE_CUT,
                TRANS_T8_BACKSPIN_CUT,
                TRANS_T9_MICRO_LOOP_RISER,
                TRANS_T10_TRANSIENT_CHOP
            };
            for (TransitionTemplateId tpl : new_tpls) {
                xcm::AudioEngine eng;
                if (!eng.init_dsp_buffers(44100.0f)) return 1;
                eng.load_track(wav2, 200.0f, 8, 8.5, true);
                eng.load_deck_b(wav1, 196.0f, 8, 8.0);
                eng.set_autodj_enabled(true);
                // Render a few pre-transition blocks to populate Deck A rolling history (used by T8 Backspin)
                for (int pre = 0; pre < 16; ++pre) {
                    eng.render_dsp_block(512);
                }

                TransitionCommand cmd{};
                cmd.template_id           = tpl;
                cmd.overlap_bars          = 1; // 4 beats @ 200 BPM = 1.2s -> ~104 blocks
                cmd.out_cue.timestamp_sec = 0.2;
                cmd.in_cue.timestamp_sec  = 0.0;
                eng.schedule_autodj_transition(cmd, true);

                bool promoted = false;
                float max_ms_carve    = 0.0f;
                float max_reverb_wet  = 0.0f;
                float max_reverb_w    = 1.0f;
                bool  saw_brake_decel = false;
                float min_varispeed   = 1.0f;
                uint8_t max_subdiv    = 0;
                float max_riser_cents = 0.0f;
                bool  saw_active      = false;

                for (int step = 0; step < 180; ++step) {
                    eng.render_dsp_block(512);
                    const auto tel = eng.autodj_telemetry();
                    if (tel.transition_active) {
                        saw_active      = true;
                        max_ms_carve    = std::max(max_ms_carve, tel.ms_carve_depth);
                        max_reverb_wet  = std::max(max_reverb_wet, tel.reverb_wash_wet);
                        max_reverb_w    = std::max(max_reverb_w, tel.reverb_stereo_width);
                        if (tel.varispeed_rate > 0.01f && tel.varispeed_rate < 0.95f) saw_brake_decel = true;
                        min_varispeed   = std::min(min_varispeed, tel.varispeed_rate);
                        max_subdiv      = std::max(max_subdiv, tel.micro_loop_subdiv);
                        max_riser_cents = std::max(max_riser_cents, tel.pitch_shift_cents);
                    }
                    if (eng.consume_autodj_transition_completed()) {
                        promoted = true;
                        break;
                    }
                }
                if (!promoted || !saw_active) {
                    std::fprintf(stderr, "[FAIL] Phase 16 live AutoDjMixer promotion failed for %s.\n",
                                 xcm::AutoDjPlanner::template_short_name(tpl));
                    return 1;
                }
                const bool post_glide = eng.autodj_telemetry().post_glide_active;
                if (tpl == TRANS_T5_MS_CENTER_CARVE && max_ms_carve < 0.5f) return 1;
                if (tpl == TRANS_T6_WASHOUT_REVERB_DROP && (max_reverb_wet < 0.4f || max_reverb_w < 1.3f || post_glide)) return 1;
                if (tpl == TRANS_T7_VINYL_BRAKE_CUT && (!saw_brake_decel || post_glide)) return 1;
                if (tpl == TRANS_T8_BACKSPIN_CUT && (min_varispeed > -1.5f || post_glide)) return 1;
                if (tpl == TRANS_T9_MICRO_LOOP_RISER && (max_subdiv < 8 || max_riser_cents < 150.0f)) return 1;
            }
        }

        // 6e. Full T1-T10 Planner Decision Matrix, v4 Exclusion of T5/T9/T10, Arousal Gating & FX Toggle Persistence
        {
            auto make_node = [](uint64_t id, float bpm, uint8_t key, float arousal, float energy, int mir_ver) {
                xcm::PlannerTrackNode n;
                n.track_id = id;
                n.nominal_bpm = bpm;
                n.global_camelot_key = key;
                n.arousal = arousal;
                n.global_energy = energy;
                n.mir_status = 1;
                n.mir_version = mir_ver;
                return n;
            };
            auto make_cue = [](SectionType type, uint8_t bars, uint8_t key, float voc,
                               float rms_l, float rms_m, float smr, float onset) {
                CuePoint c{};
                c.type = type;
                c.phrase_length_bars = bars;
                c.camelot_key = key;
                c.vocal_activity = voc;
                c.rms_low = rms_l;
                c.rms_mid = rms_m;
                c.rms_high = 0.2f;
                c.side_mid_ratio = smr;
                c.onset_density = onset;
                return c;
            };

            xcm::AutoDjPlanner p;
            p.set_allow_fx_transitions(true);

            auto na = make_node(1, 124.0f, 7, 0.80f, 0.80f, 5);
            auto nb = make_node(2, 125.0f, 7, 0.80f, 0.80f, 5);

            // T1: compatible BPM/key, 8-bar phrases
            auto ev1 = p.evaluate_cue_pair(na, make_cue(SEC_OUTRO, 8, 7, 0.15f, 0.35f, 0.35f, 0.20f, 0.40f),
                                           nb, make_cue(SEC_INTRO, 8, 7, 0.15f, 0.35f, 0.35f, 0.20f, 0.40f), 0);
            if (ev1.template_id != TRANS_T1_PHRASE_BLEND_BASS_SWAP) return 1;

            // T2: short non-percussive intro (< 8 bars)
            auto ev2 = p.evaluate_cue_pair(na, make_cue(SEC_OUTRO, 8, 7, 0.10f, 0.35f, 0.35f, 0.20f, 0.25f),
                                           nb, make_cue(SEC_INTRO, 4, 7, 0.10f, 0.20f, 0.25f, 0.20f, 0.30f), 0);
            if (ev2.template_id != TRANS_T2_INTRO_BEAT_LOOP_ROLL) return 1;

            // T3: +-1 semitone Camelot shift (8A=7 -> 3A=2)
            auto nb_t3 = make_node(3, 125.0f, 2, 0.80f, 0.80f, 5);
            auto ev3 = p.evaluate_cue_pair(na, make_cue(SEC_OUTRO, 8, 7, 0.15f, 0.35f, 0.35f, 0.20f, 0.40f),
                                           nb_t3, make_cue(SEC_INTRO, 8, 2, 0.15f, 0.35f, 0.35f, 0.20f, 0.40f), 0);
            if (ev3.template_id != TRANS_T3_HARMONIC_PITCH_BRIDGE || ev3.semitone_shift == 0) return 1;

            // T4: harmonic clash (8A=7 -> 2A=1)
            auto nb_t4 = make_node(4, 125.0f, 1, 0.80f, 0.80f, 5);
            auto ev4 = p.evaluate_cue_pair(na, make_cue(SEC_OUTRO, 8, 7, 0.15f, 0.35f, 0.35f, 0.20f, 0.40f),
                                           nb_t4, make_cue(SEC_INTRO, 8, 1, 0.15f, 0.35f, 0.35f, 0.20f, 0.40f), 0);
            if (ev4.template_id != TRANS_T4_DUB_ECHO_FREEZE_OUT) return 1;

            // T5: vocal Track A outro -> wide stereo Track B intro (high side_mid_ratio)
            auto co_t5 = make_cue(SEC_OUTRO, 8, 7, 0.72f, 0.30f, 0.35f, 0.15f, 0.35f);
            auto ci_t5 = make_cue(SEC_INTRO, 8, 7, 0.15f, 0.25f, 0.30f, 0.78f, 0.35f);
            auto ev5 = p.evaluate_cue_pair(na, co_t5, nb, ci_t5, 0);
            if (ev5.template_id != TRANS_T5_MS_CENTER_CARVE) return 1;

            // T6: moderate-large BPM delta (8% -> > 6% & <= 10%)
            auto nb_t6 = make_node(6, 134.0f, 7, 0.80f, 0.80f, 5);
            auto ev6 = p.evaluate_cue_pair(na, make_cue(SEC_OUTRO, 8, 7, 0.20f, 0.35f, 0.35f, 0.20f, 0.40f),
                                           nb_t6, make_cue(SEC_INTRO, 8, 7, 0.20f, 0.35f, 0.35f, 0.20f, 0.40f), 0);
            if (ev6.template_id != TRANS_T6_WASHOUT_REVERB_DROP) return 1;

            // T7: dramatic tempo shift (> 10%) into stripped-back intro
            auto nb_t7 = make_node(7, 142.0f, 7, 0.75f, 0.75f, 5);
            auto co_t7 = make_cue(SEC_OUTRO, 8, 7, 0.15f, 0.35f, 0.35f, 0.20f, 0.40f);
            auto ci_t7 = make_cue(SEC_INTRO, 8, 7, 0.10f, 0.12f, 0.14f, 0.20f, 0.20f);
            auto ev7 = p.evaluate_cue_pair(na, co_t7, nb_t7, ci_t7, 0);
            if (ev7.template_id != TRANS_T7_VINYL_BRAKE_CUT) return 1;

            // T8: dramatic tempo shift (> 10%) out of high-energy peak into heavy kick downbeat
            auto co_t8 = make_cue(SEC_DROP, 8, 7, 0.20f, 0.45f, 0.40f, 0.20f, 0.65f);
            auto ci_t8 = make_cue(SEC_INTRO, 4, 7, 0.10f, 0.48f, 0.40f, 0.20f, 0.65f);
            auto ev8 = p.evaluate_cue_pair(na, co_t8, nb_t7, ci_t8, 0);
            if (ev8.template_id != TRANS_T8_BACKSPIN_CUT) return 1;

            // T9: percussive Track A outro (high onset_density) -> short strong Track B drop
            auto co_t9 = make_cue(SEC_OUTRO, 8, 7, 0.10f, 0.35f, 0.35f, 0.20f, 0.78f);
            auto ci_t9 = make_cue(SEC_INTRO, 4, 7, 0.10f, 0.46f, 0.40f, 0.20f, 0.50f);
            auto ev9 = p.evaluate_cue_pair(na, co_t9, nb, ci_t9, 0);
            if (ev9.template_id != TRANS_T9_MICRO_LOOP_RISER) return 1;

            // T10: tight BPM match (0-3%) with minimal Track A -> busy percussive Track B
            auto co_t10 = make_cue(SEC_OUTRO, 8, 7, 0.10f, 0.25f, 0.25f, 0.20f, 0.18f);
            auto ci_t10 = make_cue(SEC_INTRO, 8, 7, 0.10f, 0.35f, 0.35f, 0.20f, 0.78f);
            auto ev10 = p.evaluate_cue_pair(na, co_t10, nb, ci_t10, 0);
            if (ev10.template_id != TRANS_T10_TRANSIENT_CHOP) return 1;

            // Legacy v4 nodes MUST NEVER select T5, T9, or T10
            auto na_v4 = make_node(11, 124.0f, 7, 0.80f, 0.80f, 4);
            auto nb_v4 = make_node(12, 125.0f, 7, 0.80f, 0.80f, 4);
            if (p.evaluate_cue_pair(na_v4, co_t5,  nb_v4, ci_t5,  0).template_id == TRANS_T5_MS_CENTER_CARVE ||
                p.evaluate_cue_pair(na_v4, co_t9,  nb_v4, ci_t9,  0).template_id == TRANS_T9_MICRO_LOOP_RISER ||
                p.evaluate_cue_pair(na_v4, co_t10, nb_v4, ci_t10, 0).template_id == TRANS_T10_TRANSIENT_CHOP) {
                std::fprintf(stderr, "[FAIL] Phase 16 legacy v4 tracks erroneously selected T5/T9/T10.\n");
                return 1;
            }

            // Automatic Calm / Ambient Arousal Gating: blocks T7-T10 even when allow_fx_transitions == true
            auto calm_a = make_node(21, 124.0f, 7, 0.22f, 0.25f, 5);
            auto calm_b = make_node(22, 125.0f, 7, 0.25f, 0.25f, 5);
            auto calm_fast = make_node(23, 142.0f, 7, 0.25f, 0.25f, 5);
            if (xcm::AutoDjPlanner::is_fx_template(p.evaluate_cue_pair(calm_a, co_t7,  calm_fast, ci_t7,  0).template_id) ||
                xcm::AutoDjPlanner::is_fx_template(p.evaluate_cue_pair(calm_a, co_t8,  calm_fast, ci_t8,  0).template_id) ||
                xcm::AutoDjPlanner::is_fx_template(p.evaluate_cue_pair(calm_a, co_t9,  calm_b,    ci_t9,  0).template_id) ||
                xcm::AutoDjPlanner::is_fx_template(p.evaluate_cue_pair(calm_a, co_t10, calm_b,    ci_t10, 0).template_id)) {
                std::fprintf(stderr, "[FAIL] Phase 16 calm/ambient arousal gating failed to suppress T7-T10.\n");
                return 1;
            }

            // Explicit "Allow FX Transitions" = false toggle: blocks T7-T10 even on energetic tracks
            p.set_allow_fx_transitions(false);
            if (xcm::AutoDjPlanner::is_fx_template(p.evaluate_cue_pair(na, co_t7,  nb_t7, ci_t7,  0).template_id) ||
                xcm::AutoDjPlanner::is_fx_template(p.evaluate_cue_pair(na, co_t8,  nb_t7, ci_t8,  0).template_id) ||
                xcm::AutoDjPlanner::is_fx_template(p.evaluate_cue_pair(na, co_t9,  nb,    ci_t9,  0).template_id) ||
                xcm::AutoDjPlanner::is_fx_template(p.evaluate_cue_pair(na, co_t10, nb,    ci_t10, 0).template_id)) {
                std::fprintf(stderr, "[FAIL] Phase 16 allow_fx_transitions=false failed to suppress T7-T10.\n");
                return 1;
            }

            // Verify persisted autodj_allow_fx_transitions toggle across SQLite session reload
            xcm::DatabaseManager fx_db;
            if (!fx_db.open(":memory:")) return 1;
            xcm::UiState fx_ui;
            fx_ui.init_defaults(nullptr, &fx_db);
            if (!fx_ui.autodj_allow_fx_transitions) return 1;
            fx_ui.set_autodj_allow_fx_transitions(false);
            fx_ui.save_session_to_db(true);

            xcm::UiState fx_restored;
            fx_restored.init_defaults(nullptr, &fx_db);
            if (fx_restored.autodj_allow_fx_transitions ||
                fx_restored.autodj_planner.allow_fx_transitions()) {
                std::fprintf(stderr, "[FAIL] Phase 16 autodj_allow_fx_transitions persistence failed.\n");
                return 1;
            }

            // Verify lazy AutoDjMixer heavy DSP allocation & automatic hibernation
            xcm::AutoDjMixer lazy_mix;
            if (!lazy_mix.init(44100.0f) || lazy_mix.is_heavy_dsp_allocated()) {
                std::fprintf(stderr, "[FAIL] AutoDjMixer allocated heavy DSP eagerly during init().\n");
                return 1;
            }
            xcm::TrackDecoder dec_dummy;
            TransitionCommand hib_cmd{};
            hib_cmd.template_id  = TRANS_T1_PHRASE_BLEND_BASS_SWAP;
            hib_cmd.overlap_bars = 4;
            lazy_mix.schedule_transition(hib_cmd, dec_dummy, false);
            if (!lazy_mix.is_heavy_dsp_allocated()) {
                std::fprintf(stderr, "[FAIL] AutoDjMixer failed to allocate heavy DSP on schedule_transition().\n");
                return 1;
            }
            lazy_mix.hibernate_heavy_dsp();
            if (lazy_mix.is_heavy_dsp_allocated()) {
                std::fprintf(stderr, "[FAIL] AutoDjMixer failed to hibernate heavy DSP.\n");
                return 1;
            }
            lazy_mix.shutdown();
        }
    }
    std::printf("  [OK] Phase 16 AutoDJ (MIR v5, v4 Compat, M/S Carve, Freeverb, Brake/Backspin, Riser, Chop, T1-T10 Matrix & FX Gating)\n");

    // 7. Phase 18: Tag-Authoritative MIR Extraction (OpenKey/Camelot/Unicode Key, ReplayGain, Mood) & Reference Calibration
    {
        // 7a. Key parser coverage: Camelot, OpenKey (1m..12m / 1d..12d), Musical, Unicode sharp/flat
        if (xcm::LibraryScanner::parse_camelot_key_tag("8A") != 7 ||
            xcm::LibraryScanner::parse_camelot_key_tag("08B") != 19 ||
            xcm::LibraryScanner::parse_camelot_key_tag("1m") != 7 ||   // 1m = Am = 8A
            xcm::LibraryScanner::parse_camelot_key_tag("1d") != 19 ||  // 1d = C  = 8B
            xcm::LibraryScanner::parse_camelot_key_tag("6m") != 0 ||   // 6m = Abm = 1A
            xcm::LibraryScanner::parse_camelot_key_tag("6d") != 12 ||  // 6d = B  = 1B
            xcm::LibraryScanner::parse_camelot_key_tag("12m") != 6 ||  // 12m = Dm = 7A
            xcm::LibraryScanner::parse_camelot_key_tag("C\xE2\x99\xAFm") != 11 || // C♯m = 12A
            xcm::LibraryScanner::parse_camelot_key_tag("B\xE2\x99\xAD") != 17) {  // B♭ = 6B
            std::fprintf(stderr, "[FAIL] Phase 18 key tag parser failed Camelot/OpenKey/Unicode cases.\n");
            return 1;
        }

        // 7b. Authoritative key_hint, ReplayGain LUFS calibration, Mood nudge & calibration observation
        constexpr size_t kP18Frames = 44100 * 6;
        std::vector<float> pcm(kP18Frames * 2, 0.0f);
        constexpr double kTwoPi = 2.0 * 3.14159265358979323846;
        for (size_t i = 0; i < kP18Frames; ++i) {
            const double t = static_cast<double>(i) / 44100.0;
            // Quiet A-minor triad (A3 + C4 + E4) + 120 BPM clicks
            const float tone = 0.06f * (std::sin(kTwoPi * 220.0 * t) +
                                        std::sin(kTwoPi * 261.63 * t) +
                                        std::sin(kTwoPi * 329.63 * t));
            const double beat_phase = std::fmod(t, 0.5);
            const float kick = (beat_phase < 0.04) ? (0.18f * std::sin(kTwoPi * 60.0 * beat_phase)) : 0.0f;
            pcm[2 * i]     = tone + kick;
            pcm[2 * i + 1] = tone + kick;
        }

        xcm::MirTagHints hints_calm{};
        hints_calm.bpm_hint            = 120.0f;
        hints_calm.key_hint            = 19;    // 8B (C Major) authoritative override over A-minor audio
        hints_calm.has_replaygain_db   = true;
        hints_calm.replaygain_track_db = 4.0f;  // Quiet track (-22 LUFS)
        hints_calm.mood_tag            = "Calm Dark";

        xcm::MirTrackAnalysis ana_calm;
        xcm::MirCalibrationObservation obs_calm;
        if (!xcm::MirIndexer::analyze_stereo_pcm_44k1(9001, pcm.data(), kP18Frames, ana_calm,
                                                      hints_calm, nullptr, &obs_calm) ||
            ana_calm.camelot_key != 19 ||
            !obs_calm.has_key_obs || !obs_calm.has_lufs_obs) {
            std::fprintf(stderr, "[FAIL] Phase 18 authoritative key/RG MIR analysis failed (key=%u).\n",
                         static_cast<unsigned>(ana_calm.camelot_key));
            return 1;
        }
        for (const auto& c : ana_calm.cues) {
            if (c.camelot_key != 19) {
                std::fprintf(stderr, "[FAIL] Phase 18 cue camelot_key was not anchored to authoritative key_hint.\n");
                return 1;
            }
        }

        xcm::MirTagHints hints_hype{};
        hints_hype.bpm_hint            = 120.0f;
        hints_hype.key_hint            = 19;
        hints_hype.has_replaygain_db   = true;
        hints_hype.replaygain_track_db = -10.0f; // Loud mastered track (-8 LUFS)
        hints_hype.mood_tag            = "Energetic Happy";

        xcm::MirTrackAnalysis ana_hype;
        if (!xcm::MirIndexer::analyze_stereo_pcm_44k1(9002, pcm.data(), kP18Frames, ana_hype,
                                                      hints_hype, nullptr, nullptr) ||
            !(ana_hype.global_energy > ana_calm.global_energy + 0.20f) ||
            !(ana_hype.arousal > ana_calm.arousal + 0.15f) ||
            !(ana_hype.valence > ana_calm.valence + 0.15f)) {
            std::fprintf(stderr, "[FAIL] Phase 18 ReplayGain/Mood MIR calibration did not separate quiet/calm vs loud/energetic.\n");
            return 1;
        }

        // 7c. Library BPM calibration prior shifts tempo fold window for slow-tagged collections
        std::vector<xcm::DbTrackRecord> slow_lib(10);
        for (auto& r : slow_lib) r.tag_bpm = 84.0f;
        const xcm::MirCalibrationContext slow_cal = xcm::MirIndexer::build_calibration_from_tracks(slow_lib);
        if (slow_cal.bpm_ref_count != 10 ||
            slow_cal.bpm_prior_center_bpm >= 95.0f ||
            slow_cal.bpm_fold_min >= 80.0f) {
            std::fprintf(stderr, "[FAIL] Phase 18 BPM calibration prior did not adapt to tagged 84 BPM library (center=%.1f, fold_min=%.1f).\n",
                         slow_cal.bpm_prior_center_bpm, slow_cal.bpm_fold_min);
            return 1;
        }

        // 7d. End-to-end DB tag_camelot_key persistence & Two-Pass batch calibration
        fs::path p18_dir = tmp_dir / "p18_tag_cal";
        fs::create_directories(p18_dir);
        fs::path p18_ref = p18_dir / "ref_tagged.wav";
        fs::path p18_unt = p18_dir / "untagged.wav";
        write_test_wav_file(p18_ref.string(), 44100, 5000, 124.0f, true);
        write_test_wav_file(p18_unt.string(), 44100, 5000, 124.0f, true);

        xcm::DatabaseManager p18_db;
        if (!p18_db.open(":memory:")) return 1;
        xcm::DbTrackRecord rec_ref{};
        xcm::DbTrackRecord rec_unt{};
        if (!xcm::LibraryScanner::scan_single_file(p18_ref.string(), rec_ref) ||
            !xcm::LibraryScanner::scan_single_file(p18_unt.string(), rec_unt)) return 1;
        rec_ref.tag_camelot_key = 14; // 3B (Db major)
        rec_ref.camelot_key     = 14;
        rec_ref.has_track_gain  = true;
        rec_ref.track_gain_db   = -6.0f;
        rec_ref.tag_mood        = "Upbeat";
        if (!p18_db.upsert_tracks_batch({rec_ref, rec_unt})) return 1;

        xcm::MirIndexer p18_mir;
        if (p18_mir.analyze_pending_sync(p18_db, true) != 2) return 1;
        xcm::DbTrackRecord loaded_ref{};
        if (!p18_db.load_track_by_id(rec_ref.track_id, loaded_ref) ||
            loaded_ref.tag_camelot_key != 14 ||
            loaded_ref.camelot_key != 14 ||
            loaded_ref.tag_mood != "Upbeat") {
            std::fprintf(stderr, "[FAIL] Phase 18 DB tag_camelot_key/tag_mood preservation across MIR failed.\n");
            return 1;
        }
    }
    std::printf("  [OK] Phase 18 Tag-Authoritative MIR (Camelot/OpenKey/Unicode Key, ReplayGain LUFS, Mood & Two-Pass Calibration)\n");
    return 0;
}

} // namespace xcm::test
