#pragma once

#include "dsp/dsp_primitives.h"
#include <cstddef>
#include <fftw3.h>

namespace xcm {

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
     * Pops available stereo frames from vis_ring, updates the 256-sample oscilloscope
     * waveform and 2048-sample sliding window, and runs the FFTW3f r2c DFT if new frames arrived.
     * Returns the number of stereo frames consumed.
     */
    size_t consume_and_compute(xcm_spsc_ring_t* vis_ring);

    const float* bands_64() const noexcept { return bands_64_; }
    const float* scope_samples() const noexcept { return scope_samples_; }

private:
    void compute_fft();

    bool           initialized_ = false;
    float          sample_rate_ = 44100.0f;
    float          hann_window_[kFftSize] = {0.0f};
    float          history_ring_[kFftSize] = {0.0f};
    size_t         history_write_pos_ = 0;

    float*         fft_in_  = nullptr;
    fftwf_complex* fft_out_ = nullptr;
    fftwf_plan     plan_    = nullptr;

    float          bands_64_[kNumBands]      = {0.0f};
    float          scope_samples_[kScopeSize] = {0.0f};
};

} // namespace xcm
