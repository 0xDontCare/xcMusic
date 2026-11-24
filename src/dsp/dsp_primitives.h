#ifndef XCMUSIC_DSP_PRIMITIVES_H
#define XCMUSIC_DSP_PRIMITIVES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define XCM_EQ_BAND_COUNT 10

/**
 * Lock-Free Single-Producer Single-Consumer (SPSC) Ring Buffer for interleaved float PCM.
 */
typedef struct {
    float   *buffer;
    size_t   capacity_frames; // Power of two
    size_t   channels;
    size_t   write_pos;       // Written exclusively by single producer (or init/clear when stopped)
    size_t   read_pos;        // Written exclusively by single consumer (or init/clear when stopped)
    uint32_t flush_requested; // Lock-free cross-thread flush request consumed safely by single consumer
} xcm_spsc_ring_t;

bool   xcm_spsc_init(xcm_spsc_ring_t *rb, size_t capacity_frames, size_t channels);
void   xcm_spsc_free(xcm_spsc_ring_t *rb);
/**
 * Resets ring buffer pointers directly. Safe ONLY when the consumer thread is stopped
 * or when called exclusively from the single consumer thread.
 */
void   xcm_spsc_clear(xcm_spsc_ring_t *rb);
/**
 * Thread-safe SPSC flush request callable from any non-consumer thread (UI / producer).
 * The single consumer atomically drains queued frames on its next xcm_spsc_pop() call,
 * preserving strict single-writer ownership of read_pos.
 */
void   xcm_spsc_request_flush(xcm_spsc_ring_t *rb);
bool   xcm_spsc_is_flush_pending(const xcm_spsc_ring_t *rb);
size_t xcm_spsc_available_read(const xcm_spsc_ring_t *rb);
size_t xcm_spsc_available_write(const xcm_spsc_ring_t *rb);
size_t xcm_spsc_push(xcm_spsc_ring_t *rb, const float *frames, size_t frame_count);
size_t xcm_spsc_pop(xcm_spsc_ring_t *rb, float *frames, size_t frame_count);

/**
 * Direct Form II Transposed Stereo Biquad Filter.
 */
typedef struct {
    float b0, b1, b2;
    float a1, a2;
    float z1_l, z2_l;
    float z1_r, z2_r;
} xcm_biquad_t;

void xcm_biquad_reset(xcm_biquad_t *bq);
void xcm_biquad_set_peaking_eq(xcm_biquad_t *bq, float sample_rate, float freq_hz, float q, float gain_db);
void xcm_biquad_set_lowpass_bw2(xcm_biquad_t *bq, float sample_rate, float freq_hz);
void xcm_biquad_set_highpass_bw2(xcm_biquad_t *bq, float sample_rate, float freq_hz);
void xcm_biquad_set_highpass_q(xcm_biquad_t *bq, float sample_rate, float freq_hz, float q);
void xcm_biquad_set_bandpass(xcm_biquad_t *bq, float sample_rate, float freq_hz, float q);
void xcm_biquad_process_stereo(xcm_biquad_t *bq, float *interleaved_lr, size_t frames);

/**
 * 10-Band Graphic Equalizer + Preamp (Top Deck Panel 2C).
 * Center frequencies: 31, 62, 125, 250, 500, 1000, 2000, 4000, 8000, 16000 Hz.
 */
typedef struct {
    bool         enabled;
    float        sample_rate;
    float        preamp_db;
    float        band_gains_db[XCM_EQ_BAND_COUNT];
    xcm_biquad_t bands[XCM_EQ_BAND_COUNT];
} xcm_eq10_t;

void xcm_eq10_init(xcm_eq10_t *eq, float sample_rate);
void xcm_eq10_set_band_gain(xcm_eq10_t *eq, size_t band_idx, float gain_db);
void xcm_eq10_process_stereo(xcm_eq10_t *eq, float *interleaved_lr, size_t frames);

/**
 * 3-Band Linkwitz-Riley 4th-Order (LR4, 24 dB/oct) Crossover (AutoDJ Spec Section 6.2).
 * Splits stereo input into Low (< 200 Hz), Mid (200 - 3500 Hz), High (> 3500 Hz)
 * and recombines with per-band gains.
 */
typedef struct {
    xcm_biquad_t lp_low_1, lp_low_2;
    xcm_biquad_t hp_low_1, hp_low_2;
    xcm_biquad_t lp_high_1, lp_high_2;
    xcm_biquad_t hp_high_1, hp_high_2;
} xcm_lr4_crossover_t;

void xcm_lr4_init(xcm_lr4_crossover_t *xo, float sample_rate);
void xcm_lr4_reset(xcm_lr4_crossover_t *xo);
void xcm_lr4_process_stereo(xcm_lr4_crossover_t *xo,
                            float *interleaved_lr,
                            size_t frames,
                            float gain_low,
                            float gain_mid,
                            float gain_high);

/**
 * Beat-Synced Stereo Dub Echo Freeze-Out Processor (AutoDJ Spec Section 6.1 T4).
 * Implements a 3/4-beat feedback delay line with a sweeping 2nd-order resonant
 * High-Pass Filter (60 Hz -> 1.5 kHz, Q = 1.4) and soft saturation inside the loop.
 */
typedef struct {
    float       *delay_buf;       // Interleaved stereo circular buffer
    size_t       capacity_frames; // Max delay capacity in stereo frames
    size_t       write_pos;
    float        sample_rate;
    float        current_hpf_hz;
    xcm_biquad_t fb_hpf;
} xcm_dub_echo_t;

bool xcm_dub_echo_init(xcm_dub_echo_t *echo, float sample_rate, size_t max_delay_frames);
void xcm_dub_echo_free(xcm_dub_echo_t *echo);
void xcm_dub_echo_reset(xcm_dub_echo_t *echo);
void xcm_dub_echo_process_stereo(xcm_dub_echo_t *echo,
                                 float *interleaved_lr,
                                 size_t frames,
                                 float delay_sec,
                                 float feedback,
                                 float hpf_cutoff_hz,
                                 float dry_gain,
                                 float wet_gain);

/**
 * Mid-Side (M/S) Center-Channel Carving Processor (Phase 16: T5).
 * Encodes stereo L/R <-> M/S, applies a 4th-order (24 dB/oct) sweeping HPF to the Mid
 * channel with independent Mid and Side gain envelopes, then decodes back to stereo L/R.
 */
typedef struct {
    float        sample_rate;
    float        current_mid_hpf_hz;
    xcm_biquad_t mid_hpf_1;
    xcm_biquad_t mid_hpf_2;
} xcm_ms_carve_t;

void xcm_ms_carve_init(xcm_ms_carve_t *ms, float sample_rate);
void xcm_ms_carve_reset(xcm_ms_carve_t *ms);
void xcm_ms_carve_process_stereo(xcm_ms_carve_t *ms,
                                 float *interleaved_lr,
                                 size_t frames,
                                 float mid_hpf_hz,
                                 float mid_gain,
                                 float side_gain);

/**
 * Deterministic Schroeder / Freeverb Stereo Reverb + Resonant HPF + Stereo Widener
 * (Phase 16: T6 Wash-Out / Reverb-Tail Drop).
 * 8 parallel LPF-damped comb filters + 4 series allpass filters per channel with
 * sample-rate-calibrated RT60 decay (3-5 s), sweeping HPF (20 Hz -> 2 kHz), and M/S widener.
 */
#define XCM_FREEVERB_NUM_COMBS    8
#define XCM_FREEVERB_NUM_ALLPASS  4

typedef struct {
    float       *pool;
    size_t       pool_size;
    float        sample_rate;
    float       *comb_buf_l[XCM_FREEVERB_NUM_COMBS];
    float       *comb_buf_r[XCM_FREEVERB_NUM_COMBS];
    size_t       comb_len_l[XCM_FREEVERB_NUM_COMBS];
    size_t       comb_len_r[XCM_FREEVERB_NUM_COMBS];
    size_t       comb_idx_l[XCM_FREEVERB_NUM_COMBS];
    size_t       comb_idx_r[XCM_FREEVERB_NUM_COMBS];
    float        comb_filt_l[XCM_FREEVERB_NUM_COMBS];
    float        comb_filt_r[XCM_FREEVERB_NUM_COMBS];
    float       *ap_buf_l[XCM_FREEVERB_NUM_ALLPASS];
    float       *ap_buf_r[XCM_FREEVERB_NUM_ALLPASS];
    size_t       ap_len_l[XCM_FREEVERB_NUM_ALLPASS];
    size_t       ap_len_r[XCM_FREEVERB_NUM_ALLPASS];
    size_t       ap_idx_l[XCM_FREEVERB_NUM_ALLPASS];
    size_t       ap_idx_r[XCM_FREEVERB_NUM_ALLPASS];
    float        current_hpf_hz;
    xcm_biquad_t wash_hpf;
} xcm_freeverb_t;

bool xcm_freeverb_init(xcm_freeverb_t *rv, float sample_rate);
void xcm_freeverb_free(xcm_freeverb_t *rv);
void xcm_freeverb_reset(xcm_freeverb_t *rv);
void xcm_freeverb_process_stereo(xcm_freeverb_t *rv,
                                 float *interleaved_lr,
                                 size_t frames,
                                 float hpf_cutoff_hz,
                                 float decay_sec,
                                 float damp,
                                 float stereo_width,
                                 float dry_gain,
                                 float send_gain,
                                 float wet_gain);

/**
 * 4-Point Cubic Hermite Variable-Rate Resampling Buffer Reader (Phase 16: T7 & T8).
 * Captures a 0.5-1.5 s stereo buffer and renders forward deceleration (Vinyl Brake: 1.0x -> 0.0x
 * + gentle LPF sweep) or reverse acceleration (Backspin: -1.0x -> -4.0x + fade-out).
 */
typedef struct {
    float       *buf;
    size_t       capacity_frames;
    size_t       captured_frames;
    double       read_pos;
    float        sample_rate;
    float        current_lpf_hz;
    xcm_biquad_t lpf;
} xcm_varispeed_t;

bool xcm_varispeed_init(xcm_varispeed_t *vs, float sample_rate, size_t max_frames);
void xcm_varispeed_free(xcm_varispeed_t *vs);
void xcm_varispeed_reset(xcm_varispeed_t *vs);
bool xcm_varispeed_load(xcm_varispeed_t *vs,
                        const float *stereo_pcm,
                        size_t frames,
                        double start_pos);
void xcm_varispeed_render_stereo(xcm_varispeed_t *vs,
                                 float *out_interleaved_lr,
                                 size_t frames,
                                 float rate_start,
                                 float rate_end,
                                 float lpf_cutoff_hz,
                                 float gain_start,
                                 float gain_end);

/**
 * Sidechain Transient Envelope Follower & VCA Gate (Phase 16: T10 Rhythmic Chop).
 * Isolates Deck A percussive transients (1-4 kHz BPF), tracks dual-timescale envelope,
 * momentarily ducks Deck A, and opens a VCA gate on Deck B on each percussive hit.
 */
typedef struct {
    float        sample_rate;
    xcm_biquad_t sc_bpf;
    float        env_fast;
    float        env_slow;
    float        gate_env;
    float        atk_fast;
    float        rel_fast;
    float        atk_slow;
    float        rel_slow;
    float        atk_gate;
    float        rel_gate;
} xcm_transient_gate_t;

void  xcm_transient_gate_init(xcm_transient_gate_t *tg, float sample_rate);
void  xcm_transient_gate_reset(xcm_transient_gate_t *tg);
float xcm_transient_gate_process_stereo(xcm_transient_gate_t *tg,
                                        float *deck_a_lr,
                                        float *deck_b_lr,
                                        size_t frames,
                                        float chop_depth,
                                        float duck_depth,
                                        float base_b_floor);

/**
 * Logarithmic volume (0..100%) + Constant-Power Pan/Balance (-1.0 L .. +1.0 R).
 */
void xcm_apply_volume_pan_stereo(float *interleaved_lr,
                                 size_t frames,
                                 float volume_pct,
                                 float pan_balance);

#ifdef __cplusplus
}
#endif

#endif // XCMUSIC_DSP_PRIMITIVES_H
