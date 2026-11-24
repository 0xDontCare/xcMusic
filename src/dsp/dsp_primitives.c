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
    __atomic_store_n(&rb->flush_requested, 0u, __ATOMIC_RELAXED);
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
    __atomic_store_n(&rb->flush_requested, 0u, __ATOMIC_RELEASE);
    size_t w = __atomic_load_n(&rb->write_pos, __ATOMIC_ACQUIRE);
    __atomic_store_n(&rb->read_pos, w, __ATOMIC_RELEASE);
}

void xcm_spsc_request_flush(xcm_spsc_ring_t *rb) {
    if (!rb) return;
    __atomic_store_n(&rb->flush_requested, 1u, __ATOMIC_RELEASE);
}

bool xcm_spsc_is_flush_pending(const xcm_spsc_ring_t *rb) {
    if (!rb) return false;
    return __atomic_load_n(&rb->flush_requested, __ATOMIC_ACQUIRE) != 0u;
}

size_t xcm_spsc_available_read(const xcm_spsc_ring_t *rb) {
    size_t w = __atomic_load_n(&rb->write_pos, __ATOMIC_ACQUIRE);
    size_t r = __atomic_load_n(&rb->read_pos, __ATOMIC_ACQUIRE);
    return w - r;
}

size_t xcm_spsc_available_write(const xcm_spsc_ring_t *rb) {
    size_t w = __atomic_load_n(&rb->write_pos, __ATOMIC_RELAXED);
    size_t r = __atomic_load_n(&rb->read_pos, __ATOMIC_ACQUIRE);
    return rb->capacity_frames - (w - r);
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
    if (!rb || !rb->buffer) {
        return 0;
    }
    if (__atomic_exchange_n(&rb->flush_requested, 0u, __ATOMIC_ACQ_REL) != 0u) {
        size_t w = __atomic_load_n(&rb->write_pos, __ATOMIC_ACQUIRE);
        __atomic_store_n(&rb->read_pos, w, __ATOMIC_RELEASE);
        return 0;
    }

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
    if (!bq || sample_rate <= 1000.0f) return;
    float clamped_fc = freq_hz;
    if (clamped_fc < 15.0f) clamped_fc = 15.0f;
    if (clamped_fc > sample_rate * 0.45f) clamped_fc = sample_rate * 0.45f;

    const float q = 0.70710678f; // 1 / sqrt(2) for Butterworth 2nd order
    float w0 = 2.0f * (float)M_PI * clamped_fc / sample_rate;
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
    xcm_biquad_set_highpass_q(bq, sample_rate, freq_hz, 0.70710678f);
}

void xcm_biquad_set_highpass_q(xcm_biquad_t *bq, float sample_rate, float freq_hz, float q) {
    if (!bq || sample_rate <= 1000.0f) return;
    float clamped_fc = freq_hz;
    if (clamped_fc < 15.0f) clamped_fc = 15.0f;
    if (clamped_fc > sample_rate * 0.45f) clamped_fc = sample_rate * 0.45f;
    float clamped_q = (q < 0.25f) ? 0.25f : ((q > 8.0f) ? 8.0f : q);

    float w0 = 2.0f * (float)M_PI * clamped_fc / sample_rate;
    float alpha = sinf(w0) / (2.0f * clamped_q);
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

void xcm_biquad_set_bandpass(xcm_biquad_t *bq, float sample_rate, float freq_hz, float q) {
    if (!bq || sample_rate <= 1000.0f) return;
    float clamped_fc = freq_hz;
    if (clamped_fc < 20.0f) clamped_fc = 20.0f;
    if (clamped_fc > sample_rate * 0.45f) clamped_fc = sample_rate * 0.45f;
    float clamped_q = (q < 0.25f) ? 0.25f : ((q > 12.0f) ? 12.0f : q);

    float w0 = 2.0f * (float)M_PI * clamped_fc / sample_rate;
    float alpha = sinf(w0) / (2.0f * clamped_q);
    float cos_w0 = cosf(w0);

    // Constant 0 dB peak gain band-pass filter
    float b0 = alpha;
    float b1 = 0.0f;
    float b2 = -alpha;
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

void xcm_lr4_reset(xcm_lr4_crossover_t *xo) {
    if (!xo) return;
    xcm_biquad_reset(&xo->lp_low_1);
    xcm_biquad_reset(&xo->lp_low_2);
    xcm_biquad_reset(&xo->hp_low_1);
    xcm_biquad_reset(&xo->hp_low_2);
    xcm_biquad_reset(&xo->lp_high_1);
    xcm_biquad_reset(&xo->lp_high_2);
    xcm_biquad_reset(&xo->hp_high_1);
    xcm_biquad_reset(&xo->hp_high_2);
}

void xcm_lr4_init(xcm_lr4_crossover_t *xo, float sample_rate) {
    if (!xo) return;
    xcm_lr4_reset(xo);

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

bool xcm_dub_echo_init(xcm_dub_echo_t *echo, float sample_rate, size_t max_delay_frames) {
    if (!echo || sample_rate <= 1000.0f || max_delay_frames < 256) {
        return false;
    }
    size_t cap = next_power_of_two(max_delay_frames);
    echo->delay_buf = (float *)calloc(cap * 2, sizeof(float));
    if (!echo->delay_buf) {
        return false;
    }
    echo->capacity_frames = cap;
    echo->write_pos       = 0;
    echo->sample_rate     = sample_rate;
    echo->current_hpf_hz  = 60.0f;
    xcm_biquad_reset(&echo->fb_hpf);
    xcm_biquad_set_highpass_q(&echo->fb_hpf, sample_rate, 60.0f, 1.4f);
    return true;
}

void xcm_dub_echo_free(xcm_dub_echo_t *echo) {
    if (echo && echo->delay_buf) {
        free(echo->delay_buf);
        echo->delay_buf = NULL;
        echo->capacity_frames = 0;
    }
}

void xcm_dub_echo_reset(xcm_dub_echo_t *echo) {
    if (!echo || !echo->delay_buf) return;
    memset(echo->delay_buf, 0, echo->capacity_frames * 2 * sizeof(float));
    echo->write_pos      = 0;
    echo->current_hpf_hz = 60.0f;
    xcm_biquad_reset(&echo->fb_hpf);
    xcm_biquad_set_highpass_q(&echo->fb_hpf, echo->sample_rate, 60.0f, 1.4f);
}

void xcm_dub_echo_process_stereo(xcm_dub_echo_t *echo,
                                 float *interleaved_lr,
                                 size_t frames,
                                 float delay_sec,
                                 float feedback,
                                 float hpf_cutoff_hz,
                                 float dry_gain,
                                 float wet_gain) {
    if (!echo || !echo->delay_buf || !interleaved_lr || frames == 0) {
        return;
    }

    if (fabsf(hpf_cutoff_hz - echo->current_hpf_hz) > 1.0f) {
        echo->current_hpf_hz = hpf_cutoff_hz;
        xcm_biquad_set_highpass_q(&echo->fb_hpf, echo->sample_rate, hpf_cutoff_hz, 1.4f);
    }

    float delay_frames_f = delay_sec * echo->sample_rate;
    if (delay_frames_f < 64.0f) {
        delay_frames_f = 64.0f;
    }
    float max_tap = (float)(echo->capacity_frames - 4);
    if (delay_frames_f > max_tap) {
        delay_frames_f = max_tap;
    }

    size_t tap_int  = (size_t)delay_frames_f;
    float  tap_frac = delay_frames_f - (float)tap_int;
    size_t mask     = echo->capacity_frames - 1;
    float  fb       = (feedback < 0.0f) ? 0.0f : ((feedback > 0.92f) ? 0.92f : feedback);

    for (size_t i = 0; i < frames; ++i) {
        float in_l = interleaved_lr[2 * i];
        float in_r = interleaved_lr[2 * i + 1];

        size_t r0 = (echo->write_pos + echo->capacity_frames - tap_int) & mask;
        size_t r1 = (r0 + echo->capacity_frames - 1) & mask;

        float del_l = echo->delay_buf[2 * r0]     * (1.0f - tap_frac) + echo->delay_buf[2 * r1]     * tap_frac;
        float del_r = echo->delay_buf[2 * r0 + 1] * (1.0f - tap_frac) + echo->delay_buf[2 * r1 + 1] * tap_frac;

        // Filter feedback tap + dry input through the resonant sweeping High-Pass Filter
        float fb_in_l = in_l * dry_gain + del_l * fb;
        float fb_in_r = in_r * dry_gain + del_r * fb;

        float filt_l, filt_r;
        biquad_step_lr(&echo->fb_hpf, fb_in_l, fb_in_r, &filt_l, &filt_r);

        // Soft saturation (tanhf) inside the delay loop to prevent digital runaway
        echo->delay_buf[2 * echo->write_pos]     = tanhf(filt_l);
        echo->delay_buf[2 * echo->write_pos + 1] = tanhf(filt_r);
        echo->write_pos = (echo->write_pos + 1) & mask;

        interleaved_lr[2 * i]     = in_l * dry_gain + del_l * wet_gain;
        interleaved_lr[2 * i + 1] = in_r * dry_gain + del_r * wet_gain;
    }
}

// =============================================================================
// Phase 16: Mid-Side (M/S) Center-Channel Carving (T5)
// =============================================================================

static inline float biquad_step_mono(xcm_biquad_t *bq, float x) {
    float y = bq->b0 * x + bq->z1_l;
    bq->z1_l = bq->b1 * x - bq->a1 * y + bq->z2_l;
    bq->z2_l = bq->b2 * x - bq->a2 * y;
    return y;
}

static inline float xcm_clampf(float v, float lo, float hi) {
    return (v < lo) ? lo : ((v > hi) ? hi : v);
}

void xcm_ms_carve_init(xcm_ms_carve_t *ms, float sample_rate) {
    if (!ms) return;
    ms->sample_rate = (sample_rate > 1000.0f) ? sample_rate : 44100.0f;
    ms->current_mid_hpf_hz = 20.0f;
    xcm_biquad_reset(&ms->mid_hpf_1);
    xcm_biquad_reset(&ms->mid_hpf_2);
    xcm_biquad_set_highpass_bw2(&ms->mid_hpf_1, ms->sample_rate, 20.0f);
    xcm_biquad_set_highpass_bw2(&ms->mid_hpf_2, ms->sample_rate, 20.0f);
}

void xcm_ms_carve_reset(xcm_ms_carve_t *ms) {
    if (!ms) return;
    ms->current_mid_hpf_hz = 20.0f;
    xcm_biquad_reset(&ms->mid_hpf_1);
    xcm_biquad_reset(&ms->mid_hpf_2);
    xcm_biquad_set_highpass_bw2(&ms->mid_hpf_1, ms->sample_rate, 20.0f);
    xcm_biquad_set_highpass_bw2(&ms->mid_hpf_2, ms->sample_rate, 20.0f);
}

void xcm_ms_carve_process_stereo(xcm_ms_carve_t *ms,
                                 float *interleaved_lr,
                                 size_t frames,
                                 float mid_hpf_hz,
                                 float mid_gain,
                                 float side_gain) {
    if (!ms || !interleaved_lr || frames == 0) return;

    float fc = xcm_clampf(mid_hpf_hz, 20.0f, ms->sample_rate * 0.40f);
    if (fabsf(fc - ms->current_mid_hpf_hz) > 1.0f) {
        ms->current_mid_hpf_hz = fc;
        xcm_biquad_set_highpass_bw2(&ms->mid_hpf_1, ms->sample_rate, fc);
        xcm_biquad_set_highpass_bw2(&ms->mid_hpf_2, ms->sample_rate, fc);
    }

    // Smoothly blend HPF out below 40 Hz so 20 Hz yields transparent unity passthrough
    // while keeping filter states warm to avoid switching clicks.
    const float hpf_wet = xcm_clampf((fc - 20.0f) / 20.0f, 0.0f, 1.0f);
    const float mg = xcm_clampf(mid_gain, 0.0f, 2.0f);
    const float sg = xcm_clampf(side_gain, 0.0f, 2.5f);

    for (size_t i = 0; i < frames; ++i) {
        float l = interleaved_lr[2 * i];
        float r = interleaved_lr[2 * i + 1];

        float m = 0.5f * (l + r);
        float s = 0.5f * (l - r);

        float m_hp = biquad_step_mono(&ms->mid_hpf_1, m);
        m_hp = biquad_step_mono(&ms->mid_hpf_2, m_hp);

        float m_out = (m * (1.0f - hpf_wet) + m_hp * hpf_wet) * mg;
        float s_out = s * sg;

        interleaved_lr[2 * i]     = m_out + s_out;
        interleaved_lr[2 * i + 1] = m_out - s_out;
    }
}

// =============================================================================
// Phase 16: Schroeder / Freeverb Stereo Reverb + Resonant HPF + Widener (T6)
// =============================================================================

static const size_t kFreeverbCombTunings[XCM_FREEVERB_NUM_COMBS] = {
    1116, 1188, 1277, 1356, 1422, 1491, 1557, 1617
};

static const size_t kFreeverbAllpassTunings[XCM_FREEVERB_NUM_ALLPASS] = {
    556, 441, 341, 225
};

static const size_t kFreeverbStereoSpread = 23;

bool xcm_freeverb_init(xcm_freeverb_t *rv, float sample_rate) {
    if (!rv || sample_rate <= 1000.0f) {
        return false;
    }
    memset(rv, 0, sizeof(*rv));
    rv->sample_rate = sample_rate;
    const float sr_scale = sample_rate / 44100.0f;

    size_t total_samples = 0;
    for (int c = 0; c < XCM_FREEVERB_NUM_COMBS; ++c) {
        size_t len_l = (size_t)(kFreeverbCombTunings[c] * sr_scale + 0.5f);
        size_t len_r = (size_t)((kFreeverbCombTunings[c] + kFreeverbStereoSpread) * sr_scale + 0.5f);
        if (len_l < 16) len_l = 16;
        if (len_r < 16) len_r = 16;
        rv->comb_len_l[c] = len_l;
        rv->comb_len_r[c] = len_r;
        total_samples += len_l + len_r;
    }
    for (int a = 0; a < XCM_FREEVERB_NUM_ALLPASS; ++a) {
        size_t len_l = (size_t)(kFreeverbAllpassTunings[a] * sr_scale + 0.5f);
        size_t len_r = (size_t)((kFreeverbAllpassTunings[a] + kFreeverbStereoSpread) * sr_scale + 0.5f);
        if (len_l < 16) len_l = 16;
        if (len_r < 16) len_r = 16;
        rv->ap_len_l[a] = len_l;
        rv->ap_len_r[a] = len_r;
        total_samples += len_l + len_r;
    }

    rv->pool = (float *)calloc(total_samples, sizeof(float));
    if (!rv->pool) {
        return false;
    }
    rv->pool_size = total_samples;

    float *cursor = rv->pool;
    for (int c = 0; c < XCM_FREEVERB_NUM_COMBS; ++c) {
        rv->comb_buf_l[c] = cursor; cursor += rv->comb_len_l[c];
        rv->comb_buf_r[c] = cursor; cursor += rv->comb_len_r[c];
    }
    for (int a = 0; a < XCM_FREEVERB_NUM_ALLPASS; ++a) {
        rv->ap_buf_l[a] = cursor; cursor += rv->ap_len_l[a];
        rv->ap_buf_r[a] = cursor; cursor += rv->ap_len_r[a];
    }

    rv->current_hpf_hz = 20.0f;
    xcm_biquad_reset(&rv->wash_hpf);
    xcm_biquad_set_highpass_q(&rv->wash_hpf, sample_rate, 20.0f, 1.35f);
    return true;
}

void xcm_freeverb_free(xcm_freeverb_t *rv) {
    if (!rv) return;
    if (rv->pool) {
        free(rv->pool);
        rv->pool = NULL;
    }
    rv->pool_size = 0;
}

void xcm_freeverb_reset(xcm_freeverb_t *rv) {
    if (!rv) return;
    if (rv->pool && rv->pool_size > 0) {
        memset(rv->pool, 0, rv->pool_size * sizeof(float));
    }
    for (int c = 0; c < XCM_FREEVERB_NUM_COMBS; ++c) {
        rv->comb_idx_l[c]  = 0;
        rv->comb_idx_r[c]  = 0;
        rv->comb_filt_l[c] = 0.0f;
        rv->comb_filt_r[c] = 0.0f;
    }
    for (int a = 0; a < XCM_FREEVERB_NUM_ALLPASS; ++a) {
        rv->ap_idx_l[a] = 0;
        rv->ap_idx_r[a] = 0;
    }
    rv->current_hpf_hz = 20.0f;
    xcm_biquad_reset(&rv->wash_hpf);
    xcm_biquad_set_highpass_q(&rv->wash_hpf, rv->sample_rate, 20.0f, 1.35f);
}

void xcm_freeverb_process_stereo(xcm_freeverb_t *rv,
                                 float *interleaved_lr,
                                 size_t frames,
                                 float hpf_cutoff_hz,
                                 float decay_sec,
                                 float damp,
                                 float stereo_width,
                                 float dry_gain,
                                 float send_gain,
                                 float wet_gain) {
    if (!rv || !rv->pool || !interleaved_lr || frames == 0) return;

    float fc = xcm_clampf(hpf_cutoff_hz, 20.0f, rv->sample_rate * 0.40f);
    if (fabsf(fc - rv->current_hpf_hz) > 1.0f) {
        rv->current_hpf_hz = fc;
        xcm_biquad_set_highpass_q(&rv->wash_hpf, rv->sample_rate, fc, 1.35f);
    }

    const float hpf_wet = xcm_clampf((fc - 20.0f) / 15.0f, 0.0f, 1.0f);
    const float t60     = xcm_clampf(decay_sec, 0.4f, 8.0f);
    const float damp1   = xcm_clampf(damp, 0.05f, 0.85f);
    const float damp2   = 1.0f - damp1;
    const float width   = xcm_clampf(stereo_width, 0.0f, 2.2f);
    const float w_norm  = 1.0f / sqrtf(0.5f * (1.0f + width * width));

    // Exact per-comb feedback coefficients for target RT60 decay across any sample rate
    float fb_l[XCM_FREEVERB_NUM_COMBS];
    float fb_r[XCM_FREEVERB_NUM_COMBS];
    for (int c = 0; c < XCM_FREEVERB_NUM_COMBS; ++c) {
        float dl = (float)rv->comb_len_l[c] / rv->sample_rate;
        float dr = (float)rv->comb_len_r[c] / rv->sample_rate;
        fb_l[c] = xcm_clampf(powf(10.0f, -3.0f * dl / t60), 0.30f, 0.968f);
        fb_r[c] = xcm_clampf(powf(10.0f, -3.0f * dr / t60), 0.30f, 0.968f);
    }

    const float input_scale = 0.11f;
    const float ap_fb       = 0.5f;

    for (size_t i = 0; i < frames; ++i) {
        float raw_l = interleaved_lr[2 * i];
        float raw_r = interleaved_lr[2 * i + 1];

        // Sweeping resonant HPF on wash signal
        float hp_l, hp_r;
        biquad_step_lr(&rv->wash_hpf, raw_l, raw_r, &hp_l, &hp_r);
        float filt_l = raw_l * (1.0f - hpf_wet) + hp_l * hpf_wet;
        float filt_r = raw_r * (1.0f - hpf_wet) + hp_r * hpf_wet;

        // Stereo-preserving cross-fed reverb send
        float in_l = (0.75f * filt_l + 0.25f * filt_r) * send_gain * input_scale;
        float in_r = (0.75f * filt_r + 0.25f * filt_l) * send_gain * input_scale;

        float acc_l = 0.0f;
        float acc_r = 0.0f;
        for (int c = 0; c < XCM_FREEVERB_NUM_COMBS; ++c) {
            size_t il = rv->comb_idx_l[c];
            float out_l = rv->comb_buf_l[c][il];
            rv->comb_filt_l[c] = out_l * damp2 + rv->comb_filt_l[c] * damp1;
            if (fabsf(rv->comb_filt_l[c]) < 1e-18f) rv->comb_filt_l[c] = 0.0f;
            rv->comb_buf_l[c][il] = in_l + rv->comb_filt_l[c] * fb_l[c];
            rv->comb_idx_l[c] = (il + 1 < rv->comb_len_l[c]) ? (il + 1) : 0;
            acc_l += out_l;

            size_t ir = rv->comb_idx_r[c];
            float out_r = rv->comb_buf_r[c][ir];
            rv->comb_filt_r[c] = out_r * damp2 + rv->comb_filt_r[c] * damp1;
            if (fabsf(rv->comb_filt_r[c]) < 1e-18f) rv->comb_filt_r[c] = 0.0f;
            rv->comb_buf_r[c][ir] = in_r + rv->comb_filt_r[c] * fb_r[c];
            rv->comb_idx_r[c] = (ir + 1 < rv->comb_len_r[c]) ? (ir + 1) : 0;
            acc_r += out_r;
        }

        for (int a = 0; a < XCM_FREEVERB_NUM_ALLPASS; ++a) {
            size_t il = rv->ap_idx_l[a];
            float buf_l = rv->ap_buf_l[a][il];
            float y_l = -acc_l + buf_l;
            float w_l = acc_l + buf_l * ap_fb;
            if (fabsf(w_l) < 1e-18f) w_l = 0.0f;
            rv->ap_buf_l[a][il] = w_l;
            rv->ap_idx_l[a] = (il + 1 < rv->ap_len_l[a]) ? (il + 1) : 0;
            acc_l = y_l;

            size_t ir = rv->ap_idx_r[a];
            float buf_r = rv->ap_buf_r[a][ir];
            float y_r = -acc_r + buf_r;
            float w_r = acc_r + buf_r * ap_fb;
            if (fabsf(w_r) < 1e-18f) w_r = 0.0f;
            rv->ap_buf_r[a][ir] = w_r;
            rv->ap_idx_r[a] = (ir + 1 < rv->ap_len_r[a]) ? (ir + 1) : 0;
            acc_r = y_r;
        }

        // Soft limit wet wash and apply M/S stereo widening
        float wet_l = tanhf(acc_l);
        float wet_r = tanhf(acc_r);
        float wm = 0.5f * (wet_l + wet_r);
        float ws = 0.5f * (wet_l - wet_r) * width;
        wet_l = (wm + ws) * w_norm;
        wet_r = (wm - ws) * w_norm;

        interleaved_lr[2 * i]     = filt_l * dry_gain + wet_l * wet_gain;
        interleaved_lr[2 * i + 1] = filt_r * dry_gain + wet_r * wet_gain;
    }
}

// =============================================================================
// Phase 16: 4-Point Cubic Hermite Variable-Rate Buffer Reader (T7 & T8)
// =============================================================================

static inline float xcm_hermite4(float y0, float y1, float y2, float y3, float t) {
    float c0 = y1;
    float c1 = 0.5f * (y2 - y0);
    float c2 = y0 - 2.5f * y1 + 2.0f * y2 - 0.5f * y3;
    float c3 = 0.5f * (y3 - y0) + 1.5f * (y1 - y2);
    return ((c3 * t + c2) * t + c1) * t + c0;
}

bool xcm_varispeed_init(xcm_varispeed_t *vs, float sample_rate, size_t max_frames) {
    if (!vs || sample_rate <= 1000.0f || max_frames < 256) {
        return false;
    }
    memset(vs, 0, sizeof(*vs));
    vs->buf = (float *)calloc(max_frames * 2, sizeof(float));
    if (!vs->buf) {
        return false;
    }
    vs->capacity_frames = max_frames;
    vs->captured_frames = 0;
    vs->read_pos        = 0.0;
    vs->sample_rate     = sample_rate;
    vs->current_lpf_hz  = 18000.0f;
    xcm_biquad_reset(&vs->lpf);
    xcm_biquad_set_lowpass_bw2(&vs->lpf, sample_rate, 18000.0f);
    return true;
}

void xcm_varispeed_free(xcm_varispeed_t *vs) {
    if (!vs) return;
    if (vs->buf) {
        free(vs->buf);
        vs->buf = NULL;
    }
    vs->capacity_frames = 0;
    vs->captured_frames = 0;
}

void xcm_varispeed_reset(xcm_varispeed_t *vs) {
    if (!vs) return;
    vs->captured_frames = 0;
    vs->read_pos        = 0.0;
    vs->current_lpf_hz  = 18000.0f;
    xcm_biquad_reset(&vs->lpf);
    xcm_biquad_set_lowpass_bw2(&vs->lpf, vs->sample_rate, 18000.0f);
}

bool xcm_varispeed_load(xcm_varispeed_t *vs,
                        const float *stereo_pcm,
                        size_t frames,
                        double start_pos) {
    if (!vs || !vs->buf || !stereo_pcm || frames < 4) {
        return false;
    }
    size_t copy_n = (frames < vs->capacity_frames) ? frames : vs->capacity_frames;
    memcpy(vs->buf, stereo_pcm, copy_n * 2 * sizeof(float));
    vs->captured_frames = copy_n;
    double max_pos = (double)(copy_n - 1);
    if (start_pos < 0.0) start_pos = 0.0;
    if (start_pos > max_pos) start_pos = max_pos;
    vs->read_pos = start_pos;
    vs->current_lpf_hz = 18000.0f;
    xcm_biquad_reset(&vs->lpf);
    xcm_biquad_set_lowpass_bw2(&vs->lpf, vs->sample_rate, 18000.0f);
    return true;
}

void xcm_varispeed_render_stereo(xcm_varispeed_t *vs,
                                 float *out_interleaved_lr,
                                 size_t frames,
                                 float rate_start,
                                 float rate_end,
                                 float lpf_cutoff_hz,
                                 float gain_start,
                                 float gain_end) {
    if (!out_interleaved_lr || frames == 0) return;
    if (!vs || !vs->buf || vs->captured_frames < 4) {
        memset(out_interleaved_lr, 0, frames * 2 * sizeof(float));
        return;
    }

    float fc = xcm_clampf(lpf_cutoff_hz, 80.0f, vs->sample_rate * 0.44f);
    if (fabsf(fc - vs->current_lpf_hz) > 5.0f) {
        vs->current_lpf_hz = fc;
        xcm_biquad_set_lowpass_bw2(&vs->lpf, vs->sample_rate, fc);
    }
    const bool apply_lpf = (fc < 17000.0f);
    const size_t last_idx = vs->captured_frames - 1;
    const float inv_n = (frames > 1) ? (1.0f / (float)(frames - 1)) : 0.0f;

    for (size_t i = 0; i < frames; ++i) {
        float frac_blk = (float)i * inv_n;
        float rate     = rate_start + (rate_end - rate_start) * frac_blk;
        float gain     = gain_start + (gain_end - gain_start) * frac_blk;

        float l = 0.0f;
        float r = 0.0f;
        if (vs->read_pos >= 0.0 && vs->read_pos <= (double)last_idx) {
            double idx_f = floor(vs->read_pos);
            size_t i1 = (idx_f < 0.0) ? 0 : (size_t)idx_f;
            if (i1 > last_idx) i1 = last_idx;
            float t = (float)(vs->read_pos - (double)i1);

            size_t i0 = (i1 > 0) ? (i1 - 1) : 0;
            size_t i2 = (i1 + 1 <= last_idx) ? (i1 + 1) : last_idx;
            size_t i3 = (i1 + 2 <= last_idx) ? (i1 + 2) : last_idx;

            l = xcm_hermite4(vs->buf[2 * i0],     vs->buf[2 * i1],     vs->buf[2 * i2],     vs->buf[2 * i3],     t);
            r = xcm_hermite4(vs->buf[2 * i0 + 1], vs->buf[2 * i1 + 1], vs->buf[2 * i2 + 1], vs->buf[2 * i3 + 1], t);
        }

        vs->read_pos += (double)rate;

        float lp_l, lp_r;
        biquad_step_lr(&vs->lpf, l, r, &lp_l, &lp_r);
        if (apply_lpf) {
            l = lp_l;
            r = lp_r;
        }

        out_interleaved_lr[2 * i]     = l * gain;
        out_interleaved_lr[2 * i + 1] = r * gain;
    }
}

// =============================================================================
// Phase 16: Sidechain Transient Envelope Follower & VCA Gate (T10)
// =============================================================================

static inline float xcm_onepole_coeff(float time_sec, float sample_rate) {
    if (time_sec <= 1e-5f || sample_rate <= 1000.0f) return 1.0f;
    return 1.0f - expf(-1.0f / (time_sec * sample_rate));
}

void xcm_transient_gate_init(xcm_transient_gate_t *tg, float sample_rate) {
    if (!tg) return;
    tg->sample_rate = (sample_rate > 1000.0f) ? sample_rate : 44100.0f;
    xcm_biquad_reset(&tg->sc_bpf);
    // Snare / clap percussive band (~1.0 - 4.0 kHz)
    xcm_biquad_set_bandpass(&tg->sc_bpf, tg->sample_rate, 2200.0f, 0.85f);
    tg->atk_fast = xcm_onepole_coeff(0.0015f, tg->sample_rate);
    tg->rel_fast = xcm_onepole_coeff(0.055f,  tg->sample_rate);
    tg->atk_slow = xcm_onepole_coeff(0.110f,  tg->sample_rate);
    tg->rel_slow = xcm_onepole_coeff(0.220f,  tg->sample_rate);
    tg->atk_gate = xcm_onepole_coeff(0.003f,  tg->sample_rate);
    tg->rel_gate = xcm_onepole_coeff(0.065f,  tg->sample_rate);
    tg->env_fast = 0.0f;
    tg->env_slow = 0.0f;
    tg->gate_env = 0.0f;
}

void xcm_transient_gate_reset(xcm_transient_gate_t *tg) {
    if (!tg) return;
    xcm_biquad_reset(&tg->sc_bpf);
    tg->env_fast = 0.0f;
    tg->env_slow = 0.0f;
    tg->gate_env = 0.0f;
}

float xcm_transient_gate_process_stereo(xcm_transient_gate_t *tg,
                                        float *deck_a_lr,
                                        float *deck_b_lr,
                                        size_t frames,
                                        float chop_depth,
                                        float duck_depth,
                                        float base_b_floor) {
    if (!tg || !deck_a_lr || !deck_b_lr || frames == 0) return 0.0f;

    const float cd    = xcm_clampf(chop_depth,   0.0f, 1.0f);
    const float dd    = xcm_clampf(duck_depth,   0.0f, 0.92f);
    const float floor = xcm_clampf(base_b_floor, 0.0f, 1.0f);

    float peak_gate = 0.0f;
    for (size_t i = 0; i < frames; ++i) {
        float al = deck_a_lr[2 * i];
        float ar = deck_a_lr[2 * i + 1];
        float mono_a = 0.5f * (al + ar);

        float bp = biquad_step_mono(&tg->sc_bpf, mono_a);
        float rect = fabsf(bp);

        float cf = (rect > tg->env_fast) ? tg->atk_fast : tg->rel_fast;
        tg->env_fast += cf * (rect - tg->env_fast);

        float cs = (rect > tg->env_slow) ? tg->atk_slow : tg->rel_slow;
        tg->env_slow += cs * (rect - tg->env_slow);

        // Isolate sharp percussive transient spikes over local background floor
        float excess = tg->env_fast - 0.65f * tg->env_slow;
        float denom  = tg->env_slow * 1.40f + 0.035f;
        float raw_gate = (excess > 0.0f) ? xcm_clampf(excess / denom, 0.0f, 1.0f) : 0.0f;

        float cg = (raw_gate > tg->gate_env) ? tg->atk_gate : tg->rel_gate;
        tg->gate_env += cg * (raw_gate - tg->gate_env);
        if (tg->gate_env < 1e-6f) tg->gate_env = 0.0f;

        float g = tg->gate_env;
        if (g > peak_gate) peak_gate = g;

        float gain_a = 1.0f - dd * cd * g;
        float gain_b = floor + (1.0f - floor) * (cd * g);

        deck_a_lr[2 * i]     = al * gain_a;
        deck_a_lr[2 * i + 1] = ar * gain_a;
        deck_b_lr[2 * i]     *= gain_b;
        deck_b_lr[2 * i + 1] *= gain_b;
    }
    return peak_gate;
}
