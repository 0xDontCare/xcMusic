#define MINIAUDIO_IMPLEMENTATION
#include <miniaudio.h>

#define STB_IMAGE_IMPLEMENTATION
#include <stb_image.h>

#include "audio/audio_engine.hpp"

namespace xcm {

AudioEngine::AudioEngine() = default;

AudioEngine::~AudioEngine() {
    shutdown();
}

bool AudioEngine::init_dsp_buffers(float sample_rate) {
    if (initialized_) {
        return true;
    }
    if (!xcm_spsc_init(&master_ring_, 16384, 2)) {
        return false;
    }
    if (!xcm_spsc_init(&visualizer_ring_, 8192, 2)) {
        xcm_spsc_free(&master_ring_);
        return false;
    }
    xcm_eq10_init(&master_eq_, sample_rate);
    xcm_lr4_init(&deck_a_xo_, sample_rate);
    xcm_lr4_init(&deck_b_xo_, sample_rate);
    initialized_ = true;
    return true;
}

void AudioEngine::shutdown() {
    if (initialized_) {
        xcm_spsc_free(&master_ring_);
        xcm_spsc_free(&visualizer_ring_);
        initialized_ = false;
    }
}

} // namespace xcm
