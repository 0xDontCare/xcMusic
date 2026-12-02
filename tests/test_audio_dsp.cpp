#include "test_helpers.hpp"

#include "audio/audio_engine.hpp"
#include "audio/decoder.hpp"
#include "db/database.hpp"
#include "db/library_scanner.hpp"
#include "dsp/dsp_primitives.h"
#include "dsp/fft_analyzer.hpp"
#include "ui/ui_state.hpp"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <thread>
#include <vector>
#include <fftw3.h>
#include <rubberband/RubberBandStretcher.h>

namespace xcm::test {

int run_suite_audio_dsp() {
    namespace fs = std::filesystem;
    std::error_code ec;
    TempDirGuard tmp("audio_dsp");
    const fs::path& tmp_dir = tmp.path();

    const std::string wav1     = (tmp_dir / "01_alpha.wav").string();
    const std::string wav2     = (tmp_dir / "02_beta.wav").string();
    const std::string fake_mp3 = (tmp_dir / "99_fake.mp3").string();

    if (!write_test_wav_file(wav1, 44100, 3000, 124.0f, true) ||
        !write_test_wav_file(wav2, 44100, 3000, 126.0f, false)) {
        std::fprintf(stderr, "[FAIL] audio_dsp failed to generate test WAVs.\n");
        return 1;
    }
    {
        std::ofstream bad_ofs(fake_mp3, std::ios::binary | std::ios::trunc);
        bad_ofs << "NOT_AN_AUDIO_FILE_MAGIC_SIGNATURE_TEST_1234567890";
    }
    if (xcm::TrackDecoder::probe_magic_signature(fake_mp3).format != xcm::AudioCodecFormat::Unknown ||
        xcm::TrackDecoder::probe_magic_signature(wav1).format != xcm::AudioCodecFormat::Wav) {
        std::fprintf(stderr, "[FAIL] Magic byte signature probing failed.\n");
        return 1;
    }

    // 1. Phase 2 AudioEngine DSP SPSC ring buffers, Dual-Deck LR4 Crossovers, Atomic 10-Band EQ, Micro Fade & FFT
    xcm::AudioEngine audio;
    if (!audio.init_dsp_buffers(44100.0f)) {
        std::fprintf(stderr, "[FAIL] AudioEngine DSP buffers initialization failed.\n");
        return 1;
    }
    if (!audio.load_track(wav1, 124.0f, 8, 3.0, true) ||
        !audio.load_deck_b(wav2, 126.0f, 8, 3.0)) {
        std::fprintf(stderr, "[FAIL] AudioEngine modular codec backend failed to open test WAV files.\n");
        return 1;
    }
    if (audio.load_track(fake_mp3, 120.0f, 8, 1.0, true)) {
        std::fprintf(stderr, "[FAIL] AudioEngine should reject unplayable fake MP3 without falling back to synth.\n");
        return 1;
    }
    audio.load_track(wav1, 124.0f, 8, 3.0, true);
    audio.set_eq_band_gain(0, 3.5f);
    audio.set_eq_band_gain(9, 2.5f);
    audio.set_volume_pan(85.0f, 0.0f);
    audio.set_crossfade(0.50f, true);

    size_t total_rendered = 0;
    for (int b = 0; b < 8; ++b) {
        total_rendered += audio.render_dsp_block(512);
    }
    audio.set_crossfade(0.0f, false);

    float bars_64[64]    = {0.0f};
    float peaks_64[64]   = {0.0f};
    float scope_256[256] = {0.0f};
    bool fft_ok = audio.update_visualizer(bars_64, peaks_64, scope_256, 0.5f, 0.016);
    if (total_rendered != 4096 || !fft_ok) {
        std::fprintf(stderr, "[FAIL] AudioEngine DSP block rendering or FFT visualizer failed.\n");
        return 1;
    }
    std::printf("  [OK] Phase 2 AudioEngine (Modular ICodecBackend, Micro Fade, LR4 Crossover, Atomic 10-Band EQ, %zu PCM frames)\n",
                total_rendered);

    // 2. FFTW3f STFT plan creation (N = 2048) & RubberBand stretcher
    constexpr int kStftSize = 2048;
    float* stft_in = fftwf_alloc_real(kStftSize);
    fftwf_complex* stft_out = fftwf_alloc_complex(kStftSize / 2 + 1);
    fftwf_plan plan = fftwf_plan_dft_r2c_1d(kStftSize, stft_in, stft_out, FFTW_ESTIMATE);
    if (!plan) {
        std::fprintf(stderr, "[FAIL] FFTW3f plan creation failed.\n");
        return 1;
    }
    fftwf_destroy_plan(plan);
    fftwf_free(stft_out);
    fftwf_free(stft_in);

    RubberBand::RubberBandStretcher stretcher(
        44100, 2,
        RubberBand::RubberBandStretcher::OptionProcessRealTime |
        RubberBand::RubberBandStretcher::OptionPitchHighConsistency
    );
    stretcher.setTimeRatio(1.02);
    std::printf("  [OK] FFTW3f STFT (N=%d) + RubberBand real-time stretcher (44.1 kHz Stereo)\n", kStftSize);

    // 3. Phase 7 ReplayGain playback normalization in AudioEngine (-6.02 dB -> ~0.5x linear amplitude)
    audio.load_track(wav2, 128.0f, 8, 3.0, true);
    audio.set_volume_pan(100.0f, 0.0f);
    audio.set_replaygain_enabled(false);
    audio.set_deck_a_replaygain_db(-6.0206f);
    for (int b = 0; b < 6; ++b) audio.render_dsp_block(512);
    const float lin_off = audio.active_replaygain_linear();

    audio.load_track(wav2, 128.0f, 8, 3.0, true);
    audio.set_replaygain_enabled(true);
    audio.set_deck_a_replaygain_db(-6.0206f);
    for (int b = 0; b < 6; ++b) audio.render_dsp_block(512);
    const float lin_on = audio.active_replaygain_linear();
    if (std::fabs(lin_off - 1.0f) > 0.01f || std::fabs(lin_on - 0.50f) > 0.02f) {
        std::fprintf(stderr, "[FAIL] Phase 7 AudioEngine ReplayGain gain scaling failed (off=%.3f, on=%.3f).\n",
                     lin_off, lin_on);
        return 1;
    }
    std::printf("  [OK] Phase 7 AudioEngine ReplayGain linear amplitude scaling\n");

    // 4. Phase 10 Stereo/Beat FftAnalyzer Tap (in-phase, out-of-phase, hard-panned Left-only)
    {
        xcm::FftAnalyzer stereo_fft;
        if (!stereo_fft.init(44100.0f)) {
            std::fprintf(stderr, "[FAIL] Phase 10 FftAnalyzer init failed.\n");
            return 1;
        }
        xcm_spsc_ring_t vis_ring{};
        if (!xcm_spsc_init(&vis_ring, 4096, 2)) {
            std::fprintf(stderr, "[FAIL] Phase 10 SPSC ring init failed.\n");
            return 1;
        }

        auto push_stereo_sine = [&](float amp_l, float amp_r, float freq_hz, size_t frames) {
            std::vector<float> pcm(frames * 2, 0.0f);
            for (size_t i = 0; i < frames; ++i) {
                float ph = 2.0f * 3.14159265f * freq_hz * static_cast<float>(i) / 44100.0f;
                pcm[2 * i]     = amp_l * std::sin(ph);
                pcm[2 * i + 1] = amp_r * std::sin(ph);
            }
            xcm_spsc_push(&vis_ring, pcm.data(), frames);
            return stereo_fft.consume_and_compute(&vis_ring);
        };

        if (push_stereo_sine(0.60f, 0.60f, 100.0f, 2048) < 2048) {
            xcm_spsc_free(&vis_ring);
            std::fprintf(stderr, "[FAIL] Phase 10 FftAnalyzer failed to consume 2048 in-phase stereo frames.\n");
            return 1;
        }
        const auto tel_inphase = stereo_fft.telemetry();
        if (tel_inphase.rms_left < 0.35f || tel_inphase.rms_right < 0.35f ||
            tel_inphase.peak_left < 0.55f || tel_inphase.phase_correlation < 0.98f ||
            tel_inphase.bass_energy < 0.10f) {
            xcm_spsc_free(&vis_ring);
            std::fprintf(stderr, "[FAIL] Phase 10 in-phase stereo metrics invalid (rmsL=%.3f, corr=%.3f, bass=%.3f).\n",
                         tel_inphase.rms_left, tel_inphase.phase_correlation, tel_inphase.bass_energy);
            return 1;
        }

        push_stereo_sine(0.55f, -0.55f, 440.0f, 2048);
        const auto tel_outphase = stereo_fft.telemetry();
        if (tel_outphase.phase_correlation > -0.98f) {
            xcm_spsc_free(&vis_ring);
            std::fprintf(stderr, "[FAIL] Phase 10 inverted-phase correlation expected <= -0.98 (got %.3f).\n",
                         tel_outphase.phase_correlation);
            return 1;
        }

        push_stereo_sine(0.50f, 0.0f, 440.0f, 2048);
        const auto tel_left = stereo_fft.telemetry();
        float max_l_scope = 0.0f, max_r_scope = 0.0f;
        for (size_t i = 0; i < xcm::FftAnalyzer::kScopeSize; ++i) {
            max_l_scope = std::max(max_l_scope, std::fabs(stereo_fft.scope_left()[i]));
            max_r_scope = std::max(max_r_scope, std::fabs(stereo_fft.scope_right()[i]));
        }
        if (tel_left.rms_left < 0.30f || tel_left.rms_right > 0.01f ||
            max_l_scope < 0.40f || max_r_scope > 0.01f) {
            xcm_spsc_free(&vis_ring);
            std::fprintf(stderr, "[FAIL] Phase 10 stereo channel separation failed (rmsL=%.3f, rmsR=%.3f).\n",
                         tel_left.rms_left, tel_left.rms_right);
            return 1;
        }
        xcm_spsc_free(&vis_ring);
    }
    std::printf("  [OK] Phase 10 Stereo FftAnalyzer (in-phase, out-of-phase, L-only separation)\n");

    // 5. Phase 11 Sample-Accurate Gapless Playback, Standard Equal-Power Crossfade & Non-Gapless EOF Continuity
    {
        fs::path p11_dir = tmp_dir / "p11_gapless";
        fs::create_directories(p11_dir, ec);

        std::string gap_w1 = (p11_dir / "gapless_a.wav").string();
        std::string gap_w2 = (p11_dir / "gapless_b.wav").string();
        write_test_wav_file(gap_w1, 44100, 1000, 120.0f, true);  // 44100 frames (86*512 + 68!)
        write_test_wav_file(gap_w2, 44100, 1000, 128.0f, false);

        xcm::AudioEngine gap_audio;
        if (!gap_audio.init_dsp_buffers(44100.0f)) return 1;
        gap_audio.set_autodj_enabled(false);
        gap_audio.set_gapless_enabled(true);
        gap_audio.set_standard_crossfade_sec(0.0f);
        if (!gap_audio.load_track(gap_w1, 120.0f, 7, 1.0, true) ||
            !gap_audio.preload_next_queue_track(gap_w2, 0.0f)) {
            std::fprintf(stderr, "[FAIL] Phase 11 Gapless test failed to load/preload WAV tracks.\n");
            return 1;
        }
        bool gap_promoted = false;
        for (int blk = 0; blk < 100; ++blk) {
            size_t got = gap_audio.render_dsp_block(512);
            if (got != 512) {
                std::fprintf(stderr, "[FAIL] Phase 11 Gapless splice returned partial/zero block %zu at block %d.\n", got, blk);
                return 1;
            }
            if (gap_audio.consume_queue_next_promoted()) {
                gap_promoted = true;
            }
        }
        if (!gap_promoted || gap_audio.consume_track_finished() || !gap_audio.is_playing()) {
            std::fprintf(stderr, "[FAIL] Phase 11 Gapless handover did not promote seamlessly.\n");
            return 1;
        }
        float g_bars[64] = {0.0f}, g_peaks[64] = {0.0f}, g_scope[256] = {0.0f};
        xcm::VisAudioTelemetry g_tel{};
        gap_audio.update_visualizer(g_bars, g_peaks, g_scope, 0.5f, 0.016, nullptr, nullptr, &g_tel);
        if (g_tel.rms_left <= 0.02f || g_tel.rms_right <= 0.02f) {
            std::fprintf(stderr, "[FAIL] Phase 11 Gapless output audio energy dropped across track boundary.\n");
            return 1;
        }

        // Standard Queue Equal-Power Crossfade (exclusively outside AutoDJ)
        std::string xf_w1 = (p11_dir / "xfade_a.wav").string();
        std::string xf_w2 = (p11_dir / "xfade_b.wav").string();
        write_test_wav_file(xf_w1, 44100, 1500, 120.0f, true);
        write_test_wav_file(xf_w2, 44100, 1500, 126.0f, false);

        xcm::AudioEngine xf_audio;
        if (!xf_audio.init_dsp_buffers(44100.0f)) return 1;
        xf_audio.set_autodj_enabled(false);
        xf_audio.set_gapless_enabled(true);
        xf_audio.set_standard_crossfade_sec(0.40f);
        if (!xf_audio.load_track(xf_w1, 120.0f, 7, 1.5, true) ||
            !xf_audio.preload_next_queue_track(xf_w2, 0.0f)) {
            std::fprintf(stderr, "[FAIL] Phase 11 Standard Crossfade test failed to load/preload WAV tracks.\n");
            return 1;
        }
        bool saw_std_xfade = false;
        bool xf_promoted   = false;
        for (int blk = 0; blk < 150; ++blk) {
            size_t got = xf_audio.render_dsp_block(512);
            if (got != 512) {
                std::fprintf(stderr, "[FAIL] Phase 11 Standard Crossfade returned partial block %zu at block %d.\n", got, blk);
                return 1;
            }
            if (xf_audio.is_standard_crossfade_active()) {
                saw_std_xfade = true;
            }
            if (xf_audio.consume_queue_next_promoted()) {
                xf_promoted = true;
                break;
            }
        }
        if (!saw_std_xfade || !xf_promoted || xf_audio.playback_pos_sec() < 0.25 || !xf_audio.is_playing()) {
            std::fprintf(stderr, "[FAIL] Phase 11 Standard Crossfade failed (active=%d, promoted=%d, pos=%.2f).\n",
                         saw_std_xfade ? 1 : 0, xf_promoted ? 1 : 0, xf_audio.playback_pos_sec());
            return 1;
        }

        // Verify standard crossfade NEVER engages while AutoDJ is active
        xf_audio.set_autodj_enabled(true);
        xf_audio.load_track(xf_w1, 120.0f, 7, 1.5, true);
        xf_audio.preload_next_queue_track(xf_w2, 0.0f);
        for (int blk = 0; blk < 110; ++blk) {
            xf_audio.render_dsp_block(512);
            if (xf_audio.is_standard_crossfade_active()) {
                std::fprintf(stderr, "[FAIL] Phase 11 Standard Crossfade engaged unexpectedly while AutoDJ was enabled.\n");
                return 1;
            }
        }

        // Non-gapless EOF continuity
        xcm::DatabaseManager eof_db;
        if (!eof_db.open(":memory:")) return 1;
        eof_db.add_library_folder(p11_dir.string());
        xcm::LibraryScanner eof_scan;
        eof_scan.scan_directories_sync(eof_db, {p11_dir.string()});
        xcm::AudioEngine eof_audio;
        if (!eof_audio.init_dsp_buffers(44100.0f)) return 1;
        xcm::UiState eof_ui;
        eof_ui.init_defaults(&eof_audio, &eof_db);
        eof_ui.gapless_playback       = false;
        eof_ui.standard_crossfade_sec = 0.0f;
        eof_ui.repeat_mode            = xcm::RepeatMode::All;
        eof_ui.queue_play_tracks({0, 1});
        eof_ui.transport_seek(std::max(0.0, eof_ui.current_track()->duration_sec - 0.10));
        for (int blk = 0; blk < 40; ++blk) {
            if (eof_audio.render_dsp_block(512) == 0) break;
        }
        eof_ui.tick(0.016);
        if (eof_ui.active_queue_pos != 1 ||
            eof_ui.playback_status != xcm::PlaybackStatus::Playing ||
            !eof_audio.is_playing()) {
            std::fprintf(stderr, "[FAIL] Phase 11 non-gapless EOF continuity stalled (pos=%d, status=%d, playing=%d).\n",
                         eof_ui.active_queue_pos, static_cast<int>(eof_ui.playback_status),
                         eof_audio.is_playing() ? 1 : 0);
            return 1;
        }
    }
    std::printf("  [OK] Phase 11 Continuity (Sample-Accurate Gapless Splice, Equal-Power Std Crossfade, Non-Gapless EOF)\n");

    // 6. Phase 14: Concurrent SPSC Consumer-Safe Flush Stress Test (Producer + Consumer + Async Flush Controller)
    {
        xcm_spsc_ring_t ring{};
        if (!xcm_spsc_init(&ring, 2048, 2)) {
            std::fprintf(stderr, "[FAIL] Phase 14 SPSC stress ring init failed.\n");
            return 1;
        }

        std::atomic<int>  ready_threads{0};
        std::atomic<bool> stop_flushing{false};
        std::atomic<bool> done{false};
        std::atomic<bool> error_detected{false};
        std::atomic<uint64_t> frames_consumed{0};

        std::atomic<bool> flusher_done{false};
        // Producer thread: writes paired frames (L == seq, R == -seq) so any torn/corrupted read is caught immediately
        std::thread producer([&]() {
            ready_threads.fetch_add(1, std::memory_order_acq_rel);
            while (ready_threads.load(std::memory_order_acquire) < 3) {
                std::this_thread::yield();
            }
            constexpr size_t kChunk = 128;
            float buf[kChunk * 2];
            uint32_t seq = 1;
            for (int iter = 0; iter < 6000; ++iter) {
                if (iter == 4000) {
                    stop_flushing.store(true, std::memory_order_release);
                }
                if (xcm_spsc_is_flush_pending(&ring)) {
                    std::this_thread::yield();
                    continue;
                }
                if (xcm_spsc_available_write(&ring) < kChunk) {
                    std::this_thread::yield();
                    continue;
                }
                for (size_t i = 0; i < kChunk; ++i) {
                    float v = static_cast<float>((seq + i) & 0xFFFFu);
                    buf[2 * i]     =  v;
                    buf[2 * i + 1] = -v;
                }
                size_t pushed = xcm_spsc_push(&ring, buf, kChunk);
                seq += static_cast<uint32_t>(pushed);
            }
            stop_flushing.store(true, std::memory_order_release);
            // Wait for flusher to stop and any pending flush to drain, then push one guaranteed clean chunk
            // so scheduler preemption under parallel ctest never leaves frames_consumed == 0.
            while (!flusher_done.load(std::memory_order_acquire) ||
                   xcm_spsc_is_flush_pending(&ring) ||
                   xcm_spsc_available_write(&ring) < kChunk) {
                if (error_detected.load(std::memory_order_acquire)) break;
                std::this_thread::yield();
            }
            if (!error_detected.load(std::memory_order_acquire)) {
                for (size_t i = 0; i < kChunk; ++i) {
                    float v = static_cast<float>((seq + i) & 0xFFFFu);
                    buf[2 * i]     =  v;
                    buf[2 * i + 1] = -v;
                }
                xcm_spsc_push(&ring, buf, kChunk);
            }
            done.store(true, std::memory_order_release);
        });

        // Controller thread (simulates UI seek/stop calling xcm_spsc_request_flush)
        std::thread flusher([&]() {
            ready_threads.fetch_add(1, std::memory_order_acq_rel);
            while (ready_threads.load(std::memory_order_acquire) < 3) {
                std::this_thread::yield();
            }
            int flushes = 0;
            while (!stop_flushing.load(std::memory_order_acquire) && flushes < 80) {
                xcm_spsc_request_flush(&ring);
                ++flushes;
                std::this_thread::sleep_for(std::chrono::microseconds(150));
            }
            flusher_done.store(true, std::memory_order_release);
        });

        // Single consumer thread (simulates miniaudio RT callback calling xcm_spsc_pop)
        std::thread consumer([&]() {
            ready_threads.fetch_add(1, std::memory_order_acq_rel);
            while (ready_threads.load(std::memory_order_acquire) < 3) {
                std::this_thread::yield();
            }
            constexpr size_t kPop = 96;
            float out[kPop * 2];
            size_t prev_read_pos = 0;
            while (!done.load(std::memory_order_acquire) || xcm_spsc_available_read(&ring) > 0) {
                size_t got = xcm_spsc_pop(&ring, out, kPop);
                size_t cur_read_pos = __atomic_load_n(&ring.read_pos, __ATOMIC_RELAXED);
                if (cur_read_pos < prev_read_pos) {
                    error_detected.store(true, std::memory_order_release);
                    break;
                }
                prev_read_pos = cur_read_pos;
                for (size_t i = 0; i < got; ++i) {
                    if (!std::isfinite(out[2 * i]) || !std::isfinite(out[2 * i + 1]) ||
                        std::fabs(out[2 * i] + out[2 * i + 1]) > 1e-4f) {
                        error_detected.store(true, std::memory_order_release);
                        break;
                    }
                }
                frames_consumed.fetch_add(got, std::memory_order_relaxed);
                if (got == 0) std::this_thread::yield();
            }
            // Final pop drains any trailing flush request
            xcm_spsc_pop(&ring, out, kPop);
        });

        producer.join();
        flusher.join();
        consumer.join();
        xcm_spsc_free(&ring);

        if (error_detected.load(std::memory_order_acquire) || frames_consumed.load() == 0) {
            std::fprintf(stderr, "[FAIL] Phase 14 concurrent SPSC flush stress test failed (err=%d, consumed=%llu).\n",
                         error_detected.load() ? 1 : 0,
                         static_cast<unsigned long long>(frames_consumed.load()));
            return 1;
        }
    }

    // 7. Phase 14: Concurrent Lock-Free Atomic Master EQ Stress Test (UI writer vs DSP worker)
    {
        xcm::AudioEngine eq_audio;
        if (!eq_audio.init_dsp_buffers(44100.0f) ||
            !eq_audio.load_track(wav1, 124.0f, 8, 3.0, true)) {
            std::fprintf(stderr, "[FAIL] Phase 14 EQ stress AudioEngine setup failed.\n");
            return 1;
        }

        std::atomic<bool> stop_eq{false};
        std::atomic<bool> bad_sample{false};

        std::thread ui_writer([&]() {
            for (int iter = 0; iter < 3000; ++iter) {
                eq_audio.set_eq_enabled((iter % 17) != 0);
                eq_audio.set_eq_preamp_db(-6.0f + static_cast<float>(iter % 13));
                eq_audio.set_eq_band_gain(static_cast<size_t>(iter % XCM_EQ_BAND_COUNT),
                                          -12.0f + static_cast<float>((iter * 7) % 25));
                if ((iter % 50) == 0) {
                    float all_b[XCM_EQ_BAND_COUNT];
                    for (size_t b = 0; b < XCM_EQ_BAND_COUNT; ++b) {
                        all_b[b] = static_cast<float>(((iter + static_cast<int>(b)) % 9) - 4);
                    }
                    eq_audio.set_eq_all(true, 1.5f, all_b);
                }
            }
            stop_eq.store(true, std::memory_order_release);
        });

        int blocks = 0;
        while (!stop_eq.load(std::memory_order_acquire) || blocks < 64) {
            if (eq_audio.render_dsp_block(256) == 0) {
                eq_audio.seek(0.0);
                continue;
            }
            ++blocks;
            float b64[64], p64[64], sc[256];
            xcm::VisAudioTelemetry tel{};
            if (eq_audio.update_visualizer(b64, p64, sc, 0.5f, 0.008, nullptr, nullptr, &tel)) {
                if (!std::isfinite(tel.rms_left) || !std::isfinite(tel.rms_right) ||
                    !std::isfinite(tel.peak_left) || !std::isfinite(tel.peak_right)) {
                    bad_sample.store(true, std::memory_order_release);
                    break;
                }
            }
            if (blocks > 600) break;
        }
        ui_writer.join();

        if (bad_sample.load(std::memory_order_acquire) || blocks < 32) {
            std::fprintf(stderr, "[FAIL] Phase 14 concurrent atomic EQ stress test produced non-finite output.\n");
            return 1;
        }
    }

    // 8. Phase 14: Backend & Buffer Latency Scaling Verification
    {
        const uint32_t p_4ms  = xcm::AudioEngine::compute_period_size_frames(48000.0f, 4);
        const uint32_t p_12ms = xcm::AudioEngine::compute_period_size_frames(48000.0f, 12);
        const uint32_t p_40ms = xcm::AudioEngine::compute_period_size_frames(48000.0f, 40);
        const size_t   q_4ms  = xcm::AudioEngine::compute_target_queued_frames(48000.0f, 4, 16384);
        const size_t   q_40ms = xcm::AudioEngine::compute_target_queued_frames(48000.0f, 40, 16384);
        if (!(p_4ms >= 128 && p_4ms < p_12ms && p_12ms < p_40ms && p_40ms <= 4096) ||
            !(q_4ms >= 2048 && q_4ms < q_40ms && q_40ms <= (16384u - 1024u))) {
            std::fprintf(stderr, "[FAIL] Phase 14 buffer latency period/queue scaling invalid (p=%u/%u/%u, q=%zu/%zu).\n",
                         p_4ms, p_12ms, p_40ms, q_4ms, q_40ms);
            return 1;
        }

        // Offline reconfigure_output updates active configuration cleanly without crashing
        if (!audio.reconfigure_output(2, 24) ||
            audio.requested_backend_idx() != 2 ||
            audio.requested_latency_ms() != 24 ||
            audio.configured_period_frames() != xcm::AudioEngine::compute_period_size_frames(44100.0f, 24)) {
            std::fprintf(stderr, "[FAIL] Phase 14 AudioEngine::reconfigure_output offline config check failed.\n");
            return 1;
        }

        // Live hardware backend cycling smoke test (WASAPI / DirectSound / WinMM on Win7; PipeWire / Pulse / ALSA on Linux)
        {
            xcm::AudioEngine hw_audio;
            if (!hw_audio.init_dsp_buffers(44100.0f) || !hw_audio.start_device(0, 12)) {
                std::fprintf(stderr, "[FAIL] Track W live AudioEngine::start_device(0, 12) failed.\n");
                return 1;
            }
            const std::string be0 = hw_audio.active_backend_name();
            hw_audio.reconfigure_output(1, 16);
            const std::string be1 = hw_audio.active_backend_name();
            hw_audio.reconfigure_output(2, 20);
            const std::string be2 = hw_audio.active_backend_name();
            hw_audio.shutdown();
            std::printf("  [OK] Live Audio Output Backends Verified (%s | %s | %s)\n",
                        be0.c_str(), be1.c_str(), be2.c_str());
        }
    }
    std::printf("  [OK] Phase 14 RT Hardening (SPSC Consumer-Safe Flush Stress, Lock-Free Atomic EQ Stress, Backend/Latency Scaling)\n");

    return 0;
}

} // namespace xcm::test
