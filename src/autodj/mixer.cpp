#include "autodj/mixer.hpp"

#include <rubberband/RubberBandStretcher.h>

#include <algorithm>
#include <cmath>
#include <cstring>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

namespace xcm {

// =============================================================================
// BeatGridClock Implementation
// =============================================================================

void BeatGridClock::configure(float bpm,
                              const std::vector<double>& beats,
                              const std::vector<uint8_t>& downbeats) {
    nominal_bpm     = std::clamp(bpm, 60.0f, 200.0f);
    beat_timestamps = beats;
    is_downbeat     = downbeats;
}

void BeatGridClock::evaluate(double t_sec,
                             double& out_fractional_beat,
                             double& out_beat_period_sec,
                             uint32_t& out_beat_idx,
                             uint8_t& out_beat_in_bar) const {
    const double safe_t = std::max(0.0, t_sec);
    const double nominal_period = 60.0 / std::clamp(static_cast<double>(nominal_bpm), 60.0, 200.0);

    if (beat_timestamps.size() < 2) {
        out_beat_period_sec = nominal_period;
        out_fractional_beat = safe_t / nominal_period;
        out_beat_idx        = static_cast<uint32_t>( std::floor(out_fractional_beat));
        out_beat_in_bar     = static_cast<uint8_t>(out_beat_idx % 4U);
        return;
    }

    if (safe_t <= beat_timestamps.front()) {
        double dt = std::clamp(beat_timestamps[1] - beat_timestamps[0], 0.20, 1.25);
        out_beat_period_sec = dt;
        double frac = std::clamp(1.0 - (beat_timestamps.front() - safe_t) / dt, 0.0, 1.0);
        out_fractional_beat = frac;
        out_beat_idx        = 0;
        out_beat_in_bar     = (!is_downbeat.empty() && is_downbeat[0]) ? 0 : 0;
        return;
    }

    if (safe_t >= beat_timestamps.back()) {
        size_t n = beat_timestamps.size();
        double dt = std::clamp(beat_timestamps[n - 1] - beat_timestamps[n - 2], 0.20, 1.25);
        out_beat_period_sec = dt;
        double extra_beats  = (safe_t - beat_timestamps.back()) / dt;
        out_fractional_beat = static_cast<double>(n - 1) + extra_beats;
        out_beat_idx        = static_cast<uint32_t>(std::floor(out_fractional_beat));
        out_beat_in_bar     = static_cast<uint8_t>(out_beat_idx % 4U);
        return;
    }

    auto it = std::upper_bound(beat_timestamps.begin(), beat_timestamps.end(), safe_t);
    size_t k = static_cast<size_t>(std::distance(beat_timestamps.begin(), it));
    if (k > 0) {
        k -= 1;
    }
    if (k + 1 >= beat_timestamps.size()) {
        k = beat_timestamps.size() - 2;
    }

    double t0 = beat_timestamps[k];
    double t1 = beat_timestamps[k + 1];
    double dt = std::clamp(t1 - t0, 0.20, 1.25);
    double frac = std::clamp((safe_t - t0) / dt, 0.0, 1.0);

    out_beat_period_sec = dt;
    out_fractional_beat = static_cast<double>(k) + frac;
    out_beat_idx        = static_cast<uint32_t>(k);

    // Compute beat_in_bar (0..3) anchored to is_downbeat mask
    if (is_downbeat.size() == beat_timestamps.size()) {
        size_t downbeat_k = k;
        for (size_t s = 0; s < 4 && downbeat_k > 0; ++s) {
            if (is_downbeat[downbeat_k]) {
                break;
            }
            downbeat_k--;
        }
        out_beat_in_bar = static_cast<uint8_t>((k - downbeat_k) % 4U);
    } else {
        out_beat_in_bar = static_cast<uint8_t>(k % 4U);
    }
}

// =============================================================================
// BeatLooper Implementation (5 ms Raised-Cosine Micro-Crossfade Splice)
// =============================================================================

namespace {

size_t find_nearest_stereo_zero_crossing(const float* stereo_pcm,
                                         size_t total_frames,
                                         size_t target_frame,
                                         size_t search_radius) {
    if (!stereo_pcm || total_frames == 0) {
        return 0;
    }
    target_frame = std::min(target_frame, total_frames - 1);
    size_t lo = (target_frame > search_radius) ? (target_frame - search_radius) : 0;
    size_t hi = std::min(total_frames - 1, target_frame + search_radius);

    size_t best_frame = target_frame;
    float  best_energy = 1e9f;

    for (size_t f = lo; f <= hi; ++f) {
        float l = stereo_pcm[2 * f];
        float r = stereo_pcm[2 * f + 1];
        float e = std::fabs(l) + std::fabs(r);
        // Prefer frames where the mid signal crosses zero
        if (f > lo) {
            float prev_m = stereo_pcm[2 * (f - 1)] + stereo_pcm[2 * (f - 1) + 1];
            float curr_m = l + r;
            if ((prev_m <= 0.0f && curr_m >= 0.0f) || (prev_m >= 0.0f && curr_m <= 0.0f)) {
                e *= 0.25f;
            }
        }
        if (e < best_energy) {
            best_energy = e;
            best_frame  = f;
        }
    }
    return best_frame;
}

} // namespace

void BeatLooper::reset() noexcept {
    loop_pcm_.clear();
    loop_frames_     = 0;
    read_cursor_     = 0;
    iteration_count_ = 0;
    start_sec_       = 0.0;
    end_sec_         = 0.0;
}

bool BeatLooper::capture_from_stereo_buffer(const float* stereo_pcm,
                                            size_t total_frames,
                                            float sample_rate,
                                            size_t start_frame,
                                            size_t loop_frames) {
    if (!stereo_pcm || sample_rate <= 1000.0f || loop_frames < 512 ||
        start_frame + loop_frames >= total_frames) {
        return false;
    }

    // 5 ms raised-cosine splice window (220 samples @ 44.1 kHz per AutoDJ Spec Section 6.2)
    splice_frames_ = static_cast<size_t>(std::max<long>(32, static_cast<long>(0.005 * sample_rate)));
    if (splice_frames_ * 4 > loop_frames) {
        splice_frames_ = loop_frames / 4;
    }

    const size_t snapped_start = find_nearest_stereo_zero_crossing(stereo_pcm, total_frames, start_frame, 64);
    // Preserve exact beat-multiple loop_frames so repeated loops in T2 never drift off the beat grid!
    size_t snapped_end = snapped_start + loop_frames;
    if (snapped_end + splice_frames_ >= total_frames) {
        if (total_frames <= snapped_start + splice_frames_ + 512) {
            return false;
        }
        snapped_end = total_frames - splice_frames_ - 1;
    }

    if (snapped_end <= snapped_start + splice_frames_ * 2) {
        return false;
    }

    loop_frames_ = snapped_end - snapped_start;
    loop_pcm_.resize(loop_frames_ * 2);

    // Copy main loop body [snapped_start, snapped_end)
    std::memcpy(loop_pcm_.data(),
                &stereo_pcm[snapped_start * 2],
                loop_frames_ * 2 * sizeof(float));

    // Bake the 5 ms (220-sample) raised-cosine micro-crossfade at the wrap boundary [0 .. splice_frames_ - 1]:
    // Blends the tail samples immediately following s_end (`stereo_pcm[snapped_end + i]`)
    // into the loop head (`stereo_pcm[snapped_start + i]`) with C1-continuous raised-cosine weights:
    //   w_tail(i) = 0.5 * (1 + cos(pi * i / S)),  w_head(i) = 1 - w_tail(i)
    // At i = 0 (first sample after wrapping from snapped_end - 1), w_tail(0) = 1.0,
    // so loop_pcm_[0] == stereo_pcm[snapped_end], which is the exact sample following
    // loop_pcm_[loop_frames_ - 1] == stereo_pcm[snapped_end - 1]!
    const double inv_s = 1.0 / static_cast<double>(splice_frames_);
    for (size_t i = 0; i < splice_frames_; ++i) {
        float w_tail = static_cast<float>(0.5 * (1.0 + std::cos(M_PI * static_cast<double>(i) * inv_s)));
        float w_head = 1.0f - w_tail;

        size_t head_idx = snapped_start + i;
        size_t tail_idx = snapped_end + i;

        loop_pcm_[2 * i]     = w_tail * stereo_pcm[2 * tail_idx]     + w_head * stereo_pcm[2 * head_idx];
        loop_pcm_[2 * i + 1] = w_tail * stereo_pcm[2 * tail_idx + 1] + w_head * stereo_pcm[2 * head_idx + 1];
    }

    read_cursor_     = 0;
    iteration_count_ = 0;
    start_sec_       = static_cast<double>(snapped_start) / static_cast<double>(sample_rate);
    end_sec_         = static_cast<double>(snapped_end) / static_cast<double>(sample_rate);
    return true;
}

bool BeatLooper::capture_from_decoder(TrackDecoder& decoder,
                                      float sample_rate,
                                      double start_sec,
                                      double end_sec) {
    if (!decoder.is_open() || sample_rate <= 1000.0f || end_sec <= start_sec + 0.25) {
        return false;
    }

    const size_t splice = static_cast<size_t>(std::max<long>(32, static_cast<long>(0.005 * sample_rate)));
    const size_t margin = 128;
    const double pre_sec = std::max(0.0, start_sec - static_cast<double>(margin) / sample_rate);
    const size_t start_offset = static_cast<size_t>(std::llround((start_sec - pre_sec) * sample_rate));
    const size_t loop_len     = static_cast<size_t>(std::llround((end_sec - start_sec) * sample_rate));
    const size_t total_to_read = start_offset + loop_len + splice + margin * 2;

    std::vector<float> scratch(total_to_read * 2, 0.0f);
    decoder.seek_to_second(pre_sec);
    size_t got = decoder.read_stereo_frames(scratch.data(), total_to_read);
    if (got <= start_offset + splice * 4) {
        return false;
    }

    size_t clamped_loop_len = std::min(loop_len, got - start_offset - splice - 2);
    bool ok = capture_from_stereo_buffer(scratch.data(), got, sample_rate, start_offset, clamped_loop_len);
    if (ok) {
        start_sec_ += pre_sec;
        end_sec_   += pre_sec;
        // Position the underlying decoder at end_sec_ so when the loop releases on the final bar,
        // live decoding continues seamlessly from the exact end of the loop!
        decoder.seek_to_second(end_sec_);
    }
    return ok;
}

void BeatLooper::read_loop_frames(float* out_stereo, size_t frames) noexcept {
    if (!out_stereo || frames == 0) {
        return;
    }
    if (!is_captured()) {
        std::memset(out_stereo, 0, frames * 2 * sizeof(float));
        return;
    }

    size_t remaining = frames;
    size_t out_offset = 0;

    while (remaining > 0) {
        size_t avail = loop_frames_ - read_cursor_;
        size_t chunk = std::min(remaining, avail);

        std::memcpy(&out_stereo[out_offset * 2],
                    &loop_pcm_[read_cursor_ * 2],
                    chunk * 2 * sizeof(float));

        read_cursor_ += chunk;
        out_offset   += chunk;
        remaining    -= chunk;

        if (read_cursor_ >= loop_frames_) {
            read_cursor_ = 0;
            iteration_count_++;
        }
    }
}

// =============================================================================
// AutoDjMixer Implementation
// =============================================================================

AutoDjMixer::AutoDjMixer() = default;

AutoDjMixer::~AutoDjMixer() {
    shutdown();
}

bool AutoDjMixer::init(float sample_rate) {
    if (initialized_) {
        return true;
    }
    sample_rate_ = (sample_rate > 8000.0f) ? sample_rate : 44100.0f;

    xcm_lr4_init(&deck_a_xo_, sample_rate_);
    xcm_lr4_init(&deck_b_xo_, sample_rate_);
    xcm_biquad_reset(&deck_b_roll_hpf_);
    xcm_biquad_set_highpass_bw2(&deck_b_roll_hpf_, sample_rate_, 20.0f);

    // 2.0 seconds max Dub Echo delay capacity (e.g. 131072 frames @ 44.1/48 kHz)
    if (!xcm_dub_echo_init(&deck_a_dub_echo_, sample_rate_, 131072)) {
        return false;
    }

    const RubberBand::RubberBandStretcher::Options rb_opts =
        RubberBand::RubberBandStretcher::OptionProcessRealTime |
        RubberBand::RubberBandStretcher::OptionTransientsCrisp |
        RubberBand::RubberBandStretcher::OptionPhaseLaminar;

    stretcher_b_ = std::make_unique<RubberBand::RubberBandStretcher>(
        static_cast<size_t>(sample_rate_), 2, rb_opts, 1.0, 1.0
    );
    stretcher_a_glide_ = std::make_unique<RubberBand::RubberBandStretcher>(
        static_cast<size_t>(sample_rate_), 2, rb_opts, 1.0, 1.0
    );

    constexpr size_t kScratchFrames = 2048;
    rb_in_interleaved_.resize(kScratchFrames * 2, 0.0f);
    rb_in_l_.resize(kScratchFrames, 0.0f);
    rb_in_r_.resize(kScratchFrames, 0.0f);
    rb_out_l_.resize(kScratchFrames, 0.0f);
    rb_out_r_.resize(kScratchFrames, 0.0f);

    reset();
    initialized_ = true;
    return true;
}

void AutoDjMixer::shutdown() {
    if (!initialized_) {
        return;
    }
    stretcher_b_.reset();
    stretcher_a_glide_.reset();
    xcm_dub_echo_free(&deck_a_dub_echo_);
    looper_.reset();
    initialized_ = false;
}

void AutoDjMixer::reset() {
    xcm_lr4_reset(&deck_a_xo_);
    xcm_lr4_reset(&deck_b_xo_);
    xcm_biquad_reset(&deck_b_roll_hpf_);
    xcm_biquad_set_highpass_bw2(&deck_b_roll_hpf_, sample_rate_, 20.0f);
    xcm_dub_echo_reset(&deck_a_dub_echo_);
    if (stretcher_b_) stretcher_b_->reset();
    if (stretcher_a_glide_) stretcher_a_glide_->reset();
    looper_.reset();

    has_scheduled_cmd_      = false;
    transition_active_      = false;
    manual_override_        = false;
    loop_released_          = false;
    transition_elapsed_sec_ = 0.0;
    heard_pos_b_sec_        = 0.0;
    smoothed_speed_ratio_   = 1.0f;
    last_rb_b_time_ratio_   = 1.0;
    last_rb_b_pitch_scale_  = 1.0;
    last_rb_a_time_ratio_   = 1.0;
    last_rb_a_pitch_scale_  = 1.0;
    post_glide_active_      = false;
    post_glide_draining_    = false;
    post_glide_elapsed_     = 0.0;
    post_glide_init_cents_  = 0.0f;
    post_glide_init_ratio_  = 1.0f;

    telemetry_ = AutoDjTelemetry{};
}

void AutoDjMixer::set_deck_a_grid(float nominal_bpm,
                                  const std::vector<double>& beats,
                                  const std::vector<uint8_t>& downbeats) {
    clock_a_.configure(nominal_bpm, beats, downbeats);
    telemetry_.deck_a_bpm = clock_a_.nominal_bpm;
    telemetry_.master_bpm = clock_a_.nominal_bpm;
}

void AutoDjMixer::set_deck_b_grid(float nominal_bpm,
                                  const std::vector<double>& beats,
                                  const std::vector<uint8_t>& downbeats) {
    clock_b_.configure(nominal_bpm, beats, downbeats);
    telemetry_.deck_b_bpm = clock_b_.nominal_bpm;
}

void AutoDjMixer::schedule_transition(const TransitionCommand& cmd,
                                      TrackDecoder& deck_b_decoder,
                                      bool engage_immediately) {
    // Never interrupt or re-seek an already active automated transition unless explicitly forced
    if (transition_active_ && !engage_immediately) {
        return;
    }

    scheduled_cmd_     = cmd;
    has_scheduled_cmd_ = true;
    manual_override_   = false;
    loop_released_     = false;

    overlap_beats_ = static_cast<uint32_t>(std::max<uint8_t>(1, cmd.overlap_bars)) * 4U;
    double beat_sec = 60.0 / std::clamp(static_cast<double>(clock_a_.nominal_bpm), 60.0, 200.0);
    transition_dur_sec_ = std::max(0.4, static_cast<double>(overlap_beats_) * beat_sec);

    if (stretcher_b_) {
        stretcher_b_->reset();
    }
    xcm_lr4_reset(&deck_b_xo_);
    xcm_biquad_reset(&deck_b_roll_hpf_);
    xcm_dub_echo_reset(&deck_a_dub_echo_);
    looper_.reset();

    // Pre-seek Deck B to in_cue.timestamp_sec (or capture 2/4-bar zero-crossing loop for T2)
    if (deck_b_decoder.is_open()) {
        double in_sec = std::max(0.0, cmd.in_cue.timestamp_sec);
        if (cmd.template_id == TRANS_T2_INTRO_BEAT_LOOP_ROLL) {
            double b_beat_sec = 60.0 / std::clamp(static_cast<double>(clock_b_.nominal_bpm), 60.0, 200.0);
            uint32_t loop_bars = (cmd.in_cue.phrase_length_bars >= 4) ? 4U : 2U;
            double loop_dur = static_cast<double>(loop_bars * 4U) * b_beat_sec;
            if (!looper_.capture_from_decoder(deck_b_decoder, sample_rate_, in_sec, in_sec + loop_dur)) {
                deck_b_decoder.seek_to_second(in_sec);
            }
        } else {
            deck_b_decoder.seek_to_second(in_sec);
        }
    }

    telemetry_.transition_scheduled = true;
    telemetry_.active_template      = cmd.template_id;
    telemetry_.outgoing_track_id    = cmd.outgoing_track_id;
    telemetry_.incoming_track_id    = cmd.incoming_track_id;
    telemetry_.out_cue_sec          = cmd.out_cue.timestamp_sec;
    telemetry_.in_cue_sec           = cmd.in_cue.timestamp_sec;
    telemetry_.overlap_bars         = cmd.overlap_bars;
    telemetry_.looper_engaged       = looper_.is_captured();
    telemetry_.loop_start_sec       = looper_.start_sec();
    telemetry_.loop_end_sec         = looper_.end_sec();

    if (engage_immediately) {
        double phi_a = 0.0, dt_a = 0.48;
        uint32_t b_idx = 0;
        uint8_t  b_bar = 0;
        clock_a_.evaluate(telemetry_.deck_a_pos_sec, phi_a, dt_a, b_idx, b_bar);
        engage_transition_phase_locked(telemetry_.deck_a_pos_sec, phi_a, deck_b_decoder);
    }
}

void AutoDjMixer::trigger_transition_now(TrackDecoder& deck_a_decoder,
                                         TrackDecoder& deck_b_decoder,
                                         TransitionTemplateId fallback_template) {
    double cur_a = deck_a_decoder.is_open() ? deck_a_decoder.current_time_sec() : 0.0;
    telemetry_.deck_a_pos_sec = cur_a;
    if (!has_scheduled_cmd_) {
        TransitionCommand cmd{};
        cmd.template_id        = fallback_template;
        cmd.overlap_bars       = (fallback_template == TRANS_T4_DUB_ECHO_FREEZE_OUT) ? 4 : 8;
        cmd.semitone_shift     = (fallback_template == TRANS_T3_HARMONIC_PITCH_BRIDGE) ? 1 : 0;
        cmd.out_cue.timestamp_sec = cur_a;
        cmd.in_cue.timestamp_sec  = 0.0;
        cmd.in_cue.phrase_length_bars = 4;
        schedule_transition(cmd, deck_b_decoder, true);
    } else {
        transition_active_ = false; // Allow immediate re-schedule
        scheduled_cmd_.out_cue.timestamp_sec = cur_a;
        schedule_transition(scheduled_cmd_, deck_b_decoder, true);
    }
    manual_override_ = false;
}

bool AutoDjMixer::skip_to_out_cue_and_engage(TrackDecoder& deck_a_decoder,
                                             TrackDecoder& deck_b_decoder,
                                             bool& out_promote_immediately) {
    out_promote_immediately = false;
    if (!initialized_ || !deck_a_decoder.is_open() || !deck_b_decoder.is_open()) {
        return false;
    }

    // Pressing Next a second time while a T1-T4 transition is already active promotes Deck B right away
    if (transition_active_ && !manual_override_) {
        out_promote_immediately = true;
        return true;
    }

    // Cancel any residual post-transition glide before jumping Deck A to its out_cue
    if (post_glide_active_ || post_glide_draining_) {
        post_glide_active_   = false;
        post_glide_draining_ = false;
        if (stretcher_a_glide_) {
            stretcher_a_glide_->reset();
        }
        telemetry_.post_glide_active   = false;
        telemetry_.post_glide_progress = 0.0f;
    }

    const double dur_a = std::max(0.5, deck_a_decoder.duration_sec());
    double target_out_sec = 0.0;
    if (has_scheduled_cmd_ &&
        scheduled_cmd_.out_cue.timestamp_sec > 0.1 &&
        scheduled_cmd_.out_cue.timestamp_sec < dur_a - 0.5) {
        target_out_sec = scheduled_cmd_.out_cue.timestamp_sec;
    } else {
        target_out_sec = std::max(0.0, dur_a - std::min(transition_dur_sec_, dur_a * 0.45));
    }

    // Seek Deck A cleanly to the scheduled out_cue so the user immediately hears the musical transition
    deck_a_decoder.seek_to_second(target_out_sec);
    const double pos_a = deck_a_decoder.current_time_sec();

    double phi_a = 0.0;
    double dt_a  = 0.48;
    uint32_t beat_idx_a = 0;
    uint8_t  beat_in_bar_a = 0;
    clock_a_.evaluate(pos_a, phi_a, dt_a, beat_idx_a, beat_in_bar_a);

    telemetry_.autodj_enabled     = true;
    telemetry_.deck_a_pos_sec     = pos_a;
    telemetry_.fractional_beat    = phi_a;
    telemetry_.current_beat_index = beat_idx_a;
    telemetry_.current_bar_index  = beat_idx_a / 4U;
    telemetry_.beat_in_bar        = beat_in_bar_a;

    if (!has_scheduled_cmd_) {
        TransitionCommand cmd{};
        cmd.template_id               = TRANS_T1_PHRASE_BLEND_BASS_SWAP;
        cmd.overlap_bars              = 8;
        cmd.out_cue.timestamp_sec     = pos_a;
        cmd.in_cue.timestamp_sec      = 0.0;
        cmd.in_cue.phrase_length_bars = 4;
        schedule_transition(cmd, deck_b_decoder, true);
    } else {
        manual_override_ = false;
        engage_transition_phase_locked(pos_a, phi_a, deck_b_decoder);
    }
    return true;
}

void AutoDjMixer::set_manual_override(TransitionTemplateId tpl, float progress_0_to_1, bool active) {
    manual_override_               = active;
    telemetry_.active_template     = tpl;
    telemetry_.transition_progress = std::clamp(progress_0_to_1, 0.0f, 1.0f);
    if (active && !transition_active_) {
        transition_active_           = true;
        telemetry_.transition_active = true;
    } else if (!active && !has_scheduled_cmd_) {
        transition_active_           = false;
        telemetry_.transition_active = false;
    }
}

void AutoDjMixer::compute_template_envelope(TransitionTemplateId tpl,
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
                                            float& out_echo_feedback) {
    const float cp = std::clamp(p, 0.0f, 1.0f);

    // Equal-Power Crossfader Curves for Mid & High bands (AutoDJ Spec Section 6.2):
    //   G_A(p) = cos(p * pi / 2),  G_B(p) = sin(p * pi / 2)
    const float eq_a = std::cos(cp * 0.5f * static_cast<float>(M_PI));
    const float eq_b = std::sin(cp * 0.5f * static_cast<float>(M_PI));

    // Piecewise Bass-Swap Envelope centered at p = 0.5 over 1 beat duration (dp = 1 / N_beats)
    const float dp = std::clamp(1.0f / static_cast<float>(std::max(8U, overlap_beats)), 0.03f, 0.125f);
    const float lo_edge = 0.5f - 0.5f * dp;
    const float hi_edge = 0.5f + 0.5f * dp;
    float bass_a = 1.0f;
    if (cp <= lo_edge) {
        bass_a = 1.0f;
    } else if (cp >= hi_edge) {
        bass_a = 0.0f;
    } else {
        bass_a = (hi_edge - cp) / dp;
    }
    const float bass_b = 1.0f - bass_a;

    out_hpf_cutoff_hz = 20.0f;
    out_echo_dry_gain = 1.0f;
    out_echo_wet_gain = 0.0f;
    out_echo_feedback = 0.0f;

    switch (tpl) {
        case TRANS_T1_PHRASE_BLEND_BASS_SWAP:
        case TRANS_T3_HARMONIC_PITCH_BRIDGE: {
            // 3-Band Drum Clarity Contour:
            // - Low (< 200 Hz kicks & sub-bass): 1-beat linear bass swap at p = 0.5
            // - Mid (200 Hz - 3.5 kHz): exact equal-power cos(p*pi/2) / sin(p*pi/2) (AutoDJ Spec Section 6.2)
            // - High (> 3.5 kHz hi-hats/cymbals): staggered crossover (Deck A hi-hats fade by p = 0.85,
            //   Deck B hi-hats enter from p = 0.15) to avoid double-ticking hi-hat clutter
            const float high_a = std::cos(std::clamp(cp / 0.85f, 0.0f, 1.0f) * 0.5f * static_cast<float>(M_PI));
            const float high_b = std::sin(std::clamp((cp - 0.15f) / 0.85f, 0.0f, 1.0f) * 0.5f * static_cast<float>(M_PI));

            out_gain_a_low  = bass_a;
            out_gain_a_mid  = eq_a;
            out_gain_a_high = high_a;
            out_gain_b_low  = bass_b;
            out_gain_b_mid  = eq_b;
            out_gain_b_high = high_b;
            break;
        }

        case TRANS_T2_INTRO_BEAT_LOOP_ROLL: {
            // T2: Repeat 2/4-bar loop on Deck B with sweeping HPF (800 Hz -> 20 Hz) over p in [0, 0.75],
            // then release loop on final bar(s) [0.75, 1.0] with full low-end swap.
            float sweep_norm = std::clamp(cp / 0.75f, 0.0f, 1.0f);
            out_hpf_cutoff_hz = 800.0f * std::pow(20.0f / 800.0f, sweep_norm);

            // Hold Deck A bass until loop is about to release (p = 0.65 .. 0.75)
            float t2_bass_a = (cp < 0.65f) ? 1.0f : ((cp > 0.75f) ? 0.0f : (0.75f - cp) * 10.0f);
            const float high_a = std::cos(std::clamp(cp / 0.85f, 0.0f, 1.0f) * 0.5f * static_cast<float>(M_PI));
            const float high_b = std::sin(std::clamp((cp - 0.15f) / 0.85f, 0.0f, 1.0f) * 0.5f * static_cast<float>(M_PI));

            out_gain_a_low  = t2_bass_a;
            out_gain_a_mid  = eq_a;
            out_gain_a_high = high_a;
            out_gain_b_low  = 1.0f - t2_bass_a;
            out_gain_b_mid  = eq_b;
            out_gain_b_high = high_b;
            break;
        }

        case TRANS_T4_DUB_ECHO_FREEZE_OUT: {
            // T4: Engage beat-synced feedback delay (3/4 beat) + sweeping HPF (60 Hz -> 1.2 kHz)
            // on Deck A's final bar (p < 0.5); mute Deck A dry signal on downbeat (p >= 0.5)
            // while letting resonant dub echo tail decay, and drop Deck B unstretched at c_in!
            out_hpf_cutoff_hz = 60.0f * std::pow(1200.0f / 60.0f, cp);
            out_echo_feedback = 0.68f;

            if (cp < 0.5f) {
                float pre_p = cp * 2.0f; // 0 -> 1 over first bar
                out_echo_dry_gain = 1.0f - 0.35f * pre_p;
                out_echo_wet_gain = 0.75f * pre_p;

                out_gain_a_low  = 1.0f - 0.5f * pre_p;
                out_gain_a_mid  = 1.0f;
                out_gain_a_high = 1.0f;

                out_gain_b_low  = 0.0f;
                out_gain_b_mid  = 0.0f;
                out_gain_b_high = 0.0f;
            } else {
                float tail_p = (cp - 0.5f) * 2.0f; // 0 -> 1 over freeze-out bar
                out_echo_dry_gain = 0.0f; // Dry signal muted on downbeat!
                out_echo_wet_gain = 0.85f * std::cos(tail_p * 0.5f * static_cast<float>(M_PI));

                out_gain_a_low  = 0.0f;
                out_gain_a_mid  = 1.0f;
                out_gain_a_high = 1.0f;

                // Drop Deck B unstretched on the downbeat with quick 50 ms attack ramp
                float drop_env  = std::min(1.0f, tail_p * 6.0f);
                out_gain_b_low  = drop_env;
                out_gain_b_mid  = drop_env;
                out_gain_b_high = drop_env;
            }
            break;
        }
    }
}

void AutoDjMixer::prime_stretcher(RubberBand::RubberBandStretcher* stretcher,
                                  TrackDecoder& decoder,
                                  BeatLooper* active_looper,
                                  double time_ratio,
                                  double pitch_scale,
                                  double& out_last_time_ratio,
                                  double& out_last_pitch_scale) {
    if (!stretcher) {
        return;
    }

    const double clamped_time  = std::clamp(time_ratio, 0.5, 2.0);
    const double clamped_pitch = std::clamp(pitch_scale, 0.5, 2.0);

    stretcher->reset();
    stretcher->setTimeRatio(clamped_time);
    stretcher->setPitchScale(clamped_pitch);
    out_last_time_ratio  = clamped_time;
    out_last_pitch_scale = clamped_pitch;

    // 1. Supply RubberBand's required start-pad silence frames before the first true audio frame
    size_t pad_remaining = stretcher->getPreferredStartPad();
    std::fill(rb_in_l_.begin(), rb_in_l_.end(), 0.0f);
    std::fill(rb_in_r_.begin(), rb_in_r_.end(), 0.0f);
    while (pad_remaining > 0) {
        const size_t chunk = std::min(pad_remaining, rb_in_l_.size());
        const float* in_ptrs[2] = {rb_in_l_.data(), rb_in_r_.data()};
        stretcher->process(in_ptrs, chunk, false);
        pad_remaining -= chunk;
    }

    // 2. Feed audio and discard exact getStartDelay() output frames so sample 0 of the
    //    subsequent retrieve() call aligns with sample 0 of Deck B's target downbeat/phase
    size_t discard_remaining = stretcher->getStartDelay();
    constexpr size_t kFeedChunk = 256;
    int safety_iters = 0;

    while ((discard_remaining > 0 || stretcher->available() < 512) && safety_iters++ < 64) {
        int avail = stretcher->available();
        if (avail > 0 && discard_remaining > 0) {
            size_t to_discard = std::min(discard_remaining,
                                         std::min(static_cast<size_t>(avail), rb_out_l_.size()));
            float* out_ptrs[2] = {rb_out_l_.data(), rb_out_r_.data()};
            size_t got = stretcher->retrieve(out_ptrs, to_discard);
            discard_remaining -= std::min(discard_remaining, got);
            if (discard_remaining == 0 && stretcher->available() >= 512) {
                break;
            }
        }

        size_t in_got = 0;
        if (active_looper && active_looper->is_captured()) {
            active_looper->read_loop_frames(rb_in_interleaved_.data(), kFeedChunk);
            in_got = kFeedChunk;
        } else if (decoder.is_open()) {
            in_got = decoder.read_stereo_frames(rb_in_interleaved_.data(), kFeedChunk);
        }

        if (in_got == 0) {
            break;
        }

        for (size_t i = 0; i < in_got; ++i) {
            rb_in_l_[i] = rb_in_interleaved_[2 * i];
            rb_in_r_[i] = rb_in_interleaved_[2 * i + 1];
        }
        const float* in_ptrs[2] = {rb_in_l_.data(), rb_in_r_.data()};
        stretcher->process(in_ptrs, in_got, false);
    }
}

void AutoDjMixer::engage_transition_phase_locked(double pos_a_sec,
                                                 double phi_a,
                                                 TrackDecoder& deck_b) {
    transition_active_             = true;
    transition_start_sec_          = pos_a_sec;
    transition_elapsed_sec_        = 0.0;
    loop_released_                 = false;
    telemetry_.transition_active   = true;
    telemetry_.transition_progress = 0.0f;

    const TransitionTemplateId tpl = has_scheduled_cmd_
                                         ? scheduled_cmd_.template_id
                                         : telemetry_.active_template;

    // Compute Deck A's current fractional bar phase offset in [0.0, 4.0) beats
    double delta_phi_a = 0.0;
    if (phi_a > 0.0) {
        delta_phi_a = phi_a - 4.0 * std::floor(phi_a / 4.0);
        // If within 0.08 beats of a bar downbeat (e.g. scheduled trigger), snap to 0.0
        if (delta_phi_a < 0.08 || delta_phi_a > 3.92) {
            delta_phi_a = 0.0;
        }
    }

    const double bpm_a = std::clamp(static_cast<double>(clock_a_.nominal_bpm), 60.0, 200.0);
    const double bpm_b = std::clamp(static_cast<double>(clock_b_.nominal_bpm), 60.0, 200.0);
    const double beat_sec_b = 60.0 / bpm_b;

    const float base_speed_ratio = static_cast<float>(std::clamp(bpm_a / bpm_b, 0.92, 1.08));
    smoothed_speed_ratio_        = base_speed_ratio;
    double rb_time_ratio         = 1.0 / static_cast<double>(base_speed_ratio);
    double rb_pitch_scale        = 1.0;

    if (tpl == TRANS_T3_HARMONIC_PITCH_BRIDGE) {
        int8_t st = has_scheduled_cmd_ ? scheduled_cmd_.semitone_shift : 1;
        if (st == 0) st = 1;
        rb_pitch_scale = std::pow(2.0, static_cast<double>(st) / 12.0);
    }

    const double base_in_sec = has_scheduled_cmd_ ? scheduled_cmd_.in_cue.timestamp_sec : 0.0;

    if (tpl == TRANS_T4_DUB_ECHO_FREEZE_OUT) {
        smoothed_speed_ratio_ = 1.0f;
        heard_pos_b_sec_      = base_in_sec;
        if (deck_b.is_open()) {
            deck_b.seek_to_second(base_in_sec);
        }
        if (stretcher_b_) {
            stretcher_b_->reset();
        }
        xcm_dub_echo_reset(&deck_a_dub_echo_);
        return;
    }

    if (tpl == TRANS_T2_INTRO_BEAT_LOOP_ROLL && looper_.is_captured()) {
        const size_t offset_frames = static_cast<size_t>(
            std::max<long>(0L, std::llround(delta_phi_a * beat_sec_b * static_cast<double>(sample_rate_))));
        looper_.set_read_cursor(offset_frames);
        heard_pos_b_sec_ = looper_.start_sec() +
                           static_cast<double>(looper_.read_cursor()) / static_cast<double>(sample_rate_);
        prime_stretcher(stretcher_b_.get(), deck_b, &looper_,
                        rb_time_ratio, 1.0,
                        last_rb_b_time_ratio_, last_rb_b_pitch_scale_);
    } else {
        // Align Deck B's playback entry timestamp to Deck A's exact fractional bar phase
        // using Deck B's own beat grid timestamps when available
        double target_b_sec = base_in_sec + delta_phi_a * beat_sec_b;
        if (!clock_b_.beat_timestamps.empty() && delta_phi_a > 0.0) {
            double phi_in = 0.0, dt_in = beat_sec_b;
            uint32_t idx_in = 0;
            uint8_t bib_in = 0;
            clock_b_.evaluate(base_in_sec, phi_in, dt_in, idx_in, bib_in);
            const double target_phi_b = std::round(phi_in) + delta_phi_a;
            const long k_b = static_cast<long>(std::floor(target_phi_b));
            const double frac_b = target_phi_b - static_cast<double>(k_b);
            if (k_b >= 0 && static_cast<size_t>(k_b + 1) < clock_b_.beat_timestamps.size()) {
                const double t0 = static_cast<double>(clock_b_.beat_timestamps[static_cast<size_t>(k_b)]);
                const double t1 = static_cast<double>(clock_b_.beat_timestamps[static_cast<size_t>(k_b + 1)]);
                target_b_sec = t0 + frac_b * (t1 - t0);
            }
        }
        if (deck_b.is_open()) {
            deck_b.seek_to_second(target_b_sec);
        }
        heard_pos_b_sec_ = target_b_sec;
        prime_stretcher(stretcher_b_.get(), deck_b, nullptr,
                        rb_time_ratio, rb_pitch_scale,
                        last_rb_b_time_ratio_, last_rb_b_pitch_scale_);
    }
}

size_t AutoDjMixer::read_stretched_frames(RubberBand::RubberBandStretcher* stretcher,
                                          TrackDecoder& decoder,
                                          BeatLooper* active_looper,
                                          double time_ratio,
                                          double pitch_scale,
                                          double& io_last_time_ratio,
                                          double& io_last_pitch_scale,
                                          float* out_stereo,
                                          size_t desired_frames) {
    if (!out_stereo || desired_frames == 0) {
        return 0;
    }

    if (!stretcher) {
        if (active_looper && active_looper->is_captured()) {
            active_looper->read_loop_frames(out_stereo, desired_frames);
            return desired_frames;
        }
        if (!decoder.is_open()) {
            std::memset(out_stereo, 0, desired_frames * 2 * sizeof(float));
            return 0;
        }
        size_t got = decoder.read_stereo_frames(out_stereo, desired_frames);
        if (got < desired_frames) {
            std::memset(&out_stereo[got * 2], 0, (desired_frames - got) * 2 * sizeof(float));
        }
        return got;
    }

    const double clamped_time  = std::clamp(time_ratio, 0.5, 2.0);
    const double clamped_pitch = std::clamp(pitch_scale, 0.5, 2.0);

    // Deadband filter on ratio updates (> 0.06% change) so RubberBand's internal
    // phase-vocoder resampler is not reconfigured on every 256-sample block
    if (std::fabs(clamped_time - io_last_time_ratio) > 0.0006) {
        stretcher->setTimeRatio(clamped_time);
        io_last_time_ratio = clamped_time;
    }
    if (std::fabs(clamped_pitch - io_last_pitch_scale) > 0.0006) {
        stretcher->setPitchScale(clamped_pitch);
        io_last_pitch_scale = clamped_pitch;
    }

    size_t produced = 0;
    constexpr size_t kFeedChunk = 256;
    int safety_iters = 0;

    while (produced < desired_frames && safety_iters++ < 32) {
        int avail = stretcher->available();
        if (avail > 0) {
            size_t to_get = std::min(desired_frames - produced,
                                     std::min(static_cast<size_t>(avail), rb_out_l_.size()));
            float* out_ptrs[2] = {rb_out_l_.data(), rb_out_r_.data()};
            size_t got = stretcher->retrieve(out_ptrs, to_get);
            for (size_t i = 0; i < got; ++i) {
                out_stereo[(produced + i) * 2]     = rb_out_l_[i];
                out_stereo[(produced + i) * 2 + 1] = rb_out_r_[i];
            }
            produced += got;
            if (produced >= desired_frames) {
                break;
            }
        }

        size_t in_got = 0;
        if (active_looper && active_looper->is_captured()) {
            active_looper->read_loop_frames(rb_in_interleaved_.data(), kFeedChunk);
            in_got = kFeedChunk;
        } else if (decoder.is_open()) {
            in_got = decoder.read_stereo_frames(rb_in_interleaved_.data(), kFeedChunk);
            if (in_got < kFeedChunk) {
                decoder.seek_to_second(0.0);
                in_got += decoder.read_stereo_frames(&rb_in_interleaved_[in_got * 2], kFeedChunk - in_got);
            }
        }

        if (in_got == 0) {
            break;
        }

        for (size_t i = 0; i < in_got; ++i) {
            rb_in_l_[i] = rb_in_interleaved_[2 * i];
            rb_in_r_[i] = rb_in_interleaved_[2 * i + 1];
        }
        const float* in_ptrs[2] = {rb_in_l_.data(), rb_in_r_.data()};
        stretcher->process(in_ptrs, in_got, false);
    }

    if (produced < desired_frames) {
        std::memset(&out_stereo[produced * 2], 0, (desired_frames - produced) * 2 * sizeof(float));
    }
    return produced;
}

size_t AutoDjMixer::process_block(TrackDecoder& deck_a,
                                  TrackDecoder& deck_b,
                                  float* out_stereo,
                                  size_t frames,
                                  bool autodj_enabled,
                                  bool& out_promote_deck_b) {
    out_promote_deck_b = false;
    if (!initialized_ || !out_stereo || frames == 0 || !deck_a.is_open()) {
        return 0;
    }

    constexpr size_t kMaxBlock = 512;
    const size_t n = std::min(frames, kMaxBlock);
    float buf_a[kMaxBlock * 2] = {0.0f};
    float buf_b[kMaxBlock * 2] = {0.0f};

    // 1. Evaluate Master Fractional Beat Clock on Deck A
    //    Account for any frames still buffered inside stretcher_a_glide_ during post-glide/drain
    double buffered_a_sec = 0.0;
    if ((post_glide_active_ || post_glide_draining_) && stretcher_a_glide_) {
        int avail = stretcher_a_glide_->available();
        if (avail > 0) {
            buffered_a_sec = static_cast<double>(avail) / static_cast<double>(sample_rate_);
        }
    }
    const double pos_a_before = std::max(0.0, deck_a.current_time_sec() - buffered_a_sec);
    double phi_a = 0.0;
    double dt_a  = 0.48;
    uint32_t beat_idx_a = 0;
    uint8_t  beat_in_bar_a = 0;
    clock_a_.evaluate(pos_a_before, phi_a, dt_a, beat_idx_a, beat_in_bar_a);

    const float inst_bpm_a = clock_a_.nominal_bpm > 1.0f
                                 ? clock_a_.nominal_bpm
                                 : static_cast<float>(60.0 / std::max(0.20, dt_a));
    telemetry_.autodj_enabled     = autodj_enabled;
    telemetry_.deck_a_pos_sec     = pos_a_before;
    telemetry_.fractional_beat    = phi_a;
    telemetry_.current_beat_index = beat_idx_a;
    telemetry_.current_bar_index  = beat_idx_a / 4U;
    telemetry_.beat_in_bar        = beat_in_bar_a;
    telemetry_.deck_a_bpm         = inst_bpm_a;
    telemetry_.master_bpm         = inst_bpm_a;

    // 2. Read Deck A PCM (or through post-transition 4-bar pitch/tempo recovery glide + seamless drain)
    size_t got_a = 0;
    if (post_glide_active_) {
        const double block_sec = static_cast<double>(n) / static_cast<double>(sample_rate_);
        post_glide_elapsed_ += block_sec;
        float g_prog = static_cast<float>(std::clamp(post_glide_elapsed_ / std::max(0.5, post_glide_dur_sec_), 0.0, 1.0));
        float cur_cents = post_glide_init_cents_ * (1.0f - g_prog);
        float cur_ratio = post_glide_init_ratio_ + (1.0f - post_glide_init_ratio_) * g_prog;

        double rb_time_ratio  = 1.0 / std::clamp(static_cast<double>(cur_ratio), 0.85, 1.15);
        double rb_pitch_scale = std::pow(2.0, static_cast<double>(cur_cents) / 1200.0);

        got_a = read_stretched_frames(stretcher_a_glide_.get(), deck_a, nullptr,
                                      rb_time_ratio, rb_pitch_scale,
                                      last_rb_a_time_ratio_, last_rb_a_pitch_scale_,
                                      buf_a, n);

        telemetry_.post_glide_active   = true;
        telemetry_.post_glide_progress = g_prog;
        telemetry_.pitch_shift_cents   = cur_cents;
        telemetry_.time_stretch_ratio  = cur_ratio;

        if (g_prog >= 1.0f) {
            post_glide_active_             = false;
            telemetry_.post_glide_active   = false;
            telemetry_.post_glide_progress = 0.0f;
            telemetry_.pitch_shift_cents   = 0.0f;
            telemetry_.time_stretch_ratio  = 1.0f;

            // Flush stretcher_a_glide_'s internal analysis window with final = true so every
            // sample already read from deck_a is drained seamlessly before direct decoder reads
            if (stretcher_a_glide_) {
                stretcher_a_glide_->setTimeRatio(1.0);
                stretcher_a_glide_->setPitchScale(1.0);
                last_rb_a_time_ratio_  = 1.0;
                last_rb_a_pitch_scale_ = 1.0;
                const float* in_ptrs[2] = {rb_in_l_.data(), rb_in_r_.data()};
                stretcher_a_glide_->process(in_ptrs, 0, true);
                post_glide_draining_ = (stretcher_a_glide_->available() > 0);
            }
        }
    } else if (post_glide_draining_ && stretcher_a_glide_) {
        int avail = stretcher_a_glide_->available();
        if (avail > 0) {
            size_t to_get = std::min(n, std::min(static_cast<size_t>(avail), rb_out_l_.size()));
            float* out_ptrs[2] = {rb_out_l_.data(), rb_out_r_.data()};
            size_t drained = stretcher_a_glide_->retrieve(out_ptrs, to_get);
            for (size_t i = 0; i < drained; ++i) {
                buf_a[2 * i]     = rb_out_l_[i];
                buf_a[2 * i + 1] = rb_out_r_[i];
            }
            got_a = drained;
        }
        if (got_a < n) {
            // Stretcher output buffer is now completely drained; fill remainder directly from deck_a
            post_glide_draining_ = false;
            stretcher_a_glide_->reset();
            size_t rem = n - got_a;
            size_t direct_got = deck_a.read_stereo_frames(&buf_a[got_a * 2], rem);
            // Smooth 16-sample micro-splice at the handover boundary if needed
            if (got_a > 0 && direct_got > 0) {
                const float prev_l = buf_a[(got_a - 1) * 2];
                const float prev_r = buf_a[(got_a - 1) * 2 + 1];
                const size_t ramp = std::min<size_t>(16, direct_got);
                for (size_t i = 0; i < ramp; ++i) {
                    const float a = static_cast<float>(i + 1) / static_cast<float>(ramp + 1);
                    buf_a[(got_a + i) * 2]     = (1.0f - a) * prev_l + a * buf_a[(got_a + i) * 2];
                    buf_a[(got_a + i) * 2 + 1] = (1.0f - a) * prev_r + a * buf_a[(got_a + i) * 2 + 1];
                }
            }
            got_a += direct_got;
        }
        telemetry_.post_glide_active   = false;
        telemetry_.post_glide_progress = 0.0f;
    } else {
        got_a = deck_a.read_stereo_frames(buf_a, n);
        telemetry_.post_glide_active   = false;
        telemetry_.post_glide_progress = 0.0f;
    }

    if (got_a == 0) {
        // If Deck A reaches EOF while AutoDJ has Deck B ready (or mid-transition),
        // do NOT abort and trigger track_finished_ (which would snap back to Deck A);
        // instead keep rendering silence on Deck A for the remainder of the transition
        // (or immediately promote Deck B if already near completion)!
        if ((transition_active_ || autodj_enabled) && deck_b.is_open()) {
            if (!transition_active_) {
                engage_transition_phase_locked(pos_a_before, phi_a, deck_b);
                transition_elapsed_sec_        = transition_dur_sec_;
                telemetry_.transition_progress = 1.0f;
            }
            std::memset(buf_a, 0, n * 2 * sizeof(float));
            got_a = n;
        } else {
            return 0;
        }
    }

    const double pos_a_after = std::max(0.0, deck_a.current_time_sec() - buffered_a_sec);
    telemetry_.deck_a_pos_sec = pos_a_after;

    // 3. Check if scheduled AutoDJ transition should auto-engage at out_cue.timestamp_sec
    if (autodj_enabled && has_scheduled_cmd_ && !transition_active_ && !manual_override_) {
        const double trigger_sec = scheduled_cmd_.out_cue.timestamp_sec;
        const double fallback_trigger = std::max(0.5, deck_a.duration_sec() - transition_dur_sec_ - 0.5);
        const double effective_trigger = (trigger_sec > 0.1 && trigger_sec < deck_a.duration_sec())
                                             ? trigger_sec
                                             : fallback_trigger;
        if (pos_a_after >= effective_trigger && deck_b.is_open()) {
            engage_transition_phase_locked(pos_a_after, phi_a, deck_b);
        }
    }

    // 4. If transition is not active, output Deck A directly
    if (!transition_active_ || (!autodj_enabled && !manual_override_) || !deck_b.is_open()) {
        telemetry_.transition_active  = false;
        telemetry_.gain_a_low         = 1.0f;
        telemetry_.gain_a_mid         = 1.0f;
        telemetry_.gain_a_high        = 1.0f;
        telemetry_.gain_b_low         = 0.0f;
        telemetry_.gain_b_mid         = 0.0f;
        telemetry_.gain_b_high        = 0.0f;
        telemetry_.dub_echo_feedback  = 0.0f;
        telemetry_.looper_engaged     = false;
        std::memcpy(out_stereo, buf_a, got_a * 2 * sizeof(float));
        return got_a;
    }

    // 5. Evaluate sample-accurate transition progress p in [0.0, 1.0]
    float p = telemetry_.transition_progress;
    const double block_dur_sec = static_cast<double>(got_a) / static_cast<double>(sample_rate_);
    if (!manual_override_) {
        transition_elapsed_sec_ += block_dur_sec;
        p = static_cast<float>(std::clamp(transition_elapsed_sec_ / std::max(0.4, transition_dur_sec_), 0.0, 1.0));
        telemetry_.transition_progress = p;
    }

    const TransitionTemplateId tpl = manual_override_
                                         ? telemetry_.active_template
                                         : (has_scheduled_cmd_ ? scheduled_cmd_.template_id : telemetry_.active_template);

    // 6. Continuous Beat-Phase PLL Servo & Smoothed Time-Stretch Ratio
    //    Anchor base speed ratio to stable nominal global BPMs and apply a proportional
    //    beat-phase lock loop (PLL) on wrapped beat phase error e_phi = wrap(phi_A - phi_B)
    //    so Deck A and Deck B drum transients stay tightly locked throughout the transition.
    const double bpm_a = std::clamp(static_cast<double>(clock_a_.nominal_bpm), 60.0, 200.0);
    const double bpm_b = std::clamp(static_cast<double>(clock_b_.nominal_bpm), 60.0, 200.0);
    const float base_speed_ratio = static_cast<float>(std::clamp(bpm_a / bpm_b, 0.92, 1.08));

    double phi_b = 0.0;
    double dt_b  = 60.0 / bpm_b;
    uint32_t beat_idx_b = 0;
    uint8_t  beat_in_bar_b = 0;
    clock_b_.evaluate(heard_pos_b_sec_, phi_b, dt_b, beat_idx_b, beat_in_bar_b);

    // Wrapped beat-phase error in [-0.5, +0.5] beats: positive means Deck A is ahead of Deck B
    const double raw_phase_diff = phi_a - phi_b;
    const double beat_phase_err = raw_phase_diff - std::round(raw_phase_diff);
    const float target_speed_ratio = static_cast<float>(
        std::clamp(static_cast<double>(base_speed_ratio) * (1.0 + 0.045 * beat_phase_err), 0.92, 1.08));

    smoothed_speed_ratio_ = 0.90f * smoothed_speed_ratio_ + 0.10f * target_speed_ratio;

    float speed_ratio     = smoothed_speed_ratio_;
    double rb_time_ratio  = std::clamp(1.0 / static_cast<double>(speed_ratio), 0.92, 1.08);
    float pitch_cents     = 0.0f;
    double rb_pitch_scale = 1.0;

    if (tpl == TRANS_T3_HARMONIC_PITCH_BRIDGE) {
        int8_t st = has_scheduled_cmd_ ? scheduled_cmd_.semitone_shift : 1;
        if (st == 0) st = 1;
        pitch_cents    = static_cast<float>(st) * 100.0f;
        rb_pitch_scale = std::pow(2.0, static_cast<double>(st) / 12.0);
    } else if (tpl == TRANS_T4_DUB_ECHO_FREEZE_OUT) {
        // T4 drops Deck B unstretched at c_in
        speed_ratio    = 1.0f;
        rb_time_ratio  = 1.0;
        pitch_cents    = 0.0f;
        rb_pitch_scale = 1.0;
    }

    // 7. Read Deck B frames (via BeatLooper for T2 when p < 0.75, and through RubberBandStretcher)
    BeatLooper* active_looper = nullptr;
    if (tpl == TRANS_T2_INTRO_BEAT_LOOP_ROLL && looper_.is_captured()) {
        if (p < 0.75f && !loop_released_) {
            active_looper = &looper_;
        } else if (!loop_released_) {
            loop_released_ = true;
            // Seek deck_b to the exact fractional loop cursor timestamp so releasing the
            // loop at p = 0.75 preserves 100% beat phase continuity into the track!
            const double release_sec = looper_.start_sec() +
                                       static_cast<double>(looper_.read_cursor()) / static_cast<double>(sample_rate_);
            if (deck_b.is_open()) {
                deck_b.seek_to_second(release_sec);
            }
            heard_pos_b_sec_ = release_sec;
        }
    }

    if (tpl == TRANS_T4_DUB_ECHO_FREEZE_OUT) {
        if (p < 0.5f) {
            // Hold Deck B poised at c_in until the freeze-out downbeat at p = 0.5
            std::memset(buf_b, 0, got_a * 2 * sizeof(float));
        } else {
            // Unstretched direct drop on the downbeat
            read_stretched_frames(nullptr, deck_b, nullptr,
                                  1.0, 1.0,
                                  last_rb_b_time_ratio_, last_rb_b_pitch_scale_,
                                  buf_b, got_a);
            heard_pos_b_sec_ += block_dur_sec;
        }
    } else {
        read_stretched_frames(stretcher_b_.get(), deck_b, active_looper,
                              rb_time_ratio, rb_pitch_scale,
                              last_rb_b_time_ratio_, last_rb_b_pitch_scale_,
                              buf_b, got_a);
        heard_pos_b_sec_ += block_dur_sec * static_cast<double>(speed_ratio);
        if (active_looper != nullptr) {
            const double loop_dur = std::max(0.1, active_looper->end_sec() - active_looper->start_sec());
            while (heard_pos_b_sec_ >= active_looper->end_sec()) {
                heard_pos_b_sec_ -= loop_dur;
            }
        }
    }

    // 8. Compute template envelope gains, HPF cutoff, and Dub Echo parameters
    float ga_low = 1.0f, ga_mid = 1.0f, ga_high = 1.0f;
    float gb_low = 0.0f, gb_mid = 0.0f, gb_high = 0.0f;
    float hpf_hz = 20.0f, echo_dry = 1.0f, echo_wet = 0.0f, echo_fb = 0.0f;

    compute_template_envelope(tpl, p, overlap_beats_,
                              ga_low, ga_mid, ga_high,
                              gb_low, gb_mid, gb_high,
                              hpf_hz, echo_dry, echo_wet, echo_fb);

    // 9. Apply template-specific DSP processors
    if (tpl == TRANS_T2_INTRO_BEAT_LOOP_ROLL && hpf_hz > 22.0f) {
        xcm_biquad_set_highpass_bw2(&deck_b_roll_hpf_, sample_rate_, hpf_hz);
        xcm_biquad_process_stereo(&deck_b_roll_hpf_, buf_b, got_a);
    }

    if (tpl == TRANS_T4_DUB_ECHO_FREEZE_OUT) {
        // 3/4 beat delay time synced to Deck A's BPM
        float delay_3_4_beat_sec = static_cast<float>(0.75 * (60.0 / bpm_a));
        xcm_dub_echo_process_stereo(&deck_a_dub_echo_, buf_a, got_a,
                                    delay_3_4_beat_sec, echo_fb, hpf_hz, echo_dry, echo_wet);
    }

    // 10. Apply per-deck 3-Band Linkwitz-Riley (LR4, 24 dB/oct @ 200 Hz & 3500 Hz) crossovers
    xcm_lr4_process_stereo(&deck_a_xo_, buf_a, got_a, ga_low, ga_mid, ga_high);
    xcm_lr4_process_stereo(&deck_b_xo_, buf_b, got_a, gb_low, gb_mid, gb_high);

    for (size_t i = 0; i < got_a * 2; ++i) {
        out_stereo[i] = buf_a[i] + buf_b[i];
    }

    // 11. Update live telemetry snapshot
    telemetry_.transition_active    = true;
    telemetry_.active_template      = tpl;
    telemetry_.deck_b_pos_sec       = heard_pos_b_sec_;
    telemetry_.deck_b_bpm           = static_cast<float>(bpm_b);
    telemetry_.time_stretch_ratio   = speed_ratio;
    telemetry_.pitch_shift_cents    = pitch_cents;
    telemetry_.active_hpf_cutoff_hz = hpf_hz;
    telemetry_.dub_echo_feedback    = echo_fb;
    telemetry_.looper_engaged       = (active_looper != nullptr);
    telemetry_.loop_iteration       = looper_.iteration_count();
    telemetry_.gain_a_low           = ga_low;
    telemetry_.gain_a_mid           = ga_mid;
    telemetry_.gain_a_high          = ga_high;
    telemetry_.gain_b_low           = gb_low;
    telemetry_.gain_b_mid           = gb_mid;
    telemetry_.gain_b_high          = gb_high;

    if (!manual_override_ && p >= 1.0f) {
        out_promote_deck_b = true;
    }

    return got_a;
}

void AutoDjMixer::on_deck_b_promoted_to_a() {
    // Transfer Deck B's beat grid and LR4 filter state to Deck A
    clock_a_   = clock_b_;
    deck_a_xo_ = deck_b_xo_;
    xcm_lr4_reset(&deck_b_xo_);
    xcm_dub_echo_reset(&deck_a_dub_echo_);
    looper_.reset();

    const TransitionTemplateId finished_tpl = telemetry_.active_template;
    const float last_cents = telemetry_.pitch_shift_cents;
    const float last_ratio = telemetry_.time_stretch_ratio;

    // For T1, T2, and T3, Deck B was processed through stretcher_b_, which still holds
    // pre-fed frames in its internal phase-vocoder pipeline. Always swap stretcher_b_ into
    // stretcher_a_glide_ so we either:
    //  (a) glide pitch/tempo smoothly back to 0 cents / 1.0x over 4 bars and then drain, OR
    //  (b) flush and drain stretcher_a_glide_ immediately when ratio is already ~1.0x.
    if (finished_tpl != TRANS_T4_DUB_ECHO_FREEZE_OUT && stretcher_b_) {
        std::swap(stretcher_a_glide_, stretcher_b_);
        last_rb_a_time_ratio_  = last_rb_b_time_ratio_;
        last_rb_a_pitch_scale_ = last_rb_b_pitch_scale_;
        stretcher_b_->reset();
        last_rb_b_time_ratio_  = 1.0;
        last_rb_b_pitch_scale_ = 1.0;

        if (std::fabs(last_cents) > 1.0f || std::fabs(last_ratio - 1.0f) > 0.003f) {
            post_glide_active_     = true;
            post_glide_draining_   = false;
            post_glide_elapsed_    = 0.0;
            double beat_sec        = 60.0 / std::clamp(static_cast<double>(clock_a_.nominal_bpm), 60.0, 200.0);
            post_glide_dur_sec_    = std::max(2.0, 16.0 * beat_sec); // 4 bars = 16 beats
            post_glide_init_cents_ = last_cents;
            post_glide_init_ratio_ = last_ratio;
        } else {
            post_glide_active_ = false;
            stretcher_a_glide_->setTimeRatio(1.0);
            stretcher_a_glide_->setPitchScale(1.0);
            last_rb_a_time_ratio_  = 1.0;
            last_rb_a_pitch_scale_ = 1.0;
            const float* in_ptrs[2] = {rb_in_l_.data(), rb_in_r_.data()};
            stretcher_a_glide_->process(in_ptrs, 0, true);
            post_glide_draining_ = (stretcher_a_glide_->available() > 0);
        }
    } else {
        post_glide_active_   = false;
        post_glide_draining_ = false;
        if (stretcher_b_) {
            stretcher_b_->reset();
        }
    }

    has_scheduled_cmd_              = false;
    transition_active_              = false;
    manual_override_                = false;
    loop_released_                  = false;
    transition_elapsed_sec_         = 0.0;
    telemetry_.post_glide_active    = post_glide_active_;
    telemetry_.post_glide_progress  = 0.0f;
    telemetry_.transition_scheduled = false;
    telemetry_.transition_active    = false;
    telemetry_.transition_progress  = 0.0f;
    telemetry_.gain_a_low           = 1.0f;
    telemetry_.gain_a_mid           = 1.0f;
    telemetry_.gain_a_high          = 1.0f;
    telemetry_.gain_b_low           = 0.0f;
    telemetry_.gain_b_mid           = 0.0f;
    telemetry_.gain_b_high          = 0.0f;
    telemetry_.dub_echo_feedback    = 0.0f;
    telemetry_.looper_engaged       = false;
}

} // namespace xcm
