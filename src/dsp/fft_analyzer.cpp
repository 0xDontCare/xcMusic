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

    std::memset(history_ring_, 0, sizeof(history_ring_));
    std::memset(bands_64_, 0, sizeof(bands_64_));
    std::memset(scope_samples_, 0, sizeof(scope_samples_));
    history_write_pos_ = 0;
    initialized_ = true;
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
            float mono = 0.5f * (temp_lr[2 * i] + temp_lr[2 * i + 1]);
            history_ring_[history_write_pos_] = mono;
            history_write_pos_ = (history_write_pos_ + 1) & (kFftSize - 1);
        }
        total_popped += popped;
    }

    if (total_popped > 0) {
        // Copy most recent kScopeSize samples into scope_samples_
        for (size_t i = 0; i < kScopeSize; ++i) {
            size_t idx = (history_write_pos_ + kFftSize - kScopeSize + i) & (kFftSize - 1);
            scope_samples_[i] = history_ring_[idx];
        }
        compute_fft();
    }

    return total_popped;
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

    for (size_t b = 0; b < kNumBands; ++b) {
        float t0 = static_cast<float>(b) / static_cast<float>(kNumBands);
        float t1 = static_cast<float>(b + 1) / static_cast<float>(kNumBands);
        float freq0 = f_min * std::exp(log_ratio * t0);
        float freq1 = f_min * std::exp(log_ratio * t1);

        size_t bin0 = static_cast<size_t>( std::max(1.0f, std::floor(freq0 / bin_hz)));
        size_t bin1 = static_cast<size_t>( std::max(static_cast<float>(bin0 + 1), std::ceil(freq1 / bin_hz)));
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
        bands_64_[b] = std::clamp(norm, 0.02f, 0.99f);
    }
}

} // namespace xcm
