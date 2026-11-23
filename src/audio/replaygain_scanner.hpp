#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace xcm {

/**
 * Sample-rate-adaptive ITU-R BS.1770-4 2-stage K-weighting biquad coefficients.
 *  - Stage 1 (hs_*): Acoustic head high-shelf pre-filter (+4 dB @ ~1682 Hz)
 *  - Stage 2 (hp_*): Revised Low-Frequency B-weighting (RLB) high-pass filter (~38.1 Hz)
 */
struct KWeightingCoeffs {
    double hs_b0 = 1.0, hs_b1 = 0.0, hs_b2 = 0.0, hs_a1 = 0.0, hs_a2 = 0.0;
    double hp_b0 = 1.0, hp_b1 = 0.0, hp_b2 = 0.0, hp_a1 = 0.0, hp_a2 = 0.0;
};

enum class ReplayGainScanMode : int {
    TrackOnly     = 0, // Compute per-track ReplayGain 2.0 + 4x true peak
    AlbumOnly     = 1, // Compute pooled EBU R128 Album Gain + album peak
    TrackAndAlbum = 2  // Compute both per-track and pooled album ReplayGain 2.0
};

struct ReplayGainScanItem {
    std::string filepath;
    int         track_idx      = -1;
    int         album_group_id = 0;    // Tracks sharing an album_group_id are pooled together for Album Loudness
    bool        is_target      = true; // False for unselected sibling tracks included only to complete an album pool
};

struct ReplayGainTrackResult {
    int                 track_idx       = -1;
    int                 album_group_id  = 0;
    bool                is_target       = true;
    std::string         filepath;
    bool                success         = false;
    bool                valid_loudness  = false; // False for silence below -70 LKFS gate
    int                 sample_rate_hz  = 48000;
    double              integrated_lufs = -70.0;
    float               track_gain_db   = 0.0f;  // -18.0 LUFS - integrated_lufs
    float               sample_peak     = 0.0f;  // Linear sample peak
    float               true_peak       = 0.0f;  // Linear 4x oversampled true peak
    float               true_peak_dbtp  = -120.0f;
    std::vector<double> gated_blocks;            // Absolute-gated (-70 LKFS) 400ms block energies
    std::string         error_msg;
};

struct ReplayGainAlbumResult {
    int    album_group_id  = 0;
    bool   valid           = false;
    size_t track_count     = 0;
    double integrated_lufs = -70.0;
    float  album_gain_db   = 0.0f;
    float  album_peak      = 0.0f;   // Max 4x true peak across album tracks
    float  album_peak_dbtp = -120.0f;
};

struct ReplayGainBatchResult {
    ReplayGainScanMode                 mode            = ReplayGainScanMode::TrackOnly;
    bool                               cancelled       = false;
    std::vector<ReplayGainTrackResult> tracks;
    ReplayGainAlbumResult              album{};        // Primary/first album result
    std::vector<ReplayGainAlbumResult> albums;         // One pooled EBU R128 result per distinct album_group_id
    size_t                             succeeded_count = 0;
    size_t                             failed_count    = 0;
};

/**
 * Standalone, zero-ML ITU-R BS.1770-4 / EBU R128 / ReplayGain 2.0 Loudness & True-Peak Scanner.
 *
 * Completely independent from AutoDJ MIR indexing:
 *  - Dynamically parameterizes 2-stage K-weighting biquad filters for any audio sample rate.
 *  - Integrates overlapping 400 ms gating blocks (75% overlap / 100 ms hop) with -70 LKFS
 *    absolute gating and -10 LU relative gating referenced to -18.0 LUFS.
 *  - Computes both sample peak and 4x oversampled polyphase FIR true peak (BS.1770-4 Annex 2).
 *  - Computes true EBU R128 multi-track Album Loudness by pooling absolute-gated blocks across
 *    all album tracks simultaneously before applying the -10 LU relative gate.
 */
class ReplayGainScanner {
public:
    static constexpr double kReferenceLufs    = -18.0;
    static constexpr double kAbsoluteGateLufs = -70.0;
    static constexpr double kRelativeGateLu   = -10.0;

    ReplayGainScanner() = default;
    ~ReplayGainScanner();

    ReplayGainScanner(const ReplayGainScanner&) = delete;
    ReplayGainScanner& operator=(const ReplayGainScanner&) = delete;

    // Pure classical DSP primitives
    static KWeightingCoeffs compute_k_weighting_coeffs(double sample_rate_hz) noexcept;
    static bool compute_integrated_loudness_from_blocks(const std::vector<double>& abs_gated_blocks,
                                                        double& out_lufs) noexcept;
    static float lufs_to_replaygain_db(double integrated_lufs) noexcept;
    static float linear_peak_to_dbtp(float linear_peak) noexcept;

    // Analyze interleaved stereo float PCM buffer directly
    static bool analyze_pcm_buffer(const float* interleaved_lr,
                                   size_t num_frames,
                                   int sample_rate_hz,
                                   ReplayGainTrackResult& out_res);

    // Decode and analyze a single audio file at its native sample rate
    static bool analyze_file(const std::string& filepath,
                             ReplayGainTrackResult& out_res,
                             const std::atomic<bool>* cancel_flag = nullptr);

    // Compute true EBU R128 Album Loudness by pooling absolute-gated blocks from all tracks
    static ReplayGainAlbumResult compute_album_from_tracks(const std::vector<ReplayGainTrackResult>& tracks,
                                                           int album_group_id = 0);

    // Compute per-album pooled EBU R128 Album Loudness independently for each distinct album_group_id
    static std::vector<ReplayGainAlbumResult> compute_albums_by_group(const std::vector<ReplayGainTrackResult>& tracks);

    // Synchronous multi-threaded batch scan (used by verification suite & synchronous callers)
    static ReplayGainBatchResult analyze_items_sync(const std::vector<ReplayGainScanItem>& items,
                                                    ReplayGainScanMode mode = ReplayGainScanMode::TrackAndAlbum);
    static ReplayGainBatchResult analyze_files_sync(const std::vector<std::string>& filepaths,
                                                    ReplayGainScanMode mode = ReplayGainScanMode::TrackAndAlbum);

    // Asynchronous cancellable background worker pool for UI integration
    void start_async_scan(const std::vector<ReplayGainScanItem>& items,
                          ReplayGainScanMode mode);
    void start_async_scan(const std::vector<std::string>& filepaths,
                          const std::vector<int>& track_indices,
                          ReplayGainScanMode mode);
    void stop();

    bool               is_scanning() const noexcept { return scanning_.load(std::memory_order_acquire); }
    size_t             tracks_completed() const noexcept { return tracks_completed_.load(std::memory_order_relaxed); }
    size_t             tracks_total() const noexcept { return tracks_total_.load(std::memory_order_relaxed); }
    ReplayGainScanMode active_mode() const noexcept {
        return static_cast<ReplayGainScanMode>(active_mode_.load(std::memory_order_relaxed));
    }

    // Consumes completed scan results once on the UI thread
    bool consume_completed(ReplayGainBatchResult& out_result);

private:
    std::atomic<bool>   scanning_{false};
    std::atomic<bool>   cancel_requested_{false};
    std::atomic<bool>   completed_ready_{false};
    std::atomic<size_t> tracks_completed_{0};
    std::atomic<size_t> tracks_total_{0};
    std::atomic<int>    active_mode_{0};

    std::mutex            result_mutex_;
    ReplayGainBatchResult last_result_{};
    std::thread           coordinator_thread_;
};

} // namespace xcm
