#include "audio/replaygain_scanner.hpp"
#include "audio/decoder.hpp"
#include "platform/platform_fs.hpp"

#include <algorithm>
#include <array>
#include <cmath>

namespace xcm {

namespace {

constexpr double kPi = 3.14159265358979323846;

// Absolute gate linear mean-square threshold: -70.0 LKFS = -0.691 + 10 * log10(z)
const double kAbsGateEnergy = std::pow(10.0, (ReplayGainScanner::kAbsoluteGateLufs + 0.691) / 10.0);

// Zeroth-order modified Bessel function of the first kind I0(x) for Kaiser window
double bessel_i0(double x) noexcept {
    double sum  = 1.0;
    double term = 1.0;
    const double half_x_sq = (x * x) * 0.25;
    for (int k = 1; k <= 20; ++k) {
        term *= half_x_sq / static_cast<double>(k * k);
        sum += term;
        if (term < 1e-15 * sum) break;
    }
    return sum;
}

struct BiquadState {
    double s1 = 0.0;
    double s2 = 0.0;

    inline double process(double x, double b0, double b1, double b2, double a1, double a2) noexcept {
        const double y = b0 * x + s1;
        s1 = b1 * x - a1 * y + s2;
        s2 = b2 * x - a2 * y;
        return y;
    }
};

/**
 * 4x Oversampled Polyphase FIR True-Peak Detector (ITU-R BS.1770-4 Annex 2).
 * Evaluates exact sample peaks (phase 0) plus 3 Kaiser-windowed 12-tap sinc
 * interpolation phases (+0.25, +0.50, +0.75 samples) per stereo channel.
 */
struct PolyphaseTruePeakTable {
    static constexpr int kTaps   = 12;
    static constexpr int kCenter = 5;
    double phase[3][kTaps]{};

    PolyphaseTruePeakTable() {
        constexpr double kBeta = 7.0;
        const double denom_i0 = bessel_i0(kBeta);
        static constexpr double kOffsets[3] = {0.25, 0.50, 0.75};

        for (int p = 0; p < 3; ++p) {
            double sum = 0.0;
            for (int n = 0; n < kTaps; ++n) {
                const double t = static_cast<double>(n - kCenter) - kOffsets[p];
                const double sinc_v = (std::fabs(t) < 1e-12)
                                          ? 1.0
                                          : (std::sin(kPi * t) / (kPi * t));
                // Continuous Kaiser window centered on the 12-tap interpolation kernel
                const double u = (2.0 * (static_cast<double>(n) - kOffsets[p]) / static_cast<double>(kTaps - 1)) - 1.0;
                const double u_clamped = std::clamp(u, -1.0, 1.0);
                const double win = bessel_i0(kBeta * std::sqrt(std::max(0.0, 1.0 - u_clamped * u_clamped))) / denom_i0;
                phase[p][n] = sinc_v * win;
                sum += phase[p][n];
            }
            // Enforce exact 0 dB DC gain per phase
            if (std::fabs(sum) > 1e-12) {
                for (int n = 0; n < kTaps; ++n) {
                    phase[p][n] /= sum;
                }
            }
        }
    }
};

const PolyphaseTruePeakTable& true_peak_fir_table() {
    static const PolyphaseTruePeakTable kTable{};
    return kTable;
}

class TruePeakTracker {
public:
    inline void process_stereo(float l, float r) noexcept {
        const double dl = static_cast<double>(l);
        const double dr = static_cast<double>(r);

        const double abs_l = std::fabs(dl);
        const double abs_r = std::fabs(dr);
        if (abs_l > sample_peak_) sample_peak_ = abs_l;
        if (abs_r > sample_peak_) sample_peak_ = abs_r;
        if (sample_peak_ > true_peak_) true_peak_ = sample_peak_;

        hist_l_[wr_] = dl;
        hist_r_[wr_] = dr;
        wr_ = (wr_ + 1) % kTaps;

        const auto& tbl = true_peak_fir_table();
        // Order samples oldest -> newest: idx = (wr_ + n) % kTaps
        for (int p = 0; p < 3; ++p) {
            double acc_l = 0.0;
            double acc_r = 0.0;
            int idx = wr_;
            for (int n = 0; n < kTaps; ++n) {
                const double h = tbl.phase[p][n];
                acc_l += hist_l_[idx] * h;
                acc_r += hist_r_[idx] * h;
                if (++idx == kTaps) idx = 0;
            }
            const double pl = std::fabs(acc_l);
            const double pr = std::fabs(acc_r);
            if (pl > true_peak_) true_peak_ = pl;
            if (pr > true_peak_) true_peak_ = pr;
        }
    }

    void flush() noexcept {
        for (int i = 0; i < PolyphaseTruePeakTable::kCenter + 1; ++i) {
            process_stereo(0.0f, 0.0f);
        }
    }

    float sample_peak() const noexcept { return static_cast<float>(sample_peak_); }
    float true_peak()   const noexcept { return static_cast<float>(true_peak_); }

private:
    static constexpr int kTaps = PolyphaseTruePeakTable::kTaps;
    std::array<double, kTaps> hist_l_{};
    std::array<double, kTaps> hist_r_{};
    int    wr_          = 0;
    double sample_peak_ = 0.0;
    double true_peak_   = 0.0;
};

/**
 * Streaming BS.1770-4 / EBU R128 loudness + 4x true-peak accumulator for one stereo track.
 */
class LoudnessStreamAnalyzer {
public:
    explicit LoudnessStreamAnalyzer(int sample_rate_hz)
        : sample_rate_hz_(std::clamp(sample_rate_hz, 8000, 384000)),
          coeffs_(ReplayGainScanner::compute_k_weighting_coeffs(static_cast<double>(sample_rate_hz_))),
          hop_frames_(std::max<size_t>(1, static_cast<size_t>(std::llround(static_cast<double>(sample_rate_hz_) * 0.100)))) {
        gated_blocks_.reserve(2048);
    }

    void process_interleaved(const float* interleaved_lr, size_t num_frames) {
        if (!interleaved_lr || num_frames == 0) return;

        for (size_t i = 0; i < num_frames; ++i) {
            const float fl = interleaved_lr[2 * i];
            const float fr = interleaved_lr[2 * i + 1];

            true_peak_.process_stereo(fl, fr);

            // Stage 1: Acoustic head high-shelf, Stage 2: RLB high-pass
            const double l1 = hs_l_.process(static_cast<double>(fl),
                                            coeffs_.hs_b0, coeffs_.hs_b1, coeffs_.hs_b2,
                                            coeffs_.hs_a1, coeffs_.hs_a2);
            const double l2 = hp_l_.process(l1,
                                            coeffs_.hp_b0, coeffs_.hp_b1, coeffs_.hp_b2,
                                            coeffs_.hp_a1, coeffs_.hp_a2);

            const double r1 = hs_r_.process(static_cast<double>(fr),
                                            coeffs_.hs_b0, coeffs_.hs_b1, coeffs_.hs_b2,
                                            coeffs_.hs_a1, coeffs_.hs_a2);
            const double r2 = hp_r_.process(r1,
                                            coeffs_.hp_b0, coeffs_.hp_b1, coeffs_.hp_b2,
                                            coeffs_.hp_a1, coeffs_.hp_a2);

            const double frame_sq = l2 * l2 + r2 * r2; // Stereo channel weights G_L = G_R = 1.0
            sub_sum_sq_   += frame_sq;
            total_sum_sq_ += frame_sq;
            sub_frames_++;
            total_frames_++;

            if (sub_frames_ == hop_frames_) {
                const double sub_energy = sub_sum_sq_ / static_cast<double>(hop_frames_);
                sub_ring_[sub_ring_pos_] = sub_energy;
                sub_ring_pos_ = (sub_ring_pos_ + 1) & 3;
                sub_blocks_done_++;
                sub_sum_sq_ = 0.0;
                sub_frames_ = 0;

                // 400 ms gating block = 4 consecutive 100 ms sub-blocks (75% overlap)
                if (sub_blocks_done_ >= 4) {
                    const double block_energy =
                        0.25 * (sub_ring_[0] + sub_ring_[1] + sub_ring_[2] + sub_ring_[3]);
                    if (block_energy > kAbsGateEnergy) {
                        gated_blocks_.push_back(block_energy);
                    }
                }
            }
        }
    }

    void finalize(ReplayGainTrackResult& out_res) {
        true_peak_.flush();

        // Short-track fallback (< 400 ms): emit a single momentary block across all frames
        if (sub_blocks_done_ < 4 && total_frames_ > 0) {
            const double short_energy = total_sum_sq_ / static_cast<double>(total_frames_);
            if (short_energy > kAbsGateEnergy) {
                gated_blocks_.push_back(short_energy);
            }
        }

        out_res.sample_rate_hz = sample_rate_hz_;
        out_res.sample_peak    = true_peak_.sample_peak();
        out_res.true_peak      = true_peak_.true_peak();
        out_res.true_peak_dbtp = ReplayGainScanner::linear_peak_to_dbtp(out_res.true_peak);
        out_res.gated_blocks   = std::move(gated_blocks_);

        double lufs = ReplayGainScanner::kAbsoluteGateLufs;
        if (ReplayGainScanner::compute_integrated_loudness_from_blocks(out_res.gated_blocks, lufs)) {
            out_res.valid_loudness  = true;
            out_res.integrated_lufs = lufs;
            out_res.track_gain_db   = ReplayGainScanner::lufs_to_replaygain_db(lufs);
        } else {
            out_res.valid_loudness  = false;
            out_res.integrated_lufs = ReplayGainScanner::kAbsoluteGateLufs;
            out_res.track_gain_db   = 0.0f;
        }
        out_res.success = true;
    }

private:
    int                  sample_rate_hz_;
    KWeightingCoeffs     coeffs_;
    size_t               hop_frames_;
    BiquadState          hs_l_{}, hs_r_{}, hp_l_{}, hp_r_{};
    TruePeakTracker      true_peak_{};
    double               sub_sum_sq_      = 0.0;
    double               total_sum_sq_    = 0.0;
    size_t               sub_frames_      = 0;
    uint64_t             total_frames_    = 0;
    size_t               sub_blocks_done_ = 0;
    double               sub_ring_[4]     = {0.0, 0.0, 0.0, 0.0};
    int                  sub_ring_pos_    = 0;
    std::vector<double>  gated_blocks_;
};

} // namespace

ReplayGainScanner::~ReplayGainScanner() {
    stop();
}

KWeightingCoeffs ReplayGainScanner::compute_k_weighting_coeffs(double sample_rate_hz) noexcept {
    const double fs = std::clamp(sample_rate_hz, 8000.0, 384000.0);
    KWeightingCoeffs c{};

    // Stage 1: ITU-R BS.1770-4 Acoustic Head High-Shelf Pre-Filter (analytic bilinear transform)
    {
        constexpr double f0 = 1681.974450955533;
        constexpr double G  = 3.999843853973347;
        constexpr double Q  = 0.7071752369554196;

        const double K  = std::tan(kPi * f0 / fs);
        const double Vh = std::pow(10.0, G / 20.0);
        const double Vb = std::pow(Vh, 0.4996667741545416);
        const double a0 = 1.0 + K / Q + K * K;

        c.hs_b0 = (Vh + Vb * K / Q + K * K) / a0;
        c.hs_b1 = 2.0 * (K * K - Vh) / a0;
        c.hs_b2 = (Vh - Vb * K / Q + K * K) / a0;
        c.hs_a1 = 2.0 * (K * K - 1.0) / a0;
        c.hs_a2 = (1.0 - K / Q + K * K) / a0;
    }

    // Stage 2: ITU-R BS.1770-4 Revised Low-Frequency B-Weighting (RLB) High-Pass Filter
    {
        constexpr double f0 = 38.13547087602444;
        constexpr double Q  = 0.5003270373238773;

        const double K  = std::tan(kPi * f0 / fs);
        const double a0 = 1.0 + K / Q + K * K;

        c.hp_b0 = 1.0;
        c.hp_b1 = -2.0;
        c.hp_b2 = 1.0;
        c.hp_a1 = 2.0 * (K * K - 1.0) / a0;
        c.hp_a2 = (1.0 - K / Q + K * K) / a0;
    }

    return c;
}

bool ReplayGainScanner::compute_integrated_loudness_from_blocks(const std::vector<double>& abs_gated_blocks,
                                                                double& out_lufs) noexcept {
    if (abs_gated_blocks.empty()) {
        out_lufs = kAbsoluteGateLufs;
        return false;
    }

    // Stage 1 average across all blocks above the -70.0 LKFS absolute gate
    double sum_abs = 0.0;
    size_t cnt_abs = 0;
    for (double z : abs_gated_blocks) {
        if (z > kAbsGateEnergy && std::isfinite(z)) {
            sum_abs += z;
            cnt_abs++;
        }
    }
    if (cnt_abs == 0 || sum_abs <= 0.0) {
        out_lufs = kAbsoluteGateLufs;
        return false;
    }

    // Stage 2 relative gate: Gamma_r = L_ungated - 10.0 LU  <=>  z_rel = mean_abs * 10^(-10/10) = 0.1 * mean_abs
    const double mean_abs      = sum_abs / static_cast<double>(cnt_abs);
    const double rel_threshold = mean_abs * std::pow(10.0, kRelativeGateLu / 10.0);

    double sum_rel = 0.0;
    size_t cnt_rel = 0;
    for (double z : abs_gated_blocks) {
        if (z > rel_threshold && z > kAbsGateEnergy && std::isfinite(z)) {
            sum_rel += z;
            cnt_rel++;
        }
    }
    if (cnt_rel == 0 || sum_rel <= 0.0) {
        out_lufs = kAbsoluteGateLufs;
        return false;
    }

    const double mean_rel = sum_rel / static_cast<double>(cnt_rel);
    out_lufs = -0.691 + 10.0 * std::log10(mean_rel);
    return std::isfinite(out_lufs);
}

float ReplayGainScanner::lufs_to_replaygain_db(double integrated_lufs) noexcept {
    if (!std::isfinite(integrated_lufs)) return 0.0f;
    return static_cast<float>(std::clamp(kReferenceLufs - integrated_lufs, -30.0, 30.0));
}

float ReplayGainScanner::linear_peak_to_dbtp(float linear_peak) noexcept {
    if (!std::isfinite(linear_peak) || linear_peak <= 1e-6f) return -120.0f;
    return 20.0f * std::log10(linear_peak);
}

bool ReplayGainScanner::analyze_pcm_buffer(const float* interleaved_lr,
                                           size_t num_frames,
                                           int sample_rate_hz,
                                           ReplayGainTrackResult& out_res) {
    out_res = ReplayGainTrackResult{};
    if (!interleaved_lr || num_frames == 0 || sample_rate_hz <= 0) {
        out_res.error_msg = "Empty PCM buffer or invalid sample rate.";
        return false;
    }

    LoudnessStreamAnalyzer analyzer(sample_rate_hz);
    analyzer.process_interleaved(interleaved_lr, num_frames);
    analyzer.finalize(out_res);
    return out_res.success;
}

bool ReplayGainScanner::analyze_file(const std::string& filepath,
                                     ReplayGainTrackResult& out_res,
                                     const std::atomic<bool>* cancel_flag) {
    out_res = ReplayGainTrackResult{};
    out_res.filepath = filepath;

    if (filepath.empty()) {
        out_res.error_msg = "Empty file path.";
        return false;
    }

    TrackDecoder decoder;
    // Open with target_sample_rate = 0 to decode at native sample rate with zero resampling
    if (!decoder.open(filepath, 0)) {
        out_res.error_msg = decoder.last_error().empty()
                                ? ("Failed to decode audio file: " + filepath)
                                : decoder.last_error();
        return false;
    }

    const int sr = std::clamp(decoder.stream_info().sample_rate_hz, 8000, 384000);
    LoudnessStreamAnalyzer analyzer(sr);

    constexpr size_t kChunkFrames = 4096;
    std::vector<float> pcm(kChunkFrames * 2, 0.0f);

    uint64_t total_read = 0;
    while (true) {
        if (cancel_flag && cancel_flag->load(std::memory_order_acquire)) {
            out_res.error_msg = "Scan cancelled.";
            return false;
        }
        const size_t got = decoder.read_stereo_frames(pcm.data(), kChunkFrames);
        if (got == 0) break;
        analyzer.process_interleaved(pcm.data(), got);
        total_read += got;
    }

    if (total_read == 0) {
        out_res.error_msg = "Audio file contained zero decodable PCM frames.";
        return false;
    }

    analyzer.finalize(out_res);
    return out_res.success;
}

ReplayGainAlbumResult ReplayGainScanner::compute_album_from_tracks(const std::vector<ReplayGainTrackResult>& tracks,
                                                                   int album_group_id) {
    ReplayGainAlbumResult alb{};
    alb.album_group_id  = album_group_id;
    size_t total_blocks = 0;
    float  max_peak     = 0.0f;
    size_t ok_tracks    = 0;

    for (const auto& t : tracks) {
        if (!t.success) continue;
        ok_tracks++;
        total_blocks += t.gated_blocks.size();
        if (t.true_peak > max_peak) max_peak = t.true_peak;
    }

    alb.track_count     = ok_tracks;
    alb.album_peak      = max_peak;
    alb.album_peak_dbtp = linear_peak_to_dbtp(max_peak);

    if (ok_tracks == 0 || total_blocks == 0) {
        alb.valid           = false;
        alb.integrated_lufs = kAbsoluteGateLufs;
        alb.album_gain_db   = 0.0f;
        return alb;
    }

    // True EBU R128 Album Loudness: pool all absolute-gated 400 ms blocks across all album tracks
    // simultaneously, then apply the single -10 LU relative gate over the pooled distribution.
    std::vector<double> pooled;
    pooled.reserve(total_blocks);
    for (const auto& t : tracks) {
        if (!t.success || t.gated_blocks.empty()) continue;
        pooled.insert(pooled.end(), t.gated_blocks.begin(), t.gated_blocks.end());
    }

    double album_lufs = kAbsoluteGateLufs;
    if (compute_integrated_loudness_from_blocks(pooled, album_lufs)) {
        alb.valid           = true;
        alb.integrated_lufs = album_lufs;
        alb.album_gain_db   = lufs_to_replaygain_db(album_lufs);
    } else {
        alb.valid           = false;
        alb.integrated_lufs = kAbsoluteGateLufs;
        alb.album_gain_db   = 0.0f;
    }
    return alb;
}

std::vector<ReplayGainAlbumResult> ReplayGainScanner::compute_albums_by_group(
    const std::vector<ReplayGainTrackResult>& tracks) {
    std::vector<int> group_order;
    for (const auto& t : tracks) {
        if (std::find(group_order.begin(), group_order.end(), t.album_group_id) == group_order.end()) {
            group_order.push_back(t.album_group_id);
        }
    }

    std::vector<ReplayGainAlbumResult> results;
    results.reserve(group_order.size());

    for (int gid : group_order) {
        size_t total_blocks = 0;
        float  max_peak     = 0.0f;
        size_t ok_tracks    = 0;
        for (const auto& t : tracks) {
            if (!t.success || t.album_group_id != gid) continue;
            ok_tracks++;
            total_blocks += t.gated_blocks.size();
            if (t.true_peak > max_peak) max_peak = t.true_peak;
        }

        ReplayGainAlbumResult alb{};
        alb.album_group_id  = gid;
        alb.track_count     = ok_tracks;
        alb.album_peak      = max_peak;
        alb.album_peak_dbtp = linear_peak_to_dbtp(max_peak);

        if (ok_tracks > 0 && total_blocks > 0) {
            std::vector<double> pooled;
            pooled.reserve(total_blocks);
            for (const auto& t : tracks) {
                if (!t.success || t.album_group_id != gid || t.gated_blocks.empty()) continue;
                pooled.insert(pooled.end(), t.gated_blocks.begin(), t.gated_blocks.end());
            }
            double album_lufs = kAbsoluteGateLufs;
            if (compute_integrated_loudness_from_blocks(pooled, album_lufs)) {
                alb.valid           = true;
                alb.integrated_lufs = album_lufs;
                alb.album_gain_db   = lufs_to_replaygain_db(album_lufs);
            }
        }
        results.push_back(std::move(alb));
    }
    return results;
}

ReplayGainBatchResult ReplayGainScanner::analyze_items_sync(const std::vector<ReplayGainScanItem>& items,
                                                            ReplayGainScanMode mode) {
    ReplayGainBatchResult batch{};
    batch.mode = mode;
    if (items.empty()) return batch;

    batch.tracks.resize(items.size());
    const unsigned int hw = std::max(2u, std::min(8u, std::thread::hardware_concurrency()));
    const size_t n_workers = std::min<size_t>(hw, items.size());
    std::atomic<size_t> next_idx{0};

    auto worker_fn = [&]() {
        while (true) {
            const size_t i = next_idx.fetch_add(1, std::memory_order_relaxed);
            if (i >= items.size()) break;
            ReplayGainTrackResult res{};
            analyze_file(items[i].filepath, res, nullptr);
            res.track_idx      = items[i].track_idx;
            res.album_group_id = items[i].album_group_id;
            res.is_target      = items[i].is_target;
            batch.tracks[i]    = std::move(res);
        }
    };

    if (n_workers <= 1) {
        worker_fn();
    } else {
        std::vector<std::thread> workers;
        workers.reserve(n_workers);
        for (size_t w = 0; w < n_workers; ++w) {
            workers.emplace_back(worker_fn);
        }
        for (auto& th : workers) {
            if (th.joinable()) th.join();
        }
    }

    for (const auto& t : batch.tracks) {
        if (t.success) batch.succeeded_count++;
        else           batch.failed_count++;
    }
    if (mode != ReplayGainScanMode::TrackOnly) {
        batch.albums = compute_albums_by_group(batch.tracks);
        if (!batch.albums.empty()) {
            batch.album = batch.albums.front();
        }
    }
    return batch;
}

ReplayGainBatchResult ReplayGainScanner::analyze_files_sync(const std::vector<std::string>& filepaths,
                                                            ReplayGainScanMode mode) {
    std::vector<ReplayGainScanItem> items;
    items.reserve(filepaths.size());
    for (size_t i = 0; i < filepaths.size(); ++i) {
        ReplayGainScanItem it{};
        it.filepath       = filepaths[i];
        it.track_idx      = static_cast<int>(i);
        it.album_group_id = 0;
        it.is_target      = true;
        items.push_back(std::move(it));
    }
    return analyze_items_sync(items, mode);
}

void ReplayGainScanner::start_async_scan(const std::vector<ReplayGainScanItem>& items,
                                         ReplayGainScanMode mode) {
    stop();
    if (items.empty()) return;

    cancel_requested_.store(false, std::memory_order_release);
    completed_ready_.store(false, std::memory_order_release);
    tracks_completed_.store(0, std::memory_order_relaxed);
    tracks_total_.store(items.size(), std::memory_order_relaxed);
    active_mode_.store(static_cast<int>(mode), std::memory_order_relaxed);
    scanning_.store(true, std::memory_order_release);

    std::vector<ReplayGainScanItem> items_copy = items;

    coordinator_thread_ = std::thread([this,
                                       scan_items = std::move(items_copy),
                                       mode]() {
        ReplayGainBatchResult batch{};
        batch.mode = mode;
        batch.tracks.resize(scan_items.size());

        const unsigned int hw = std::max(2u, std::min(8u, std::thread::hardware_concurrency()));
        const size_t n_workers = std::min<size_t>(hw, scan_items.size());
        std::atomic<size_t> next_idx{0};

        auto worker_fn = [&]() {
            while (!cancel_requested_.load(std::memory_order_acquire)) {
                const size_t i = next_idx.fetch_add(1, std::memory_order_relaxed);
                if (i >= scan_items.size()) break;
                ReplayGainTrackResult res{};
                analyze_file(scan_items[i].filepath, res, &cancel_requested_);
                res.track_idx      = scan_items[i].track_idx;
                res.album_group_id = scan_items[i].album_group_id;
                res.is_target      = scan_items[i].is_target;
                batch.tracks[i]    = std::move(res);
                tracks_completed_.fetch_add(1, std::memory_order_relaxed);
            }
        };

        if (n_workers <= 1) {
            worker_fn();
        } else {
            std::vector<std::thread> workers;
            workers.reserve(n_workers);
            for (size_t w = 0; w < n_workers; ++w) {
                workers.emplace_back(worker_fn);
            }
            for (auto& th : workers) {
                if (th.joinable()) th.join();
            }
        }

        batch.cancelled = cancel_requested_.load(std::memory_order_acquire);
        if (!batch.cancelled) {
            for (const auto& t : batch.tracks) {
                if (t.success) batch.succeeded_count++;
                else           batch.failed_count++;
            }
            if (mode != ReplayGainScanMode::TrackOnly) {
                batch.albums = compute_albums_by_group(batch.tracks);
                if (!batch.albums.empty()) {
                    batch.album = batch.albums.front();
                }
            }
        }

        // Release per-track block vectors before delivering result to UI to keep memory tiny
        for (auto& t : batch.tracks) {
            t.gated_blocks.clear();
            t.gated_blocks.shrink_to_fit();
        }

        {
            std::lock_guard<std::mutex> lock(result_mutex_);
            last_result_ = std::move(batch);
        }
        release_unused_process_memory();
        scanning_.store(false, std::memory_order_release);
        completed_ready_.store(true, std::memory_order_release);
    });
}

void ReplayGainScanner::start_async_scan(const std::vector<std::string>& filepaths,
                                         const std::vector<int>& track_indices,
                                         ReplayGainScanMode mode) {
    std::vector<ReplayGainScanItem> items;
    items.reserve(filepaths.size());
    for (size_t i = 0; i < filepaths.size(); ++i) {
        ReplayGainScanItem it{};
        it.filepath       = filepaths[i];
        it.track_idx      = (i < track_indices.size()) ? track_indices[i] : -1;
        it.album_group_id = 0;
        it.is_target      = true;
        items.push_back(std::move(it));
    }
    start_async_scan(items, mode);
}

void ReplayGainScanner::stop() {
    cancel_requested_.store(true, std::memory_order_release);
    if (coordinator_thread_.joinable()) {
        coordinator_thread_.join();
    }
    scanning_.store(false, std::memory_order_release);
}

bool ReplayGainScanner::consume_completed(ReplayGainBatchResult& out_result) {
    if (!completed_ready_.exchange(false, std::memory_order_acq_rel)) {
        return false;
    }
    std::lock_guard<std::mutex> lock(result_mutex_);
    out_result = std::move(last_result_);
    last_result_ = ReplayGainBatchResult{};
    return true;
}

} // namespace xcm
