#include "dsp/dsp_primitives.h"

#include <math.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static const float kEqCenterFreqs[XCM_EQ_BAND_COUNT] = {
    31.25f, 62.5f, 125.0f, 250.0f, 500.0f,
    1000.0f, 2000.0f, 4000.0f, 8000.0f, 16000.0f
};

static size_t next_power_of_two(size_t n) {
    size_t p = 1;
    while (p < n) {
        p <<= 1;
    }
    return p;
}

bool xcm_spsc_init(xcm_spsc_ring_t *rb, size_t capacity_frames, size_t channels) {
    if (!rb || capacity_frames == 0 || channels == 0) {
        return false;
    }
    size_t cap = next_power_of_two(capacity_frames);
    rb->buffer = (float *)calloc(cap * channels, sizeof(float));
    if (!rb->buffer) {
        return false;
    }
    rb->capacity_frames = cap;
    rb->channels = channels;
    __atomic_store_n(&rb->write_pos, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&rb->read_pos, 0, __ATOMIC_RELAXED);
    return true;
}

void xcm_spsc_free(xcm_spsc_ring_t *rb) {
    if (rb && rb->buffer) {
        free(rb->buffer);
        rb->buffer = NULL;
    }
}

void xcm_spsc_clear(xcm_spsc_ring_t *rb) {
    if (!rb) return;
    size_t w = __atomic_load_n(&rb->write_pos, __ATOMIC_RELAXED);
    __atomic_store_n(&rb->read_pos, w, __ATOMIC_RELEASE);
}

size_t xcm_spsc_available_read(const xcm_spsc_ring_t *rb) {
    size_t w = __atomic_load_n(&rb->write_pos, __ATOMIC_ACQUIRE);
    size_t r = __atomic_load_n(&rb->read_pos, __ATOMIC_RELAXED);
    return w - r;
}

size_t xcm_spsc_available_write(const xcm_spsc_ring_t *rb) {
    return rb->capacity_frames - xcm_spsc_available_read(rb);
}

size_t xcm_spsc_push(xcm_spsc_ring_t *rb, const float *frames, size_t frame_count) {
    size_t avail = xcm_spsc_available_write(rb);
    size_t to_write = (frame_count < avail) ? frame_count : avail;
    if (to_write == 0) {
        return 0;
    }

    size_t w = __atomic_load_n(&rb->write_pos, __ATOMIC_RELAXED);
    size_t mask = rb->capacity_frames - 1;
    size_t idx = w & mask;

    size_t first_chunk = rb->capacity_frames - idx;
    if (first_chunk > to_write) {
        first_chunk = to_write;
    }

    memcpy(&rb->buffer[idx * rb->channels],
           frames,
           first_chunk * rb->channels * sizeof(float));

    size_t second_chunk = to_write - first_chunk;
    if (second_chunk > 0) {
        memcpy(&rb->buffer[0],
               &frames[first_chunk * rb->channels],
               second_chunk * rb->channels * sizeof(float));
    }

    __atomic_store_n(&rb->write_pos, w + to_write, __ATOMIC_RELEASE);
    return to_write;
}

size_t xcm_spsc_pop(xcm_spsc_ring_t *rb, float *frames, size_t frame_count) {
    size_t avail = xcm_spsc_available_read(rb);
    size_t to_read = (frame_count < avail) ? frame_count : avail;
    if (to_read == 0) {
        return 0;
    }

    size_t r = __atomic_load_n(&rb->read_pos, __ATOMIC_RELAXED);
    size_t mask = rb->capacity_frames - 1;
    size_t idx = r & mask;

    size_t first_chunk = rb->capacity_frames - idx;
    if (first_chunk > to_read) {
        first_chunk = to_read;
    }

    memcpy(frames,
           &rb->buffer[idx * rb->channels],
           first_chunk * rb->channels * sizeof(float));

    size_t second_chunk = to_read - first_chunk;
    if (second_chunk > 0) {
        memcpy(&frames[first_chunk * rb->channels],
               &rb->buffer[0],
               second_chunk * rb->channels * sizeof(float));
    }

    __atomic_store_n(&rb->read_pos, r + to_read, __ATOMIC_RELEASE);
    return to_read;
}

void xcm_biquad_reset(xcm_biquad_t *bq) {
    if (!bq) return;
    bq->z1_l = bq->z2_l = 0.0f;
    bq->z1_r = bq->z2_r = 0.0f;
}

void xcm_biquad_set_peaking_eq(xcm_biquad_t *bq, float sample_rate, float freq_hz, float q, float gain_db) {
    float A = powf(10.0f, gain_db / 40.0f);
    float w0 = 2.0f * (float)M_PI * freq_hz / sample_rate;
    float alpha = sinf(w0) / (2.0f * q);
    float cos_w0 = cosf(w0);

    float b0 = 1.0f + alpha * A;
    float b1 = -2.0f * cos_w0;
    float b2 = 1.0f - alpha * A;
    float a0 = 1.0f + alpha / A;
    float a1 = -2.0f * cos_w0;
    float a2 = 1.0f - alpha / A;

    bq->b0 = b0 / a0;
    bq->b1 = b1 / a0;
    bq->b2 = b2 / a0;
    bq->a1 = a1 / a0;
    bq->a2 = a2 / a0;
}

void xcm_biquad_set_lowpass_bw2(xcm_biquad_t *bq, float sample_rate, float freq_hz) {
    const float q = 0.70710678f; // 1 / sqrt(2) for Butterworth 2nd order
    float w0 = 2.0f * (float)M_PI * freq_hz / sample_rate;
    float alpha = sinf(w0) / (2.0f * q);
    float cos_w0 = cosf(w0);

    float b0 = (1.0f - cos_w0) * 0.5f;
    float b1 = 1.0f - cos_w0;
    float b2 = (1.0f - cos_w0) * 0.5f;
    float a0 = 1.0f + alpha;
    float a1 = -2.0f * cos_w0;
    float a2 = 1.0f - alpha;

    bq->b0 = b0 / a0;
    bq->b1 = b1 / a0;
    bq->b2 = b2 / a0;
    bq->a1 = a1 / a0;
    bq->a2 = a2 / a0;
}

void xcm_biquad_set_highpass_bw2(xcm_biquad_t *bq, float sample_rate, float freq_hz) {
    const float q = 0.70710678f;
    float w0 = 2.0f * (float)M_PI * freq_hz / sample_rate;
    float alpha = sinf(w0) / (2.0f * q);
    float cos_w0 = cosf(w0);

    float b0 = (1.0f + cos_w0) * 0.5f;
    float b1 = -(1.0f + cos_w0);
    float b2 = (1.0f + cos_w0) * 0.5f;
    float a0 = 1.0f + alpha;
    float a1 = -2.0f * cos_w0;
    float a2 = 1.0f - alpha;

    bq->b0 = b0 / a0;
    bq->b1 = b1 / a0;
    bq->b2 = b2 / a0;
    bq->a1 = a1 / a0;
    bq->a2 = a2 / a0;
}

void xcm_biquad_process_stereo(xcm_biquad_t *bq, float *interleaved_lr, size_t frames) {
    for (size_t i = 0; i < frames; ++i) {
        float xl = interleaved_lr[2 * i];
        float xr = interleaved_lr[2 * i + 1];

        float yl = bq->b0 * xl + bq->z1_l;
        bq->z1_l = bq->b1 * xl - bq->a1 * yl + bq->z2_l;
        bq->z2_l = bq->b2 * xl - bq->a2 * yl;

        float yr = bq->b0 * xr + bq->z1_r;
        bq->z1_r = bq->b1 * xr - bq->a1 * yr + bq->z2_r;
        bq->z2_r = bq->b2 * xr - bq->a2 * yr;

        interleaved_lr[2 * i]     = yl;
        interleaved_lr[2 * i + 1] = yr;
    }
}

void xcm_eq10_init(xcm_eq10_t *eq, float sample_rate) {
    if (!eq) return;
    eq->enabled = true;
    eq->sample_rate = sample_rate;
    eq->preamp_db = 0.0f;
    for (size_t i = 0; i < XCM_EQ_BAND_COUNT; ++i) {
        eq->band_gains_db[i] = 0.0f;
        xcm_biquad_reset(&eq->bands[i]);
        xcm_biquad_set_peaking_eq(&eq->bands[i], sample_rate, kEqCenterFreqs[i], 1.4142f, 0.0f);
    }
}

void xcm_eq10_set_band_gain(xcm_eq10_t *eq, size_t band_idx, float gain_db) {
    if (!eq || band_idx >= XCM_EQ_BAND_COUNT) return;
    eq->band_gains_db[band_idx] = gain_db;
    xcm_biquad_set_peaking_eq(&eq->bands[band_idx], eq->sample_rate, kEqCenterFreqs[band_idx], 1.4142f, gain_db);
}

void xcm_eq10_process_stereo(xcm_eq10_t *eq, float *interleaved_lr, size_t frames) {
    if (!eq || !eq->enabled) return;
    float preamp_lin = powf(10.0f, eq->preamp_db / 20.0f);
    if (fabsf(preamp_lin - 1.0f) > 1e-4f) {
        for (size_t i = 0; i < frames * 2; ++i) {
            interleaved_lr[i] *= preamp_lin;
        }
    }
    for (size_t b = 0; b < XCM_EQ_BAND_COUNT; ++b) {
        if (fabsf(eq->band_gains_db[b]) > 1e-3f) {
            xcm_biquad_process_stereo(&eq->bands[b], interleaved_lr, frames);
        }
    }
}

void xcm_lr4_init(xcm_lr4_crossover_t *xo, float sample_rate) {
    if (!xo) return;
    xcm_biquad_reset(&xo->lp_low_1);
    xcm_biquad_reset(&xo->lp_low_2);
    xcm_biquad_reset(&xo->hp_low_1);
    xcm_biquad_reset(&xo->hp_low_2);
    xcm_biquad_reset(&xo->lp_high_1);
    xcm_biquad_reset(&xo->lp_high_2);
    xcm_biquad_reset(&xo->hp_high_1);
    xcm_biquad_reset(&xo->hp_high_2);

    xcm_biquad_set_lowpass_bw2(&xo->lp_low_1, sample_rate, 200.0f);
    xcm_biquad_set_lowpass_bw2(&xo->lp_low_2, sample_rate, 200.0f);
    xcm_biquad_set_highpass_bw2(&xo->hp_low_1, sample_rate, 200.0f);
    xcm_biquad_set_highpass_bw2(&xo->hp_low_2, sample_rate, 200.0f);

    xcm_biquad_set_lowpass_bw2(&xo->lp_high_1, sample_rate, 3500.0f);
    xcm_biquad_set_lowpass_bw2(&xo->lp_high_2, sample_rate, 3500.0f);
    xcm_biquad_set_highpass_bw2(&xo->hp_high_1, sample_rate, 3500.0f);
    xcm_biquad_set_highpass_bw2(&xo->hp_high_2, sample_rate, 3500.0f);
}

static inline void biquad_step_lr(xcm_biquad_t *bq, float xl, float xr, float *yl, float *yr) {
    float out_l = bq->b0 * xl + bq->z1_l;
    bq->z1_l = bq->b1 * xl - bq->a1 * out_l + bq->z2_l;
    bq->z2_l = bq->b2 * xl - bq->a2 * out_l;

    float out_r = bq->b0 * xr + bq->z1_r;
    bq->z1_r = bq->b1 * xr - bq->a1 * out_r + bq->z2_r;
    bq->z2_r = bq->b2 * xr - bq->a2 * out_r;

    *yl = out_l;
    *yr = out_r;
}

void xcm_lr4_process_stereo(xcm_lr4_crossover_t *xo,
                            float *interleaved_lr,
                            size_t frames,
                            float gain_low,
                            float gain_mid,
                            float gain_high) {
    if (!xo || !interleaved_lr) return;

    for (size_t i = 0; i < frames; ++i) {
        float in_l = interleaved_lr[2 * i];
        float in_r = interleaved_lr[2 * i + 1];

        // 1. Low band (< 200 Hz): 2 cascaded BW2 lowpass filters
        float low_l, low_r;
        biquad_step_lr(&xo->lp_low_1, in_l, in_r, &low_l, &low_r);
        biquad_step_lr(&xo->lp_low_2, low_l, low_r, &low_l, &low_r);

        // 2. Mid+High (> 200 Hz): 2 cascaded BW2 highpass filters
        float mh_l, mh_r;
        biquad_step_lr(&xo->hp_low_1, in_l, in_r, &mh_l, &mh_r);
        biquad_step_lr(&xo->hp_low_2, mh_l, mh_r, &mh_l, &mh_r);

        // 3. Split Mid+High at 3500 Hz into Mid and High
        float mid_l, mid_r;
        biquad_step_lr(&xo->lp_high_1, mh_l, mh_r, &mid_l, &mid_r);
        biquad_step_lr(&xo->lp_high_2, mid_l, mid_r, &mid_l, &mid_r);

        float high_l, high_r;
        biquad_step_lr(&xo->hp_high_1, mh_l, mh_r, &high_l, &high_r);
        biquad_step_lr(&xo->hp_high_2, high_l, high_r, &high_l, &high_r);

        interleaved_lr[2 * i]     = low_l * gain_low + mid_l * gain_mid + high_l * gain_high;
        interleaved_lr[2 * i + 1] = low_r * gain_low + mid_r * gain_mid + high_r * gain_high;
    }
}

void xcm_apply_volume_pan_stereo(float *interleaved_lr,
                                 size_t frames,
                                 float volume_pct,
                                 float pan_balance) {
    if (!interleaved_lr) return;

    float v_norm = volume_pct * 0.01f;
    if (v_norm < 0.0f) v_norm = 0.0f;
    if (v_norm > 1.0f) v_norm = 1.0f;

    // Smooth logarithmic-style cubic volume law (0% -> 0.0, 100% -> 1.0)
    float base_gain = (v_norm <= 0.001f) ? 0.0f : (v_norm * v_norm);

    // Constant-power pan law: pan in [-1.0, +1.0] -> angle in [0, pi/2]
    float pan_clamped = pan_balance;
    if (pan_clamped < -1.0f) pan_clamped = -1.0f;
    if (pan_clamped >  1.0f) pan_clamped =  1.0f;
    float angle = (pan_clamped + 1.0f) * 0.25f * (float)M_PI;
    // Normalize by sqrt(2) so center (pan = 0) yields unity gain 1.0 on both channels
    float gain_l = base_gain * cosf(angle) * 1.41421356f;
    float gain_r = base_gain * sinf(angle) * 1.41421356f;

    for (size_t i = 0; i < frames; ++i) {
        float l = interleaved_lr[2 * i]     * gain_l;
        float r = interleaved_lr[2 * i + 1] * gain_r;

        // Soft clipper above +/- 0.95 to prevent digital harshness
        if (l >  1.0f) l =  1.0f;
        if (l < -1.0f) l = -1.0f;
        if (r >  1.0f) r =  1.0f;
        if (r < -1.0f) r = -1.0f;

        interleaved_lr[2 * i]     = l;
        interleaved_lr[2 * i + 1] = r;
    }
}
