#define MINIAUDIO_IMPLEMENTATION
#include <miniaudio.h>

#define STB_IMAGE_IMPLEMENTATION
#include <stb_image.h>

#include "audio/audio_engine.hpp"
#include "audio/remote_track_cache.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

namespace xcm {

AudioEngine::AudioEngine() {
    for (size_t b = 0; b < XCM_EQ_BAND_COUNT; ++b) {
        eq_band_gains_db_[b].store(0.0f, std::memory_order_relaxed);
    }
}

AudioEngine::~AudioEngine() {
    shutdown();
}

uint32_t AudioEngine::compute_period_size_frames(float sample_rate, int buffer_latency_ms) noexcept {
    const float sr = (sample_rate > 8000.0f) ? sample_rate : 44100.0f;
    const int clamped_ms = std::clamp(buffer_latency_ms, 4, 40);
    const double raw = static_cast<double>(sr) * (static_cast<double>(clamped_ms) / 1000.0);
    // Align to 16-frame boundary for SIMD/ALSA cleanliness while keeping latency accurate
    const uint32_t aligned = static_cast<uint32_t>(std::llround(raw / 16.0) * 16LL);
    return std::clamp<uint32_t>(aligned, 128u, 4096u);
}

size_t AudioEngine::compute_target_queued_frames(float sample_rate,
                                                 int buffer_latency_ms,
                                                 size_t ring_capacity_frames) noexcept {
    const uint32_t period = compute_period_size_frames(sample_rate, buffer_latency_ms);
    const size_t desired  = static_cast<size_t>(period) * 8u;
    const size_t max_safe = (ring_capacity_frames > 2048u) ? (ring_capacity_frames - 1024u) : ring_capacity_frames;
    return std::clamp<size_t>(desired, 2048u, std::max<size_t>(2048u, max_safe));
}

std::string AudioEngine::active_backend_name() const {
    std::lock_guard<std::mutex> lock(device_mutex_);
    return active_backend_name_;
}

void AudioEngine::ma_data_callback(ma_device* pDevice, void* pOutput, const void* /*pInput*/, uint32_t frameCount) {
    auto* engine = static_cast<AudioEngine*>(pDevice->pUserData);
    auto* out_f32 = static_cast<float*>(pOutput);
    if (!engine || !out_f32) {
        return;
    }

    size_t popped = xcm_spsc_pop(&engine->master_ring_, out_f32, frameCount);
    if (popped < frameCount) {
        std::memset(&out_f32[popped * 2], 0, (frameCount - popped) * 2 * sizeof(float));
    }
}

void AudioEngine::request_master_ring_flush() noexcept {
    stream_generation_.fetch_add(1, std::memory_order_acq_rel);
    if (has_hw_device_.load(std::memory_order_acquire)) {
        // Strict SPSC ownership: consumer (ma_data_callback) drains read_pos safely on next pop
        xcm_spsc_request_flush(&master_ring_);
    } else {
        // No RT consumer active (headless / software clock fallback)
        xcm_spsc_clear(&master_ring_);
    }
    if (broadcast_tap_active_.load(std::memory_order_acquire)) {
        xcm_spsc_request_flush(&broadcast_ring_);
    }
}

void AudioEngine::set_broadcast_tap_active(bool active) noexcept {
    const bool prev = broadcast_tap_active_.exchange(active, std::memory_order_acq_rel);
    if (prev != active && initialized_) {
        xcm_spsc_request_flush(&broadcast_ring_);
    }
}

size_t AudioEngine::pop_broadcast_frames(float* out_interleaved_lr, size_t max_frames) noexcept {
    if (!initialized_ || !out_interleaved_lr || max_frames == 0) {
        return 0;
    }
    return xcm_spsc_pop(&broadcast_ring_, out_interleaved_lr, max_frames);
}

void AudioEngine::sync_master_eq_on_dsp_thread() noexcept {
    const uint32_t ver = eq_params_version_.load(std::memory_order_acquire);
    if (ver == applied_eq_version_) {
        return;
    }
    master_eq_.enabled   = eq_enabled_.load(std::memory_order_relaxed);
    master_eq_.preamp_db = eq_preamp_db_.load(std::memory_order_relaxed);
    for (size_t b = 0; b < XCM_EQ_BAND_COUNT; ++b) {
        const float g = eq_band_gains_db_[b].load(std::memory_order_relaxed);
        if (std::fabs(g - master_eq_.band_gains_db[b]) > 1e-4f) {
            xcm_eq10_set_band_gain(&master_eq_, b, g);
        }
    }
    applied_eq_version_ = ver;
}

void AudioEngine::set_eq_enabled(bool enabled) noexcept {
    eq_enabled_.store(enabled, std::memory_order_relaxed);
    eq_params_version_.fetch_add(1, std::memory_order_release);
}

bool AudioEngine::is_eq_enabled() const noexcept {
    return eq_enabled_.load(std::memory_order_relaxed);
}

void AudioEngine::set_eq_preamp_db(float preamp_db) noexcept {
    if (!std::isfinite(preamp_db)) preamp_db = 0.0f;
    eq_preamp_db_.store(std::clamp(preamp_db, -12.0f, 12.0f), std::memory_order_relaxed);
    eq_params_version_.fetch_add(1, std::memory_order_release);
}

float AudioEngine::eq_preamp_db() const noexcept {
    return eq_preamp_db_.load(std::memory_order_relaxed);
}

void AudioEngine::set_eq_band_gain(size_t band_idx, float gain_db) noexcept {
    if (band_idx >= XCM_EQ_BAND_COUNT) return;
    if (!std::isfinite(gain_db)) gain_db = 0.0f;
    eq_band_gains_db_[band_idx].store(std::clamp(gain_db, -12.0f, 12.0f), std::memory_order_relaxed);
    eq_params_version_.fetch_add(1, std::memory_order_release);
}

float AudioEngine::eq_band_gain(size_t band_idx) const noexcept {
    if (band_idx >= XCM_EQ_BAND_COUNT) return 0.0f;
    return eq_band_gains_db_[band_idx].load(std::memory_order_relaxed);
}

void AudioEngine::set_eq_all(bool enabled, float preamp_db, const float bands_db[XCM_EQ_BAND_COUNT]) noexcept {
    eq_enabled_.store(enabled, std::memory_order_relaxed);
    if (!std::isfinite(preamp_db)) preamp_db = 0.0f;
    eq_preamp_db_.store(std::clamp(preamp_db, -12.0f, 12.0f), std::memory_order_relaxed);
    if (bands_db) {
        for (size_t b = 0; b < XCM_EQ_BAND_COUNT; ++b) {
            float g = std::isfinite(bands_db[b]) ? std::clamp(bands_db[b], -12.0f, 12.0f) : 0.0f;
            eq_band_gains_db_[b].store(g, std::memory_order_relaxed);
        }
    }
    eq_params_version_.fetch_add(1, std::memory_order_release);
}

Eq10Params AudioEngine::eq_params() const noexcept {
    Eq10Params out{};
    out.enabled   = eq_enabled_.load(std::memory_order_relaxed);
    out.preamp_db = eq_preamp_db_.load(std::memory_order_relaxed);
    for (size_t b = 0; b < XCM_EQ_BAND_COUNT; ++b) {
        out.band_gains_db[b] = eq_band_gains_db_[b].load(std::memory_order_relaxed);
    }
    return out;
}

bool AudioEngine::init_dsp_buffers(float sample_rate) {
    if (initialized_) {
        return true;
    }
    sample_rate_ = (sample_rate > 8000.0f) ? sample_rate : 44100.0f;

    if (!xcm_spsc_init(&master_ring_, 16384, 2)) {
        return false;
    }
    if (!xcm_spsc_init(&visualizer_ring_, 8192, 2)) {
        xcm_spsc_free(&master_ring_);
        return false;
    }
    if (!xcm_spsc_init(&broadcast_ring_, 32768, 2)) {
        xcm_spsc_free(&visualizer_ring_);
        xcm_spsc_free(&master_ring_);
        return false;
    }
    if (!fft_analyzer_.init(sample_rate_)) {
        xcm_spsc_free(&broadcast_ring_);
        xcm_spsc_free(&visualizer_ring_);
        xcm_spsc_free(&master_ring_);
        return false;
    }
    if (!autodj_mixer_.init(sample_rate_)) {
        fft_analyzer_.shutdown();
        xcm_spsc_free(&broadcast_ring_);
        xcm_spsc_free(&visualizer_ring_);
        xcm_spsc_free(&master_ring_);
        return false;
    }

    xcm_eq10_init(&master_eq_, sample_rate_);
    applied_eq_version_ = 0;
    eq_params_version_.fetch_add(1, std::memory_order_release);
    sync_master_eq_on_dsp_thread();

    const int cur_lat = requested_latency_ms_.load(std::memory_order_relaxed);
    configured_period_frames_.store(compute_period_size_frames(sample_rate_, cur_lat),
                                    std::memory_order_relaxed);
    target_queued_frames_.store(compute_target_queued_frames(sample_rate_, cur_lat, master_ring_.capacity_frames),
                                std::memory_order_relaxed);

    track_duration_sec_.store(0.0, std::memory_order_relaxed);
    fade_gain_.store(0.0f, std::memory_order_relaxed);
    initialized_ = true;
    return true;
}

bool AudioEngine::open_hw_device_unlocked(int backend_idx, int buffer_latency_ms) {
    const int clamped_backend = std::clamp(backend_idx, 0, 2);
    const int clamped_latency = std::clamp(buffer_latency_ms, 4, 40);
    const uint32_t period_frames = compute_period_size_frames(sample_rate_, clamped_latency);
    const size_t   queued_target = compute_target_queued_frames(sample_rate_, clamped_latency, master_ring_.capacity_frames);

    requested_backend_idx_.store(clamped_backend, std::memory_order_relaxed);
    requested_latency_ms_.store(clamped_latency, std::memory_order_relaxed);
    configured_period_frames_.store(period_frames, std::memory_order_relaxed);
    target_queued_frames_.store(queued_target, std::memory_order_relaxed);

#ifdef _WIN32
    // Backend priority order mapping Top Deck [Options] -> miniaudio Windows 7+ backends:
    //  0: WASAPI (wasapi -> dsound -> winmm)
    //  1: DirectSound (dsound -> wasapi -> winmm)
    //  2: WinMM (winmm -> dsound)
    ma_backend backend_list[3];
    ma_uint32  backend_count = 0;
    if (clamped_backend == 2) {
        backend_list[0] = ma_backend_winmm;
        backend_list[1] = ma_backend_dsound;
        backend_count   = 2;
    } else if (clamped_backend == 1) {
        backend_list[0] = ma_backend_dsound;
        backend_list[1] = ma_backend_wasapi;
        backend_list[2] = ma_backend_winmm;
        backend_count   = 3;
    } else {
        backend_list[0] = ma_backend_wasapi;
        backend_list[1] = ma_backend_dsound;
        backend_list[2] = ma_backend_winmm;
        backend_count   = 3;
    }
#else
    // Backend priority order mapping Top Deck [Options] -> miniaudio Linux backends:
    //  0: PipeWire (via pipewire-pulse / pulseaudio -> alsa -> jack)
    //  1: PulseAudio (pulseaudio -> alsa)
    //  2: ALSA Direct (alsa -> pulseaudio fallback if hw device is busy)
    ma_backend backend_list[3];
    ma_uint32  backend_count = 0;
    if (clamped_backend == 2) {
        backend_list[0] = ma_backend_alsa;
        backend_list[1] = ma_backend_pulseaudio;
        backend_count   = 2;
    } else if (clamped_backend == 1) {
        backend_list[0] = ma_backend_pulseaudio;
        backend_list[1] = ma_backend_alsa;
        backend_count   = 2;
    } else {
        backend_list[0] = ma_backend_pulseaudio;
        backend_list[1] = ma_backend_alsa;
        backend_list[2] = ma_backend_jack;
        backend_count   = 3;
    }
#endif

    ma_context_config ctx_cfg = ma_context_config_init();
    ctx_cfg.pulse.pApplicationName = "xcMusic";
    ctx_cfg.jack.pClientName       = "xcMusic";

    ma_ctx_ = new ma_context{};
    ma_result ctx_rc = ma_context_init(backend_list, backend_count, &ctx_cfg, ma_ctx_);
    if (ctx_rc != MA_SUCCESS) {
        // Fallback to miniaudio default backend enumeration
        ctx_rc = ma_context_init(nullptr, 0, &ctx_cfg, ma_ctx_);
    }
    if (ctx_rc != MA_SUCCESS) {
        delete ma_ctx_;
        ma_ctx_ = nullptr;
        active_backend_name_ = "Null Audio Sink (Auto Fallback)";
        has_hw_device_.store(false, std::memory_order_release);
        return false;
    }

    ma_dev_ = new ma_device{};
    ma_device_config dev_cfg = ma_device_config_init(ma_device_type_playback);
    dev_cfg.playback.format          = ma_format_f32;
    dev_cfg.playback.channels        = 2;
    dev_cfg.sampleRate               = static_cast<ma_uint32>(sample_rate_);
    dev_cfg.periodSizeInFrames       = period_frames;
    dev_cfg.periods                  = 3;
    dev_cfg.performanceProfile       = (clamped_latency <= 15)
                                           ? ma_performance_profile_low_latency
                                           : ma_performance_profile_conservative;
    dev_cfg.pulse.pStreamNamePlayback = "xcMusic Playback";
    dev_cfg.alsa.noMMap              = MA_FALSE;
    dev_cfg.dataCallback             = &AudioEngine::ma_data_callback;
    dev_cfg.pUserData                = this;

    if (ma_device_init(ma_ctx_, &dev_cfg, ma_dev_) == MA_SUCCESS) {
        if (ma_device_start(ma_dev_) == MA_SUCCESS) {
            const char* bname = ma_get_backend_name(ma_ctx_->backend);
            active_backend_name_ = bname ? bname : "Unknown";
            has_hw_device_.store(true, std::memory_order_release);
            return true;
        }
        ma_device_uninit(ma_dev_);
    }

    delete ma_dev_;
    ma_dev_ = nullptr;
    ma_context_uninit(ma_ctx_);
    delete ma_ctx_;
    ma_ctx_ = nullptr;
    active_backend_name_ = "Null Audio Sink (Auto Fallback)";
    has_hw_device_.store(false, std::memory_order_release);
    return false;
}

void AudioEngine::close_hw_device_unlocked() {
    has_hw_device_.store(false, std::memory_order_release);
    if (ma_dev_) {
        ma_device_uninit(ma_dev_);
        delete ma_dev_;
        ma_dev_ = nullptr;
    }
    if (ma_ctx_) {
        ma_context_uninit(ma_ctx_);
        delete ma_ctx_;
        ma_ctx_ = nullptr;
    }
    active_backend_name_ = "Null Audio Sink (Software Clock)";
}

bool AudioEngine::start_device(int backend_idx, int buffer_latency_ms, bool force_null_sink) {
    std::lock_guard<std::mutex> dlock(device_mutex_);
    if (!initialized_ && !init_dsp_buffers(44100.0f)) {
        return false;
    }
    const int use_backend = (backend_idx >= 0)
                                ? std::clamp(backend_idx, 0, 2)
                                : requested_backend_idx_.load(std::memory_order_relaxed);
    const int use_latency = (buffer_latency_ms > 0)
                                ? std::clamp(buffer_latency_ms, 4, 40)
                                : requested_latency_ms_.load(std::memory_order_relaxed);

    if (device_started_) {
        return true;
    }

    forced_null_sink_.store(force_null_sink, std::memory_order_release);
    if (force_null_sink) {
        requested_backend_idx_.store(use_backend, std::memory_order_relaxed);
        requested_latency_ms_.store(use_latency, std::memory_order_relaxed);
        has_hw_device_.store(false, std::memory_order_release);
        active_backend_name_ = "Null Audio Sink (Software Clock)";
    } else {
        open_hw_device_unlocked(use_backend, use_latency);
    }

    worker_running_.store(true, std::memory_order_release);
    dsp_thread_ = std::thread(&AudioEngine::dsp_worker_loop, this);
    device_started_ = true;
    return true;
}

bool AudioEngine::reconfigure_output(int backend_idx, int buffer_latency_ms) {
    std::lock_guard<std::mutex> dlock(device_mutex_);
    const int clamped_backend = std::clamp(backend_idx, 0, 2);
    const int clamped_latency = std::clamp(buffer_latency_ms, 4, 40);

    const uint32_t new_period = compute_period_size_frames(sample_rate_, clamped_latency);
    const size_t   ring_cap   = initialized_ ? master_ring_.capacity_frames : 16384u;
    const size_t   new_target = compute_target_queued_frames(sample_rate_, clamped_latency, ring_cap);

    const bool unchanged = (clamped_backend == requested_backend_idx_.load(std::memory_order_relaxed) &&
                            clamped_latency == requested_latency_ms_.load(std::memory_order_relaxed));

    requested_backend_idx_.store(clamped_backend, std::memory_order_relaxed);
    requested_latency_ms_.store(clamped_latency, std::memory_order_relaxed);
    configured_period_frames_.store(new_period, std::memory_order_relaxed);
    target_queued_frames_.store(new_target, std::memory_order_relaxed);

    if (unchanged || !device_started_ || forced_null_sink_.load(std::memory_order_acquire)) {
        return true;
    }

    // Safely stop DSP worker & close old hardware device before reopening with new config
    worker_running_.store(false, std::memory_order_release);
    if (dsp_thread_.joinable()) {
        dsp_thread_.join();
    }
    close_hw_device_unlocked();

    // Neither producer nor consumer is running here — safe to reset master_ring_ directly
    xcm_spsc_clear(&master_ring_);

    open_hw_device_unlocked(clamped_backend, clamped_latency);

    // Apply click-free fade-in when resuming audio output on the new device
    if (target_playing_.load(std::memory_order_relaxed)) {
        fade_gain_.store(0.0f, std::memory_order_relaxed);
    }

    worker_running_.store(true, std::memory_order_release);
    dsp_thread_ = std::thread(&AudioEngine::dsp_worker_loop, this);
    return true;
}

void AudioEngine::shutdown() {
    std::lock_guard<std::mutex> dlock(device_mutex_);
    worker_running_.store(false, std::memory_order_release);
    if (dsp_thread_.joinable()) {
        dsp_thread_.join();
    }

    close_hw_device_unlocked();
    device_started_ = false;

    if (initialized_) {
        std::lock_guard<std::mutex> lock(deck_mutex_);
        deck_a_.close();
        deck_b_.close();
        queue_next_decoder_.close();
        queue_next_filepath_.clear();
        queue_next_ready_.store(false, std::memory_order_relaxed);
        queue_next_promoted_.store(false, std::memory_order_relaxed);
        std_xfade_active_.store(false, std::memory_order_relaxed);
        std_xfade_elapsed_sec_ = 0.0;
        std_xfade_dur_sec_     = 0.0;
        deck_a_eof_draining_.store(false, std::memory_order_relaxed);
        autodj_mixer_.shutdown();
        fft_analyzer_.shutdown();
        xcm_spsc_free(&broadcast_ring_);
        xcm_spsc_free(&visualizer_ring_);
        xcm_spsc_free(&master_ring_);
        initialized_ = false;
    }
}

void AudioEngine::detach_lan_service() noexcept {
    lan_service_.store(nullptr, std::memory_order_release);
    std::lock_guard<std::mutex> lock(deck_mutex_);
    if (deck_a_.is_remote()) {
        target_playing_.store(false, std::memory_order_release);
        playing_.store(false, std::memory_order_release);
        fade_gain_.store(0.0f, std::memory_order_relaxed);
        deck_a_.close();
        deck_a_filepath_.clear();
        request_master_ring_flush();
    }
    if (deck_b_.is_remote()) {
        deck_b_.close();
        deck_b_filepath_.clear();
    }
    if (queue_next_decoder_.is_remote()) {
        queue_next_decoder_.close();
        queue_next_filepath_.clear();
        queue_next_ready_.store(false, std::memory_order_release);
        std_xfade_active_.store(false, std::memory_order_release);
        std_xfade_elapsed_sec_ = 0.0;
        std_xfade_dur_sec_     = 0.0;
    }
    remote_buffering_.store(false, std::memory_order_release);
    deck_a_stream_failed_.store(false, std::memory_order_release);
    deck_a_failed_uri_.clear();
    deck_b_stream_failed_.store(false, std::memory_order_release);
    queue_next_stream_failed_.store(false, std::memory_order_release);
}

bool AudioEngine::consume_deck_a_stream_failed(double* out_failed_pos_sec,
                                               std::string* out_failed_uri) {
    if (!deck_a_stream_failed_.exchange(false, std::memory_order_acq_rel)) {
        return false;
    }
    if (out_failed_pos_sec) {
        *out_failed_pos_sec = deck_a_failed_pos_sec_.load(std::memory_order_relaxed);
    }
    if (out_failed_uri) {
        std::lock_guard<std::mutex> lock(deck_mutex_);
        *out_failed_uri = deck_a_failed_uri_;
    }
    return true;
}

RemoteStreamTelemetry AudioEngine::remote_stream_telemetry() const {
    RemoteStreamTelemetry out{};
    std::lock_guard<std::mutex> lock(deck_mutex_);
    if (auto ca = deck_a_.remote_cache()) {
        const RemoteCacheStats st = ca->stats();
        out.deck_a_remote       = true;
        out.deck_a_buffering    = remote_buffering_.load(std::memory_order_acquire);
        out.deck_a_cached_bytes = st.cached_bytes;
        out.deck_a_total_bytes  = st.total_size_bytes;
    }
    if (auto cb = deck_b_.remote_cache()) {
        const RemoteCacheStats st = cb->stats();
        out.deck_b_remote       = true;
        out.deck_b_ready        = deck_b_.is_remote_ready_for_dsp();
        out.deck_b_cached_bytes = st.cached_bytes;
        out.deck_b_total_bytes  = st.total_size_bytes;
    }
    return out;
}

bool AudioEngine::load_track(const std::string& filepath,
                             float nominal_bpm,
                             uint8_t /*camelot_key*/,
                             double duration_hint_sec,
                             bool auto_play) {
    // Open and pre-stage remote/local decoder outside deck_mutex_ so active DSP rendering
    // never blocks on network handshakes or disk header probing
    TrackDecoder temp_decoder;
    const bool ok = temp_decoder.open_uri(
        filepath, lan_service_.load(std::memory_order_acquire),
        static_cast<uint32_t>(sample_rate_), duration_hint_sec);
    if (ok && temp_decoder.is_remote()) {
        temp_decoder.prestage_for_second(0.0, 4.0, 5000);
    }

    std::lock_guard<std::mutex> lock(deck_mutex_);
    if (!ok) {
        last_error_ = temp_decoder.last_error();
        target_playing_.store(false, std::memory_order_release);
        playing_.store(false, std::memory_order_release);
        fade_gain_.store(0.0f, std::memory_order_relaxed);
        track_duration_sec_.store(0.0, std::memory_order_relaxed);
        playback_pos_sec_.store(0.0, std::memory_order_relaxed);
        remote_buffering_.store(false, std::memory_order_release);
        return false;
    }

    deck_a_.close();
    deck_a_ = std::move(temp_decoder);
    last_error_.clear();
    deck_a_filepath_ = filepath;
    queue_next_decoder_.close();
    queue_next_filepath_.clear();
    queue_next_ready_.store(false, std::memory_order_release);
    queue_next_promoted_.store(false, std::memory_order_release);
    std_xfade_active_.store(false, std::memory_order_release);
    std_xfade_elapsed_sec_ = 0.0;
    std_xfade_dur_sec_     = 0.0;
    deck_a_eof_draining_.store(false, std::memory_order_release);
    remote_buffering_.store(false, std::memory_order_release);
    deck_a_stream_failed_.store(false, std::memory_order_release);
    deck_b_stream_failed_.store(false, std::memory_order_release);
    queue_next_stream_failed_.store(false, std::memory_order_release);
    autodj_mixer_.reset();
    autodj_mixer_.set_deck_a_grid(nominal_bpm, {}, {});
    {
        std::lock_guard<std::mutex> tlock(telemetry_mutex_);
        cached_telemetry_ = autodj_mixer_.telemetry();
    }
    request_master_ring_flush();
    playback_pos_sec_.store(0.0, std::memory_order_relaxed);
    track_duration_sec_.store(deck_a_.duration_sec(), std::memory_order_relaxed);
    track_finished_.store(false, std::memory_order_release);
    autodj_transition_completed_.store(false, std::memory_order_release);
    pending_stop_reset_.store(false, std::memory_order_relaxed);
    replaygain_snap_pending_.store(true, std::memory_order_release);

    // Start from 0 gain so Play ramps smoothly over ~22 ms
    fade_gain_.store(0.0f, std::memory_order_relaxed);
    target_playing_.store(auto_play, std::memory_order_release);
    playing_.store(auto_play, std::memory_order_release);
    return true;
}

bool AudioEngine::load_deck_b(const std::string& filepath,
                              float nominal_bpm,
                              uint8_t /*camelot_key*/,
                              double duration_hint_sec,
                              double prestage_in_cue_sec,
                              double prestage_window_sec) {
    // Open and pre-stage Deck B (including remote HTTP 206 in_cue + T2 loop region) OUTSIDE
    // deck_mutex_ so active real-time DSP rendering on Deck A never blocks on disk or LAN I/O
    TrackDecoder temp_decoder;
    const bool ok = temp_decoder.open_uri(
        filepath, lan_service_.load(std::memory_order_acquire),
        static_cast<uint32_t>(sample_rate_), duration_hint_sec);
    if (!ok) {
        return false;
    }
    if (temp_decoder.is_remote()) {
        const double stage_sec = (prestage_in_cue_sec >= 0.0) ? prestage_in_cue_sec : 0.0;
        const double stage_win = std::clamp(prestage_window_sec, 2.0, 12.0);
        if (!temp_decoder.prestage_for_second(stage_sec, stage_win, 6000) &&
            temp_decoder.is_remote_stream_failed()) {
            return false;
        }
    }

    std::lock_guard<std::mutex> lock(deck_mutex_);
    deck_b_.close();
    deck_b_ = std::move(temp_decoder);
    deck_b_filepath_ = filepath;
    deck_b_stream_failed_.store(false, std::memory_order_release);
    autodj_mixer_.set_deck_b_grid(nominal_bpm, {}, {});
    {
        std::lock_guard<std::mutex> tlock(telemetry_mutex_);
        cached_telemetry_ = autodj_mixer_.telemetry();
    }
    return true;
}

void AudioEngine::set_deck_a_beat_grid(float nominal_bpm,
                                       const std::vector<double>& beats,
                                       const std::vector<uint8_t>& downbeats) {
    std::lock_guard<std::mutex> lock(deck_mutex_);
    autodj_mixer_.set_deck_a_grid(nominal_bpm, beats, downbeats);
    std::lock_guard<std::mutex> tlock(telemetry_mutex_);
    cached_telemetry_ = autodj_mixer_.telemetry();
}

void AudioEngine::set_deck_b_beat_grid(float nominal_bpm,
                                       const std::vector<double>& beats,
                                       const std::vector<uint8_t>& downbeats) {
    std::lock_guard<std::mutex> lock(deck_mutex_);
    autodj_mixer_.set_deck_b_grid(nominal_bpm, beats, downbeats);
    std::lock_guard<std::mutex> tlock(telemetry_mutex_);
    cached_telemetry_ = autodj_mixer_.telemetry();
}

void AudioEngine::schedule_autodj_transition(const TransitionCommand& cmd, bool engage_immediately) {
    std::lock_guard<std::mutex> lock(deck_mutex_);
    autodj_mixer_.schedule_transition(cmd, deck_b_, engage_immediately);
    std::lock_guard<std::mutex> tlock(telemetry_mutex_);
    cached_telemetry_ = autodj_mixer_.telemetry();
}

void AudioEngine::trigger_autodj_transition_now(TransitionTemplateId fallback_tpl) {
    std::lock_guard<std::mutex> lock(deck_mutex_);
    autodj_enabled_.store(true, std::memory_order_relaxed);
    autodj_mixer_.trigger_transition_now(deck_a_, deck_b_, fallback_tpl);
    std::lock_guard<std::mutex> tlock(telemetry_mutex_);
    cached_telemetry_ = autodj_mixer_.telemetry();
}

void AudioEngine::set_autodj_manual_override(TransitionTemplateId tpl, float progress_0_to_1, bool active) {
    std::lock_guard<std::mutex> lock(deck_mutex_);
    crossfade_pos_.store(std::clamp(progress_0_to_1, 0.0f, 1.0f), std::memory_order_relaxed);
    crossfade_active_.store(active, std::memory_order_relaxed);
    autodj_mixer_.set_manual_override(tpl, progress_0_to_1, active);
    std::lock_guard<std::mutex> tlock(telemetry_mutex_);
    cached_telemetry_ = autodj_mixer_.telemetry();
}

bool AudioEngine::skip_to_autodj_out_cue() {
    std::lock_guard<std::mutex> lock(deck_mutex_);
    if (!autodj_enabled_.load(std::memory_order_relaxed) || !deck_a_.is_open() || !deck_b_.is_open()) {
        return false;
    }

    bool promote_now = false;
    if (!autodj_mixer_.skip_to_out_cue_and_engage(deck_a_, deck_b_, promote_now)) {
        return false;
    }

    request_master_ring_flush();
    deck_a_eof_draining_.store(false, std::memory_order_release);
    track_finished_.store(false, std::memory_order_release);
    pending_stop_reset_.store(false, std::memory_order_relaxed);

    if (promote_now) {
        deck_a_.close();
        deck_a_ = std::move(deck_b_);
        deck_a_filepath_ = std::move(deck_b_filepath_);
        deck_b_filepath_.clear();
        replaygain_deck_a_db_.store(replaygain_deck_b_db_.load(std::memory_order_relaxed),
                                    std::memory_order_relaxed);
        autodj_mixer_.on_deck_b_promoted_to_a();
        track_duration_sec_.store(deck_a_.duration_sec(), std::memory_order_relaxed);
        playback_pos_sec_.store(deck_a_.current_time_sec(), std::memory_order_relaxed);
        crossfade_pos_.store(0.0f, std::memory_order_relaxed);
        crossfade_active_.store(false, std::memory_order_relaxed);
        autodj_transition_completed_.store(true, std::memory_order_release);
    } else {
        playback_pos_sec_.store(autodj_mixer_.telemetry().deck_a_pos_sec, std::memory_order_relaxed);
        // Smooth ~22 ms micro fade-in across the out_cue jump to prevent seek clicks
        fade_gain_.store(0.0f, std::memory_order_relaxed);
    }

    {
        std::lock_guard<std::mutex> tlock(telemetry_mutex_);
        cached_telemetry_ = autodj_mixer_.telemetry();
    }

    target_playing_.store(true, std::memory_order_release);
    playing_.store(true, std::memory_order_release);
    return true;
}

void AudioEngine::set_standard_crossfade_sec(float seconds) noexcept {
    if (!std::isfinite(seconds)) seconds = 0.0f;
    standard_crossfade_sec_.store(std::clamp(seconds, 0.0f, 12.0f), std::memory_order_relaxed);
}

bool AudioEngine::preload_next_queue_track(const std::string& filepath,
                                           float replaygain_db,
                                           double duration_hint_sec) {
    if (filepath.empty()) {
        clear_next_queue_track();
        return false;
    }

    // Open & pre-stage next track header (and opening remote chunks) outside deck_mutex_
    // so active playback DSP never stalls on disk or LAN I/O
    TrackDecoder temp_decoder;
    if (!temp_decoder.open_uri(filepath, lan_service_.load(std::memory_order_acquire),
                               static_cast<uint32_t>(sample_rate_), duration_hint_sec)) {
        return false;
    }
    if (temp_decoder.is_remote()) {
        if (!temp_decoder.prestage_for_second(0.0, 5.0, 5000) &&
            temp_decoder.is_remote_stream_failed()) {
            return false;
        }
    }

    std::lock_guard<std::mutex> lock(deck_mutex_);
    if (std_xfade_active_.load(std::memory_order_relaxed)) {
        // Never swap out a preloaded track while an equal-power standard crossfade is actively reading it
        return false;
    }
    queue_next_decoder_.close();
    queue_next_decoder_ = std::move(temp_decoder);
    queue_next_filepath_ = filepath;
    queue_next_stream_failed_.store(false, std::memory_order_release);
    if (!std::isfinite(replaygain_db)) replaygain_db = 0.0f;
    queue_next_rg_db_.store(std::clamp(replaygain_db, -24.0f, 18.0f), std::memory_order_relaxed);
    queue_next_ready_.store(true, std::memory_order_release);
    return true;
}

void AudioEngine::clear_next_queue_track() {
    std::lock_guard<std::mutex> lock(deck_mutex_);
    queue_next_decoder_.close();
    queue_next_filepath_.clear();
    queue_next_ready_.store(false, std::memory_order_release);
    std_xfade_active_.store(false, std::memory_order_release);
    std_xfade_elapsed_sec_ = 0.0;
    std_xfade_dur_sec_     = 0.0;
}

AutoDjTelemetry AudioEngine::autodj_telemetry() const {
    std::lock_guard<std::mutex> tlock(telemetry_mutex_);
    return cached_telemetry_;
}

void AudioEngine::set_playing(bool play) {
    if (play && (track_finished_.load(std::memory_order_acquire) ||
                 deck_a_eof_draining_.load(std::memory_order_acquire) ||
                 deck_a_stream_failed_.load(std::memory_order_acquire))) {
        // Never re-wake an already-exhausted EOF or failed remote deck before UI loads next/failover
        return;
    }
    bool prev_target = target_playing_.exchange(play, std::memory_order_acq_rel);
    if (play) {
        pending_stop_reset_.store(false, std::memory_order_relaxed);
        playing_.store(true, std::memory_order_release);
    } else if (prev_target && !device_started_) {
        // In synchronous headless mode without worker thread, update playing_ when faded
        playing_.store(false, std::memory_order_release);
    }
}

void AudioEngine::stop() {
    target_playing_.store(false, std::memory_order_release);
    playback_pos_sec_.store(0.0, std::memory_order_relaxed);
    deck_a_eof_draining_.store(false, std::memory_order_release);
    track_finished_.store(false, std::memory_order_release);
    remote_buffering_.store(false, std::memory_order_release);
    deck_a_stream_failed_.store(false, std::memory_order_release);

    if (device_started_ && playing_.load(std::memory_order_relaxed) &&
        fade_gain_.load(std::memory_order_relaxed) > 0.01f) {
        // Let the DSP worker ramp gain down to 0 over ~22 ms and then rewind Deck A
        pending_stop_reset_.store(true, std::memory_order_release);
        return;
    }

    playing_.store(false, std::memory_order_release);
    fade_gain_.store(0.0f, std::memory_order_relaxed);
    pending_stop_reset_.store(false, std::memory_order_relaxed);
    std::lock_guard<std::mutex> lock(deck_mutex_);
    deck_a_.seek_to_second(0.0);
    queue_next_decoder_.close();
    queue_next_filepath_.clear();
    queue_next_ready_.store(false, std::memory_order_release);
    queue_next_promoted_.store(false, std::memory_order_release);
    std_xfade_active_.store(false, std::memory_order_release);
    std_xfade_elapsed_sec_ = 0.0;
    std_xfade_dur_sec_     = 0.0;
    request_master_ring_flush();
}

void AudioEngine::seek(double position_sec) {
    std::lock_guard<std::mutex> lock(deck_mutex_);
    deck_a_.seek_to_second(position_sec);
    remote_buffering_.store(false, std::memory_order_release);
    if (deck_a_.is_remote() && deck_a_.is_remote_stream_failed()) {
        last_error_        = deck_a_.remote_error();
        deck_a_failed_uri_ = deck_a_filepath_;
        deck_a_failed_pos_sec_.store(std::max(0.0, position_sec), std::memory_order_relaxed);
        deck_a_stream_failed_.store(true, std::memory_order_release);
    }
    deck_a_eof_draining_.store(false, std::memory_order_release);
    track_finished_.store(false, std::memory_order_release);
    if (std_xfade_active_.load(std::memory_order_relaxed)) {
        std_xfade_active_.store(false, std::memory_order_release);
        std_xfade_elapsed_sec_ = 0.0;
        std_xfade_dur_sec_     = 0.0;
        if (queue_next_decoder_.is_open()) {
            queue_next_decoder_.seek_to_second(0.0);
        }
    }
    request_master_ring_flush();
    playback_pos_sec_.store(deck_a_.current_time_sec(), std::memory_order_relaxed);
}

void AudioEngine::set_volume_pan(float volume_pct, float pan_balance) noexcept {
    volume_pct_.store(volume_pct, std::memory_order_relaxed);
    pan_balance_.store(pan_balance, std::memory_order_relaxed);
}

void AudioEngine::set_crossfade(float progress_0_to_1, bool active) noexcept {
    crossfade_pos_.store(std::clamp(progress_0_to_1, 0.0f, 1.0f), std::memory_order_relaxed);
    crossfade_active_.store(active, std::memory_order_relaxed);
}

void AudioEngine::set_replaygain_enabled(bool enabled) noexcept {
    replaygain_enabled_.store(enabled, std::memory_order_relaxed);
}

void AudioEngine::set_deck_a_replaygain_db(float gain_db) noexcept {
    if (!std::isfinite(gain_db)) gain_db = 0.0f;
    replaygain_deck_a_db_.store(std::clamp(gain_db, -24.0f, 18.0f), std::memory_order_relaxed);
}

void AudioEngine::set_deck_b_replaygain_db(float gain_db) noexcept {
    if (!std::isfinite(gain_db)) gain_db = 0.0f;
    replaygain_deck_b_db_.store(std::clamp(gain_db, -24.0f, 18.0f), std::memory_order_relaxed);
}

bool AudioEngine::suspend_file_if_open(const std::string& filepath, double& out_pos_sec, bool& out_was_playing) {
    out_pos_sec     = 0.0;
    out_was_playing = false;
    if (filepath.empty()) return false;

    std::lock_guard<std::mutex> lock(deck_mutex_);
    if (deck_b_.is_open() && deck_b_filepath_ == filepath) {
        deck_b_.close();
        deck_b_filepath_.clear();
    }
    if (queue_next_decoder_.is_open() && queue_next_filepath_ == filepath) {
        queue_next_decoder_.close();
        queue_next_filepath_.clear();
        queue_next_ready_.store(false, std::memory_order_release);
        std_xfade_active_.store(false, std::memory_order_release);
        std_xfade_elapsed_sec_ = 0.0;
        std_xfade_dur_sec_     = 0.0;
    }
    if (deck_a_.is_open() && deck_a_filepath_ == filepath) {
        out_pos_sec     = deck_a_.current_time_sec();
        out_was_playing = target_playing_.load(std::memory_order_relaxed);
        target_playing_.store(false, std::memory_order_release);
        playing_.store(false, std::memory_order_release);
        deck_a_.close();
        request_master_ring_flush();
        return true;
    }
    return false;
}

void AudioEngine::resume_file_after_write(const std::string& filepath,
                                          double pos_sec,
                                          bool was_playing,
                                          float nominal_bpm,
                                          uint8_t camelot_key,
                                          double duration_hint_sec,
                                          float replaygain_db) {
    set_deck_a_replaygain_db(replaygain_db);
    if (load_track(filepath, nominal_bpm, camelot_key, duration_hint_sec, was_playing)) {
        if (pos_sec > 0.05) {
            seek(pos_sec);
        }
        set_playing(was_playing);
    }
}

AudioStreamInfo AudioEngine::active_stream_info() const {
    std::lock_guard<std::mutex> lock(deck_mutex_);
    return deck_a_.stream_info();
}

std::string AudioEngine::last_error() const {
    std::lock_guard<std::mutex> lock(deck_mutex_);
    return last_error_;
}

size_t AudioEngine::render_dsp_block(size_t frame_count) {
    if (!initialized_ || frame_count == 0) {
        return 0;
    }

    constexpr size_t kMaxBlock = 512;
    size_t n = std::min(frame_count, kMaxBlock);
    float buf_a[kMaxBlock * 2] = {0.0f};

    size_t got_a = 0;
    uint64_t block_gen = 0;
    {
        std::lock_guard<std::mutex> lock(deck_mutex_);
        block_gen = stream_generation_.load(std::memory_order_acquire);
        if (!deck_a_.is_open()) {
            playing_.store(false, std::memory_order_release);
            remote_buffering_.store(false, std::memory_order_release);
            return 0;
        }

        // Strict RT-safety guard: codec callbacks invoked during render_dsp_block()
        // must NEVER wait on condition variables or network sockets.
        RemoteTrackCache::ScopedDspNonBlocking guard_a(deck_a_.remote_cache().get(), true);
        RemoteTrackCache::ScopedDspNonBlocking guard_b(deck_b_.remote_cache().get(), true);
        RemoteTrackCache::ScopedDspNonBlocking guard_q(queue_next_decoder_.remote_cache().get(), true);

        // Hard remote stream failure checks (trigger clean multi-source failover on UI thread)
        if (deck_a_.is_remote() && deck_a_.is_remote_stream_failed()) {
            last_error_        = deck_a_.remote_error();
            deck_a_failed_uri_ = deck_a_filepath_;
            deck_a_failed_pos_sec_.store(playback_pos_sec_.load(std::memory_order_relaxed),
                                         std::memory_order_relaxed);
            deck_a_stream_failed_.store(true, std::memory_order_release);
            remote_buffering_.store(false, std::memory_order_release);
            playing_.store(false, std::memory_order_release);
            target_playing_.store(false, std::memory_order_release);
            fade_gain_.store(0.0f, std::memory_order_relaxed);
            return 0;
        }
        if (deck_b_.is_remote() && deck_b_.is_remote_stream_failed()) {
            deck_b_.close();
            deck_b_filepath_.clear();
            deck_b_stream_failed_.store(true, std::memory_order_release);
        }
        if (queue_next_decoder_.is_remote() && queue_next_decoder_.is_remote_stream_failed()) {
            queue_next_decoder_.close();
            queue_next_filepath_.clear();
            queue_next_ready_.store(false, std::memory_order_release);
            std_xfade_active_.store(false, std::memory_order_release);
            std_xfade_elapsed_sec_ = 0.0;
            std_xfade_dur_sec_     = 0.0;
            queue_next_stream_failed_.store(true, std::memory_order_release);
        }

        const bool  adj_on      = autodj_enabled_.load(std::memory_order_relaxed);
        const bool  xfade_on    = crossfade_active_.load(std::memory_order_relaxed);
        const bool  gapless_on  = gapless_enabled_.load(std::memory_order_relaxed);
        const float std_xf_sec  = standard_crossfade_sec_.load(std::memory_order_relaxed);
        bool        rg_applied  = false;
        AutoDjTelemetry cur_tel{};

        constexpr size_t kDspReadyBytes = 128u * 1024u;

        auto finalize_eof_or_drain = [&]() -> size_t {
            if (deck_a_.is_remote() && deck_a_.is_remote_stream_failed()) {
                last_error_        = deck_a_.remote_error();
                deck_a_failed_uri_ = deck_a_filepath_;
                deck_a_failed_pos_sec_.store(playback_pos_sec_.load(std::memory_order_relaxed),
                                             std::memory_order_relaxed);
                deck_a_stream_failed_.store(true, std::memory_order_release);
                remote_buffering_.store(false, std::memory_order_release);
                playing_.store(false, std::memory_order_release);
                target_playing_.store(false, std::memory_order_release);
                fade_gain_.store(0.0f, std::memory_order_relaxed);
                return 0;
            }
            if (has_hw_device_.load(std::memory_order_relaxed) &&
                xcm_spsc_available_read(&master_ring_) > 0) {
                deck_a_eof_draining_.store(true, std::memory_order_release);
                return 0;
            }
            deck_a_eof_draining_.store(false, std::memory_order_release);
            track_finished_.store(true, std::memory_order_release);
            playing_.store(false, std::memory_order_release);
            target_playing_.store(false, std::memory_order_release);
            fade_gain_.store(0.0f, std::memory_order_relaxed);
            return 0;
        };

        auto promote_queue_next_to_a = [&]() {
            deck_a_.close();
            deck_a_ = std::move(queue_next_decoder_);
            deck_a_filepath_ = std::move(queue_next_filepath_);
            queue_next_filepath_.clear();
            queue_next_ready_.store(false, std::memory_order_release);
            replaygain_deck_a_db_.store(queue_next_rg_db_.load(std::memory_order_relaxed),
                                        std::memory_order_relaxed);
            autodj_mixer_.reset();
            track_duration_sec_.store(deck_a_.duration_sec(), std::memory_order_relaxed);
            playback_pos_sec_.store(deck_a_.current_time_sec(), std::memory_order_relaxed);
            std_xfade_active_.store(false, std::memory_order_release);
            std_xfade_elapsed_sec_ = 0.0;
            std_xfade_dur_sec_     = 0.0;
            deck_a_eof_draining_.store(false, std::memory_order_release);
            queue_next_promoted_.store(true, std::memory_order_release);
        };

        if (adj_on || xfade_on || autodj_mixer_.is_post_glide_busy()) {
            // AutoDJ / Manual Dual-Deck path — standard crossfade is strictly disabled here
            if (std_xfade_active_.load(std::memory_order_relaxed)) {
                std_xfade_active_.store(false, std::memory_order_release);
                std_xfade_elapsed_sec_ = 0.0;
                std_xfade_dur_sec_     = 0.0;
            }

            // Non-blocking RAM readiness gate for remote Deck A & Deck B before touching codecs
            const AutoDjTelemetry pre_tel = autodj_mixer_.telemetry();
            const bool approaching_out_cue =
                pre_tel.transition_scheduled &&
                (pre_tel.out_cue_sec > 0.0) &&
                (deck_a_.current_time_sec() + 0.50 >= pre_tel.out_cue_sec);
            const size_t need_a = approaching_out_cue ? (256u * 1024u) : kDspReadyBytes;
            const bool need_b_now =
                deck_b_.is_open() && deck_b_.is_remote() &&
                (pre_tel.transition_active || xfade_on || approaching_out_cue);

            if ((deck_a_.is_remote() && !deck_a_.is_remote_ready_for_dsp(need_a)) ||
                (need_b_now && !deck_b_.is_remote_ready_for_dsp(kDspReadyBytes))) {
                remote_buffering_.store(true, std::memory_order_release);
                return 0;
            }
            remote_buffering_.store(false, std::memory_order_release);

            if (xfade_on && !adj_on) {
                autodj_mixer_.set_manual_override(
                    autodj_mixer_.telemetry().active_template,
                    crossfade_pos_.load(std::memory_order_relaxed),
                    true
                );
            }

            bool promote_deck_b = false;
            got_a = autodj_mixer_.process_block(deck_a_, deck_b_, buf_a, n, adj_on || xfade_on, promote_deck_b);

            if (promote_deck_b && deck_b_.is_open()) {
                deck_a_.close();
                deck_a_ = std::move(deck_b_);
                deck_a_filepath_ = std::move(deck_b_filepath_);
                deck_b_filepath_.clear();
                replaygain_deck_a_db_.store(replaygain_deck_b_db_.load(std::memory_order_relaxed),
                                            std::memory_order_relaxed);
                autodj_mixer_.on_deck_b_promoted_to_a();
                track_duration_sec_.store(deck_a_.duration_sec(), std::memory_order_relaxed);
                playback_pos_sec_.store(autodj_mixer_.telemetry().deck_a_pos_sec, std::memory_order_relaxed);
                crossfade_pos_.store(0.0f, std::memory_order_relaxed);
                crossfade_active_.store(false, std::memory_order_relaxed);
                autodj_transition_completed_.store(true, std::memory_order_release);
            } else if (!pending_stop_reset_.load(std::memory_order_relaxed)) {
                playback_pos_sec_.store(autodj_mixer_.telemetry().deck_a_pos_sec, std::memory_order_relaxed);
            }

            cur_tel = autodj_mixer_.telemetry();
            {
                std::lock_guard<std::mutex> tlock(telemetry_mutex_);
                cached_telemetry_ = cur_tel;
            }

            if (got_a == 0) {
                return finalize_eof_or_drain();
            }
        } else {
            // Standard Queue Playback Continuity Path (non-AutoDJ):
            // Hibernate heavy AutoDJ phase-vocoders / reverbs / delay lines when completely inactive
            if (autodj_mixer_.is_heavy_dsp_allocated()) {
                autodj_mixer_.hibernate_heavy_dsp();
            }
            //  1) Equal-power Standard Queue Crossfade (0.05..12.0 s)
            //  2) Sample-Accurate Gapless Playback (zero-sample splice across Deck A EOF)
            //  3) Clean non-gapless EOF with hardware buffer drain
            const bool next_ready = queue_next_ready_.load(std::memory_order_acquire) &&
                                    queue_next_decoder_.is_open();
            const bool rg_on      = replaygain_enabled_.load(std::memory_order_relaxed);
            const float rg_a_lin  = rg_on
                                        ? std::pow(10.0f, std::clamp(replaygain_deck_a_db_.load(std::memory_order_relaxed), -24.0f, 18.0f) / 20.0f)
                                        : 1.0f;
            const float rg_b_lin  = rg_on
                                        ? std::pow(10.0f, std::clamp(queue_next_rg_db_.load(std::memory_order_relaxed), -24.0f, 18.0f) / 20.0f)
                                        : 1.0f;

            if (next_ready && !std_xfade_active_.load(std::memory_order_relaxed) && std_xf_sec > 0.05f) {
                const double dur_a = deck_a_.duration_sec();
                const double pos_a = deck_a_.current_time_sec();
                const double rem_a = dur_a - pos_a;
                const double dur_b = queue_next_decoder_.duration_sec();
                const double max_safe_xf = std::max(0.10, std::min(dur_a, dur_b) * 0.45);
                const double eff_xf = std::min<double>(static_cast<double>(std_xf_sec), max_safe_xf);
                if (dur_a > 0.20 && rem_a <= eff_xf + 0.005) {
                    std_xfade_dur_sec_     = std::max(0.08, std::min(eff_xf, std::max(0.08, rem_a)));
                    std_xfade_elapsed_sec_ = 0.0;
                    std_xfade_active_.store(true, std::memory_order_release);
                }
            }

            if (std_xfade_active_.load(std::memory_order_relaxed) && next_ready) {
                if ((deck_a_.is_remote() && !deck_a_.is_remote_ready_for_dsp(kDspReadyBytes)) ||
                    (queue_next_decoder_.is_remote() && !queue_next_decoder_.is_remote_ready_for_dsp(kDspReadyBytes))) {
                    remote_buffering_.store(true, std::memory_order_release);
                    return 0;
                }
                remote_buffering_.store(false, std::memory_order_release);

                float buf_b[kMaxBlock * 2] = {0.0f};
                const size_t ra = deck_a_.read_stereo_frames(buf_a, n);
                const size_t rb = queue_next_decoder_.read_stereo_frames(buf_b, n);
                got_a = std::max(ra, rb);

                float p_end = 1.0f;
                const double inv_sr = 1.0 / static_cast<double>(sample_rate_);
                const double safe_dur = std::max(0.05, std_xfade_dur_sec_);
                for (size_t i = 0; i < got_a; ++i) {
                    const double t_i = std_xfade_elapsed_sec_ + static_cast<double>(i) * inv_sr;
                    const float  p   = static_cast<float>(std::clamp(t_i / safe_dur, 0.0, 1.0));
                    const float  ang = static_cast<float>(0.5 * M_PI) * p;
                    const float  ga  = std::cos(ang) * rg_a_lin;
                    const float  gb  = std::sin(ang) * rg_b_lin;
                    buf_a[2 * i]     = buf_a[2 * i]     * ga + buf_b[2 * i]     * gb;
                    buf_a[2 * i + 1] = buf_a[2 * i + 1] * ga + buf_b[2 * i + 1] * gb;
                    p_end = p;
                }
                std_xfade_elapsed_sec_ += static_cast<double>(got_a) * inv_sr;
                replaygain_smoothed_linear_.store(rg_a_lin * (1.0f - p_end) + rg_b_lin * p_end,
                                                  std::memory_order_relaxed);
                replaygain_snap_pending_.store(false, std::memory_order_relaxed);
                rg_applied = true;

                if (std_xfade_elapsed_sec_ >= std_xfade_dur_sec_ || ra == 0) {
                    promote_queue_next_to_a();
                } else if (!pending_stop_reset_.load(std::memory_order_relaxed)) {
                    playback_pos_sec_.store(deck_a_.current_time_sec(), std::memory_order_relaxed);
                }
            } else {
                if (deck_a_.is_remote() && !deck_a_.is_remote_ready_for_dsp(kDspReadyBytes)) {
                    remote_buffering_.store(true, std::memory_order_release);
                    return 0;
                }
                // Near EOF with remote Gapless next track: ensure next track's opening bytes are warm in RAM
                if (next_ready && queue_next_decoder_.is_remote() &&
                    deck_a_.duration_sec() > 0.0 &&
                    (deck_a_.duration_sec() - deck_a_.current_time_sec()) <= 0.15 &&
                    !queue_next_decoder_.is_remote_ready_for_dsp(kDspReadyBytes)) {
                    remote_buffering_.store(true, std::memory_order_release);
                    return 0;
                }
                remote_buffering_.store(false, std::memory_order_release);

                got_a = deck_a_.read_stereo_frames(buf_a, n);

                if (got_a < n && next_ready && ((gapless_on && std_xf_sec <= 0.05f) || got_a == 0)) {
                    const size_t first_part = got_a;
                    promote_queue_next_to_a();
                    const size_t rem = n - first_part;
                    const size_t got_b = deck_a_.read_stereo_frames(&buf_a[first_part * 2], rem);
                    got_a = first_part + got_b;

                    float rg_lin = replaygain_smoothed_linear_.load(std::memory_order_relaxed);
                    if (replaygain_snap_pending_.exchange(false, std::memory_order_acq_rel)) {
                        rg_lin = rg_a_lin;
                    }
                    const float rg_alpha = 1.0f - std::exp(-1.0f / std::max(16.0f, 0.012f * sample_rate_));
                    for (size_t i = 0; i < got_a; ++i) {
                        const float tgt = (i < first_part) ? rg_a_lin : rg_b_lin;
                        rg_lin += rg_alpha * (tgt - rg_lin);
                        buf_a[2 * i]     *= rg_lin;
                        buf_a[2 * i + 1] *= rg_lin;
                    }
                    replaygain_smoothed_linear_.store(rg_lin, std::memory_order_relaxed);
                    rg_applied = true;
                }

                if (!pending_stop_reset_.load(std::memory_order_relaxed)) {
                    playback_pos_sec_.store(deck_a_.current_time_sec(), std::memory_order_relaxed);
                }
            }

            {
                std::lock_guard<std::mutex> tlock(telemetry_mutex_);
                cached_telemetry_.autodj_enabled      = false;
                cached_telemetry_.transition_active   = false;
                cached_telemetry_.transition_progress = 0.0f;
                cached_telemetry_.deck_a_pos_sec      = playback_pos_sec_.load(std::memory_order_relaxed);
                cur_tel = cached_telemetry_;
            }

            if (got_a == 0) {
                return finalize_eof_or_drain();
            }
        }

        // Master Bus 0: ReplayGain Loudness Normalization (click-free 12 ms 1-pole smoother)
        if (!rg_applied) {
            float target_rg_db = 0.0f;
            if (replaygain_enabled_.load(std::memory_order_relaxed)) {
                const float rg_a = replaygain_deck_a_db_.load(std::memory_order_relaxed);
                if (cur_tel.transition_active) {
                    const float rg_b = replaygain_deck_b_db_.load(std::memory_order_relaxed);
                    const float p    = std::clamp(cur_tel.transition_progress, 0.0f, 1.0f);
                    target_rg_db     = rg_a * (1.0f - p) + rg_b * p;
                } else {
                    target_rg_db = rg_a;
                }
            }
            const float target_rg_lin = std::pow(10.0f, std::clamp(target_rg_db, -24.0f, 18.0f) / 20.0f);
            float rg_lin = replaygain_smoothed_linear_.load(std::memory_order_relaxed);
            if (replaygain_snap_pending_.exchange(false, std::memory_order_acq_rel)) {
                rg_lin = target_rg_lin;
            }
            const float rg_alpha = 1.0f - std::exp(-1.0f / std::max(16.0f, 0.012f * sample_rate_));
            if (std::fabs(rg_lin - 1.0f) > 1e-5f || std::fabs(target_rg_lin - 1.0f) > 1e-5f) {
                for (size_t i = 0; i < got_a; ++i) {
                    rg_lin += rg_alpha * (target_rg_lin - rg_lin);
                    buf_a[2 * i]     *= rg_lin;
                    buf_a[2 * i + 1] *= rg_lin;
                }
            } else {
                rg_lin = 1.0f;
            }
            replaygain_smoothed_linear_.store(rg_lin, std::memory_order_relaxed);
        }
    }

    // Compute Play / Pause / Stop micro fade-in & fade-out envelope (~22 ms S-curve) once
    // so both the Pre-EQ Live Radio Broadcast Tap and local speaker output share click-free fades.
    const bool  want_play = target_playing_.load(std::memory_order_relaxed);
    const float fade_step = 1.0f / std::max(64.0f, 0.022f * sample_rate_);
    float       fg        = fade_gain_.load(std::memory_order_relaxed);
    float       fade_env[kMaxBlock];
    for (size_t i = 0; i < got_a; ++i) {
        if (want_play) {
            fg = std::min(1.0f, fg + fade_step);
        } else {
            fg = std::max(0.0f, fg - fade_step);
        }
        fade_env[i] = fg * fg * (3.0f - 2.0f * fg);
    }
    fade_gain_.store(fg, std::memory_order_relaxed);

    // Pre-EQ Lock-Free Live Radio Broadcast Tap (post-AutoDJ, post-ReplayGain, pre-Master-EQ,
    // pre-Volume/Pan, and completely unaffected by Mute Local Speakers)
    if (broadcast_tap_active_.load(std::memory_order_acquire) &&
        stream_generation_.load(std::memory_order_acquire) == block_gen) {
        float bcast_buf[kMaxBlock * 2];
        for (size_t i = 0; i < got_a; ++i) {
            const float env = fade_env[i];
            bcast_buf[2 * i]     = buf_a[2 * i]     * env;
            bcast_buf[2 * i + 1] = buf_a[2 * i + 1] * env;
        }
        xcm_spsc_push(&broadcast_ring_, bcast_buf, got_a);
    }

    // Master Bus 1: Thread-safe atomic EQ sync at DSP block boundary + 10-Band Cascaded Biquads
    sync_master_eq_on_dsp_thread();
    xcm_eq10_process_stereo(&master_eq_, buf_a, got_a);

    // Push post-EQ signal to Visualizer SPSC Ring Buffer only when a visualizer consumer is active
    if (visualizer_active_.load(std::memory_order_relaxed)) {
        xcm_spsc_push(&visualizer_ring_, buf_a, got_a);
    }

    // Master Bus 2: Logarithmic Volume & Constant-Power Stereo Pan/Balance
    float vol = volume_pct_.load(std::memory_order_relaxed);
    float pan = pan_balance_.load(std::memory_order_relaxed);
    xcm_apply_volume_pan_stereo(buf_a, got_a, vol, pan);

    // Master Bus 3: Apply micro-fade + click-free Mute Local Speakers ramp (~12 ms)
    const bool  mute_spk   = local_speakers_muted_.load(std::memory_order_relaxed);
    const float mute_step  = 1.0f / std::max(32.0f, 0.012f * sample_rate_);
    float       mg         = local_mute_gain_;
    for (size_t i = 0; i < got_a; ++i) {
        if (mute_spk) {
            mg = std::max(0.0f, mg - mute_step);
        } else {
            mg = std::min(1.0f, mg + mute_step);
        }
        const float combined = fade_env[i] * mg;
        buf_a[2 * i]     *= combined;
        buf_a[2 * i + 1] *= combined;
    }
    local_mute_gain_ = mg;

    if (!want_play && fg <= 0.0001f) {
        fade_gain_.store(0.0f, std::memory_order_relaxed);
        playing_.store(false, std::memory_order_release);
        if (pending_stop_reset_.exchange(false, std::memory_order_acq_rel)) {
            std::lock_guard<std::mutex> lock(deck_mutex_);
            deck_a_.seek_to_second(0.0);
            queue_next_decoder_.close();
            queue_next_filepath_.clear();
            queue_next_ready_.store(false, std::memory_order_release);
            std_xfade_active_.store(false, std::memory_order_release);
            std_xfade_elapsed_sec_ = 0.0;
            std_xfade_dur_sec_     = 0.0;
            playback_pos_sec_.store(0.0, std::memory_order_relaxed);
        }
    }

    // Push final master signal to Audio Output SPSC Ring Buffer unless a seek/load flushed this generation
    if (has_hw_device_.load(std::memory_order_relaxed) &&
        stream_generation_.load(std::memory_order_acquire) == block_gen) {
        xcm_spsc_push(&master_ring_, buf_a, got_a);
    }

    return got_a;
}

void AudioEngine::dsp_worker_loop() {
    constexpr size_t kBlockFrames = 512;

    // Exact drift-free rational wall-clock pacer for Null Audio Sink mode
    bool                                  null_clock_armed     = false;
    std::chrono::steady_clock::time_point null_epoch{};
    uint64_t                              null_frames_rendered = 0;

    while (worker_running_.load(std::memory_order_acquire)) {
        if (deck_a_eof_draining_.load(std::memory_order_acquire)) {
            null_clock_armed = false;
            if (!has_hw_device_.load(std::memory_order_relaxed) ||
                xcm_spsc_available_read(&master_ring_) == 0) {
                deck_a_eof_draining_.store(false, std::memory_order_release);
                track_finished_.store(true, std::memory_order_release);
                playing_.store(false, std::memory_order_release);
                target_playing_.store(false, std::memory_order_release);
                fade_gain_.store(0.0f, std::memory_order_relaxed);
            } else {
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
            continue;
        }

        if (!playing_.load(std::memory_order_relaxed) &&
            !target_playing_.load(std::memory_order_relaxed)) {
            null_clock_armed = false;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            continue;
        }

        if (has_hw_device_.load(std::memory_order_relaxed)) {
            null_clock_armed = false;
            // Burst-fill master_ring_ up to latency-adapted target_queued_frames_ so Dual-Deck
            // FLAC decoding + RubberBand phase-vocoder stretching never starve the RT callback
            const size_t target_queued = target_queued_frames_.load(std::memory_order_relaxed);
            bool rendered_any = false;
            while (worker_running_.load(std::memory_order_relaxed) &&
                   (playing_.load(std::memory_order_relaxed) || target_playing_.load(std::memory_order_relaxed)) &&
                   !xcm_spsc_is_flush_pending(&master_ring_) &&
                   xcm_spsc_available_read(&master_ring_) < target_queued) {
                if (render_dsp_block(kBlockFrames) == 0) {
                    break;
                }
                rendered_any = true;
            }
            if (!rendered_any) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        } else {
            // Drift-free 1x wall-clock Null Audio Sink pacing (soundcard-less servers & --no-audio)
            if (!null_clock_armed) {
                null_epoch           = std::chrono::steady_clock::now();
                null_frames_rendered = 0;
                null_clock_armed     = true;
            }
            const size_t rendered = render_dsp_block(kBlockFrames);
            if (rendered == 0) {
                null_clock_armed = false;
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
                continue;
            }
            null_frames_rendered += rendered;
            const auto elapsed_ns = std::chrono::nanoseconds(static_cast<int64_t>(
                (static_cast<double>(null_frames_rendered) * 1e9) / static_cast<double>(sample_rate_)
            ));
            const auto next_tp = null_epoch + elapsed_ns;
            const auto now     = std::chrono::steady_clock::now();
            if (now > next_tp + std::chrono::milliseconds(250)) {
                // Re-anchor after OS suspend or long stall without bursting audio
                null_epoch           = now;
                null_frames_rendered = 0;
            } else if (next_tp > now) {
                std::this_thread::sleep_until(next_tp);
            }
        }
    }
}

bool AudioEngine::update_visualizer(float out_bars_64[64],
                                    float out_peaks_64[64],
                                    float out_scope_256[256],
                                    float smoothing,
                                    double dt_sec,
                                    float out_scope_left_256[256],
                                    float out_scope_right_256[256],
                                    VisAudioTelemetry* out_telemetry) {
    if (!visualizer_active_.load(std::memory_order_relaxed)) {
        if (xcm_spsc_available_read(&visualizer_ring_) > 0) {
            xcm_spsc_request_flush(&visualizer_ring_);
            float discard_buf[512];
            while (xcm_spsc_pop(&visualizer_ring_, discard_buf, 256) > 0) {}
        }
        return false;
    }

    size_t consumed = fft_analyzer_.consume_and_compute(&visualizer_ring_);
    const float* raw_bands   = fft_analyzer_.bands_64();
    const float* raw_scope   = fft_analyzer_.scope_samples();
    const float* raw_scope_l = fft_analyzer_.scope_left();
    const float* raw_scope_r = fft_analyzer_.scope_right();
    const VisAudioTelemetry& raw_tel = fft_analyzer_.telemetry();

    const bool is_play = target_playing_.load(std::memory_order_relaxed);
    const float alpha  = std::clamp(smoothing, 0.1f, 0.95f);

    for (int i = 0; i < 64; ++i) {
        float target = is_play ? raw_bands[i] : 0.02f;
        out_bars_64[i] = out_bars_64[i] * alpha + target * (1.0f - alpha);
        if (out_bars_64[i] > out_peaks_64[i]) {
            out_peaks_64[i] = out_bars_64[i];
        } else {
            out_peaks_64[i] = std::max(0.02f, out_peaks_64[i] - static_cast<float>(dt_sec * 0.35));
        }
    }

    auto copy_or_decay = [is_play](float* dst, const float* src) {
        if (!dst) return;
        if (is_play) {
            std::memcpy(dst, src, 256 * sizeof(float));
        } else {
            for (int i = 0; i < 256; ++i) {
                dst[i] *= 0.85f;
            }
        }
    };
    copy_or_decay(out_scope_256,       raw_scope);
    copy_or_decay(out_scope_left_256,  raw_scope_l);
    copy_or_decay(out_scope_right_256, raw_scope_r);

    if (out_telemetry) {
        if (is_play) {
            *out_telemetry = raw_tel;
        } else {
            out_telemetry->rms_left          *= 0.82f;
            out_telemetry->rms_right         *= 0.82f;
            out_telemetry->peak_left         *= 0.82f;
            out_telemetry->peak_right        *= 0.82f;
            out_telemetry->phase_correlation *= 0.85f;
            out_telemetry->bass_energy       *= 0.82f;
            out_telemetry->mid_energy        *= 0.82f;
            out_telemetry->high_energy       *= 0.82f;
            out_telemetry->beat_onset        *= 0.78f;
        }
    }

    return consumed > 0;
}

} // namespace xcm
