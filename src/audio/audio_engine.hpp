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

struct ma_context;
struct ma_device;

namespace xcm {

namespace net { class LanMeshService; }

struct RemoteStreamTelemetry {
    bool     deck_a_remote       = false;
    bool     deck_a_buffering    = false;
    size_t   deck_a_cached_bytes = 0;
    uint64_t deck_a_total_bytes  = 0;
    bool     deck_b_remote       = false;
    bool     deck_b_ready        = false;
    size_t   deck_b_cached_bytes = 0;
    uint64_t deck_b_total_bytes  = 0;
};

struct Eq10Params {
    bool  enabled                         = true;
    float preamp_db                       = 0.0f;
    float band_gains_db[XCM_EQ_BAND_COUNT] = {0.0f};
};

class AudioEngine {
public:
    AudioEngine();
    ~AudioEngine();

    AudioEngine(const AudioEngine&) = delete;
    AudioEngine& operator=(const AudioEngine&) = delete;

    bool init_dsp_buffers(float sample_rate = 44100.0f);

    /**
     * Starts audio hardware output & DSP worker thread using either the passed
     * backend/latency settings or the last configured settings (0=PipeWire, 1=PulseAudio,
     * 2=ALSA Direct; latency clamped to 4..40 ms).
     * When `force_null_sink` is true (or if no audio hardware is available), runs the
     * drift-free 1x wall-clock software Null Audio Sink so playback, Gapless, Crossfade,
     * AutoDJ, and Live Radio Broadcast run at exact real-time speed without a soundcard.
     */
    bool start_device(int backend_idx = -1, int buffer_latency_ms = -1, bool force_null_sink = false);

    /**
     * Configures (and live-reopens if already running) the audio backend priority,
     * hardware period size, and software ring-buffer headroom without disrupting
     * open decoders or playback position.
     */
    bool reconfigure_output(int backend_idx, int buffer_latency_ms);

    void shutdown();

    /**
     * Binds or cleanly detaches the LAN Mesh service used to stream `xcm://peer/...` URIs.
     * Call detach_lan_service() before shutting down LanMeshService so all active remote
     * cache prefetch threads stop and join before LanMeshService is destroyed.
     */
    void set_lan_service(net::LanMeshService* svc) noexcept {
        lan_service_.store(svc, std::memory_order_release);
    }
    void detach_lan_service() noexcept;

    static uint32_t compute_period_size_frames(float sample_rate, int buffer_latency_ms) noexcept;
    static size_t   compute_target_queued_frames(float sample_rate,
                                                 int buffer_latency_ms,
                                                 size_t ring_capacity_frames) noexcept;

    int         requested_backend_idx() const noexcept { return requested_backend_idx_.load(std::memory_order_relaxed); }
    int         requested_latency_ms() const noexcept { return requested_latency_ms_.load(std::memory_order_relaxed); }
    uint32_t    configured_period_frames() const noexcept { return configured_period_frames_.load(std::memory_order_relaxed); }
    size_t      target_queued_frames() const noexcept { return target_queued_frames_.load(std::memory_order_relaxed); }
    bool        has_hw_device() const noexcept { return has_hw_device_.load(std::memory_order_acquire); }
    bool        is_null_sink() const noexcept { return !has_hw_device_.load(std::memory_order_acquire); }
    float       sample_rate() const noexcept { return sample_rate_; }
    std::string active_backend_name() const;

    /**
     * Local Speaker Mute (Track N2): mutes local speaker output with click-free smoothing
     * while keeping the Pre-EQ Live Radio broadcast tap and visualizers at full level.
     */
    void set_local_speakers_muted(bool muted) noexcept {
        local_speakers_muted_.store(muted, std::memory_order_relaxed);
    }
    bool is_local_speakers_muted() const noexcept {
        return local_speakers_muted_.load(std::memory_order_relaxed);
    }

    /**
     * Lock-free Pre-EQ Live Radio Broadcast Tap (post-AutoDJ, post-ReplayGain, pre-Master-EQ,
     * pre-Volume/Pan/Local-Mute). Hibernates with zero CPU when inactive.
     */
    void   set_broadcast_tap_active(bool active) noexcept;
    bool   is_broadcast_tap_active() const noexcept {
        return broadcast_tap_active_.load(std::memory_order_acquire);
    }
    size_t pop_broadcast_frames(float* out_interleaved_lr, size_t max_frames) noexcept;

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
     * When `prestage_in_cue_sec >= 0` on a remote LAN stream, pre-seeks and pre-stages
     * `prestage_window_sec` of audio into RemoteTrackCache OUTSIDE deck_mutex_ so AutoDJ
     * transition engagement hits RAM with zero network blocking.
     */
    bool load_deck_b(const std::string& filepath,
                     float nominal_bpm = 126.0f,
                     uint8_t camelot_key = 8,
                     double duration_hint_sec = 240.0,
                     double prestage_in_cue_sec = -1.0,
                     double prestage_window_sec = 6.0);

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
    bool  preload_next_queue_track(const std::string& filepath,
                                   float replaygain_db,
                                   double duration_hint_sec = 0.0);
    void  clear_next_queue_track();
    bool  consume_queue_next_promoted() noexcept {
        return queue_next_promoted_.exchange(false, std::memory_order_acq_rel);
    }
    bool  is_standard_crossfade_active() const noexcept {
        return std_xfade_active_.load(std::memory_order_relaxed);
    }

    // Remote LAN streaming telemetry & failover triggers (Milestone N1.3)
    bool is_remote_buffering() const noexcept {
        return remote_buffering_.load(std::memory_order_acquire);
    }
    bool consume_deck_a_stream_failed(double* out_failed_pos_sec = nullptr,
                                      std::string* out_failed_uri = nullptr);
    bool consume_deck_b_stream_failed() noexcept {
        return deck_b_stream_failed_.exchange(false, std::memory_order_acq_rel);
    }
    bool consume_queue_next_stream_failed() noexcept {
        return queue_next_stream_failed_.exchange(false, std::memory_order_acq_rel);
    }
    RemoteStreamTelemetry remote_stream_telemetry() const;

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
     * Lock-free thread-safe 10-Band Master Equalizer parameter controls.
     * UI writes atomic values and bumps eq_params_version_; DSP thread applies
     * biquad coefficient updates cleanly at block boundaries.
     */
    void       set_eq_enabled(bool enabled) noexcept;
    bool       is_eq_enabled() const noexcept;
    void       set_eq_preamp_db(float preamp_db) noexcept;
    float      eq_preamp_db() const noexcept;
    void       set_eq_band_gain(size_t band_idx, float gain_db) noexcept;
    float      eq_band_gain(size_t band_idx) const noexcept;
    void       set_eq_all(bool enabled, float preamp_db, const float bands_db[XCM_EQ_BAND_COUNT]) noexcept;
    Eq10Params eq_params() const noexcept;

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

    void  set_visualizer_active(bool active) noexcept { visualizer_active_.store(active, std::memory_order_relaxed); }
    bool  is_visualizer_active() const noexcept { return visualizer_active_.load(std::memory_order_relaxed); }

    const FftAnalyzer& fft_analyzer() const noexcept { return fft_analyzer_; }
    AudioStreamInfo    active_stream_info() const;
    std::string        last_error() const;
    float              current_fade_gain() const noexcept { return fade_gain_.load(std::memory_order_relaxed); }

private:
    bool open_hw_device_unlocked(int backend_idx, int buffer_latency_ms);
    void close_hw_device_unlocked();
    void request_master_ring_flush() noexcept;
    void sync_master_eq_on_dsp_thread() noexcept;
    void dsp_worker_loop();
    static void ma_data_callback(ma_device* pDevice, void* pOutput, const void* pInput, uint32_t frameCount);

    bool                  initialized_         = false;
    bool                  device_started_      = false;
    float                 sample_rate_         = 44100.0f;

    xcm_spsc_ring_t       master_ring_{};
    xcm_spsc_ring_t       visualizer_ring_{};
    xcm_spsc_ring_t       broadcast_ring_{};
    xcm_eq10_t            master_eq_{}; // DSP-thread owned (never mutated directly from UI thread)
    AutoDjMixer           autodj_mixer_{};
    FftAnalyzer           fft_analyzer_{};

    // Lock-free atomic Master EQ parameters synced at DSP block boundaries
    std::atomic<bool>     eq_enabled_{true};
    std::atomic<float>    eq_preamp_db_{0.0f};
    std::atomic<float>    eq_band_gains_db_[XCM_EQ_BAND_COUNT]{};
    std::atomic<uint32_t> eq_params_version_{0};
    uint32_t              applied_eq_version_  = 0;

    mutable std::mutex    device_mutex_;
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
    std::string           active_backend_name_{"None (Headless)"};

    ma_context*           ma_ctx_              = nullptr;
    ma_device*            ma_dev_              = nullptr;
    std::thread           dsp_thread_;
    std::atomic<bool>     worker_running_{false};
    std::atomic<bool>     has_hw_device_{false};
    std::atomic<bool>     forced_null_sink_{false};
    std::atomic<bool>     local_speakers_muted_{false};
    float                 local_mute_gain_     = 1.0f; // DSP-thread owned click-free mute ramp
    std::atomic<bool>     broadcast_tap_active_{false};
    std::atomic<int>      requested_backend_idx_{0};
    std::atomic<int>      requested_latency_ms_{12};
    std::atomic<uint32_t> configured_period_frames_{528};
    std::atomic<size_t>   target_queued_frames_{4224};
    std::atomic<uint64_t> stream_generation_{0};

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
    std::atomic<double>               playback_pos_sec_{0.0};
    std::atomic<double>               track_duration_sec_{0.0};
    std::atomic<bool>                 track_finished_{false};
    std::atomic<bool>                 visualizer_active_{true};

    // Milestone N1.3: Remote LAN streaming state & failover flags
    std::atomic<net::LanMeshService*> lan_service_{nullptr};
    std::atomic<bool>                 remote_buffering_{false};
    std::atomic<bool>                 deck_a_stream_failed_{false};
    std::atomic<double>               deck_a_failed_pos_sec_{0.0};
    std::string                       deck_a_failed_uri_;
    std::atomic<bool>                 deck_b_stream_failed_{false};
    std::atomic<bool>                 queue_next_stream_failed_{false};
};

} // namespace xcm
