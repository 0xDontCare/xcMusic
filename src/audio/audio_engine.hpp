#pragma once

#include "audio/decoder.hpp"
#include "dsp/dsp_primitives.h"
#include "dsp/fft_analyzer.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>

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

    double playback_pos_sec() const noexcept { return playback_pos_sec_.load(std::memory_order_relaxed); }
    double track_duration_sec() const noexcept { return track_duration_sec_.load(std::memory_order_relaxed); }
    bool   consume_track_finished() noexcept { return track_finished_.exchange(false, std::memory_order_acq_rel); }

    /**
     * Processes a single DSP mixing block (can be called directly in headless tests
     * or continuously by the background DSP Mixing Worker thread).
     */
    size_t render_dsp_block(size_t frame_count);

    /**
     * Drains visualizer SPSC ring buffer, runs FFTW3f, and updates UI spectrum & oscilloscope arrays.
     */
    bool update_visualizer(float out_bars_64[64],
                           float out_peaks_64[64],
                           float out_scope_256[256],
                           float smoothing,
                           double dt_sec);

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
    FftAnalyzer           fft_analyzer_{};

    mutable std::mutex    deck_mutex_;
    TrackDecoder          deck_a_;
    TrackDecoder          deck_b_;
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
    std::atomic<float>    crossfade_pos_{0.0f};
    std::atomic<bool>     crossfade_active_{false};
    std::atomic<double>   playback_pos_sec_{0.0};
    std::atomic<double>   track_duration_sec_{0.0};
    std::atomic<bool>     track_finished_{false};
};

} // namespace xcm
