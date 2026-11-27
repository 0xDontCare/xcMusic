#pragma once

#include "audio/decoder.hpp"
#include "autodj/autodj_types.h"
#include "dsp/dsp_primitives.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace RubberBand {
class RubberBandStretcher;
}

namespace xcm {

/**
 * Snapshot of live Dual-Deck AutoDJ telemetry for the UI thread and verification tests.
 */
struct AutoDjTelemetry {
    bool                 autodj_enabled        = false;
    bool                 transition_scheduled  = false;
    bool                 transition_active     = false;
    bool                 post_glide_active     = false;
    TransitionTemplateId active_template       = TRANS_T1_PHRASE_BLEND_BASS_SWAP;
    float                transition_progress   = 0.0f;  // p in [0.0, 1.0]
    float                post_glide_progress   = 0.0f;  // [0.0, 1.0] over 4 bars after T3/stretch

    // Master Fractional Beat Clock telemetry
    double               deck_a_pos_sec        = 0.0;
    double               deck_b_pos_sec        = 0.0;
    double               fractional_beat       = 0.0;   // Master beat phase Phi(t)
    uint32_t             current_beat_index    = 0;
    uint32_t             current_bar_index     = 0;
    uint8_t              beat_in_bar           = 0;     // 0..3 (0 = downbeat)
    float                master_bpm            = 124.0f;
    float                deck_a_bpm            = 124.0f;
    float                deck_b_bpm            = 124.0f;

    // Phase-Vocoder (RubberBand), Pitch Bridge, Looper & Dub Echo telemetry
    float                time_stretch_ratio    = 1.0f;  // R_time(k) = dt_B(k) / dt_A(k)
    float                pitch_shift_cents     = 0.0f;  // +/- 100 cents (T3) or 0..+350 cents (T9)
    float                active_hpf_cutoff_hz  = 20.0f; // T2/T4/T5/T6/T9 active HPF cutoff
    float                dub_echo_feedback     = 0.0f;  // 0.0 .. 0.68 during T4
    bool                 looper_engaged        = false;
    uint32_t             loop_iteration        = 0;
    double               loop_start_sec        = 0.0;
    double               loop_end_sec          = 0.0;

    // Phase 16 (T5-T10) Live Classical DSP Activity Telemetry
    float                ms_carve_depth        = 0.0f;  // [0..1] T5 M/S Center-Channel Carving depth
    float                reverb_wash_wet       = 0.0f;  // [0..1] T6 Freeverb Wash-Out wet return
    float                reverb_stereo_width   = 1.0f;  // [1..2] T6 Stereo Widener factor
    float                varispeed_rate        = 1.0f;  // T7 Brake (1->0) / T8 Backspin (-1->-4)
    uint8_t              micro_loop_subdiv     = 0;     // T9 Micro-Loop subdivision (0=off, 1,2,4,8,16)
    float                transient_gate_level  = 0.0f;  // [0..1] T10 Sidechain Transient Gate opening

    // Per-Deck 3-Band Linkwitz-Riley (LR4) Crossover Envelope Gains
    float                gain_a_low            = 1.0f;
    float                gain_a_mid            = 1.0f;
    float                gain_a_high           = 1.0f;
    float                gain_b_low            = 0.0f;
    float                gain_b_mid            = 0.0f;
    float                gain_b_high           = 0.0f;

    uint64_t             outgoing_track_id     = 0;
    uint64_t             incoming_track_id     = 0;
    double               out_cue_sec           = 0.0;
    double               in_cue_sec            = 0.0;
    uint8_t              overlap_bars          = 8;
};

/**
 * Sample-accurate Fractional Beat Clock backed by a track's MIR beat grid.
 */
struct BeatGridClock {
    float                nominal_bpm = 124.0f;
    std::vector<double>  beat_timestamps;
    std::vector<uint8_t> is_downbeat;

    void configure(float bpm,
                   const std::vector<double>& beats,
                   const std::vector<uint8_t>& downbeats);

    /**
     * Evaluates fractional beat Phi(t), instantaneous beat duration dt(k),
     * beat index k, and bar phase (0..3) at playback timestamp t_sec.
     */
    void evaluate(double t_sec,
                  double& out_fractional_beat,
                  double& out_beat_period_sec,
                  uint32_t& out_beat_idx,
                  uint8_t& out_beat_in_bar) const;
};

/**
 * Click-Free 2/4-Bar Beat-Looper with 5 ms (220-sample @ 44.1 kHz) raised-cosine splice
 * and zero-crossing boundary snapping (per _temp/AutoDJ_Spec.md Section 6.1 T2 & 6.2).
 */
class BeatLooper {
public:
    BeatLooper() = default;

    /**
     * Captures a loop region [start_sec, end_sec] from an open TrackDecoder,
     * snapping start/end to stereo zero-crossings and baking a 5 ms raised-cosine
     * micro-crossfade splice between the tail following end_sec and pre-roll before start_sec.
     */
    bool capture_from_decoder(TrackDecoder& decoder,
                              float sample_rate,
                              double start_sec,
                              double end_sec);

    /**
     * Captures a loop region directly from an in-memory stereo float buffer (used for
     * unit/continuity verification and pre-decoded buffers).
     */
    bool capture_from_stereo_buffer(const float* stereo_pcm,
                                    size_t total_frames,
                                    float sample_rate,
                                    size_t start_frame,
                                    size_t loop_frames);

    void reset() noexcept;

    /**
     * Reads `frames` stereo samples from the active loop, wrapping click-free across
     * the baked 5 ms raised-cosine splice boundary and incrementing `iteration_count()`.
     */
    void read_loop_frames(float* out_stereo, size_t frames) noexcept;

    bool     is_captured() const noexcept { return !loop_pcm_.empty() && loop_frames_ > 0; }
    size_t   loop_frames() const noexcept { return loop_frames_; }
    size_t   splice_frames() const noexcept { return splice_frames_; }
    size_t   read_cursor() const noexcept { return read_cursor_; }
    void     set_read_cursor(size_t pos) noexcept {
        if (loop_frames_ > 0) read_cursor_ = pos % loop_frames_;
    }
    uint32_t iteration_count() const noexcept { return iteration_count_; }
    double   start_sec() const noexcept { return start_sec_; }
    double   end_sec() const noexcept { return end_sec_; }

private:
    std::vector<float> loop_pcm_; // Baked click-free loop buffer of length loop_frames_ * 2
    size_t             loop_frames_     = 0;
    size_t             splice_frames_   = 220;
    size_t             read_cursor_     = 0;
    uint32_t           iteration_count_ = 0;
    double             start_sec_       = 0.0;
    double             end_sec_         = 0.0;
};

/**
 * Windowed Micro-Loop Riser Engine (Phase 16: T9 Micro-Loop Buildup "Riser" Roll).
 * Captures a zero-crossing-aligned 1-beat slice with extra splice tail and renders
 * dynamically halved subdivisions (1 -> 1/2 -> 1/4 -> 1/8 -> 1/16 beat) with C1-continuous
 * 2-5 ms Hann crossfade boundaries and 4-point Hermite pitch-rise (+0..+4 semitones).
 */
class MicroLoopRiser {
public:
    MicroLoopRiser() = default;

    bool capture_from_stereo_buffer(const float* stereo_pcm,
                                    size_t total_frames,
                                    float sample_rate,
                                    size_t start_frame,
                                    size_t beat_frames);

    void reset() noexcept;

    void render_frames(float* out_stereo,
                       size_t frames,
                       uint8_t subdivision,
                       float pitch_semitones) noexcept;

    bool    is_captured() const noexcept { return !slice_pcm_.empty() && beat_frames_ > 0; }
    size_t  beat_frames() const noexcept { return beat_frames_; }
    size_t  splice_frames() const noexcept { return splice_frames_; }
    uint8_t current_subdivision() const noexcept { return current_subdiv_; }

private:
    std::vector<float> slice_pcm_; // beat_frames_ + splice_frames_ + 4 stereo frames
    size_t             total_slice_frames_ = 0;
    size_t             beat_frames_        = 0;
    size_t             splice_frames_      = 154; // ~3.5 ms @ 44.1 kHz
    double             read_phase_         = 0.0;
    uint8_t            current_subdiv_     = 1;
};

/**
 * Deterministic per-frame / per-block Classical DSP parameter envelope for T1-T10.
 */
struct TemplateDspParams {
    float   gain_a_low          = 1.0f;
    float   gain_a_mid          = 1.0f;
    float   gain_a_high         = 1.0f;
    float   gain_b_low          = 0.0f;
    float   gain_b_mid          = 0.0f;
    float   gain_b_high         = 0.0f;
    float   hpf_cutoff_hz       = 20.0f;
    float   echo_dry_gain       = 1.0f;
    float   echo_wet_gain       = 0.0f;
    float   echo_feedback       = 0.0f;
    // Phase 16 (T5-T10)
    float   ms_mid_hpf_hz       = 20.0f;
    float   ms_mid_gain_b       = 1.0f;
    float   ms_side_gain_b      = 1.0f;
    float   ms_carve_depth      = 0.0f;
    float   reverb_dry_gain     = 1.0f;
    float   reverb_send_gain    = 0.0f;
    float   reverb_wet_gain     = 0.0f;
    float   reverb_decay_sec    = 4.0f;
    float   reverb_stereo_width = 1.0f;
    float   varispeed_rate      = 1.0f;
    float   varispeed_lpf_hz    = 18000.0f;
    float   varispeed_gain      = 1.0f;
    uint8_t micro_loop_subdiv   = 0;
    float   micro_loop_pitch_st = 0.0f;
    float   micro_loop_gain     = 1.0f;
    float   chop_depth          = 0.0f;
    float   chop_duck_depth     = 0.0f;
    float   chop_b_floor        = 1.0f;
    bool    deck_b_hold_silent  = false;
};

/**
 * Phase 6 Real-Time Dual-Deck Mixing Engine (`src/autodj/mixer`).
 * Coordinates:
 *  - Per-deck 3-Band Linkwitz-Riley (LR4, 24 dB/oct at 200 Hz and 3500 Hz) crossovers
 *  - librubberband real-time time-stretcher & pitch-shifter synced to Master Beat Clock
 *  - Click-free Beat-Looper (5 ms raised-cosine splice) + sweeping Butterworth HPF
 *  - Beat-synced Dub Echo Freeze-Out (3/4 beat delay + sweeping resonant HPF)
 *  - Automated execution of Transition Templates T1, T2, T3, and T4
 */
class AutoDjMixer {
public:
    AutoDjMixer();
    ~AutoDjMixer();

    AutoDjMixer(const AutoDjMixer&) = delete;
    AutoDjMixer& operator=(const AutoDjMixer&) = delete;

    bool init(float sample_rate = 44100.0f);
    void shutdown();
    void reset();
    bool ensure_heavy_dsp_allocated();
    void hibernate_heavy_dsp();
    bool is_heavy_dsp_allocated() const noexcept { return heavy_dsp_allocated_; }

    void set_deck_a_grid(float nominal_bpm,
                         const std::vector<double>& beats,
                         const std::vector<uint8_t>& downbeats);

    void set_deck_b_grid(float nominal_bpm,
                         const std::vector<double>& beats,
                         const std::vector<uint8_t>& downbeats);

    /**
     * Schedules a TransitionCommand from the Graph Pathfinder (AutoDjPlanner).
     * When Deck A reaches `cmd.out_cue.timestamp_sec` (or `trigger_now()` is called),
     * the transition engages automatically.
     */
    void schedule_transition(const TransitionCommand& cmd,
                             TrackDecoder& deck_b_decoder,
                             bool engage_immediately = false);

    /**
     * Immediately engages the scheduled (or manual fallback) transition at Deck A's
     * current playback position.
     */
    void trigger_transition_now(TrackDecoder& deck_a_decoder,
                                TrackDecoder& deck_b_decoder,
                                TransitionTemplateId fallback_template = TRANS_T1_PHRASE_BLEND_BASS_SWAP);

    /**
     * Phase 11 AutoDJ Out-Cue Skip:
     *  - When no transition is active yet, seeks Deck A cleanly to the scheduled out_cue
     *    timestamp and immediately engages the phase-locked T1-T4 transition into Deck B.
     *  - When a transition is already active, sets `out_promote_immediately = true` so a
     *    second Next press promotes Deck B immediately.
     */
    bool skip_to_out_cue_and_engage(TrackDecoder& deck_a_decoder,
                                    TrackDecoder& deck_b_decoder,
                                    bool& out_promote_immediately);

    bool has_scheduled_transition() const noexcept { return has_scheduled_cmd_; }
    bool is_post_glide_busy() const noexcept { return post_glide_active_ || post_glide_draining_; }

    /**
     * Allows manual override of the transition template and progress slider from UI.
     */
    void set_manual_override(TransitionTemplateId tpl, float progress_0_to_1, bool active);

    /**
     * Evaluates the full deterministic Classical DSP parameter envelope for T1-T10.
     */
    static TemplateDspParams compute_template_dsp_params(TransitionTemplateId tpl,
                                                         float p,
                                                         uint32_t overlap_beats);

    /**
     * Returns true for beat-matched templates using RubberBand stretcher_b_ (T1, T2, T3, T5, T9, T10),
     * and false for native-tempo unstretched drop templates (T4, T6, T7, T8).
     */
    static bool template_uses_stretcher(TransitionTemplateId tpl) noexcept;

    /**
     * Evaluates deterministic LR4 crossover gains, HPF cutoff, and Dub Echo parameters
     * for a given template `tpl`, normalized progress `p` in [0, 1], and overlap beats.
     */
    static void compute_template_envelope(TransitionTemplateId tpl,
                                          float p,
                                          uint32_t overlap_beats,
                                          float& out_gain_a_low,
                                          float& out_gain_a_mid,
                                          float& out_gain_a_high,
                                          float& out_gain_b_low,
                                          float& out_gain_b_mid,
                                          float& out_gain_b_high,
                                          float& out_hpf_cutoff_hz,
                                          float& out_echo_dry_gain,
                                          float& out_echo_wet_gain,
                                          float& out_echo_feedback);

    /**
     * Renders `frames` stereo samples of Dual-Deck audio.
     * Sets `out_promote_deck_b = true` when an automated transition reaches p >= 1.0
     * so `AudioEngine` can promote Deck B to Deck A seamlessly without re-seeking.
     */
    size_t process_block(TrackDecoder& deck_a,
                         TrackDecoder& deck_b,
                         float* out_stereo,
                         size_t frames,
                         bool autodj_enabled,
                         bool& out_promote_deck_b);

    /**
     * Called by AudioEngine immediately after swapping `deck_b_` into `deck_a_` at the
     * end of a transition. Transfers Deck B's beat grid and engages the 4-bar post-transition
     * pitch/tempo glide back to natural 1.0x / 0 cents if needed.
     */
    void on_deck_b_promoted_to_a();

    const AutoDjTelemetry& telemetry() const noexcept { return telemetry_; }
    const BeatLooper&      looper() const noexcept { return looper_; }

private:
    void prime_stretcher(RubberBand::RubberBandStretcher* stretcher,
                         TrackDecoder& decoder,
                         BeatLooper* active_looper,
                         double time_ratio,
                         double pitch_scale,
                         double& out_last_time_ratio,
                         double& out_last_pitch_scale);

    void engage_transition_phase_locked(double pos_a_sec,
                                        double phi_a,
                                        TrackDecoder* deck_a,
                                        TrackDecoder& deck_b);

    void capture_deck_a_fx_buffer(TransitionTemplateId tpl, TrackDecoder* deck_a);
    void append_deck_a_history(const float* stereo_pcm, size_t frames) noexcept;

    size_t read_stretched_frames(RubberBand::RubberBandStretcher* stretcher,
                                 TrackDecoder& decoder,
                                 BeatLooper* active_looper,
                                 double time_ratio,
                                 double pitch_scale,
                                 double& io_last_time_ratio,
                                 double& io_last_pitch_scale,
                                 float* out_stereo,
                                 size_t desired_frames);

    bool                                                 initialized_          = false;
    bool                                                 heavy_dsp_allocated_  = false;
    float                                                sample_rate_          = 44100.0f;

    xcm_lr4_crossover_t                                  deck_a_xo_{};
    xcm_lr4_crossover_t                                  deck_b_xo_{};
    xcm_biquad_t                                         deck_b_roll_hpf_{};
    xcm_dub_echo_t                                       deck_a_dub_echo_{};
    // Phase 16 (T5-T10) Classical DSP processors
    xcm_ms_carve_t                                       deck_b_ms_carve_{};
    xcm_freeverb_t                                       deck_a_freeverb_{};
    xcm_varispeed_t                                      deck_a_varispeed_{};
    xcm_biquad_t                                         deck_a_riser_hpf_{};
    xcm_transient_gate_t                                 transient_gate_{};
    MicroLoopRiser                                       micro_looper_{};

    // Rolling 2.0s stereo history of Deck A for zero-hitch Backspin (T8) & fallback captures
    std::vector<float>                                   deck_a_history_;
    size_t                                               deck_a_history_cap_    = 0;
    size_t                                               deck_a_history_write_  = 0;
    size_t                                               deck_a_history_filled_ = 0;
    std::vector<float>                                   fx_capture_scratch_;
    bool                                                 pending_deck_a_capture_ = false;
    float                                                prev_transition_p_      = 0.0f;

    std::unique_ptr<RubberBand::RubberBandStretcher>     stretcher_b_;
    std::unique_ptr<RubberBand::RubberBandStretcher>     stretcher_a_glide_;

    BeatGridClock                                        clock_a_{};
    BeatGridClock                                        clock_b_{};
    BeatLooper                                           looper_{};

    TransitionCommand                                    scheduled_cmd_{};
    bool                                                 has_scheduled_cmd_      = false;
    bool                                                 transition_active_      = false;
    bool                                                 manual_override_        = false;
    bool                                                 loop_released_          = false;
    double                                               transition_start_sec_   = 0.0;
    double                                               transition_elapsed_sec_ = 0.0;
    double                                               transition_dur_sec_     = 15.0;
    uint32_t                                             overlap_beats_          = 32;
    double                                               heard_pos_b_sec_        = 0.0;
    float                                                smoothed_speed_ratio_   = 1.0f;
    double                                               last_rb_b_time_ratio_   = 1.0;
    double                                               last_rb_b_pitch_scale_  = 1.0;
    double                                               last_rb_a_time_ratio_   = 1.0;
    double                                               last_rb_a_pitch_scale_  = 1.0;

    // Post-transition 4-bar (16-beat) recovery glide & seamless buffer drain on Deck A
    bool                                                 post_glide_active_      = false;
    bool                                                 post_glide_draining_    = false;
    double                                               post_glide_elapsed_     = 0.0;
    double                                               post_glide_dur_sec_     = 8.0;
    float                                                post_glide_init_cents_  = 0.0f;
    float                                                post_glide_init_ratio_  = 1.0f;

    // Pre-allocated scratch buffers for RubberBand de-interleaving
    std::vector<float>                                   rb_in_interleaved_;
    std::vector<float>                                   rb_in_l_;
    std::vector<float>                                   rb_in_r_;
    std::vector<float>                                   rb_out_l_;
    std::vector<float>                                   rb_out_r_;

    AutoDjTelemetry                                      telemetry_{};
};

} // namespace xcm
