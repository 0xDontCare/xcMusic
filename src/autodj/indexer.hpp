#pragma once

#include "autodj/autodj_types.h"
#include "db/database.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>
#include <thread>
#include <vector>

namespace xcm {

/**
 * Offline MIR Analysis Engine (Milestone 5.1, per _temp/AutoDJ_Spec.md Section 4).
 *
 * Operates on decoded 32-bit float stereo PCM resampled to fs = 44100 Hz
 * using a Hann-windowed STFT (N = 2048, H = 512) via fftw3f:
 *  - 4.1: Sub-Band Log-Spectral Flux ODF, Autocorrelation Tempo (65-185 BPM),
 *         Ellis Dynamic Programming Beat Tracker, 4-Phase Downbeat Alignment.
 *  - 4.2: Beat-Synchronous 12-Chroma + 13-MFCC vectors, Self-Similarity Matrix (SSM),
 *         Foote's 64x64 Gaussian Checkerboard Novelty & In/Out Cue Point Extraction.
 *  - 4.3: Classical Mid/Side Ratio + Spectral Flatness (Wiener Entropy) Vocal Activity Detector.
 *  - 4.4: Krumhansl-Kessler 24-Key Harmonic Profiler mapped to Camelot Wheel (0..23).
 */
class MirIndexer {
public:
    MirIndexer() = default;
    ~MirIndexer();

    MirIndexer(const MirIndexer&) = delete;
    MirIndexer& operator=(const MirIndexer&) = delete;

    /**
     * Analyzes a single audio file on disk (or pre-decoded stereo PCM) and populates
     * out_analysis with beats, downbeats, Camelot key, BPM, energy, vocal activity, and cues.
     * When bpm_hint > 0.0 (from authoritative tag_bpm), calibrates tempo & beat tracking to it.
     */
    static bool analyze_single_file(uint64_t track_id,
                                    const std::string& filepath,
                                    MirTrackAnalysis& out_analysis,
                                    double* out_audio_duration_sec = nullptr,
                                    float bpm_hint = 0.0f);

    /**
     * Analyzes pre-resampled 44.1 kHz interleaved stereo float PCM [L, R, L, R...] directly.
     */
    static bool analyze_stereo_pcm_44k1(uint64_t track_id,
                                        const float* stereo_lr,
                                        size_t num_frames,
                                        MirTrackAnalysis& out_analysis,
                                        float bpm_hint = 0.0f);

    /**
     * Resamples interleaved stereo float PCM from src_sample_rate to 44100 Hz.
     */
    static void resample_stereo_to_44k1(const float* src_lr,
                                        size_t src_frames,
                                        uint32_t src_sample_rate,
                                        std::vector<float>& out_44k1_lr);

    /**
     * Correlates a 12-bin pitch-class chroma vector (C=0, C#=1, ..., B=11)
     * against the 24 Krumhansl-Kessler major/minor profiles and returns
     * the corresponding Camelot wheel index 0..23 (0..11 = 1A..12A, 12..23 = 1B..12B).
     * Optionally outputs continuous major-vs-minor correlation margin (best_major - best_minor).
     */
    static uint8_t classify_krumhansl_camelot_key(const float chroma[12],
                                                  float* out_major_minor_margin = nullptr);

    /**
     * Synchronous multi-threaded MIR indexing pass over pending/stale tracks in db.
     * Returns the number of tracks successfully analyzed and persisted to autodj_analysis & autodj_cues.
     */
    size_t analyze_pending_sync(DatabaseManager& db, bool reanalyze_all = false);

    /**
     * Synchronous multi-threaded MIR indexing pass restricted to a specific subset of track_ids
     * (e.g., Current Queue or Active Filter View).
     */
    size_t analyze_tracks_sync(DatabaseManager& db,
                               const std::vector<uint64_t>& track_ids,
                               bool force_reanalyze = false);

    /**
     * Starts an asynchronous background MIR indexing pass over pending/stale tracks in db.
     */
    void start_async_indexing(DatabaseManager& db, bool reanalyze_all = false);

    /**
     * Starts an asynchronous background MIR indexing pass restricted to a specific subset of track_ids.
     */
    void start_async_indexing_subset(DatabaseManager& db,
                                     const std::vector<uint64_t>& track_ids,
                                     bool force_reanalyze = false);
    void stop();

    bool   is_indexing() const noexcept { return indexing_.load(std::memory_order_acquire); }
    size_t tracks_total() const noexcept { return total_count_.load(std::memory_order_relaxed); }
    size_t tracks_completed() const noexcept { return completed_count_.load(std::memory_order_relaxed); }
    size_t tracks_failed() const noexcept { return failed_count_.load(std::memory_order_relaxed); }
    double realtime_speed_factor() const noexcept { return speed_factor_.load(std::memory_order_relaxed); }

    bool consume_indexing_completed() noexcept {
        return completed_flag_.exchange(false, std::memory_order_acq_rel);
    }

private:
    static bool analyze_mid_side_pcm_44k1(uint64_t track_id,
                                          std::vector<float>& mid_pcm,
                                          std::vector<float>& side_pcm,
                                          double global_rms_accum,
                                          MirTrackAnalysis& out_analysis,
                                          float bpm_hint);
    size_t run_indexing_batch(DatabaseManager& db, const std::vector<DbTrackRecord>& pending);

    std::atomic<bool>   indexing_{false};
    std::atomic<bool>   cancel_requested_{false};
    std::atomic<bool>   completed_flag_{false};
    std::atomic<size_t> total_count_{0};
    std::atomic<size_t> completed_count_{0};
    std::atomic<size_t> failed_count_{0};
    std::atomic<double> speed_factor_{0.0};
    std::thread         worker_thread_;
};

} // namespace xcm
