#pragma once

#include "dsp/dsp_primitives.h"
#include <cstddef>
#include <fftw3.h>

namespace xcm {

struct VisAudioTelemetry {
    float rms_left          = 0.0f; // Linear RMS [0..1+]
    float rms_right         = 0.0f;
    float peak_left         = 0.0f; // Block sample peak [0..1+]
    float peak_right        = 0.0f;
    float phase_correlation = 0.0f; // Stereo phase correlation [-1.0, +1.0]
    float bass_energy       = 0.0f; // Sub/bass normalized band average [0..1]
    float mid_energy        = 0.0f; // Mid normalized band average [0..1]
    float high_energy       = 0.0f; // High normalized band average [0..1]
    float beat_onset        = 0.0f; // Bass/percussive transient onset pulse [0..1]
};

class FftAnalyzer {
public:
    static constexpr size_t kFftSize   = 2048;
    static constexpr size_t kNumBins   = kFftSize / 2 + 1;
    static constexpr size_t kNumBands  = 64;
    static constexpr size_t kScopeSize = 256;

    FftAnalyzer() = default;
    ~FftAnalyzer();

    FftAnalyzer(const FftAnalyzer&) = delete;
    FftAnalyzer& operator=(const FftAnalyzer&) = delete;

    bool init(float sample_rate = 44100.0f);
    void shutdown();

    /**
     * Pops available stereo frames from vis_ring, updates stereo/mono oscilloscope
     * waveforms, stereo RMS/Peak/Phase correlation telemetry, and runs FFTW3f r2c DFT
     * plus sub-band beat onset energy analysis if new frames arrived.
     * Returns the number of stereo frames consumed.
     */
    size_t consume_and_compute(xcm_spsc_ring_t* vis_ring);

    const float* bands_64() const noexcept { return bands_64_; }
    const float* scope_samples() const noexcept { return scope_samples_; }
    const float* scope_left() const noexcept { return scope_left_; }
    const float* scope_right() const noexcept { return scope_right_; }
    const VisAudioTelemetry& telemetry() const noexcept { return telemetry_; }

private:
    void compute_fft();
    void compute_stereo_metrics();

    bool           initialized_ = false;
    float          sample_rate_ = 44100.0f;
    float          hann_window_[kFftSize]   = {0.0f};
    float          history_ring_[kFftSize]  = {0.0f};
    float          history_left_[kFftSize]  = {0.0f};
    float          history_right_[kFftSize] = {0.0f};
    size_t         history_write_pos_ = 0;

    float*         fft_in_  = nullptr;
    fftwf_complex* fft_out_ = nullptr;
    fftwf_plan     plan_    = nullptr;

    float          bands_64_[kNumBands]       = {0.0f};
    float          scope_samples_[kScopeSize] = {0.0f};
    float          scope_left_[kScopeSize]    = {0.0f};
    float          scope_right_[kScopeSize]   = {0.0f};

    float          bass_ema_         = 0.0f;
    float          prev_bass_energy_ = 0.0f;
    VisAudioTelemetry telemetry_{};
};

} // namespace xcm
