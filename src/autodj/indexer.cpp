#include "autodj/indexer.hpp"
#include "audio/decoder.hpp"
#include "platform/platform_fs.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fftw3.h>
#include <mutex>
#include <numeric>

namespace xcm {

namespace {

constexpr int    kSampleRate   = 44100;
constexpr int    kStftSize     = 2048;
constexpr int    kHopSize      = 512;
constexpr int    kNumBins      = kStftSize / 2 + 1; // 1025
constexpr float  kBinHz        = static_cast<float>(kSampleRate) / static_cast<float>(kStftSize); // ~21.5332 Hz
constexpr double kFrameRateHz  = static_cast<double>(kSampleRate) / static_cast<double>(kHopSize); // ~86.1328 Hz
constexpr int    kNumMelBands  = 26;
constexpr int    kNumMfcc      = 13;
constexpr int    kNumChroma    = 12;
constexpr int    kBeatFeatDim  = kNumChroma + kNumMfcc; // 25
constexpr int    kKernelSize   = 64;
constexpr int    kKernelHalf   = kKernelSize / 2; // 32

// Sub-band bin ranges (at 21.5332 Hz / bin):
// Kick: 30 - 200 Hz -> bins [1..9]
// Low-band downbeat: 30 - 120 Hz -> bins [1..6]
// Snare/percussion: 1500 - 4000 Hz -> bins [70..186]
// Vocal bandpass B_v: 300 - 3400 Hz -> bins [14..158]
// RMS Low: 20 - 250 Hz -> bins [1..12]
// RMS Mid: 250 - 4000 Hz -> bins [12..186]
// RMS High: 4000 - 20000 Hz -> bins [186..929]
constexpr int kKickBinLo  = 1;
constexpr int kKickBinHi  = 9;
constexpr int kLowDbBinLo = 1;
constexpr int kLowDbBinHi = 6;
constexpr int kSnareBinLo = 70;
constexpr int kSnareBinHi = 186;
constexpr int kVocalBinLo = 14;
constexpr int kVocalBinHi = 158;
constexpr int kRmsLowHi   = 12;
constexpr int kRmsMidHi   = 186;
constexpr int kRmsHighHi  = 929;

std::mutex g_fftw_plan_mutex;

struct ThreadFftwContext {
    float*         in_real  = nullptr;
    fftwf_complex* out_cplx = nullptr;
    fftwf_plan     plan     = nullptr;

    ThreadFftwContext() {
        std::lock_guard<std::mutex> lock(g_fftw_plan_mutex);
        in_real  = fftwf_alloc_real(kStftSize);
        out_cplx = fftwf_alloc_complex(kNumBins);
        plan     = fftwf_plan_dft_r2c_1d(kStftSize, in_real, out_cplx, FFTW_ESTIMATE);
    }

    ~ThreadFftwContext() {
        std::lock_guard<std::mutex> lock(g_fftw_plan_mutex);
        if (plan)     fftwf_destroy_plan(plan);
        if (out_cplx) fftwf_free(out_cplx);
        if (in_real)  fftwf_free(in_real);
    }
};

float hz_to_mel(float hz) noexcept {
    return 2595.0f * std::log10(1.0f + hz / 700.0f);
}

float mel_to_hz(float mel) noexcept {
    return 700.0f * (std::pow(10.0f, mel / 2595.0f) - 1.0f);
}

struct MelFilter {
    int                start_bin = 0;
    std::vector<float> weights;
};

struct MirDspTables {
    std::array<float, kStftSize>                      hann_window{};
    std::array<int, kNumBins>                         bin_to_chroma{};
    std::array<float, kNumBins>                       bin_chroma_weight{};
    std::array<MelFilter, kNumMelBands>               mel_filters{};
    std::array<std::array<float, kNumMelBands>, kNumMfcc> dct_matrix{};
    std::array<std::array<float, kKernelSize>, kKernelSize> foote_kernel{};
    std::array<std::array<float, 12>, 24>             camelot_profiles{};

    static const MirDspTables& instance() {
        static const MirDspTables tables;
        return tables;
    }

private:
    MirDspTables() {
        constexpr float kPi = 3.14159265358979323846f;

        // 1. Hann window (N = 2048)
        for (int n = 0; n < kStftSize; ++n) {
            hann_window[n] = 0.5f * (1.0f - std::cos((2.0f * kPi * static_cast<float>(n)) /
                                                     static_cast<float>(kStftSize - 1)));
        }

        // 2. STFT bin -> 12-pitch-class Chroma mapping (C=0, C#=1, ..., A=9, A#=10, B=11)
        // Reference: C2 = 65.40639 Hz -> pitch class 0
        bin_to_chroma.fill(-1);
        bin_chroma_weight.fill(0.0f);
        for (int k = 3; k <= 120; ++k) {
            float freq = static_cast<float>(k) * kBinHz;
            if (freq < 60.0f || freq > 2400.0f) continue;
            // midi note: 69 = A4 (440 Hz), pitch class = midi % 12 (where 60 = C4 -> 0)
            float midi = 69.0f + 12.0f * std::log2(freq / 440.0f);
            int nearest_midi = static_cast<int>(std::round(midi));
            int pc = ((nearest_midi % 12) + 12) % 12;
            bin_to_chroma[k] = pc;
            // Slight Gaussian roll-off around middle octaves for harmonic stability
            float dev = std::fabs(midi - static_cast<float>(nearest_midi));
            bin_chroma_weight[k] = std::exp(-2.5f * dev * dev);
        }

        // 3. 26-band triangular Mel filterbank (40 Hz .. 16000 Hz) + 13x26 DCT-II matrix
        const float mel_min = hz_to_mel(40.0f);
        const float mel_max = hz_to_mel(16000.0f);
        std::array<int, kNumMelBands + 2> mel_bins{};
        for (int m = 0; m < kNumMelBands + 2; ++m) {
            float mel = mel_min + (mel_max - mel_min) * static_cast<float>(m) /
                                      static_cast<float>(kNumMelBands + 1);
            float hz  = mel_to_hz(mel);
            int bin   = static_cast<int>(std::floor((kStftSize + 1) * hz / static_cast<float>(kSampleRate)));
            mel_bins[m] = std::clamp(bin, 1, kNumBins - 1);
        }

        for (int m = 0; m < kNumMelBands; ++m) {
            int b_left   = mel_bins[m];
            int b_center = std::max(b_left + 1, mel_bins[m + 1]);
            int b_right  = std::max(b_center + 1, mel_bins[m + 2]);
            b_right      = std::min(b_right, kNumBins - 1);

            mel_filters[m].start_bin = b_left;
            mel_filters[m].weights.resize(static_cast<size_t>(b_right - b_left + 1), 0.0f);
            for (int k = b_left; k <= b_center && k <= b_right; ++k) {
                mel_filters[m].weights[static_cast<size_t>(k - b_left)] =
                    static_cast<float>(k - b_left) / static_cast<float>(std::max(1, b_center - b_left));
            }
            for (int k = b_center; k <= b_right; ++k) {
                mel_filters[m].weights[static_cast<size_t>(k - b_left)] =
                    static_cast<float>(b_right - k) / static_cast<float>(std::max(1, b_right - b_center));
            }
        }

        const float dct_scale = std::sqrt(2.0f / static_cast<float>(kNumMelBands));
        for (int c = 0; c < kNumMfcc; ++c) {
            for (int m = 0; m < kNumMelBands; ++m) {
                dct_matrix[c][m] = dct_scale * std::cos(
                    (kPi * static_cast<float>(c) * (static_cast<float>(m) + 0.5f)) /
                    static_cast<float>(kNumMelBands)
                );
            }
        }

        // 4. Foote's 64x64 radially Gaussian-tapered checkerboard kernel (16 bars)
        // u, v in [-32, 31]
        constexpr float kSigma = 16.0f;
        float kernel_norm = 0.0f;
        for (int u = -kKernelHalf; u < kKernelHalf; ++u) {
            for (int v = -kKernelHalf; v < kKernelHalf; ++v) {
                float fu = static_cast<float>(u) + 0.5f;
                float fv = static_cast<float>(v) + 0.5f;
                float gauss = std::exp(-(fu * fu + fv * fv) / (2.0f * kSigma * kSigma));
                float sign  = ((u < 0 && v < 0) || (u >= 0 && v >= 0)) ? 1.0f : -1.0f;
                foote_kernel[u + kKernelHalf][v + kKernelHalf] = sign * gauss;
                kernel_norm += gauss;
            }
        }
        if (kernel_norm > 0.0f) {
            for (int u = 0; u < kKernelSize; ++u) {
                for (int v = 0; v < kKernelSize; ++v) {
                    foote_kernel[u][v] /= kernel_norm;
                }
            }
        }

        // 5. Krumhansl-Kessler 24-key profiles mapped directly to Camelot wheel indices 0..23
        // Pitch classes: 0=C, 1=C#, 2=D, 3=Eb, 4=E, 5=F, 6=F#, 7=G, 8=Ab, 9=A, 10=Bb, 11=B
        static constexpr float kKrumhanslMajor[12] = {
            6.35f, 2.23f, 3.48f, 2.33f, 4.38f, 4.09f,
            2.52f, 5.19f, 2.39f, 3.66f, 2.29f, 2.88f
        };
        static constexpr float kKrumhanslMinor[12] = {
            6.33f, 2.68f, 3.52f, 5.38f, 2.60f, 3.53f,
            2.54f, 4.75f, 3.98f, 2.69f, 3.34f, 3.17f
        };

        // Root pitch class for each Camelot index:
        // 0..11 (1A..12A Minor): Abm(8), Ebm(3), Bbm(10), Fm(5), Cm(0), Gm(7), Dm(2), Am(9), Em(4), Bm(11), F#m(6), C#m(1)
        // 12..23 (1B..12B Major): B(11), F#(6), Db(1), Ab(8), Eb(3), Bb(10), F(5), C(0), G(7), D(2), A(9), E(4)
        static constexpr int kCamelotMinorRoots[12] = {8, 3, 10, 5, 0, 7, 2, 9, 4, 11, 6, 1};
        static constexpr int kCamelotMajorRoots[12] = {11, 6, 1, 8, 3, 10, 5, 0, 7, 2, 9, 4};

        auto build_zero_mean_unit_profile = [](const float base[12], int root_pc, std::array<float, 12>& out) {
            float mean = 0.0f;
            for (int p = 0; p < 12; ++p) {
                // Profile shifted so tonic is at root_pc
                out[p] = base[(p - root_pc + 12) % 12];
                mean += out[p];
            }
            mean /= 12.0f;
            float norm_sq = 0.0f;
            for (int p = 0; p < 12; ++p) {
                out[p] -= mean;
                norm_sq += out[p] * out[p];
            }
            float inv_norm = (norm_sq > 1e-12f) ? (1.0f / std::sqrt(norm_sq)) : 1.0f;
            for (int p = 0; p < 12; ++p) {
                out[p] *= inv_norm;
            }
        };

        for (int i = 0; i < 12; ++i) {
            build_zero_mean_unit_profile(kKrumhanslMinor, kCamelotMinorRoots[i], camelot_profiles[i]);
            build_zero_mean_unit_profile(kKrumhanslMajor, kCamelotMajorRoots[i], camelot_profiles[12 + i]);
        }
    }
};

void normalize_l2(float* vec, int dim) noexcept {
    float sum_sq = 0.0f;
    for (int i = 0; i < dim; ++i) {
        sum_sq += vec[i] * vec[i];
    }
    if (sum_sq > 1e-12f) {
        float inv = 1.0f / std::sqrt(sum_sq);
        for (int i = 0; i < dim; ++i) {
            vec[i] *= inv;
        }
    }
}

} // namespace

MirIndexer::~MirIndexer() {
    stop();
}

void MirIndexer::stop() {
    cancel_requested_.store(true, std::memory_order_release);
    if (worker_thread_.joinable()) {
        worker_thread_.join();
    }
    indexing_.store(false, std::memory_order_release);
}

void MirIndexer::resample_stereo_to_44k1(const float* src_lr,
                                         size_t src_frames,
                                         uint32_t src_sample_rate,
                                         std::vector<float>& out_44k1_lr) {
    if (!src_lr || src_frames == 0) {
        out_44k1_lr.clear();
        return;
    }
    if (src_sample_rate == kSampleRate || src_sample_rate == 0) {
        out_44k1_lr.assign(src_lr, src_lr + src_frames * 2);
        return;
    }

    const double ratio = static_cast<double>(src_sample_rate) / static_cast<double>(kSampleRate);
    const size_t dst_frames = std::max<size_t>(
        1, static_cast<size_t>(std::llround((static_cast<double>(src_frames) * static_cast<double>(kSampleRate)) /
                                            static_cast<double>(src_sample_rate))));
    out_44k1_lr.resize(dst_frames * 2);

    for (size_t i = 0; i < dst_frames; ++i) {
        double src_pos = static_cast<double>(i) * ratio;
        size_t idx0 = static_cast<size_t>(src_pos);
        if (idx0 >= src_frames - 1) {
            idx0 = src_frames - 1;
            out_44k1_lr[2 * i]     = src_lr[2 * idx0];
            out_44k1_lr[2 * i + 1] = src_lr[2 * idx0 + 1];
        } else {
            float frac = static_cast<float>(src_pos - static_cast<double>(idx0));
            out_44k1_lr[2 * i]     = src_lr[2 * idx0]     * (1.0f - frac) + src_lr[2 * (idx0 + 1)]     * frac;
            out_44k1_lr[2 * i + 1] = src_lr[2 * idx0 + 1] * (1.0f - frac) + src_lr[2 * (idx0 + 1) + 1] * frac;
        }
    }
}

uint8_t MirIndexer::classify_krumhansl_camelot_key(const float chroma[12],
                                                   float* out_major_minor_margin,
                                                   float major_minor_bias) {
    if (out_major_minor_margin) {
        *out_major_minor_margin = 0.0f;
    }
    const auto& tables = MirDspTables::instance();

    float mean = 0.0f;
    for (int p = 0; p < 12; ++p) {
        mean += chroma[p];
    }
    mean /= 12.0f;

    float centered[12];
    float norm_sq = 0.0f;
    for (int p = 0; p < 12; ++p) {
        centered[p] = chroma[p] - mean;
        norm_sq += centered[p] * centered[p];
    }
    if (norm_sq < 1e-12f) {
        return 7; // Default 8A (A minor) for silent/unpitched input
    }
    float inv_norm = 1.0f / std::sqrt(norm_sq);
    for (int p = 0; p < 12; ++p) {
        centered[p] *= inv_norm;
    }

    const float clamped_bias = std::clamp(major_minor_bias, -0.15f, 0.15f);
    uint8_t best_camelot    = 7;
    float   best_corr       = -2.0f;
    float   best_minor_corr = -2.0f;
    float   best_major_corr = -2.0f;
    for (uint8_t ck = 0; ck < 24; ++ck) {
        float corr = 0.0f;
        for (int p = 0; p < 12; ++p) {
            corr += centered[p] * tables.camelot_profiles[ck][p];
        }
        const float adj_corr = corr + ((ck >= 12) ? (0.5f * clamped_bias) : (-0.5f * clamped_bias));
        if (ck < 12) {
            if (adj_corr > best_minor_corr) best_minor_corr = adj_corr;
        } else {
            if (adj_corr > best_major_corr) best_major_corr = adj_corr;
        }
        if (adj_corr > best_corr) {
            best_corr    = adj_corr;
            best_camelot = ck;
        }
    }
    if (out_major_minor_margin) {
        *out_major_minor_margin = std::clamp(best_major_corr - best_minor_corr, -1.0f, 1.0f);
    }
    return best_camelot;
}

MirCalibrationContext MirIndexer::build_calibration_from_tracks(const std::vector<DbTrackRecord>& tracks) {
    MirCalibrationContext cal{};
    std::vector<float> log_bpms;
    log_bpms.reserve(tracks.size());

    for (const auto& t : tracks) {
        if (t.tag_bpm >= 40.0f && t.tag_bpm <= 260.0f) {
            log_bpms.push_back(std::log2(t.tag_bpm));
        }
    }

    cal.bpm_ref_count = log_bpms.size();
    if (log_bpms.size() >= 3) {
        std::sort(log_bpms.begin(), log_bpms.end());
        const size_t n = log_bpms.size();
        const float med_log = log_bpms[n / 2];
        const float q1_log  = log_bpms[n / 4];
        const float q3_log  = log_bpms[(3 * n) / 4];
        const float med_bpm = std::pow(2.0f, med_log);

        // Smoothly blend library tagged-BPM median with neutral 136 BPM prior so small subsets don't overfit
        const float blend = std::min(1.0f, static_cast<float>(n) / 10.0f);
        cal.bpm_prior_center_bpm = std::clamp(
            (1.0f - blend) * 136.0f + blend * med_bpm, 68.0f, 185.0f);
        const float iqr_oct = std::max(0.18f, (q3_log - q1_log) * 0.75f);
        cal.bpm_prior_sigma_oct = std::clamp((1.0f - blend) * 0.70f + blend * std::max(0.35f, iqr_oct), 0.35f, 0.85f);

        // Center the 1-octave fold window cleanly around the calibrated tempo center
        const float fold_center = cal.bpm_prior_center_bpm;
        cal.bpm_fold_min = std::clamp(fold_center * 0.68f, 64.0f, 96.0f);
        cal.bpm_fold_max = std::clamp(cal.bpm_fold_min * 2.0f, 128.0f, 192.0f);
    }
    return cal;
}

bool MirIndexer::analyze_stereo_pcm_44k1(uint64_t track_id,
                                         const float* stereo_lr,
                                         size_t num_frames,
                                         MirTrackAnalysis& out_analysis,
                                         float bpm_hint) {
    MirTagHints hints{};
    hints.bpm_hint = bpm_hint;
    return analyze_stereo_pcm_44k1(track_id, stereo_lr, num_frames, out_analysis, hints, nullptr, nullptr);
}

bool MirIndexer::analyze_stereo_pcm_44k1(uint64_t track_id,
                                         const float* stereo_lr,
                                         size_t num_frames,
                                         MirTrackAnalysis& out_analysis,
                                         const MirTagHints& hints,
                                         const MirCalibrationContext* calibration,
                                         MirCalibrationObservation* out_obs) {
    out_analysis = MirTrackAnalysis{};
    out_analysis.track_id = track_id;

    if (!stereo_lr || num_frames < static_cast<size_t>(kStftSize)) {
        out_analysis.status = 2; // FAILED
        return false;
    }

    // Separate Mid and Side signals for fast contiguous STFT windowing
    std::vector<float> mid_pcm(num_frames);
    std::vector<float> side_pcm(num_frames);
    double global_rms_accum = 0.0;
    for (size_t i = 0; i < num_frames; ++i) {
        const float l = stereo_lr[2 * i];
        const float r = stereo_lr[2 * i + 1];
        mid_pcm[i]  = 0.5f * (l + r);
        side_pcm[i] = 0.5f * (l - r);
        global_rms_accum += static_cast<double>(l * l + r * r) * 0.5;
    }

    MirCalibrationContext default_cal{};
    const MirCalibrationContext& eff_cal = calibration ? *calibration : default_cal;
    return analyze_mid_side_pcm_44k1(track_id, mid_pcm, side_pcm, global_rms_accum,
                                     out_analysis, hints, eff_cal, out_obs);
}

bool MirIndexer::analyze_mid_side_pcm_44k1(uint64_t track_id,
                                           std::vector<float>& mid_pcm,
                                           std::vector<float>& side_pcm,
                                           double global_rms_accum,
                                           MirTrackAnalysis& out_analysis,
                                           const MirTagHints& hints,
                                           const MirCalibrationContext& calibration,
                                           MirCalibrationObservation* out_obs) {
    out_analysis = MirTrackAnalysis{};
    out_analysis.track_id = track_id;
    if (out_obs) *out_obs = MirCalibrationObservation{};

    const size_t num_frames = std::min(mid_pcm.size(), side_pcm.size());
    if (num_frames < static_cast<size_t>(kStftSize)) {
        out_analysis.status = 2; // FAILED
        return false;
    }

    const auto& tables = MirDspTables::instance();
    static thread_local ThreadFftwContext fft_ctx;
    if (!fft_ctx.plan) {
        out_analysis.status = 2;
        return false;
    }

    const size_t num_stft_frames = 1 + (num_frames - kStftSize) / kHopSize;
    if (num_stft_frames < 4) {
        out_analysis.status = 2;
        return false;
    }

    const float raw_rms = static_cast<float>(std::sqrt(global_rms_accum / static_cast<double>(num_frames)));
    // Map raw RMS (or authoritative ReplayGain 2.0 integrated LUFS = -18.0 - track_gain_db) to [0.05, 1.0]
    const float rms_db = 20.0f * std::log10(std::max(1e-5f, raw_rms));
    float calibrated_db = rms_db + calibration.rms_to_lufs_offset_db;
    if (hints.has_replaygain_db && std::isfinite(hints.replaygain_track_db)) {
        const float lufs_db = -18.0f - hints.replaygain_track_db;
        calibrated_db = 0.80f * lufs_db + 0.20f * rms_db;
        if (out_obs) {
            out_obs->has_lufs_obs      = true;
            out_obs->lufs_minus_rms_db = std::clamp(lufs_db - rms_db, -8.0f, 8.0f);
        }
    }
    out_analysis.global_energy = std::clamp((calibrated_db + 36.0f) / 32.0f, 0.05f, 1.0f);

    // Per-STFT-frame features
    std::vector<float> odf(num_stft_frames, 0.0f);
    std::vector<float> odf_low(num_stft_frames, 0.0f);
    std::vector<std::array<float, kNumChroma>>   frame_chroma(num_stft_frames);
    std::vector<std::array<float, kNumMelBands>> frame_log_mel(num_stft_frames);
    std::vector<float> frame_rms_low(num_stft_frames, 0.0f);
    std::vector<float> frame_rms_mid(num_stft_frames, 0.0f);
    std::vector<float> frame_rms_high(num_stft_frames, 0.0f);
    std::vector<float> frame_vocal_mid_power(num_stft_frames, 0.0f);
    std::vector<float> frame_vocal_mid_sfm(num_stft_frames, 1.0f);

    std::array<float, kNumBins> prev_log_mag{};
    prev_log_mag.fill(0.0f);
    std::array<float, kNumBins> mag{};
    std::array<float, kNumBins> power{};

    std::array<float, kNumChroma> global_chroma_accum{};
    global_chroma_accum.fill(0.0f);

    // Accumulators for continuous Zero-ML Spectral Centroid (brightness) & 6-band Octave Spectral Contrast
    double centroid_hz_weighted_sum = 0.0;
    double centroid_weight_sum      = 0.0;
    double contrast_db_weighted_sum = 0.0;
    double contrast_weight_sum      = 0.0;
    std::vector<float> band_scratch;
    band_scratch.reserve(256);

    constexpr float kGamma = 10.0f;
    constexpr float kEps   = 1e-10f;
    constexpr int   kVocalBinCount = kVocalBinHi - kVocalBinLo + 1;

    // -------------------------------------------------------------------------
    // Pass A: Hann-Windowed STFT (N = 2048, H = 512) over Mid signal
    // -------------------------------------------------------------------------
    for (size_t f = 0; f < num_stft_frames; ++f) {
        const float* frame_ptr = mid_pcm.data() + f * kHopSize;
        for (int n = 0; n < kStftSize; ++n) {
            fft_ctx.in_real[n] = frame_ptr[n] * tables.hann_window[n];
        }

        fftwf_execute(fft_ctx.plan);

        for (int k = 0; k < kNumBins; ++k) {
            float re = fft_ctx.out_cplx[k][0];
            float im = fft_ctx.out_cplx[k][1];
            float p  = re * re + im * im;
            power[k] = p;
            mag[k]   = std::sqrt(p);
        }

        // 4.1.1 Sub-Band Onset Detection Function (ODF):
        // Normalize Kick (30-200 Hz, 9 bins) and Snare (1.5-4 kHz, 117 bins) by bin count
        // and combine with w_low = 0.65, w_high = 0.35 per AutoDJ Spec Section 4.1.1
        float flux_kick  = 0.0f;
        float flux_low   = 0.0f;
        float flux_snare = 0.0f;
        for (int k = kKickBinLo; k <= kKickBinHi; ++k) {
            float cur_log = std::log1p(kGamma * mag[k]);
            float diff    = cur_log - prev_log_mag[k];
            if (diff > 0.0f) {
                flux_kick += diff;
                if (k <= kLowDbBinHi) {
                    flux_low += diff;
                }
            }
            prev_log_mag[k] = cur_log;
        }
        for (int k = kSnareBinLo; k <= kSnareBinHi; ++k) {
            float cur_log = std::log1p(kGamma * mag[k]);
            float diff    = cur_log - prev_log_mag[k];
            if (diff > 0.0f) {
                flux_snare += diff;
            }
            prev_log_mag[k] = cur_log;
        }
        const float norm_kick  = flux_kick  / static_cast<float>(kKickBinHi - kKickBinLo + 1);
        const float norm_snare = flux_snare / static_cast<float>(kSnareBinHi - kSnareBinLo + 1);
        const float flux_perc  = 0.65f * norm_kick + 0.35f * norm_snare;
        if (f > 0) {
            odf[f]     = flux_perc;
            odf_low[f] = flux_low / static_cast<float>(kLowDbBinHi - kLowDbBinLo + 1);
        }

        // 26-band log-Mel energies (for 13-dim MFCCs)
        auto& lmel = frame_log_mel[f];
        for (int m = 0; m < kNumMelBands; ++m) {
            const auto& mf = tables.mel_filters[m];
            float e = 0.0f;
            for (size_t j = 0; j < mf.weights.size(); ++j) {
                e += power[static_cast<size_t>(mf.start_bin) + j] * mf.weights[j];
            }
            lmel[m] = std::log(std::max(kEps, e));
        }

        // 3-Band RMS energy (20-250 Hz, 250-4000 Hz, 4000-20000 Hz)
        float p_low = 0.0f, p_mid = 0.0f, p_high = 0.0f;
        for (int k = 1; k <= kRmsLowHi; ++k) p_low += power[k];
        for (int k = kRmsLowHi + 1; k <= kRmsMidHi; ++k) p_mid += power[k];
        for (int k = kRmsMidHi + 1; k <= kRmsHighHi; ++k) p_high += power[k];
        frame_rms_low[f]  = std::sqrt(p_low  / static_cast<float>(kRmsLowHi)) / static_cast<float>(kStftSize);
        frame_rms_mid[f]  = std::sqrt(p_mid  / static_cast<float>(kRmsMidHi - kRmsLowHi)) / static_cast<float>(kStftSize);
        frame_rms_high[f] = std::sqrt(p_high / static_cast<float>(kRmsHighHi - kRmsMidHi)) / static_cast<float>(kStftSize);

        // Energy-weighted Spectral Centroid (brightness) & 6-Band Octave Spectral Contrast (every 4 frames)
        const float frame_energy_w = frame_rms_low[f] + frame_rms_mid[f] + frame_rms_high[f];
        if (frame_energy_w > 1e-4f) {
            float mag_sum = 0.0f;
            float f_mag_sum = 0.0f;
            for (int k = 1; k < kNumBins; ++k) {
                float mk = mag[k];
                mag_sum   += mk;
                f_mag_sum += mk * (static_cast<float>(k) * kBinHz);
            }
            if (mag_sum > 1e-6f) {
                centroid_hz_weighted_sum += static_cast<double>(f_mag_sum / mag_sum) * static_cast<double>(frame_energy_w);
                centroid_weight_sum      += static_cast<double>(frame_energy_w);
            }

            if ((f & 3U) == 0U) {
                static constexpr int kContrastEdges[7] = {4, 8, 16, 32, 64, 128, 372};
                float frame_contrast = 0.0f;
                int valid_bands = 0;
                for (int b = 0; b < 6; ++b) {
                    int b0 = kContrastEdges[b];
                    int b1 = std::min(kNumBins, kContrastEdges[b + 1]);
                    int cnt = b1 - b0;
                    if (cnt < 2) continue;
                    band_scratch.resize(static_cast<size_t>(cnt));
                    for (int j = 0; j < cnt; ++j) {
                        band_scratch[static_cast<size_t>(j)] = mag[b0 + j];
                    }
                    std::sort(band_scratch.begin(), band_scratch.end());
                    int q_cnt = std::max(1, cnt / 5);
                    float valley_sum = 0.0f;
                    float peak_sum   = 0.0f;
                    for (int j = 0; j < q_cnt; ++j) {
                        valley_sum += band_scratch[static_cast<size_t>(j)];
                        peak_sum   += band_scratch[static_cast<size_t>(cnt - 1 - j)];
                    }
                    float valley = (valley_sum / static_cast<float>(q_cnt)) + 1e-6f;
                    float peak   = (peak_sum   / static_cast<float>(q_cnt)) + 1e-6f;
                    frame_contrast += 20.0f * std::log10(peak / valley);
                    valid_bands++;
                }
                if (valid_bands > 0) {
                    contrast_db_weighted_sum += static_cast<double>(frame_contrast / static_cast<float>(valid_bands)) *
                                                static_cast<double>(frame_energy_w);
                    contrast_weight_sum      += static_cast<double>(frame_energy_w);
                }
            }
        }

        // Vocal Bandpass B_v = [300 Hz, 3400 Hz] Mid power & Spectral Flatness (Wiener entropy)
        float v_power_sum = 0.0f;
        float v_log_sum   = 0.0f;
        for (int k = kVocalBinLo; k <= kVocalBinHi; ++k) {
            float pk = power[k] + kEps;
            v_power_sum += pk;
            v_log_sum   += std::log(pk);
        }
        float arith_mean = v_power_sum / static_cast<float>(kVocalBinCount);
        float geom_mean  = std::exp(v_log_sum / static_cast<float>(kVocalBinCount));
        float sfm_m      = (arith_mean > kEps) ? std::clamp(geom_mean / arith_mean, 0.0f, 1.0f) : 1.0f;
        frame_vocal_mid_power[f] = v_power_sum;
        frame_vocal_mid_sfm[f]   = sfm_m;

        // 12-bin Harmonic Pitch Class Profile (HPCP) via Parabolic Spectral Peak Interpolation:
        // Avoids linear FFT bin-spacing bias (where k * 21.53 Hz = F0 harmonics biased every song to 7B/8A!)
        auto& chr = frame_chroma[f];
        chr.fill(0.0f);
        const float tonal_weight = (1.0f - sfm_m) * (1.0f - sfm_m);
        for (int k = 6; k <= 145; ++k) {
            float m0 = mag[k - 1];
            float m1 = mag[k];
            float m2 = mag[k + 1];
            if (m1 <= m0 || m1 < m2 || m1 < 1e-4f) {
                continue;
            }
            // Local background floor over +/- 4 bins to reject broadband percussion noise
            float local_bg = 0.25f * (mag[k - 3] + mag[k - 2] + mag[k + 2] + mag[k + 3]);
            float prom = m1 - local_bg;
            if (prom <= 0.0f) {
                continue;
            }

            float denom = m0 - 2.0f * m1 + m2;
            float delta = (std::fabs(denom) > 1e-7f)
                              ? std::clamp(0.5f * (m0 - m2) / denom, -0.5f, 0.5f)
                              : 0.0f;
            float exact_hz = (static_cast<float>(k) + delta) * kBinHz;
            if (exact_hz < 120.0f || exact_hz > 3100.0f) {
                continue;
            }

            float midi = 69.0f + 12.0f * std::log2(exact_hz / 440.0f);
            int nearest_midi = static_cast<int>(std::round(midi));
            float cent_dev   = midi - static_cast<float>(nearest_midi); // in [-0.5, +0.5]
            if (std::fabs(cent_dev) > 0.45f) {
                continue;
            }

            int pc = ((nearest_midi % 12) + 12) % 12;
            float cos_win  = std::cos(cent_dev * 3.14159265f);
            //Equalize 1/f spectral roll-off so mid-octave chords & melodies balance bass roots
            float freq_eq  = std::sqrt(exact_hz / 440.0f);
            float peak_val = std::log1p(25.0f * prom * freq_eq) * (cos_win * cos_win);
            chr[pc] += peak_val;
            global_chroma_accum[pc] += peak_val * tonal_weight;
        }
    }

    // -------------------------------------------------------------------------
    // 4.4 Global Harmonic Key Detection (Krumhansl-Kessler 24-Key Profiles)
    //     + Authoritative Key Tag Precedence & Library Calibration Residual
    // -------------------------------------------------------------------------
    float major_minor_margin = 0.0f;
    const bool has_authoritative_key = (hints.key_hint >= 0 && hints.key_hint < 24);
    if (has_authoritative_key) {
        float unbiased_margin = 0.0f;
        (void)classify_krumhansl_camelot_key(global_chroma_accum.data(), &unbiased_margin, 0.0f);
        const bool tagged_major = (hints.key_hint >= 12);
        if (out_obs) {
            // Only record mode calibration residual when Krumhansl disagreed with or was weak on the tagged mode
            out_obs->has_key_obs = true;
            if (tagged_major && unbiased_margin < 0.06f) {
                out_obs->key_major_minor_resid = std::clamp(0.06f - unbiased_margin, 0.0f, 0.25f);
            } else if (!tagged_major && unbiased_margin > -0.06f) {
                out_obs->key_major_minor_resid = std::clamp(-0.06f - unbiased_margin, -0.25f, 0.0f);
            } else {
                out_obs->key_major_minor_resid = 0.0f;
            }
        }
        out_analysis.camelot_key = static_cast<uint8_t>(hints.key_hint);
        major_minor_margin = tagged_major
                                 ? std::max(unbiased_margin, 0.12f)
                                 : std::min(unbiased_margin, -0.12f);
    } else {
        out_analysis.camelot_key = classify_krumhansl_camelot_key(
            global_chroma_accum.data(), &major_minor_margin, calibration.major_minor_bias);
    }

    // -------------------------------------------------------------------------
    // 4.1.2 ODF Local Mean Normalization & 4/4 Metrical Comb Tempo Estimator
    // -------------------------------------------------------------------------
    std::vector<float> odf_local_mean(num_stft_frames, 0.0f);
    std::vector<float> odf_raw_excess(num_stft_frames, 0.0f);
    std::vector<float> odf_norm(num_stft_frames, 0.0f);
    std::vector<float> odf_zero_mean(num_stft_frames, 0.0f);
    {
        constexpr int kLocalHalfWin = 18; // ~0.42s local adaptive threshold window
        float max_val = 0.0f;
        double mean_accum = 0.0;
        for (size_t i = 0; i < num_stft_frames; ++i) {
            size_t lo = (i > kLocalHalfWin) ? (i - kLocalHalfWin) : 0;
            size_t hi = std::min(num_stft_frames - 1, i + kLocalHalfWin);
            float sum = 0.0f;
            for (size_t j = lo; j <= hi; ++j) sum += odf[j];
            float local_mean = sum / static_cast<float>(hi - lo + 1);
            float v = std::max(0.0f, odf[i] - local_mean);
            odf_local_mean[i] = local_mean;
            odf_raw_excess[i] = v;
            odf_norm[i] = v;
            if (v > max_val) max_val = v;
        }
        if (max_val > 1e-6f) {
            float inv_max = 1.0f / max_val;
            for (float& v : odf_norm) {
                v *= inv_max;
                mean_accum += static_cast<double>(v);
            }
        }
        const float global_mean = static_cast<float>(mean_accum / static_cast<double>(std::max<size_t>(1, num_stft_frames)));
        // Apply 3-tap Hann smoothing [0.25, 0.50, 0.25] before autocorrelation so half-integer beat lags
        // (e.g. tau = 32.5 frames @ 159 BPM or 33.5 frames @ 154.3 BPM) do not split their correlation
        // energy 50/50 across adjacent integer bins!
        for (size_t i = 0; i < num_stft_frames; ++i) {
            float v0 = (i > 0) ? odf_norm[i - 1] : odf_norm[i];
            float v1 = odf_norm[i];
            float v2 = (i + 1 < num_stft_frames) ? odf_norm[i + 1] : odf_norm[i];
            odf_zero_mean[i] = (0.25f * v0 + 0.50f * v1 + 0.25f * v2) - global_mean;
        }
    }

    // Lag window corresponding to 65 - 190 BPM, with harmonics up to 4x bar lag:
    const int tau_min = static_cast<int>(std::floor((60.0 * kFrameRateHz) / 190.0)); // 27
    const int tau_max = static_cast<int>(std::ceil((60.0 * kFrameRateHz) / 65.0));   // 80
    const int max_comb_lag = tau_max * 4 + 4;
    std::vector<float> acf(static_cast<size_t>(max_comb_lag + 1), 0.0f);

    const int min_acf_lag = std::max(4, tau_min / 2);
    for (int tau = min_acf_lag; tau <= max_comb_lag; ++tau) {
        if (static_cast<size_t>(tau) >= num_stft_frames) break;
        double sum = 0.0;
        const size_t count = num_stft_frames - static_cast<size_t>(tau);
        for (size_t n = static_cast<size_t>(tau); n < num_stft_frames; ++n) {
            sum += static_cast<double>(odf_zero_mean[n]) * static_cast<double>(odf_zero_mean[n - tau]);
        }
        acf[tau] = std::max(0.0f, static_cast<float>(sum / static_cast<double>(std::max<size_t>(1, count))));
    }

    // Evaluate 4/4 metrical comb score at lag tau (1 beat, 2 beats, 3 beats, 4 beats = 1 bar, and 1/2 beat eighth-note subdivision)
    auto eval_comb_score = [&](int tau) noexcept -> float {
        if (tau < min_acf_lag || tau > tau_max) return 0.0f;
        auto peak_near = [&](int target_lag, int radius) noexcept -> float {
            int lo = std::max(min_acf_lag, target_lag - radius);
            int hi = std::min(max_comb_lag, target_lag + radius);
            float best = 0.0f;
            for (int l = lo; l <= hi; ++l) {
                if (acf[l] > best) best = acf[l];
            }
            return best;
        };
        float c1    = peak_near(tau, 0);
        float c2    = peak_near(tau * 2, 1);
        float c3    = peak_near(tau * 3, 1);
        float c4    = peak_near(tau * 4, 2);
        float chalf = peak_near(tau / 2, 1);
        return c1 + 0.50f * c2 + 0.15f * c3 + 0.35f * c4 + 0.25f * chalf;
    };

    int   best_tau   = 43; // ~120 BPM fallback
    float best_score = -1.0f;
    const float prior_center = std::clamp(calibration.bpm_prior_center_bpm, 64.0f, 192.0f);
    const float prior_sigma  = std::clamp(calibration.bpm_prior_sigma_oct, 0.30f, 0.90f);
    for (int tau = tau_min; tau <= tau_max; ++tau) {
        float s = eval_comb_score(tau);
        // Broad log-tempo perceptual prior (136 BPM default; calibrated from tagged library tracks when present)
        float bpm_cand = static_cast<float>((60.0 * kFrameRateHz) / static_cast<double>(tau));
        float log_diff = std::log2(bpm_cand / prior_center);
        float prior    = std::exp(-0.5f * (log_diff / prior_sigma) * (log_diff / prior_sigma));
        float weighted = s * (0.85f + 0.15f * prior);
        if (weighted > best_score) {
            best_score = weighted;
            best_tau   = tau;
        }
    }

    // Disambiguate 3/2 (dotted-quarter, e.g. 102-112 BPM for 153-168 BPM),
    // 4/3 (e.g. 112-124 BPM for 150-165 BPM), and 6/5 (e.g. 132 BPM for 158.5 BPM)
    // subharmonic traps common in Eurobeat & fast Rock/Metal:
    {
        const int orig_tau = best_tau;
        const float orig_comb = eval_comb_score(orig_tau);
        const float orig_acf  = acf[orig_tau];
        const double ratios[3] = {2.0 / 3.0, 3.0 / 4.0, 5.0 / 6.0};

        int   best_fast_tau   = orig_tau;
        float best_fast_score = 0.0f;
        for (double r : ratios) {
            int c_base = static_cast<int>(std::round(static_cast<double>(orig_tau) * r));
            for (int d = -1; d <= 1; ++d) {
                int ct = c_base + d;
                if (ct >= tau_min && ct <= tau_max) {
                    float c_score = eval_comb_score(ct);
                    if (c_score >= 0.68f * orig_comb && acf[ct] >= 0.48f * orig_acf &&
                        c_score > best_fast_score) {
                        best_fast_score = c_score;
                        best_fast_tau   = ct;
                    }
                }
            }
        }
        best_tau = best_fast_tau;
    }

    // Parabolic sub-frame interpolation around best_tau
    double refined_tau = static_cast<double>(best_tau);
    if (best_tau > tau_min && best_tau < tau_max) {
        float y0 = acf[best_tau - 1];
        float y1 = acf[best_tau];
        float y2 = acf[best_tau + 1];
        float denom = y0 - 2.0f * y1 + y2;
        if (std::fabs(denom) > 1e-6f) {
            double delta = 0.5 * static_cast<double>(y0 - y2) / static_cast<double>(denom);
            refined_tau += std::clamp(delta, -0.45, 0.45);
        }
    }

    float estimated_bpm = static_cast<float>((60.0 * kFrameRateHz) / refined_tau);
    const float fold_min = std::clamp(calibration.bpm_fold_min, 60.0f, 100.0f);
    const float fold_max = std::clamp(calibration.bpm_fold_max, fold_min * 1.9f, 200.0f);
    // Fold octave ambiguities into calibrated primary range ([88, 176] BPM default)
    while (estimated_bpm < fold_min) estimated_bpm *= 2.0f;
    while (estimated_bpm > fold_max) estimated_bpm *= 0.5f;

    // High-Precision Long-Lag Multi-Bar Comb Refinement (m in {1, 2, 4, 8, 16, 32} beats):
    // Eliminates the +/- 0.25 BPM coarse STFT lag quantization error that causes beats
    // to drift apart over 8- or 16-bar transitions!
    if (num_stft_frames >= 512) {
        auto eval_acf_at_float_lag = [&](double lag_f) noexcept -> float {
            int l0 = static_cast<int>(std::floor(lag_f));
            double frac = lag_f - static_cast<double>(l0);
            if (l0 < 4 || static_cast<size_t>(l0 + 2) >= num_stft_frames) return 0.0f;
            auto compute_single_lag = [&](int l) noexcept -> float {
                if (l <= max_comb_lag) return acf[l];
                double sum = 0.0;
                const size_t cnt = num_stft_frames - static_cast<size_t>(l);
                for (size_t n = static_cast<size_t>(l); n < num_stft_frames; n += 2) {
                    sum += static_cast<double>(odf_zero_mean[n]) * static_cast<double>(odf_zero_mean[n - l]);
                }
                return std::max(0.0f, static_cast<float>((sum * 2.0) / static_cast<double>(std::max<size_t>(1, cnt))));
            };
            float a0 = compute_single_lag(l0);
            float a1 = compute_single_lag(l0 + 1);
            return static_cast<float>((1.0 - frac) * a0 + frac * a1);
        };

        float best_fine_bpm   = estimated_bpm;
        float best_fine_score = -1.0f;
        const float lo_bpm = std::max(fold_min, estimated_bpm - 1.8f);
        const float hi_bpm = std::min(fold_max, estimated_bpm + 1.8f);
        static constexpr int   kCombMults[6]   = {1, 2, 4, 8, 16, 32};
        static constexpr float kCombWeights[6] = {1.00f, 0.70f, 0.85f, 0.80f, 0.75f, 0.70f};

        for (float cand_bpm = lo_bpm; cand_bpm <= hi_bpm + 1e-4f; cand_bpm += 0.05f) {
            double base_tau = (60.0 * kFrameRateHz) / static_cast<double>(cand_bpm);
            float score = 0.0f;
            for (int m = 0; m < 6; ++m) {
                score += kCombWeights[m] * eval_acf_at_float_lag(base_tau * static_cast<double>(kCombMults[m]));
            }
            if (score > best_fine_score) {
                best_fine_score = score;
                best_fine_bpm   = cand_bpm;
            }
        }

        // Snap to exact integer/half-integer DAW BPM if within +/- 0.12 BPM
        float nearest_half = std::round(best_fine_bpm * 2.0f) * 0.5f;
        if (std::fabs(best_fine_bpm - nearest_half) <= 0.12f) {
            best_fine_bpm = nearest_half;
        }
        estimated_bpm = best_fine_bpm;
    }

    // If the file carries an authoritative BPM tag (tag_bpm), calibrate MIR tempo directly to it
    // so the beat tracker and downbeat alignment lock tightly onto the known tempo!
    if (hints.bpm_hint >= 40.0f && hints.bpm_hint <= 260.0f) {
        estimated_bpm = hints.bpm_hint;
    }

    out_analysis.nominal_bpm = std::round(estimated_bpm * 10.0f) / 10.0f;

    const double tau_bpm = (60.0 * kFrameRateHz) / static_cast<double>(out_analysis.nominal_bpm);
    const int    tau_int = std::max(8, static_cast<int>(std::round(tau_bpm)));

    // -------------------------------------------------------------------------
    // 4.1.3 Dynamic Programming Beat Sequence (Ellis's DP Tracker) + Phase-Locked Regularization
    // C({b_i}) = sum O(b_i) - alpha * sum (log((b_i - b_{i-1}) / tau_BPM))^2
    // -------------------------------------------------------------------------
    constexpr float kAlphaDp = 24.0f;
    const int min_lag = std::max(4, static_cast<int>(std::floor(0.72 * tau_bpm)));
    const int max_lag = std::max(min_lag + 2, static_cast<int>(std::ceil(1.38 * tau_bpm)));

    std::vector<float> dp_score(num_stft_frames, 0.0f);
    std::vector<int>   dp_back(num_stft_frames, -1);

    for (size_t n = 0; n < num_stft_frames; ++n) {
        // Weight low-band kick onset + total percussive onset so beats anchor to kick/snare transients
        dp_score[n] = 0.65f * odf_norm[n] + 0.35f * odf_low[n];
        if (static_cast<int>(n) < min_lag) continue;

        int p_hi = static_cast<int>(n) - min_lag;
        int p_lo = std::max(0, static_cast<int>(n) - max_lag);
        float best_prev = -1e9f;
        int   best_p    = -1;

        for (int p = p_lo; p <= p_hi; ++p) {
            float ratio    = static_cast<float>(static_cast<int>(n) - p) / static_cast<float>(tau_bpm);
            float log_r    = std::log(ratio);
            float penalty  = kAlphaDp * log_r * log_r;
            float cand_val = dp_score[p] - penalty;
            if (cand_val > best_prev) {
                best_prev = cand_val;
                best_p    = p;
            }
        }

        if (best_p >= 0 && best_prev > 0.0f) {
            dp_score[n] += best_prev;
            dp_back[n]   = best_p;
        }
    }

    // Backtrack from best ending frame within final tau_int frames
    int best_end = static_cast<int>(num_stft_frames) - 1;
    float best_end_score = dp_score[best_end];
    int search_start = std::max(0, static_cast<int>(num_stft_frames) - tau_int);
    for (int n = search_start; n < static_cast<int>(num_stft_frames); ++n) {
        if (dp_score[n] > best_end_score) {
            best_end_score = dp_score[n];
            best_end       = n;
        }
    }

    std::vector<int> beat_frames;
    for (int cur = best_end; cur >= 0; cur = dp_back[cur]) {
        beat_frames.push_back(cur);
    }
    std::reverse(beat_frames.begin(), beat_frames.end());

    // Fallback to uniform beat grid if audio is very short or near-silent
    if (beat_frames.size() < 4) {
        beat_frames.clear();
        for (double f = 0.0; f < static_cast<double>(num_stft_frames); f += tau_bpm) {
            beat_frames.push_back(static_cast<int>(std::round(f)));
        }
    }

    const size_t num_beats = beat_frames.size();
    out_analysis.beat_timestamps.resize(num_beats);

    // Compute median fractional phase offset of DP beats relative to constant studio tempo grid tau_bpm
    // and regularize beat timestamps so off-beat synth/guitar syncopations never shift cue points off the beat grid!
    std::vector<double> phase_offsets;
    phase_offsets.reserve(num_beats);
    for (size_t i = 0; i < num_beats; ++i) {
        double raw_f = static_cast<double>(beat_frames[i]);
        double rem   = std::fmod(raw_f, tau_bpm);
        if (rem < 0.0) rem += tau_bpm;
        phase_offsets.push_back(rem);
    }
    // Circular mean of phase_offsets on [0, tau_bpm)
    double sin_sum = 0.0, cos_sum = 0.0;
    const double two_pi_over_tau = (2.0 * 3.14159265358979323846) / tau_bpm;
    for (double po : phase_offsets) {
        sin_sum += std::sin(po * two_pi_over_tau);
        cos_sum += std::cos(po * two_pi_over_tau);
    }
    double global_phase_frames = std::atan2(sin_sum, cos_sum) / two_pi_over_tau;
    if (global_phase_frames < 0.0) global_phase_frames += tau_bpm;

    for (size_t i = 0; i < num_beats; ++i) {
        double raw_f = static_cast<double>(beat_frames[i]);
        // Nearest grid point k * tau_bpm + global_phase_frames to raw_f
        double k_grid = std::round((raw_f - global_phase_frames) / tau_bpm);
        double grid_f = std::max(0.0, k_grid * tau_bpm + global_phase_frames);
        // If DP beat is within +/- 0.25 beats of the global studio grid, lock 80% to the studio grid
        double reg_f  = (std::fabs(raw_f - grid_f) <= 0.28 * tau_bpm)
                            ? (0.80 * grid_f + 0.20 * raw_f)
                            : raw_f;
        out_analysis.beat_timestamps[i] =
            (reg_f * static_cast<double>(kHopSize)) / static_cast<double>(kSampleRate);
    }
    // Ensure strict monotonicity of beat_timestamps
    for (size_t i = 1; i < num_beats; ++i) {
        if (out_analysis.beat_timestamps[i] <= out_analysis.beat_timestamps[i - 1] + 0.05) {
            out_analysis.beat_timestamps[i] = out_analysis.beat_timestamps[i - 1] + (tau_bpm * kHopSize) / kSampleRate;
        }
    }

    // -------------------------------------------------------------------------
    // 4.2.1 Beat-Synchronous Features (v_i in R^25: 12 Chroma + 13 MFCC)
    // -------------------------------------------------------------------------
    std::vector<std::array<float, kNumChroma>>  beat_chroma(num_beats);
    std::vector<std::array<float, kNumMfcc>>    beat_mfcc_raw(num_beats);
    std::vector<std::array<float, kBeatFeatDim>> beat_vec25(num_beats);
    std::vector<float> beat_rms_low(num_beats, 0.0f);
    std::vector<float> beat_rms_mid(num_beats, 0.0f);
    std::vector<float> beat_rms_high(num_beats, 0.0f);

    for (size_t b = 0; b < num_beats; ++b) {
        size_t f_start = static_cast<size_t>(beat_frames[b]);
        size_t f_end   = (b + 1 < num_beats)
                             ? static_cast<size_t>(beat_frames[b + 1])
                             : num_stft_frames;
        if (f_end <= f_start) {
            f_end = std::min(num_stft_frames, f_start + 1);
        }
        float inv_count = 1.0f / static_cast<float>(f_end - f_start);

        std::array<float, kNumChroma> chr{};
        std::array<float, kNumMelBands> lmel{};
        chr.fill(0.0f);
        lmel.fill(0.0f);
        float r_lo = 0.0f, r_mi = 0.0f, r_hi = 0.0f;

        for (size_t f = f_start; f < f_end; ++f) {
            for (int c = 0; c < kNumChroma; ++c)   chr[c]  += frame_chroma[f][c];
            for (int m = 0; m < kNumMelBands; ++m) lmel[m] += frame_log_mel[f][m];
            r_lo += frame_rms_low[f];
            r_mi += frame_rms_mid[f];
            r_hi += frame_rms_high[f];
        }

        for (int m = 0; m < kNumMelBands; ++m) lmel[m] *= inv_count;
        beat_rms_low[b]  = r_lo * inv_count;
        beat_rms_mid[b]  = r_mi * inv_count;
        beat_rms_high[b] = r_hi * inv_count;

        // Compute 13-dim MFCC via DCT-II of averaged log-Mel energies
        std::array<float, kNumMfcc> mfcc{};
        for (int c = 0; c < kNumMfcc; ++c) {
            float sum = 0.0f;
            for (int m = 0; m < kNumMelBands; ++m) {
                sum += tables.dct_matrix[c][m] * lmel[m];
            }
            mfcc[c] = sum;
        }
        beat_mfcc_raw[b] = mfcc;

        // L2-normalize 12-Chroma and 13-MFCC, then combine into v_b in R^25
        normalize_l2(chr.data(), kNumChroma);
        beat_chroma[b] = chr;

        std::array<float, kNumMfcc> mfcc_norm = mfcc;
        normalize_l2(mfcc_norm.data(), kNumMfcc);

        for (int c = 0; c < kNumChroma; ++c) beat_vec25[b][c] = chr[c];
        for (int c = 0; c < kNumMfcc; ++c)   beat_vec25[b][kNumChroma + c] = mfcc_norm[c];
        normalize_l2(beat_vec25[b].data(), kBeatFeatDim);
    }

    // -------------------------------------------------------------------------
    // 4.1.4 Downbeat Phase Alignment (phi in {0, 1, 2, 3})
    // Maximize weighted sum of low-band (30-120 Hz) onset energy and
    // beat-synchronous chroma flux at indices b_i === phi (mod 4).
    // -------------------------------------------------------------------------
    float phase_scores[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    for (size_t b = 0; b < num_beats; ++b) {
        int f_idx = beat_frames[b];
        float low_energy = odf_low[f_idx];
        if (f_idx > 0) low_energy = std::max(low_energy, odf_low[f_idx - 1]);
        if (f_idx + 1 < static_cast<int>(num_stft_frames)) {
            low_energy = std::max(low_energy, odf_low[f_idx + 1]);
        }

        float chroma_flux = 0.0f;
        if (b > 0) {
            for (int c = 0; c < kNumChroma; ++c) {
                float d = beat_chroma[b][c] - beat_chroma[b - 1][c];
                chroma_flux += d * d;
            }
            chroma_flux = std::sqrt(chroma_flux);
        }

        phase_scores[b % 4] += 0.65f * low_energy + 0.35f * chroma_flux;
    }

    size_t phi_star = 0;
    for (size_t phi = 1; phi < 4; ++phi) {
        if (phase_scores[phi] > phase_scores[phi_star]) {
            phi_star = phi;
        }
    }

    out_analysis.is_downbeat.assign(num_beats, 0);
    for (size_t b = phi_star; b < num_beats; b += 4) {
        out_analysis.is_downbeat[b] = 1;
    }

    // -------------------------------------------------------------------------
    // 4.2.2 & 4.2.3 Self-Similarity Matrix (SSM) & Foote's 64x64 Checkerboard Novelty
    // N(i) = sum_{u=-32}^{31} sum_{v=-32}^{31} K(u, v) S(i+u, i+v)
    // -------------------------------------------------------------------------
    std::vector<float> novelty(num_beats, 0.0f);
    const int eff_half = std::clamp(static_cast<int>(num_beats) / 4, 2, kKernelHalf);

    auto ssm_entry = [&](int bi, int bj) noexcept -> float {
        int ci = std::clamp(bi, 0, static_cast<int>(num_beats) - 1);
        int cj = std::clamp(bj, 0, static_cast<int>(num_beats) - 1);
        const auto& va = beat_vec25[static_cast<size_t>(ci)];
        const auto& vb = beat_vec25[static_cast<size_t>(cj)];
        float dot = 0.0f;
        for (int d = 0; d < kBeatFeatDim; ++d) {
            dot += va[d] * vb[d];
        }
        return dot;
    };

    // Only evaluate Novelty at downbeat indices (plus neighbor context) since cues must coincide with downbeats
    for (size_t i = 0; i < num_beats; ++i) {
        float nov = 0.0f;
        for (int u = -eff_half; u < eff_half; ++u) {
            int ku = (u * kKernelHalf) / eff_half + kKernelHalf;
            ku = std::clamp(ku, 0, kKernelSize - 1);
            for (int v = u; v < eff_half; ++v) {
                int kv = (v * kKernelHalf) / eff_half + kKernelHalf;
                kv = std::clamp(kv, 0, kKernelSize - 1);
                float s_val = ssm_entry(static_cast<int>(i) + u, static_cast<int>(i) + v);
                float k_val = tables.foote_kernel[ku][kv];
                nov += (u == v) ? (k_val * s_val) : (2.0f * k_val * s_val);
            }
        }
        novelty[i] = std::max(0.0f, nov);
    }

    // -------------------------------------------------------------------------
    // 4.2.4 Cue Selection (Audible In-Cues in first 20%, Out-Cues in 70%..89% with >= 12-bar margin)
    // -------------------------------------------------------------------------
    float avg_beat_energy = 0.0f;
    for (size_t b = 0; b < num_beats; ++b) {
        avg_beat_energy += beat_rms_low[b] + beat_rms_mid[b];
    }
    avg_beat_energy /= static_cast<float>(std::max<size_t>(1, num_beats));

    // Find first and last audible beat (ignoring silent pre-gaps and final fade-out tails)
    size_t first_audible_beat = 0;
    size_t last_audible_beat  = (num_beats > 0) ? (num_beats - 1) : 0;
    const float min_audible_e = avg_beat_energy * 0.16f;
    for (size_t b = 0; b < num_beats; ++b) {
        if (beat_rms_low[b] + beat_rms_mid[b] >= min_audible_e) {
            first_audible_beat = b;
            break;
        }
    }
    for (size_t b = num_beats; b > first_audible_beat; --b) {
        if (beat_rms_low[b - 1] + beat_rms_mid[b - 1] >= min_audible_e) {
            last_audible_beat = b - 1;
            break;
        }
    }

    const double total_dur_sec   = static_cast<double>(num_frames) / static_cast<double>(kSampleRate);
    const double audible_end_sec = (last_audible_beat < out_analysis.beat_timestamps.size())
                                       ? out_analysis.beat_timestamps[last_audible_beat]
                                       : total_dur_sec;
    // Reserve at least 12 bars (48 beats) or 22s before audible_end_sec on full-length tracks
    // so an 8- or 16-bar transition never hits silence or EOF mid-crossfade!
    const double min_out_margin_sec = (total_dur_sec >= 60.0)
                                          ? std::max(22.0, (48.0 * 60.0) / std::max(60.0f, out_analysis.nominal_bpm))
                                          : std::max(0.25, total_dur_sec * 0.15);
    const double max_allowed_cue_sec = std::max(0.5, audible_end_sec - min_out_margin_sec);

    std::vector<size_t> downbeat_indices;
    for (size_t b = phi_star; b < num_beats; b += 4) {
        double t_b = out_analysis.beat_timestamps[b];
        if (b >= first_audible_beat && t_b <= max_allowed_cue_sec) {
            downbeat_indices.push_back(b);
        }
    }
    if (downbeat_indices.empty()) {
        for (size_t b = phi_star; b < num_beats; b += 4) {
            downbeat_indices.push_back(b);
        }
    }
    if (downbeat_indices.empty()) {
        downbeat_indices.push_back(0);
    }

    // Rank downbeats by local novelty peak prominence
    struct CandidateBeat {
        size_t beat_idx = 0;
        float  score    = 0.0f;
    };
    std::vector<CandidateBeat> candidates;
    candidates.reserve(downbeat_indices.size());
    for (size_t k = 0; k < downbeat_indices.size(); ++k) {
        size_t b = downbeat_indices[k];
        // Penalize downbeats whose subsequent 16 beats have very low RMS (fade-out tail)
        size_t span_end = std::min(num_beats, b + 16);
        float phrase_e = 0.0f;
        for (size_t j = b; j < span_end; ++j) {
            phrase_e += beat_rms_low[j] + beat_rms_mid[j];
        }
        phrase_e /= static_cast<float>(std::max<size_t>(1, span_end - b));
        if (total_dur_sec >= 60.0 && phrase_e < avg_beat_energy * 0.22f) {
            continue;
        }

        float cur_n  = novelty[b];
        float prev_n = (k > 0) ? novelty[downbeat_indices[k - 1]] : 0.0f;
        float next_n = (k + 1 < downbeat_indices.size()) ? novelty[downbeat_indices[k + 1]] : 0.0f;
        bool is_local_max = (cur_n >= prev_n && cur_n >= next_n);
        float prominence  = is_local_max ? (cur_n + 0.5f * (cur_n - 0.5f * (prev_n + next_n))) : (0.25f * cur_n);
        candidates.push_back({b, prominence});
    }

    std::sort(candidates.begin(), candidates.end(),
              [](const CandidateBeat& a, const CandidateBeat& b) { return a.score > b.score; });

    const size_t min_beat_sep = std::min<size_t>(16, std::max<size_t>(4, num_beats / 6)); // 4 bars (16 beats)

    std::vector<size_t> selected_beats;
    auto try_add_beat = [&](size_t b_idx) {
        for (size_t existing : selected_beats) {
            size_t diff = (b_idx > existing) ? (b_idx - existing) : (existing - b_idx);
            if (diff < min_beat_sep) return false;
        }
        selected_beats.push_back(b_idx);
        return true;
    };

    // Always anchor the first audible downbeat (Intro) and the best Out-Cue in [72%, 88%] of duration
    try_add_beat(downbeat_indices.front());
    if (downbeat_indices.size() >= 3) {
        try_add_beat(downbeat_indices.back());
    }
    for (const auto& cand : candidates) {
        if (selected_beats.size() >= 16) break;
        try_add_beat(cand.beat_idx);
    }

    // Ensure at least one In-Cue (<= 20% duration) and one Out-Cue (>= 68% of max_allowed_cue_sec) exist
    bool has_in_cue  = false;
    bool has_out_cue = false;
    for (size_t b : selected_beats) {
        double t_b = out_analysis.beat_timestamps[b];
        if (t_b <= total_dur_sec * 0.20) has_in_cue = true;
        if (t_b >= max_allowed_cue_sec * 0.72) has_out_cue = true;
    }
    if (!has_in_cue && !downbeat_indices.empty()) {
        selected_beats.push_back(downbeat_indices.front());
    }
    if (!has_out_cue && downbeat_indices.size() >= 2) {
        size_t out_db = downbeat_indices.back();
        if (std::find(selected_beats.begin(), selected_beats.end(), out_db) == selected_beats.end()) {
            if (selected_beats.size() >= 16) selected_beats.pop_back();
            selected_beats.push_back(out_db);
        }
    }

    std::sort(selected_beats.begin(), selected_beats.end());
    selected_beats.erase(std::unique(selected_beats.begin(), selected_beats.end()), selected_beats.end());
    if (selected_beats.size() > 16) {
        selected_beats.resize(16);
    }

    // -------------------------------------------------------------------------
    // 4.3 & 4.4 Populate CuePoint Descriptors (Vocal Activity, Key, RMS, MFCC)
    // -------------------------------------------------------------------------
    constexpr float kThetaMs  = 2.0f;  // Mid-to-Side power ratio threshold
    constexpr float kThetaSfm = 0.38f; // Spectral Flatness (Wiener entropy) upper threshold for vowels
    const float silence_floor = 1e-5f * static_cast<float>(kVocalBinCount);

    float total_vocal_accum = 0.0f;
    out_analysis.cues.reserve(selected_beats.size());

    for (size_t idx = 0; idx < selected_beats.size(); ++idx) {
        const size_t b_start = selected_beats[idx];
        const size_t b_next  = (idx + 1 < selected_beats.size()) ? selected_beats[idx + 1] : num_beats;
        const size_t dist_bars = std::max<size_t>(4, (b_next - b_start) / 4);

        CuePoint cue{};
        cue.beat_index    = static_cast<uint32_t>(b_start);
        cue.timestamp_sec = out_analysis.beat_timestamps[b_start];

        // Quantize phrase_length_bars to {4, 8, 16} per Section 3.1
        if (dist_bars >= 14) {
            cue.phrase_length_bars = 16;
        } else if (dist_bars >= 6) {
            cue.phrase_length_bars = 8;
        } else {
            cue.phrase_length_bars = 4;
        }

        // Aggregate features over the 8-bar window (32 beats) following cue point
        const size_t b_end = std::min(num_beats, b_start + 32);
        const size_t beat_span = std::max<size_t>(1, b_end - b_start);
        const float  inv_span  = 1.0f / static_cast<float>(beat_span);

        std::array<float, kNumChroma> phrase_chroma{};
        phrase_chroma.fill(0.0f);
        for (size_t b = b_start; b < b_end; ++b) {
            cue.rms_low  += beat_rms_low[b];
            cue.rms_mid  += beat_rms_mid[b];
            cue.rms_high += beat_rms_high[b];
            for (int c = 0; c < kNumChroma; ++c) {
                phrase_chroma[c] += beat_chroma[b][c];
            }
            for (int m = 0; m < kNumMfcc; ++m) {
                cue.mfcc_mean[m] += beat_mfcc_raw[b][m];
            }
        }
        cue.rms_low  *= inv_span;
        cue.rms_mid  *= inv_span;
        cue.rms_high *= inv_span;
        for (int m = 0; m < kNumMfcc; ++m) {
            cue.mfcc_mean[m] *= inv_span;
        }

        // 4.4 Phrase-level Krumhansl-Kessler Camelot key (anchored to authoritative tag key when present)
        cue.camelot_key = has_authoritative_key
                              ? static_cast<uint8_t>(hints.key_hint)
                              : classify_krumhansl_camelot_key(phrase_chroma.data(), nullptr, calibration.major_minor_bias);

        // 4.2.4 Structural section classification:
        // First 18% -> SEC_INTRO (primary In-Cues)
        // 18% .. 70% -> SEC_BODY / SEC_DROP
        // >= 70% (with >= 12-bar margin before audible end) -> SEC_OUTRO / late SEC_DROP (Out-Cues)
        const double rel_pos = (total_dur_sec > 0.0) ? (cue.timestamp_sec / total_dur_sec) : 0.0;
        const float  phrase_energy = cue.rms_low + cue.rms_mid;
        if (idx == 0 || rel_pos <= 0.18) {
            cue.type = SEC_INTRO;
        } else if (idx + 1 == selected_beats.size() || cue.timestamp_sec >= max_allowed_cue_sec * 0.78 || rel_pos >= 0.72) {
            cue.type = (phrase_energy > avg_beat_energy * 1.12f && idx + 1 < selected_beats.size())
                           ? SEC_DROP
                           : SEC_OUTRO;
        } else {
            cue.type = (phrase_energy > avg_beat_energy * 1.12f) ? SEC_DROP : SEC_BODY;
        }

        // 4.3 Classical Vocal Activity Detection over the 8-bar STFT window
        const size_t f_start = static_cast<size_t>(beat_frames[b_start]);
        const size_t f_end   = (b_end < num_beats)
                                   ? static_cast<size_t>(beat_frames[b_end])
                                   : num_stft_frames;
        int vocal_active_frames = 0;
        int vocal_total_frames  = 0;

        for (size_t f = f_start; f < f_end; ++f) {
            const float* side_ptr = side_pcm.data() + f * kHopSize;
            for (int n = 0; n < kStftSize; ++n) {
                fft_ctx.in_real[n] = side_ptr[n] * tables.hann_window[n];
            }
            fftwf_execute(fft_ctx.plan);

            float side_vocal_power = 0.0f;
            for (int k = kVocalBinLo; k <= kVocalBinHi; ++k) {
                float re = fft_ctx.out_cplx[k][0];
                float im = fft_ctx.out_cplx[k][1];
                side_vocal_power += re * re + im * im;
            }

            float mid_vocal_power = frame_vocal_mid_power[f];
            float r_ms            = mid_vocal_power / (side_vocal_power + 1e-7f);
            float sfm_m           = frame_vocal_mid_sfm[f];

            if (mid_vocal_power > silence_floor && r_ms > kThetaMs && sfm_m < kThetaSfm) {
                vocal_active_frames++;
            }
            vocal_total_frames++;
        }

        cue.vocal_activity = (vocal_total_frames > 0)
            ? std::clamp(static_cast<float>(vocal_active_frames) / static_cast<float>(vocal_total_frames), 0.0f, 1.0f)
            : 0.0f;
        total_vocal_accum += cue.vocal_activity;

        // Phase 16 (MIR v5): Per-cue stereo width ratio RMS(S) / RMS(M)
        {
            const size_t s_start = std::min(num_frames, f_start * static_cast<size_t>(kHopSize));
            const size_t s_end   = std::min(num_frames, f_end * static_cast<size_t>(kHopSize) +
                                                        static_cast<size_t>(kStftSize));
            double mid_sq_sum  = 0.0;
            double side_sq_sum = 0.0;
            for (size_t s = s_start; s < s_end; ++s) {
                const double mv = static_cast<double>(mid_pcm[s]);
                const double sv = static_cast<double>(side_pcm[s]);
                mid_sq_sum  += mv * mv;
                side_sq_sum += sv * sv;
            }
            const size_t s_cnt = std::max<size_t>(1, s_end - s_start);
            const double rms_m = std::sqrt(mid_sq_sum  / static_cast<double>(s_cnt));
            const double rms_s = std::sqrt(side_sq_sum / static_cast<double>(s_cnt));
            if (rms_m > 1e-6) {
                cue.side_mid_ratio = std::clamp(static_cast<float>(rms_s / rms_m), 0.0f, 4.0f);
            } else if (rms_s > 1e-6) {
                cue.side_mid_ratio = 4.0f;
            } else {
                cue.side_mid_ratio = 0.0f;
            }
        }

        // Phase 16 (MIR v5): Per-cue normalized percussive transient density in [0.0, 1.0]
        // Uses adaptive relative prominence + absolute flux floor + 70 ms refractory window
        // so steady tonal chords/pads stay near 0 while percussive drums/breaks score high.
        {
            constexpr size_t kRefractoryFrames = 6; // ~70 ms @ 86.13 Hz STFT rate
            int cue_peaks = 0;
            size_t last_peak_f = 0;
            bool has_last_peak = false;
            double raw_excess_sum = 0.0;
            const size_t f_span = std::max<size_t>(1, f_end - f_start);
            for (size_t f = f_start; f < f_end; ++f) {
                const float raw_ex = odf_raw_excess[f];
                const float peak_thresh = std::max(0.14f, 0.45f * odf_local_mean[f]);
                if (raw_ex > 0.08f) {
                    raw_excess_sum += static_cast<double>(raw_ex - 0.08f);
                }
                if (f > 0 && f + 1 < num_stft_frames &&
                    raw_ex > peak_thresh &&
                    odf_norm[f] > 0.16f &&
                    odf_norm[f] >= odf_norm[f - 1] &&
                    odf_norm[f] > odf_norm[f + 1] &&
                    (!has_last_peak || (f - last_peak_f) >= kRefractoryFrames)) {
                    cue_peaks++;
                    last_peak_f   = f;
                    has_last_peak = true;
                }
            }
            const double cue_dur_sec    = std::max(0.25, static_cast<double>(f_span) / kFrameRateHz);
            const float peaks_per_sec   = static_cast<float>(cue_peaks) / static_cast<float>(cue_dur_sec);
            const float mean_raw_excess = static_cast<float>(raw_excess_sum / static_cast<double>(f_span));
            cue.onset_density = std::clamp(
                0.70f * std::clamp(peaks_per_sec / 5.5f, 0.0f, 1.0f) +
                0.30f * std::clamp(mean_raw_excess / 0.35f, 0.0f, 1.0f),
                0.0f, 1.0f);
        }

        out_analysis.cues.push_back(cue);
    }

    // Release full-track Mid/Side PCM buffers immediately now that STFT & per-cue vocal/stereo passes are complete
    std::vector<float>().swap(mid_pcm);
    std::vector<float>().swap(side_pcm);

    out_analysis.vocal_activity = !out_analysis.cues.empty()
        ? (total_vocal_accum / static_cast<float>(out_analysis.cues.size()))
        : 0.0f;

    // -------------------------------------------------------------------------
    // Phase 9: Compact Multi-Band RMS Waveform Envelope (kMirWaveformBins x 3 u8)
    // -------------------------------------------------------------------------
    out_analysis.waveform_rgb.assign(kMirWaveformBins * 3, 0);
    {
        std::vector<float> bin_low(kMirWaveformBins, 0.0f);
        std::vector<float> bin_mid(kMirWaveformBins, 0.0f);
        std::vector<float> bin_high(kMirWaveformBins, 0.0f);
        std::vector<float> bin_tot(kMirWaveformBins, 0.0f);

        for (size_t b = 0; b < kMirWaveformBins; ++b) {
            size_t f0 = (b * num_stft_frames) / kMirWaveformBins;
            size_t f1 = ((b + 1) * num_stft_frames) / kMirWaveformBins;
            if (f1 <= f0) f1 = std::min(num_stft_frames, f0 + 1);
            float sum_l = 0.0f, sum_m = 0.0f, sum_h = 0.0f;
            float pk_l = 0.0f, pk_m = 0.0f, pk_h = 0.0f;
            const size_t cnt = f1 - f0;
            for (size_t f = f0; f < f1; ++f) {
                float rl = frame_rms_low[f];
                float rm = frame_rms_mid[f];
                float rh = frame_rms_high[f];
                sum_l += rl; sum_m += rm; sum_h += rh;
                if (rl > pk_l) pk_l = rl;
                if (rm > pk_m) pk_m = rm;
                if (rh > pk_h) pk_h = rh;
            }
            const float inv_c = 1.0f / static_cast<float>(std::max<size_t>(1, cnt));
            // Blend RMS mean (65%) + local peak (35%) so kick transients & sustained pads both read clearly
            bin_low[b]  = 0.65f * (sum_l * inv_c) + 0.35f * pk_l;
            bin_mid[b]  = 0.65f * (sum_m * inv_c) + 0.35f * pk_m;
            bin_high[b] = 0.65f * (sum_h * inv_c) + 0.35f * pk_h;
            bin_tot[b]  = bin_low[b] + bin_mid[b] + bin_high[b];
        }

        // Normalize to 98th percentile total energy so single clipped transients don't squash the waveform
        std::vector<float> sorted_tot = bin_tot;
        std::sort(sorted_tot.begin(), sorted_tot.end());
        float ref_scale = sorted_tot[std::min(sorted_tot.size() - 1, (sorted_tot.size() * 98) / 100)];
        if (ref_scale < 1e-6f) ref_scale = sorted_tot.back();
        if (ref_scale < 1e-6f) ref_scale = 1.0f;

        for (size_t b = 0; b < kMirWaveformBins; ++b) {
            auto quant = [&](float val, float band_gain) -> uint8_t {
                float norm = std::clamp((val * band_gain) / ref_scale, 0.0f, 1.0f);
                float comp = std::pow(norm, 0.65f);
                return static_cast<uint8_t>(std::clamp(std::round(comp * 255.0f), 0.0f, 255.0f));
            };
            out_analysis.waveform_rgb[b * 3 + 0] = quant(bin_low[b],  1.35f);
            out_analysis.waveform_rgb[b * 3 + 1] = quant(bin_mid[b],  1.65f);
            out_analysis.waveform_rgb[b * 3 + 2] = quant(bin_high[b], 2.40f);
        }
    }

    // -------------------------------------------------------------------------
    // Phase 9: Continuous Zero-ML Arousal & Valence Coordinates (NO hard clustering)
    //   Arousal (Calm <-> Exciting): loudness, effective BPM, rhythmic onset density, brightness
    //   Valence (Passionate <-> Joyful): Krumhansl major-minor margin, brightness, spectral contrast, tempo
    // -------------------------------------------------------------------------
    {
        const float eff_bpm = (hints.bpm_hint > 0.0f) ? hints.bpm_hint : out_analysis.nominal_bpm;
        const float f_loudness = std::clamp(out_analysis.global_energy, 0.0f, 1.0f);
        const float f_tempo    = std::clamp((eff_bpm - 65.0f) / 105.0f, 0.0f, 1.0f);

        // Rhythmic onset density (local ODF peaks per second + mean normalized ODF intensity)
        int onset_peaks = 0;
        double odf_sum  = 0.0;
        for (size_t f = 1; f + 1 < num_stft_frames; ++f) {
            odf_sum += static_cast<double>(odf_norm[f]);
            if (odf_norm[f] > 0.22f && odf_norm[f] >= odf_norm[f - 1] && odf_norm[f] > odf_norm[f + 1]) {
                onset_peaks++;
            }
        }
        const float onsets_per_sec = static_cast<float>(onset_peaks) / static_cast<float>(std::max(1.0, total_dur_sec));
        const float mean_odf       = static_cast<float>(odf_sum / static_cast<double>(std::max<size_t>(1, num_stft_frames)));
        const float f_onset        = std::clamp(0.65f * (onsets_per_sec / 5.5f) + 0.35f * (mean_odf / 0.28f), 0.0f, 1.0f);

        const float mean_centroid_hz = (centroid_weight_sum > 1e-6)
                                           ? static_cast<float>(centroid_hz_weighted_sum / centroid_weight_sum)
                                           : 1200.0f;
        const float f_centroid = std::clamp(std::log2(std::max(150.0f, mean_centroid_hz) / 380.0f) / 3.3f, 0.0f, 1.0f);

        const float mean_contrast_db = (contrast_weight_sum > 1e-6)
                                           ? static_cast<float>(contrast_db_weighted_sum / contrast_weight_sum)
                                           : 18.0f;
        const float f_contrast = std::clamp((mean_contrast_db - 8.0f) / 26.0f, 0.0f, 1.0f);

        const float f_mode_margin = std::clamp(0.5f + 0.5f * std::tanh(major_minor_margin * 3.5f), 0.0f, 1.0f);

        float arousal = 0.32f * f_loudness + 0.26f * f_tempo + 0.24f * f_onset + 0.18f * f_centroid;
        float valence = 0.45f * f_mode_margin + 0.25f * f_centroid + 0.20f * f_contrast + 0.10f * f_tempo;

        // Gentle continuous nudge from standard MOOD / TMOO tag when present (no discrete bucketing)
        if (!hints.mood_tag.empty()) {
            std::string ml;
            ml.reserve(hints.mood_tag.size());
            for (char c : hints.mood_tag) {
                ml.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
            }
            if (ml.find("calm") != std::string::npos || ml.find("chill") != std::string::npos ||
                ml.find("ambient") != std::string::npos || ml.find("relax") != std::string::npos ||
                ml.find("peace") != std::string::npos || ml.find("soft") != std::string::npos) {
                arousal -= 0.12f;
            }
            if (ml.find("energ") != std::string::npos || ml.find("intens") != std::string::npos ||
                ml.find("aggress") != std::string::npos || ml.find("excit") != std::string::npos ||
                ml.find("driv") != std::string::npos || ml.find("party") != std::string::npos) {
                arousal += 0.12f;
            }
            if (ml.find("happy") != std::string::npos || ml.find("joy") != std::string::npos ||
                ml.find("upbeat") != std::string::npos || ml.find("cheer") != std::string::npos ||
                ml.find("bright") != std::string::npos || ml.find("euphor") != std::string::npos) {
                valence += 0.12f;
            }
            if (ml.find("sad") != std::string::npos || ml.find("melanch") != std::string::npos ||
                ml.find("dark") != std::string::npos || ml.find("brood") != std::string::npos ||
                ml.find("passion") != std::string::npos || ml.find("dramat") != std::string::npos ||
                ml.find("angry") != std::string::npos) {
                valence -= 0.12f;
            }
        }

        out_analysis.arousal = std::clamp(arousal, 0.0f, 1.0f);
        out_analysis.valence = std::clamp(valence, 0.0f, 1.0f);
    }

    out_analysis.mir_version = kCurrentMirVersion;
    out_analysis.status      = 1; // DONE
    return true;
}

bool MirIndexer::analyze_single_file(uint64_t track_id,
                                     const std::string& filepath,
                                     MirTrackAnalysis& out_analysis,
                                     double* out_audio_duration_sec,
                                     float bpm_hint) {
    MirTagHints hints{};
    hints.bpm_hint = bpm_hint;
    return analyze_single_file(track_id, filepath, out_analysis, hints, nullptr, out_audio_duration_sec, nullptr);
}

bool MirIndexer::analyze_single_file(uint64_t track_id,
                                     const std::string& filepath,
                                     MirTrackAnalysis& out_analysis,
                                     const MirTagHints& hints,
                                     const MirCalibrationContext* calibration,
                                     double* out_audio_duration_sec,
                                     MirCalibrationObservation* out_obs) {
    TrackDecoder decoder;
    if (!decoder.open(filepath, kSampleRate)) {
        out_analysis = MirTrackAnalysis{};
        out_analysis.track_id = track_id;
        out_analysis.status   = 2;
        return false;
    }

    const int stream_sr = (decoder.stream_info().sample_rate_hz > 0)
                              ? decoder.stream_info().sample_rate_hz
                              : kSampleRate;
    const double est_dur = std::max(1.0, decoder.duration_sec());
    const size_t est_44k_frames = static_cast<size_t>(est_dur * static_cast<double>(kSampleRate)) + 4096u;

    // Stream-decode chunks directly into 44.1 kHz Mid/Side planar vectors,
    // avoiding duplicate full-track raw_lr + resampled_lr stereo allocations.
    std::vector<float> mid_pcm;
    std::vector<float> side_pcm;
    mid_pcm.reserve(est_44k_frames);
    side_pcm.reserve(est_44k_frames);
    double global_rms_accum = 0.0;

    constexpr size_t kChunkFrames = 16384;
    if (stream_sr == kSampleRate) {
        std::vector<float> chunk(kChunkFrames * 2);
        while (true) {
            const size_t got = decoder.read_stereo_frames(chunk.data(), kChunkFrames);
            if (got == 0) break;
            for (size_t i = 0; i < got; ++i) {
                const float l = chunk[2 * i];
                const float r = chunk[2 * i + 1];
                mid_pcm.push_back(0.5f * (l + r));
                side_pcm.push_back(0.5f * (l - r));
                global_rms_accum += static_cast<double>(l * l + r * r) * 0.5;
            }
        }
    } else {
        // Streaming linear resampler from stream_sr (e.g. 48000 Hz Opus/Vorbis) -> 44100 Hz
        // Maintains 1 boundary frame across chunks to produce output identical to resample_stereo_to_44k1.
        std::vector<float> chunk((kChunkFrames + 1) * 2, 0.0f);
        const double ratio = static_cast<double>(stream_sr) / static_cast<double>(kSampleRate);
        uint64_t total_src_frames = 0;
        size_t   dst_idx          = 0;
        float    last_l           = 0.0f;
        float    last_r           = 0.0f;
        bool     has_prev         = false;

        while (true) {
            float* read_dst = has_prev ? &chunk[2] : &chunk[0];
            const size_t got = decoder.read_stereo_frames(read_dst, kChunkFrames);
            if (got == 0) break;

            const uint64_t base_frame = has_prev ? (total_src_frames - 1u) : 0u;
            const size_t   avail      = got + (has_prev ? 1u : 0u);
            total_src_frames += got;

            while (true) {
                const double   src_pos = static_cast<double>(dst_idx) * ratio;
                const uint64_t idx0    = static_cast<uint64_t>(src_pos);
                if (idx0 + 1u >= base_frame + avail) {
                    break;
                }
                const size_t local0 = static_cast<size_t>(idx0 - base_frame);
                const float  frac   = static_cast<float>(src_pos - static_cast<double>(idx0));
                const float  l      = chunk[2 * local0]     * (1.0f - frac) + chunk[2 * (local0 + 1)]     * frac;
                const float  r      = chunk[2 * local0 + 1] * (1.0f - frac) + chunk[2 * (local0 + 1) + 1] * frac;
                mid_pcm.push_back(0.5f * (l + r));
                side_pcm.push_back(0.5f * (l - r));
                global_rms_accum += static_cast<double>(l * l + r * r) * 0.5;
                ++dst_idx;
            }

            last_l   = chunk[2 * (avail - 1)];
            last_r   = chunk[2 * (avail - 1) + 1];
            chunk[0] = last_l;
            chunk[1] = last_r;
            has_prev = true;
        }

        if (total_src_frames > 0) {
            const size_t expected_dst = std::max<size_t>(
                1, static_cast<size_t>(std::llround((static_cast<double>(total_src_frames) * static_cast<double>(kSampleRate)) /
                                                    static_cast<double>(stream_sr))));
            while (dst_idx < expected_dst) {
                mid_pcm.push_back(0.5f * (last_l + last_r));
                side_pcm.push_back(0.5f * (last_l - last_r));
                global_rms_accum += static_cast<double>(last_l * last_l + last_r * last_r) * 0.5;
                ++dst_idx;
            }
        }
    }
    decoder.close();

    const size_t num_frames = mid_pcm.size();
    if (num_frames == 0) {
        out_analysis = MirTrackAnalysis{};
        out_analysis.track_id = track_id;
        out_analysis.status   = 2;
        return false;
    }

    if (out_audio_duration_sec) {
        *out_audio_duration_sec = static_cast<double>(num_frames) / static_cast<double>(kSampleRate);
    }

    MirCalibrationContext default_cal{};
    const MirCalibrationContext& eff_cal = calibration ? *calibration : default_cal;
    return analyze_mid_side_pcm_44k1(track_id, mid_pcm, side_pcm, global_rms_accum,
                                     out_analysis, hints, eff_cal, out_obs);
}

size_t MirIndexer::run_indexing_batch(DatabaseManager& db, const std::vector<DbTrackRecord>& pending) {
    // Ensure static DSP lookup tables are initialized before launching threads
    (void)MirDspTables::instance();

    total_count_.store(pending.size(), std::memory_order_relaxed);
    completed_count_.store(0, std::memory_order_relaxed);
    failed_count_.store(0, std::memory_order_relaxed);

    if (pending.empty()) {
        return 0;
    }

    const auto t_start = std::chrono::steady_clock::now();

    // Build initial BPM calibration priors across the entire tracked library (deterministic Zero-ML)
    MirCalibrationContext cal = build_calibration_from_tracks(db.load_all_tracks());

    // Partition pending tracks into:
    //   Pass A (Reference tracks carrying authoritative Key or ReplayGain tags) -> analyzed first
    //           so their deterministic Krumhansl mode & LUFS-vs-RMS residuals calibrate Pass B.
    //   Pass B (Untagged / BPM-only tracks) -> analyzed using calibrated priors from Pass A + DB.
    std::vector<const DbTrackRecord*> ref_tracks;
    std::vector<const DbTrackRecord*> other_tracks;
    ref_tracks.reserve(pending.size());
    other_tracks.reserve(pending.size());
    for (const auto& rec : pending) {
        if ((rec.tag_camelot_key >= 0 && rec.tag_camelot_key < 24) || rec.has_track_gain) {
            ref_tracks.push_back(&rec);
        } else {
            other_tracks.push_back(&rec);
        }
    }

    // Cap concurrent full-track STFT/SSM workers to 4 to bound peak transient RAM while preserving per-core throughput
    const unsigned int hw_threads = std::max(1u, std::min(4u, std::thread::hardware_concurrency()));
    const size_t num_workers = std::min<size_t>(hw_threads, pending.size());

    std::atomic<double> total_audio_sec{0.0};
    std::mutex batch_mutex;
    std::vector<MirTrackAnalysis> finished_batch;
    finished_batch.reserve(16);
    size_t total_persisted = 0;

    std::mutex obs_mutex;
    std::vector<float> key_resids;
    std::vector<float> lufs_offsets;

    auto run_pass = [&](const std::vector<const DbTrackRecord*>& pass_list,
                        const MirCalibrationContext& pass_cal,
                        bool collect_obs) {
        if (pass_list.empty() || cancel_requested_.load(std::memory_order_acquire)) return;
        std::atomic<size_t> next_idx{0};
        const size_t pass_workers = std::min<size_t>(num_workers, pass_list.size());

        auto worker_fn = [&]() {
            while (!cancel_requested_.load(std::memory_order_acquire)) {
                size_t i = next_idx.fetch_add(1, std::memory_order_relaxed);
                if (i >= pass_list.size()) break;

                const DbTrackRecord& rec = *pass_list[i];
                MirTagHints hints{};
                hints.bpm_hint            = rec.tag_bpm;
                hints.key_hint            = rec.tag_camelot_key;
                hints.has_replaygain_db   = rec.has_track_gain;
                hints.replaygain_track_db = rec.track_gain_db;
                hints.mood_tag            = rec.tag_mood;

                MirTrackAnalysis ana;
                MirCalibrationObservation obs;
                double dur_sec = 0.0;
                if (analyze_single_file(rec.track_id, rec.filepath, ana, hints, &pass_cal,
                                        &dur_sec, collect_obs ? &obs : nullptr)) {
                    double prev = total_audio_sec.load(std::memory_order_relaxed);
                    while (!total_audio_sec.compare_exchange_weak(prev, prev + dur_sec, std::memory_order_relaxed)) {}

                    if (collect_obs && (obs.has_key_obs || obs.has_lufs_obs)) {
                        std::lock_guard<std::mutex> olk(obs_mutex);
                        if (obs.has_key_obs)  key_resids.push_back(obs.key_major_minor_resid);
                        if (obs.has_lufs_obs) lufs_offsets.push_back(obs.lufs_minus_rms_db);
                    }

                    std::vector<MirTrackAnalysis> to_flush;
                    {
                        std::lock_guard<std::mutex> lock(batch_mutex);
                        finished_batch.push_back(std::move(ana));
                        total_persisted++;
                        if (finished_batch.size() >= 8) {
                            to_flush.swap(finished_batch);
                        }
                    }
                    if (!to_flush.empty()) {
                        db.save_mir_analysis_batch(to_flush);
                    }
                    completed_count_.fetch_add(1, std::memory_order_relaxed);
                } else {
                    db.mark_mir_analysis_failed(rec.track_id);
                    failed_count_.fetch_add(1, std::memory_order_relaxed);
                }
            }
        };

        std::vector<std::thread> pool;
        pool.reserve(pass_workers);
        for (size_t w = 0; w < pass_workers; ++w) {
            pool.emplace_back(worker_fn);
        }
        for (auto& t : pool) {
            if (t.joinable()) t.join();
        }
    };

    // Pass A: Tagged reference tracks
    run_pass(ref_tracks, cal, true);

    // Fold Pass A observations into deterministic calibration priors for Pass B
    if (!key_resids.empty()) {
        const float sum = std::accumulate(key_resids.begin(), key_resids.end(), 0.0f);
        const float mean_resid = sum / static_cast<float>(key_resids.size());
        const float weight = std::min(1.0f, static_cast<float>(key_resids.size()) / 6.0f);
        cal.major_minor_bias = std::clamp(mean_resid * weight, -0.12f, 0.12f);
        cal.key_ref_count    = key_resids.size();
    }
    if (!lufs_offsets.empty()) {
        std::sort(lufs_offsets.begin(), lufs_offsets.end());
        const float med_off = lufs_offsets[lufs_offsets.size() / 2];
        const float weight  = std::min(1.0f, static_cast<float>(lufs_offsets.size()) / 4.0f);
        cal.rms_to_lufs_offset_db = std::clamp(med_off * weight, -6.0f, 6.0f);
        cal.loudness_ref_count    = lufs_offsets.size();
    }

    // Pass B: Untagged tracks using calibrated priors
    run_pass(other_tracks, cal, false);

    if (!finished_batch.empty()) {
        db.save_mir_analysis_batch(finished_batch);
        std::vector<MirTrackAnalysis>().swap(finished_batch);
    }

    // Reclaim SQLite page cache and fragmented per-worker heap arenas back to the OS
    db.release_cache_memory();
    release_unused_process_memory();

    const auto t_end = std::chrono::steady_clock::now();
    const double wall_sec = std::max(
        1e-6, std::chrono::duration<double>(t_end - t_start).count());
    const double per_core_speed =
        (total_audio_sec.load(std::memory_order_relaxed) / wall_sec) /
        static_cast<double>(std::max<size_t>(1, num_workers));
    speed_factor_.store(per_core_speed, std::memory_order_relaxed);

    return total_persisted;
}

size_t MirIndexer::analyze_pending_sync(DatabaseManager& db, bool reanalyze_all) {
    if (reanalyze_all) {
        db.reset_all_mir_status();
    }
    auto pending = db.load_pending_mir_tracks(reanalyze_all);
    return run_indexing_batch(db, pending);
}

size_t MirIndexer::analyze_tracks_sync(DatabaseManager& db,
                                       const std::vector<uint64_t>& track_ids,
                                       bool force_reanalyze) {
    auto pending = db.load_mir_tracks_by_ids(track_ids, !force_reanalyze);
    return run_indexing_batch(db, pending);
}

void MirIndexer::start_async_indexing(DatabaseManager& db, bool reanalyze_all) {
    if (indexing_.load(std::memory_order_acquire)) {
        return;
    }
    if (worker_thread_.joinable()) {
        worker_thread_.join();
    }

    cancel_requested_.store(false, std::memory_order_release);
    completed_flag_.store(false, std::memory_order_release);
    indexing_.store(true, std::memory_order_release);

    worker_thread_ = std::thread([this, &db, reanalyze_all]() {
        analyze_pending_sync(db, reanalyze_all);
        indexing_.store(false, std::memory_order_release);
        completed_flag_.store(true, std::memory_order_release);
    });
}

void MirIndexer::start_async_indexing_subset(DatabaseManager& db,
                                             const std::vector<uint64_t>& track_ids,
                                             bool force_reanalyze) {
    if (indexing_.load(std::memory_order_acquire) || track_ids.empty()) {
        return;
    }
    if (worker_thread_.joinable()) {
        worker_thread_.join();
    }

    cancel_requested_.store(false, std::memory_order_release);
    completed_flag_.store(false, std::memory_order_release);
    indexing_.store(true, std::memory_order_release);

    worker_thread_ = std::thread([this, &db, track_ids, force_reanalyze]() {
        analyze_tracks_sync(db, track_ids, force_reanalyze);
        indexing_.store(false, std::memory_order_release);
        completed_flag_.store(true, std::memory_order_release);
    });
}

} // namespace xcm
