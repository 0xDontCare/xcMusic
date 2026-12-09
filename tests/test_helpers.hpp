#pragma once

#include <filesystem>
#include <string>

namespace xcm::test {

/**
 * RAII temporary directory scoped to a single test suite (safe under ctest -j).
 */
class TempDirGuard {
public:
    explicit TempDirGuard(const std::string& suite_name);
    ~TempDirGuard();

    TempDirGuard(const TempDirGuard&) = delete;
    TempDirGuard& operator=(const TempDirGuard&) = delete;

    const std::filesystem::path& path() const noexcept { return dir_; }

private:
    std::filesystem::path dir_;
};

bool write_test_wav_file(const std::string& path,
                         int sample_rate,
                         int duration_ms,
                         float target_bpm = 120.0f,
                         bool minor_key = true);

bool write_calibrated_sine_wav(const std::string& path,
                               int sample_rate,
                               int duration_ms,
                               double freq_hz,
                               double peak_amp);

bool write_test_aiff_file(const std::string& path,
                          int sample_rate,
                          int duration_ms,
                          double freq_hz = 440.0);

bool write_test_flac_file(const std::string& path,
                          int sample_rate,
                          int duration_ms,
                          double freq_hz = 440.0);

bool write_test_mp3_file(const std::string& path,
                         int duration_ms);

bool write_test_opus_file(const std::string& path,
                          int duration_ms,
                          double freq_hz = 440.0);

bool write_test_vorbis_file(const std::string& path,
                            int sample_rate,
                            int duration_ms,
                            double freq_hz = 440.0);

bool write_test_png_2x2(const std::string& path);

bool write_test_checkerboard_png(const std::string& path, int width, int height);

// Modular verification test suite entrypoints (return 0 on pass, non-zero on failure)
int run_suite_db_library();
int run_suite_audio_dsp();
int run_suite_autodj();
int run_suite_replaygain();
int run_suite_ui_themes();
int run_suite_mpris();
int run_suite_lan_mesh();
int run_suite_live_radio();

} // namespace xcm::test
