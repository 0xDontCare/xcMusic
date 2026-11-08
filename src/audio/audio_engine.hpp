#pragma once

#include "dsp/dsp_primitives.h"

namespace xcm {

class AudioEngine {
public:
    AudioEngine();
    ~AudioEngine();

    AudioEngine(const AudioEngine&) = delete;
    AudioEngine& operator=(const AudioEngine&) = delete;

    bool init_dsp_buffers(float sample_rate = 44100.0f);
    void shutdown();

    xcm_eq10_t& master_eq() noexcept { return master_eq_; }

private:
    bool                initialized_ = false;
    xcm_spsc_ring_t     master_ring_{};
    xcm_spsc_ring_t     visualizer_ring_{};
    xcm_eq10_t          master_eq_{};
    xcm_lr4_crossover_t deck_a_xo_{};
    xcm_lr4_crossover_t deck_b_xo_{};
};

} // namespace xcm
