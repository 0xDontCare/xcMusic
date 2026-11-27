#include "test_helpers.hpp"
#include "platform/platform_fs.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <vector>

#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

namespace xcm::test {

TempDirGuard::TempDirGuard(const std::string& suite_name) {
    namespace fs = std::filesystem;
    std::error_code ec;
#ifdef _WIN32
    const long pid = static_cast<long>(::_getpid());
#else
    const long pid = static_cast<long>(::getpid());
#endif
    const std::string leaf = "xcmusic_test_" + suite_name + "_" + std::to_string(pid);
    dir_ = fs::temp_directory_path(ec) / fs_from_utf8(leaf);
    fs::remove_all(dir_, ec);
    fs::create_directories(dir_, ec);
}

TempDirGuard::~TempDirGuard() {
    std::error_code ec;
    if (!dir_.empty()) {
        std::filesystem::remove_all(dir_, ec);
    }
}

bool write_test_wav_file(const std::string& path,
                         int sample_rate,
                         int duration_ms,
                         float target_bpm,
                         bool minor_key) {
    std::ofstream ofs(fs_from_utf8(path), std::ios::binary | std::ios::trunc);
    if (!ofs.is_open()) return false;

    const int channels = 2;
    const int bits_per_sample = 16;
    const int num_frames = static_cast<int>((static_cast<int64_t>(sample_rate) * static_cast<int64_t>(duration_ms)) / 1000);
    const uint32_t data_bytes = static_cast<uint32_t>(num_frames * channels * (bits_per_sample / 8));
    const uint32_t riff_size  = 36 + data_bytes;
    const uint32_t byte_rate  = static_cast<uint32_t>(sample_rate * channels * (bits_per_sample / 8));
    const uint16_t block_align = static_cast<uint16_t>(channels * (bits_per_sample / 8));
    const uint32_t fmt_size   = 16;
    const uint16_t audio_fmt  = 1; // PCM
    const uint16_t ch16       = static_cast<uint16_t>(channels);
    const uint32_t sr32       = static_cast<uint32_t>(sample_rate);
    const uint16_t bps16      = static_cast<uint16_t>(bits_per_sample);

    ofs.write("RIFF", 4);
    ofs.write(reinterpret_cast<const char*>(&riff_size), 4);
    ofs.write("WAVEfmt ", 8);
    ofs.write(reinterpret_cast<const char*>(&fmt_size), 4);
    ofs.write(reinterpret_cast<const char*>(&audio_fmt), 2);
    ofs.write(reinterpret_cast<const char*>(&ch16), 2);
    ofs.write(reinterpret_cast<const char*>(&sr32), 4);
    ofs.write(reinterpret_cast<const char*>(&byte_rate), 4);
    ofs.write(reinterpret_cast<const char*>(&block_align), 2);
    ofs.write(reinterpret_cast<const char*>(&bps16), 2);
    ofs.write("data", 4);
    ofs.write(reinterpret_cast<const char*>(&data_bytes), 4);

    constexpr float kTwoPi = 6.2831853071795864769f;
    const float beat_period_sec = 60.0f / std::max(60.0f, target_bpm);
    const float total_sec       = static_cast<float>(duration_ms) / 1000.0f;

    // A minor (A3=220, C4=261.63, E4=329.63 -> 8A) vs C major (C4=261.63, E4=329.63, G4=392.00 -> 8B)
    const float f_root  = minor_key ? 220.00f : 261.63f;
    const float f_third = minor_key ? 261.63f : 329.63f;
    const float f_fifth = minor_key ? 329.63f : 392.00f;

    for (int i = 0; i < num_frames; ++i) {
        float t = static_cast<float>(i) / static_cast<float>(sample_rate);
        float rel_pos = t / std::max(0.1f, total_sec);

        int   beat_idx    = static_cast<int>(t / beat_period_sec);
        float beat_phase  = std::fmod(t, beat_period_sec);
        bool  is_downbeat = ((beat_idx % 4) == 0);

        float kick_env = std::exp(-beat_phase * 28.0f) * (is_downbeat ? 1.0f : 0.65f);
        float kick_sig = std::sin(kTwoPi * (65.0f + 55.0f * kick_env) * beat_phase) * kick_env;
        float click_env = std::exp(-beat_phase * 140.0f) * (is_downbeat ? 0.55f : 0.35f);
        float click_sig = std::sin(kTwoPi * 2200.0f * beat_phase) * click_env;

        float sec_gain = (rel_pos < 0.25f) ? 0.45f : ((rel_pos < 0.72f) ? 1.0f : 0.40f);
        float harm = 0.50f * std::sin(kTwoPi * f_root * t) +
                     0.30f * std::sin(kTwoPi * f_third * t) +
                     0.25f * std::sin(kTwoPi * f_fifth * t) +
                     0.15f * std::sin(kTwoPi * (f_root * 2.0f) * t);

        float vocal_mid = 0.0f;
        float side_diff = 0.0f;
        if (rel_pos >= 0.28f && rel_pos <= 0.68f) {
            vocal_mid = 0.35f * std::sin(kTwoPi * (f_root * 2.0f) * t) +
                        0.20f * std::sin(kTwoPi * (f_fifth * 2.0f) * t);
        } else {
            side_diff = 0.20f * std::sin(kTwoPi * (f_third * 2.0f) * t);
        }

        float mid_val = (0.48f * kick_sig + 0.18f * click_sig + 0.34f * sec_gain * harm + vocal_mid);
        float l_val   = std::clamp(mid_val + side_diff, -0.98f, 0.98f);
        float r_val   = std::clamp(mid_val - side_diff, -0.98f, 0.98f);

        int16_t sample_l = static_cast<int16_t>(l_val * 24000.0f);
        int16_t sample_r = static_cast<int16_t>(r_val * 24000.0f);
        ofs.write(reinterpret_cast<const char*>(&sample_l), 2);
        ofs.write(reinterpret_cast<const char*>(&sample_r), 2);
    }
    return ofs.good();
}

bool write_calibrated_sine_wav(const std::string& path,
                               int sample_rate,
                               int duration_ms,
                               double freq_hz,
                               double peak_amp) {
    std::ofstream ofs(fs_from_utf8(path), std::ios::binary | std::ios::trunc);
    if (!ofs.is_open()) return false;
    const uint32_t num_frames = static_cast<uint32_t>((static_cast<uint64_t>(sample_rate) * duration_ms) / 1000ULL);
    const uint16_t channels = 2;
    const uint16_t bits_per_sample = 16;
    const uint32_t data_bytes = num_frames * channels * (bits_per_sample / 8);
    const uint32_t riff_size = 36 + data_bytes;
    const uint32_t byte_rate = static_cast<uint32_t>(sample_rate) * channels * (bits_per_sample / 8);
    const uint16_t block_align = channels * (bits_per_sample / 8);
    const uint32_t fmt_chunk_sz = 16;
    const uint16_t audio_fmt = 1;

    ofs.write("RIFF", 4);
    ofs.write(reinterpret_cast<const char*>(&riff_size), 4);
    ofs.write("WAVE", 4);
    ofs.write("fmt ", 4);
    ofs.write(reinterpret_cast<const char*>(&fmt_chunk_sz), 4);
    ofs.write(reinterpret_cast<const char*>(&audio_fmt), 2);
    ofs.write(reinterpret_cast<const char*>(&channels), 2);
    uint32_t sr_u32 = static_cast<uint32_t>(sample_rate);
    ofs.write(reinterpret_cast<const char*>(&sr_u32), 4);
    ofs.write(reinterpret_cast<const char*>(&byte_rate), 4);
    ofs.write(reinterpret_cast<const char*>(&block_align), 2);
    ofs.write(reinterpret_cast<const char*>(&bits_per_sample), 2);
    ofs.write("data", 4);
    ofs.write(reinterpret_cast<const char*>(&data_bytes), 4);

    constexpr double kTwoPi = 6.28318530717958647692;
    for (uint32_t i = 0; i < num_frames; ++i) {
        const double t = static_cast<double>(i) / static_cast<double>(sample_rate);
        const double v = std::clamp(peak_amp * std::sin(kTwoPi * freq_hz * t), -1.0, 1.0);
        const int16_t s = static_cast<int16_t>(std::llround(v * 32767.0));
        ofs.write(reinterpret_cast<const char*>(&s), 2);
        ofs.write(reinterpret_cast<const char*>(&s), 2);
    }
    return ofs.good();
}

bool write_test_png_2x2(const std::string& path) {
    static const uint8_t kPng2x2[76] = {
        0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A, 0x00, 0x00, 0x00, 0x0D,
        0x49, 0x48, 0x44, 0x52, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x02,
        0x08, 0x06, 0x00, 0x00, 0x00, 0x72, 0xB6, 0x0D, 0x24, 0x00, 0x00, 0x00,
        0x13, 0x49, 0x44, 0x41, 0x54, 0x78, 0x9C, 0x63, 0xF8, 0xCF, 0xC0, 0xF0,
        0x1F, 0x0C, 0x19, 0x18, 0xFE, 0x83, 0x01, 0x00, 0x49, 0xC8, 0x09, 0xF7,
        0x14, 0x63, 0x32, 0x9D, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4E, 0x44,
        0xAE, 0x42, 0x60, 0x82
    };
    std::ofstream ofs(fs_from_utf8(path), std::ios::binary | std::ios::trunc);
    if (!ofs.is_open()) return false;
    ofs.write(reinterpret_cast<const char*>(kPng2x2), sizeof(kPng2x2));
    return ofs.good();
}

bool write_test_checkerboard_png(const std::string& path, int width, int height) {
    if (width <= 0 || height <= 0) return false;

    auto be32 = [](std::vector<uint8_t>& out, uint32_t v) {
        out.push_back(static_cast<uint8_t>((v >> 24) & 0xFFu));
        out.push_back(static_cast<uint8_t>((v >> 16) & 0xFFu));
        out.push_back(static_cast<uint8_t>((v >>  8) & 0xFFu));
        out.push_back(static_cast<uint8_t>((v >>  0) & 0xFFu));
    };

    auto crc32 = [](const uint8_t* data, size_t len) -> uint32_t {
        uint32_t c = 0xFFFFFFFFu;
        for (size_t i = 0; i < len; ++i) {
            c ^= data[i];
            for (int b = 0; b < 8; ++b) {
                c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            }
        }
        return c ^ 0xFFFFFFFFu;
    };

    auto append_chunk = [&](std::vector<uint8_t>& png, const char tag[4], const std::vector<uint8_t>& payload) {
        be32(png, static_cast<uint32_t>(payload.size()));
        const size_t crc_start = png.size();
        png.insert(png.end(), tag, tag + 4);
        png.insert(png.end(), payload.begin(), payload.end());
        const uint32_t c = crc32(png.data() + crc_start, png.size() - crc_start);
        be32(png, c);
    };

    // Build raw RGB scanlines with 1px alternating black(0) / white(255) checkerboard
    const size_t row_bytes = 1u + static_cast<size_t>(width) * 3u;
    std::vector<uint8_t> raw(static_cast<size_t>(height) * row_bytes, 0u);
    for (int y = 0; y < height; ++y) {
        uint8_t* row = raw.data() + static_cast<size_t>(y) * row_bytes;
        row[0] = 0u; // PNG filter type: None
        for (int x = 0; x < width; ++x) {
            const uint8_t v = (((x + y) & 1) == 0) ? 0u : 255u;
            row[1u + static_cast<size_t>(x) * 3u + 0u] = v;
            row[1u + static_cast<size_t>(x) * 3u + 1u] = v;
            row[1u + static_cast<size_t>(x) * 3u + 2u] = v;
        }
    }

    // Wrap raw scanlines in valid uncompressed zlib stream (stored DEFLATE blocks + Adler-32)
    std::vector<uint8_t> zstream;
    zstream.reserve(raw.size() + 64u);
    zstream.push_back(0x78u);
    zstream.push_back(0x01u);

    uint32_t s1 = 1u, s2 = 0u;
    for (uint8_t b : raw) {
        s1 = (s1 + b) % 65521u;
        s2 = (s2 + s1) % 65521u;
    }

    size_t pos = 0;
    while (pos < raw.size()) {
        const size_t chunk_len = std::min<size_t>(65535u, raw.size() - pos);
        const bool is_last = (pos + chunk_len >= raw.size());
        zstream.push_back(is_last ? 0x01u : 0x00u);
        const uint16_t len16  = static_cast<uint16_t>(chunk_len);
        const uint16_t nlen16 = static_cast<uint16_t>(~len16);
        zstream.push_back(static_cast<uint8_t>(len16 & 0xFFu));
        zstream.push_back(static_cast<uint8_t>((len16 >> 8) & 0xFFu));
        zstream.push_back(static_cast<uint8_t>(nlen16 & 0xFFu));
        zstream.push_back(static_cast<uint8_t>((nlen16 >> 8) & 0xFFu));
        zstream.insert(zstream.end(), raw.begin() + static_cast<std::ptrdiff_t>(pos),
                       raw.begin() + static_cast<std::ptrdiff_t>(pos + chunk_len));
        pos += chunk_len;
    }
    be32(zstream, (s2 << 16) | s1);

    std::vector<uint8_t> png = {0x89u, 0x50u, 0x4Eu, 0x47u, 0x0Du, 0x0Au, 0x1Au, 0x0Au};
    std::vector<uint8_t> ihdr;
    be32(ihdr, static_cast<uint32_t>(width));
    be32(ihdr, static_cast<uint32_t>(height));
    ihdr.push_back(8u); // bit depth
    ihdr.push_back(2u); // color type: Truecolor RGB
    ihdr.push_back(0u); // compression
    ihdr.push_back(0u); // filter
    ihdr.push_back(0u); // interlace
    append_chunk(png, "IHDR", ihdr);
    append_chunk(png, "IDAT", zstream);
    append_chunk(png, "IEND", {});

    std::ofstream ofs(fs_from_utf8(path), std::ios::binary | std::ios::trunc);
    if (!ofs.is_open()) return false;
    ofs.write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
    return ofs.good();
}

} // namespace xcm::test
