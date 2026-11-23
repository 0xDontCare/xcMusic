#include "dsp/fft_analyzer.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

namespace xcm {

FftAnalyzer::~FftAnalyzer() {
    shutdown();
}

bool FftAnalyzer::init(float sample_rate) {
    shutdown();
    sample_rate_ = sample_rate;

    for (size_t i = 0; i < kFftSize; ++i) {
        hann_window_[i] = 0.5f * (1.0f - std::cos(2.0f * static_cast<float>(M_PI) * static_cast<float>(i) /
                                                  static_cast<float>(kFftSize - 1)));
    }

    fft_in_  = fftwf_alloc_real(kFftSize);
    fft_out_ = fftwf_alloc_complex(kNumBins);
    if (!fft_in_ || !fft_out_) {
        shutdown();
        return false;
    }

    plan_ = fftwf_plan_dft_r2c_1d(static_cast<int>(kFftSize), fft_in_, fft_out_, FFTW_ESTIMATE);
    if (!plan_) {
        shutdown();
        return false;
    }

    std::memset(history_ring_,  0, sizeof(history_ring_));
    std::memset(history_left_,  0, sizeof(history_left_));
    std::memset(history_right_, 0, sizeof(history_right_));
    std::memset(bands_64_,      0, sizeof(bands_64_));
    std::memset(scope_samples_, 0, sizeof(scope_samples_));
    std::memset(scope_left_,    0, sizeof(scope_left_));
    std::memset(scope_right_,   0, sizeof(scope_right_));
    history_write_pos_ = 0;
    bass_ema_          = 0.0f;
    prev_bass_energy_  = 0.0f;
    telemetry_         = VisAudioTelemetry{};
    initialized_       = true;
    return true;
}

void FftAnalyzer::shutdown() {
    if (plan_) {
        fftwf_destroy_plan(plan_);
        plan_ = nullptr;
    }
    if (fft_out_) {
        fftwf_free(fft_out_);
        fft_out_ = nullptr;
    }
    if (fft_in_) {
        fftwf_free(fft_in_);
        fft_in_ = nullptr;
    }
    initialized_ = false;
}

size_t FftAnalyzer::consume_and_compute(xcm_spsc_ring_t* vis_ring) {
    if (!initialized_ || !vis_ring) {
        return 0;
    }

    constexpr size_t kChunkFrames = 512;
    float temp_lr[kChunkFrames * 2];
    size_t total_popped = 0;

    while (xcm_spsc_available_read(vis_ring) > 0 && total_popped < 4096) {
        size_t popped = xcm_spsc_pop(vis_ring, temp_lr, kChunkFrames);
        if (popped == 0) break;

        for (size_t i = 0; i < popped; ++i) {
            const float l = temp_lr[2 * i];
            const float r = temp_lr[2 * i + 1];
            history_left_[history_write_pos_]  = l;
            history_right_[history_write_pos_] = r;
            history_ring_[history_write_pos_]  = 0.5f * (l + r);
            history_write_pos_ = (history_write_pos_ + 1) & (kFftSize - 1);
        }
        total_popped += popped;
    }

    if (total_popped > 0) {
        // Copy most recent kScopeSize stereo & mono samples
        for (size_t i = 0; i < kScopeSize; ++i) {
            size_t idx = (history_write_pos_ + kFftSize - kScopeSize + i) & (kFftSize - 1);
            scope_left_[i]    = history_left_[idx];
            scope_right_[i]   = history_right_[idx];
            scope_samples_[i] = history_ring_[idx];
        }
        compute_stereo_metrics();
        compute_fft();
    }

    return total_popped;
}

void FftAnalyzer::compute_stereo_metrics() {
    constexpr size_t kWindow = 512;
    double sum_l2 = 0.0;
    double sum_r2 = 0.0;
    double sum_lr = 0.0;
    float  peak_l = 0.0f;
    float  peak_r = 0.0f;

    for (size_t i = 0; i < kWindow; ++i) {
        size_t idx = (history_write_pos_ + kFftSize - kWindow + i) & (kFftSize - 1);
        const float l = history_left_[idx];
        const float r = history_right_[idx];
        sum_l2 += static_cast<double>(l) * static_cast<double>(l);
        sum_r2 += static_cast<double>(r) * static_cast<double>(r);
        sum_lr += static_cast<double>(l) * static_cast<double>(r);
        peak_l = std::max(peak_l, std::fabs(l));
        peak_r = std::max(peak_r, std::fabs(r));
    }

    telemetry_.rms_left   = static_cast<float>(std::sqrt(sum_l2 / static_cast<double>(kWindow)));
    telemetry_.rms_right  = static_cast<float>(std::sqrt(sum_r2 / static_cast<double>(kWindow)));
    telemetry_.peak_left  = peak_l;
    telemetry_.peak_right = peak_r;

    const double denom = std::sqrt(sum_l2 * sum_r2);
    if (denom > 1e-8) {
        telemetry_.phase_correlation = static_cast<float>(std::clamp(sum_lr / denom, -1.0, 1.0));
    } else {
        telemetry_.phase_correlation = 0.0f;
    }
}

void FftAnalyzer::compute_fft() {
    for (size_t i = 0; i < kFftSize; ++i) {
        size_t idx = (history_write_pos_ + i) & (kFftSize - 1);
        fft_in_[i] = history_ring_[idx] * hann_window_[i];
    }

    fftwf_execute(plan_);

    const float bin_hz = sample_rate_ / static_cast<float>(kFftSize);
    const float f_min  = 28.0f;
    const float f_max  = std::min(18000.0f, sample_rate_ * 0.48f);
    const float log_ratio = std::log(f_max / f_min);

    float bass_sum = 0.0f;
    float mid_sum  = 0.0f;
    float high_sum = 0.0f;
    int   bass_cnt = 0;
    int   mid_cnt  = 0;
    int   high_cnt = 0;

    for (size_t b = 0; b < kNumBands; ++b) {
        float t0 = static_cast<float>(b) / static_cast<float>(kNumBands);
        float t1 = static_cast<float>(b + 1) / static_cast<float>(kNumBands);
        float freq0 = f_min * std::exp(log_ratio * t0);
        float freq1 = f_min * std::exp(log_ratio * t1);

        size_t bin0 = static_cast<size_t>(std::max(1.0f, std::floor(freq0 / bin_hz)));
        size_t bin1 = static_cast<size_t>(std::max(static_cast<float>(bin0 + 1), std::ceil(freq1 / bin_hz)));
        bin0 = std::min(bin0, kNumBins - 1);
        bin1 = std::min(bin1, kNumBins);

        float max_mag = 0.0f;
        for (size_t k = bin0; k < bin1; ++k) {
            float re = fft_out_[k][0];
            float im = fft_out_[k][1];
            float mag = std::sqrt(re * re + im * im) / static_cast<float>(kFftSize * 0.25);
            if (mag > max_mag) {
                max_mag = mag;
            }
        }

        // Apply +3 dB/octave visual tilt so high frequencies match perceived loudness
        float center_freq = 0.5f * (freq0 + freq1);
        float tilt_db = 3.0f * std::log2(std::max(1.0f, center_freq / 250.0f));
        float db = 20.0f * std::log10(max_mag + 1e-6f) + tilt_db;

        // Normalize [-58 dB .. 0 dB] -> [0.0 .. 1.0]
        float norm = (db + 58.0f) / 58.0f;
        float clamped = std::clamp(norm, 0.02f, 0.99f);
        bands_64_[b] = clamped;

        if (b < 14) {
            bass_sum += clamped;
            bass_cnt++;
        } else if (b < 42) {
            mid_sum += clamped;
            mid_cnt++;
        } else {
            high_sum += clamped;
            high_cnt++;
        }
    }

    const float bass_e = (bass_cnt > 0) ? (bass_sum / static_cast<float>(bass_cnt)) : 0.0f;
    const float mid_e  = (mid_cnt  > 0) ? (mid_sum  / static_cast<float>(mid_cnt))  : 0.0f;
    const float high_e = (high_cnt > 0) ? (high_sum / static_cast<float>(high_cnt)) : 0.0f;

    // Classical bass-flux beat/onset transient energy relative to running moving average
    bass_ema_ = 0.88f * bass_ema_ + 0.12f * bass_e;
    const float pos_flux  = std::max(0.0f, bass_e - prev_bass_energy_);
    const float over_avg  = std::max(0.0f, bass_e - bass_ema_ * 1.04f);
    const float onset_raw = std::clamp(over_avg * 4.2f + pos_flux * 3.0f, 0.0f, 1.0f);

    prev_bass_energy_       = bass_e;
    telemetry_.bass_energy  = bass_e;
    telemetry_.mid_energy   = mid_e;
    telemetry_.high_energy  = high_e;
    telemetry_.beat_onset   = onset_raw;
}

} // namespace xcm
