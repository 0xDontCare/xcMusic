#pragma once

#include "audio/decoder.hpp"
#include "autodj/mixer.hpp"
#include "dsp/dsp_primitives.h"
#include "dsp/fft_analyzer.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

struct ma_device;

namespace xcm {

class AudioEngine {
public:
    AudioEngine();
    ~AudioEngine();

    AudioEngine(const AudioEngine&) = delete;
    AudioEngine& operator=(const AudioEngine&) = delete;

    bool init_dsp_buffers(float sample_rate = 44100.0f);
    bool start_device();
    void shutdown();

    /**
     * Loads a verified audio track into Deck A (primary deck) and optionally starts playback
     * with a smooth micro fade-in ramp. Returns false if the file is incompatible/unplayable.
     */
    bool load_track(const std::string& filepath,
                    float nominal_bpm = 124.0f,
                    uint8_t camelot_key = 8,
                    double duration_hint_sec = 240.0,
                    bool auto_play = true);

    /**
     * Loads a verified audio track into Deck B (incoming deck for Dual-Deck crossfading / AutoDJ).
     */
    bool load_deck_b(const std::string& filepath,
                     float nominal_bpm = 126.0f,
                     uint8_t camelot_key = 8,
                     double duration_hint_sec = 240.0);

    /**
     * Configures the extracted MIR beat grids on Deck A and Deck B for the Master Beat Clock.
     */
    void set_deck_a_beat_grid(float nominal_bpm,
                              const std::vector<double>& beats,
                              const std::vector<uint8_t>& downbeats);

    void set_deck_b_beat_grid(float nominal_bpm,
                              const std::vector<double>& beats,
                              const std::vector<uint8_t>& downbeats);

    /**
     * Schedules an automated AutoDJ transition (T1-T4) or triggers it immediately.
     */
    void set_autodj_enabled(bool enabled) noexcept {
        autodj_enabled_.store(enabled, std::memory_order_relaxed);
    }
    bool is_autodj_enabled() const noexcept {
        return autodj_enabled_.load(std::memory_order_relaxed);
    }

    void schedule_autodj_transition(const TransitionCommand& cmd, bool engage_immediately = false);
    void trigger_autodj_transition_now(TransitionTemplateId fallback_tpl = TRANS_T1_PHRASE_BLEND_BASS_SWAP);
    void set_autodj_manual_override(TransitionTemplateId tpl, float progress_0_to_1, bool active);

    /**
     * Phase 11 AutoDJ Out-Cue Skip: seeks Deck A cleanly to its scheduled out_cue and
     * immediately engages the planned T1-T4 transition into Deck B (or promotes Deck B
     * immediately if a transition is already active). Returns true if handled.
     */
    bool skip_to_autodj_out_cue();

    /**
     * Returns true once when an automated AutoDJ transition reaches p = 1.0 and promotes
     * Deck B directly into Deck A.
     */
    bool consume_autodj_transition_completed() noexcept {
        return autodj_transition_completed_.exchange(false, std::memory_order_acq_rel);
    }

    /**
     * Standard Queue Continuity Controls (Phase 11 — active exclusively outside AutoDJ):
     *  - True sample-accurate Gapless Playback (zero-sample splice at Deck A EOF)
     *  - Equal-power Standard Queue Crossfade (0.0 = off, up to 12.0 seconds)
     */
    void  set_gapless_enabled(bool enabled) noexcept {
        gapless_enabled_.store(enabled, std::memory_order_relaxed);
    }
    bool  is_gapless_enabled() const noexcept {
        return gapless_enabled_.load(std::memory_order_relaxed);
    }
    void  set_standard_crossfade_sec(float seconds) noexcept;
    float standard_crossfade_sec() const noexcept {
        return standard_crossfade_sec_.load(std::memory_order_relaxed);
    }
    bool  preload_next_queue_track(const std::string& filepath, float replaygain_db);
    void  clear_next_queue_track();
    bool  consume_queue_next_promoted() noexcept {
        return queue_next_promoted_.exchange(false, std::memory_order_acq_rel);
    }
    bool  is_standard_crossfade_active() const noexcept {
        return std_xfade_active_.load(std::memory_order_relaxed);
    }

    AutoDjTelemetry autodj_telemetry() const;

    /**
     * Toggles playback state with a smooth ~22 ms fade-in / fade-out envelope.
     */
    void set_playing(bool play);
    bool is_playing() const noexcept { return target_playing_.load(std::memory_order_relaxed); }

    /**
     * Triggers a smooth ~22 ms fade-out and rewinds Deck A to 0.0 s once silent.
     */
    void stop();
    void seek(double position_sec);

    void set_volume_pan(float volume_pct, float pan_balance) noexcept;
    void set_crossfade(float progress_0_to_1, bool active) noexcept;

    /**
     * ReplayGain playback normalization controls (lock-free atomics, click-free smoothing).
     */
    void  set_replaygain_enabled(bool enabled) noexcept;
    bool  is_replaygain_enabled() const noexcept { return replaygain_enabled_.load(std::memory_order_relaxed); }
    void  set_deck_a_replaygain_db(float gain_db) noexcept;
    void  set_deck_b_replaygain_db(float gain_db) noexcept;
    float active_replaygain_linear() const noexcept { return replaygain_smoothed_linear_.load(std::memory_order_relaxed); }

    /**
     * Safely releases file handles on Deck A / Deck B before modifying tags on disk,
     * and seamlessly reopens / seeks / resumes afterwards.
     */
    bool suspend_file_if_open(const std::string& filepath, double& out_pos_sec, bool& out_was_playing);
    void resume_file_after_write(const std::string& filepath,
                                 double pos_sec,
                                 bool was_playing,
                                 float nominal_bpm,
                                 uint8_t camelot_key,
                                 double duration_hint_sec,
                                 float replaygain_db);

    double playback_pos_sec() const noexcept { return playback_pos_sec_.load(std::memory_order_relaxed); }
    double track_duration_sec() const noexcept { return track_duration_sec_.load(std::memory_order_relaxed); }
    bool   consume_track_finished() noexcept { return track_finished_.exchange(false, std::memory_order_acq_rel); }

    /**
     * Processes a single DSP mixing block (can be called directly in headless tests
     * or continuously by the background DSP Mixing Worker thread).
     */
    size_t render_dsp_block(size_t frame_count);

    /**
     * Drains visualizer SPSC ring buffer, runs FFTW3f, and updates UI spectrum, stereo/mono
     * oscilloscope arrays, and stereo/beat telemetry.
     */
    bool update_visualizer(float out_bars_64[64],
                           float out_peaks_64[64],
                           float out_scope_256[256],
                           float smoothing,
                           double dt_sec,
                           float out_scope_left_256[256] = nullptr,
                           float out_scope_right_256[256] = nullptr,
                           VisAudioTelemetry* out_telemetry = nullptr);

    xcm_eq10_t&          master_eq() noexcept { return master_eq_; }
    const FftAnalyzer&   fft_analyzer() const noexcept { return fft_analyzer_; }
    AudioStreamInfo      active_stream_info() const;
    std::string          last_error() const;
    float                current_fade_gain() const noexcept { return fade_gain_.load(std::memory_order_relaxed); }

private:
    void dsp_worker_loop();
    static void ma_data_callback(ma_device* pDevice, void* pOutput, const void* pInput, uint32_t frameCount);

    bool                  initialized_         = false;
    bool                  device_started_      = false;
    float                 sample_rate_         = 44100.0f;

    xcm_spsc_ring_t       master_ring_{};
    xcm_spsc_ring_t       visualizer_ring_{};
    xcm_eq10_t            master_eq_{};
    xcm_lr4_crossover_t   deck_a_xo_{};
    xcm_lr4_crossover_t   deck_b_xo_{};
    AutoDjMixer           autodj_mixer_{};
    FftAnalyzer           fft_analyzer_{};

    mutable std::mutex    deck_mutex_;
    mutable std::mutex    telemetry_mutex_;
    AutoDjTelemetry       cached_telemetry_{};
    TrackDecoder          deck_a_;
    TrackDecoder          deck_b_;
    TrackDecoder          queue_next_decoder_;
    std::string           deck_a_filepath_;
    std::string           deck_b_filepath_;
    std::string           queue_next_filepath_;
    std::string           last_error_;

    ma_device*            ma_dev_              = nullptr;
    std::thread           dsp_thread_;
    std::atomic<bool>     worker_running_{false};
    std::atomic<bool>     has_hw_device_{false};

    std::atomic<bool>     playing_{false};
    std::atomic<bool>     target_playing_{false};
    std::atomic<bool>     pending_stop_reset_{false};
    std::atomic<float>    fade_gain_{0.0f};
    std::atomic<float>    volume_pct_{82.0f};
    std::atomic<float>    pan_balance_{0.0f};
    std::atomic<bool>     replaygain_enabled_{true};
    std::atomic<float>    replaygain_deck_a_db_{0.0f};
    std::atomic<float>    replaygain_deck_b_db_{0.0f};
    std::atomic<float>    replaygain_smoothed_linear_{1.0f};
    std::atomic<bool>     replaygain_snap_pending_{true};
    std::atomic<float>    crossfade_pos_{0.0f};
    std::atomic<bool>     crossfade_active_{false};
    std::atomic<bool>     autodj_enabled_{false};
    std::atomic<bool>     autodj_transition_completed_{false};
    std::atomic<bool>     gapless_enabled_{true};
    std::atomic<float>    standard_crossfade_sec_{0.0f};
    std::atomic<float>    queue_next_rg_db_{0.0f};
    std::atomic<bool>     queue_next_ready_{false};
    std::atomic<bool>     queue_next_promoted_{false};
    std::atomic<bool>     std_xfade_active_{false};
    double                std_xfade_elapsed_sec_ = 0.0;
    double                std_xfade_dur_sec_     = 0.0;
    std::atomic<bool>     deck_a_eof_draining_{false};
    std::atomic<double>   playback_pos_sec_{0.0};
    std::atomic<double>   track_duration_sec_{0.0};
    std::atomic<bool>     track_finished_{false};
};

} // namespace xcm
