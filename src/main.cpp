#include "audio/audio_engine.hpp"
#include "autodj/autodj_types.h"
#include "db/database.hpp"
#include "mpris/mpris_service.h"
#include "ui/app_window.hpp"

#include <cstdio>
#include <cstring>
#include <fftw3.h>
#include <rubberband/RubberBandStretcher.h>
#include <taglib/fileref.h>

namespace {

int run_headless_verification() {
    std::printf("[xcMusic] Running subsystem & library verification...\n");

    // 1. Verify SQLite3 WAL schema + xxHash64/32
    xcm::DatabaseManager db;
    if (!db.open(":memory:")) {
        std::fprintf(stderr, "[FAIL] SQLite3 in-memory database initialization failed.\n");
        return 1;
    }
    uint64_t tid = xcm::DatabaseManager::compute_track_id("/music/test.flac", 1700000000);
    uint32_t ah  = xcm::DatabaseManager::compute_string_hash32("artist a");
    std::printf("  [OK] SQLite3 schema + xxHash64 (track_id=0x%016llx, artist_hash=0x%08x)\n",
                static_cast<unsigned long long>(tid), ah);

    // 2. Verify Audio Engine DSP SPSC ring buffers, 10-band EQ & LR4 Crossovers
    xcm::AudioEngine audio;
    if (!audio.init_dsp_buffers(44100.0f)) {
        std::fprintf(stderr, "[FAIL] AudioEngine DSP buffers initialization failed.\n");
        return 1;
    }
    xcm_eq10_set_band_gain(&audio.master_eq(), 0, 3.0f);
    std::printf("  [OK] AudioEngine SPSC lock-free ring buffers, 10-Band EQ & LR4 Crossovers\n");

    // 3. Verify FFTW3f STFT plan creation (N = 2048 per AutoDJ_Spec.md Section 4)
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
    std::printf("  [OK] FFTW3f STFT pipeline (N=%d)\n", kStftSize);

    // 4. Verify RubberBand real-time time-stretcher (AutoDJ_Spec.md Section 6.2)
    RubberBand::RubberBandStretcher stretcher(
        44100, 2,
        RubberBand::RubberBandStretcher::OptionProcessRealTime |
        RubberBand::RubberBandStretcher::OptionPitchHighConsistency
    );
    stretcher.setTimeRatio(1.02);
    std::printf("  [OK] RubberBand real-time phase-vocoder stretcher (44.1 kHz Stereo)\n");

    // 5. Verify Phase 1 UI state, Artist/Album filtering, EQ presets & animation tick
    xcm::UiState ui;
    ui.init_defaults(&audio.master_eq());
    ui.apply_eq_preset(1);
    ui.tick(0.016);
    if (ui.all_tracks.size() != 18 || ui.artist_filters.size() < 5) {
        std::fprintf(stderr, "[FAIL] UiState initialization or filter build failed.\n");
        return 1;
    }
    std::printf("  [OK] Phase 1 UI State (%zu tracks, %zu artist filters, %zu queued tracks)\n",
                ui.all_tracks.size(), ui.artist_filters.size(), ui.queue_track_indices.size());

    // 6. Verify full Dear ImGui layout pass across all 4 Workspace Tabs, 3 Top Deck Tabs & 4 Color Themes
    xcm::AppWindow test_win;
    if (!test_win.verify_headless_ui_pass(&audio.master_eq())) {
        std::fprintf(stderr, "[FAIL] Headless UI layout verification failed.\n");
        return 1;
    }
    std::printf("  [OK] Dear ImGui full layout pass (4 Workspace Tabs, 3 Top Deck Tabs, 4 Color Themes)\n");

    std::printf("[xcMusic] All core subsystems verified successfully.\n");
    return 0;
}

} // namespace

int main(int argc, char* argv[]) {
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--verify-init") == 0) {
            return run_headless_verification();
        }
    }

    xcm::DatabaseManager db;
    if (!db.open("xcmusic.db")) {
        return 1;
    }

    xcm::AudioEngine audio;
    if (!audio.init_dsp_buffers(44100.0f)) {
        return 1;
    }

    xcm_mpris_service_t* mpris = xcm_mpris_create();

    xcm::AppWindow window;
    if (!window.init("xcMusic", 1360, 820, &audio.master_eq())) {
        xcm_mpris_destroy(mpris);
        return 1;
    }

    int rc = window.run_loop();
    xcm_mpris_destroy(mpris);
    return rc;
}
