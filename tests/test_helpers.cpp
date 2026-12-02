#include "test_helpers.hpp"
#include "platform/platform_fs.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <vector>

#include <ogg/ogg.h>
#include <opus/opus.h>
#ifdef XCMUSIC_HAS_VORBISENC
#include <vorbis/codec.h>
#include <vorbis/vorbisenc.h>
#endif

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

bool write_test_aiff_file(const std::string& path,
                          int sample_rate,
                          int duration_ms,
                          double freq_hz) {
    if (sample_rate <= 0 || duration_ms <= 0) return false;
    std::ofstream ofs(fs_from_utf8(path), std::ios::binary | std::ios::trunc);
    if (!ofs.is_open()) return false;

    auto write_be16 = [&](uint16_t v) {
        uint8_t b[2] = {static_cast<uint8_t>((v >> 8) & 0xFFu), static_cast<uint8_t>(v & 0xFFu)};
        ofs.write(reinterpret_cast<const char*>(b), 2);
    };
    auto write_be32 = [&](uint32_t v) {
        uint8_t b[4] = {
            static_cast<uint8_t>((v >> 24) & 0xFFu),
            static_cast<uint8_t>((v >> 16) & 0xFFu),
            static_cast<uint8_t>((v >>  8) & 0xFFu),
            static_cast<uint8_t>(v & 0xFFu)
        };
        ofs.write(reinterpret_cast<const char*>(b), 4);
    };
    auto write_ieee80 = [&](double val) {
        uint8_t ext[10] = {0};
        if (val > 0.0) {
            int exp = 0;
            double mant = std::frexp(val, &exp); // mant in [0.5, 1.0)
            uint16_t biased = static_cast<uint16_t>((exp - 1) + 16383);
            uint64_t sig    = static_cast<uint64_t>(std::ldexp(mant, 64));
            ext[0] = static_cast<uint8_t>((biased >> 8) & 0x7Fu);
            ext[1] = static_cast<uint8_t>(biased & 0xFFu);
            for (int i = 0; i < 8; ++i) {
                ext[2 + i] = static_cast<uint8_t>((sig >> (56 - i * 8)) & 0xFFu);
            }
        }
        ofs.write(reinterpret_cast<const char*>(ext), 10);
    };

    const uint32_t num_frames = static_cast<uint32_t>((static_cast<uint64_t>(sample_rate) * duration_ms) / 1000ULL);
    const uint32_t pcm_bytes  = num_frames * 2u * 2u; // Stereo 16-bit
    const uint32_t ssnd_sz    = 8u + pcm_bytes;
    const uint32_t form_sz    = 4u + (8u + 18u) + (8u + ssnd_sz);

    ofs.write("FORM", 4);
    write_be32(form_sz);
    ofs.write("AIFF", 4);

    ofs.write("COMM", 4);
    write_be32(18u);
    write_be16(2u);          // channels
    write_be32(num_frames);
    write_be16(16u);         // sample size
    write_ieee80(static_cast<double>(sample_rate));

    ofs.write("SSND", 4);
    write_be32(ssnd_sz);
    write_be32(0u);          // offset
    write_be32(0u);          // blockSize

    constexpr double kTwoPi = 6.28318530717958647692;
    for (uint32_t i = 0; i < num_frames; ++i) {
        const double t = static_cast<double>(i) / static_cast<double>(sample_rate);
        const int16_t l = static_cast<int16_t>(std::llround(0.45 * std::sin(kTwoPi * freq_hz * t) * 32767.0));
        const int16_t r = static_cast<int16_t>(std::llround(0.45 * std::cos(kTwoPi * freq_hz * t) * 32767.0));
        write_be16(static_cast<uint16_t>(l));
        write_be16(static_cast<uint16_t>(r));
    }
    return ofs.good();
}

bool write_test_flac_file(const std::string& path,
                          int sample_rate,
                          int duration_ms,
                          double freq_hz) {
    if (sample_rate != 44100 && sample_rate != 48000) {
        sample_rate = 44100;
    }
    if (duration_ms <= 0) return false;

    constexpr uint32_t kBlockSize = 1024u;
    const uint32_t raw_frames   = static_cast<uint32_t>((static_cast<uint64_t>(sample_rate) * duration_ms) / 1000ULL);
    const uint32_t num_blocks   = std::max<uint32_t>(1u, (raw_frames + kBlockSize - 1u) / kBlockSize);
    const uint64_t total_frames = static_cast<uint64_t>(num_blocks) * kBlockSize;

    auto flac_crc8 = [](const uint8_t* data, size_t len) -> uint8_t {
        uint8_t crc = 0;
        for (size_t i = 0; i < len; ++i) {
            crc ^= data[i];
            for (int b = 0; b < 8; ++b) {
                crc = (crc & 0x80u) ? static_cast<uint8_t>((crc << 1) ^ 0x07u)
                                    : static_cast<uint8_t>(crc << 1);
            }
        }
        return crc;
    };
    auto flac_crc16 = [](const uint8_t* data, size_t len) -> uint16_t {
        uint16_t crc = 0;
        for (size_t i = 0; i < len; ++i) {
            crc ^= static_cast<uint16_t>(data[i]) << 8;
            for (int b = 0; b < 8; ++b) {
                crc = (crc & 0x8000u) ? static_cast<uint16_t>((crc << 1) ^ 0x8005u)
                                      : static_cast<uint16_t>(crc << 1);
            }
        }
        return crc;
    };

    std::vector<uint8_t> out;
    out.reserve(static_cast<size_t>(total_frames * 4u + num_blocks * 16u + 64u));

    // Native FLAC magic + last STREAMINFO metadata block (34 bytes)
    out.insert(out.end(), {'f', 'L', 'a', 'C'});
    out.push_back(0x80u); // is_last = 1, type = 0 (STREAMINFO)
    out.push_back(0x00u);
    out.push_back(0x00u);
    out.push_back(34u);

    uint8_t si[34] = {0};
    si[0] = static_cast<uint8_t>((kBlockSize >> 8) & 0xFFu);
    si[1] = static_cast<uint8_t>(kBlockSize & 0xFFu);
    si[2] = si[0];
    si[3] = si[1];
    // min/max frame size (0 = unknown): si[4..9] = 0
    const uint32_t sr_u = static_cast<uint32_t>(sample_rate);
    const uint32_t ch_m1 = 1u;  // 2 channels -> 1
    const uint32_t bps_m1 = 15u;// 16 bps -> 15
    si[10] = static_cast<uint8_t>((sr_u >> 12) & 0xFFu);
    si[11] = static_cast<uint8_t>((sr_u >> 4) & 0xFFu);
    si[12] = static_cast<uint8_t>(((sr_u & 0x0Fu) << 4) | ((ch_m1 & 0x07u) << 1) | ((bps_m1 >> 4) & 0x01u));
    si[13] = static_cast<uint8_t>(((bps_m1 & 0x0Fu) << 4) | static_cast<uint8_t>((total_frames >> 32) & 0x0Fu));
    si[14] = static_cast<uint8_t>((total_frames >> 24) & 0xFFu);
    si[15] = static_cast<uint8_t>((total_frames >> 16) & 0xFFu);
    si[16] = static_cast<uint8_t>((total_frames >>  8) & 0xFFu);
    si[17] = static_cast<uint8_t>(total_frames & 0xFFu);
    // MD5 si[18..33] left zero (standard uncomputed MD5)
    out.insert(out.end(), si, si + 34);

    constexpr double kTwoPi = 6.28318530717958647692;
    const uint8_t sr_code   = (sample_rate == 48000) ? 0x0Au : 0x09u;
    const uint8_t bs_sr_byte = static_cast<uint8_t>((0x0Au << 4) | sr_code); // 0x0A = 1024 samples (256 * 2^(10-8))

    std::vector<uint8_t> frame;
    frame.reserve(kBlockSize * 4u + 32u);

    for (uint32_t blk = 0; blk < num_blocks; ++blk) {
        frame.clear();
        frame.push_back(0xFFu);
        frame.push_back(0xF8u); // Fixed block size sync
        frame.push_back(bs_sr_byte);
        frame.push_back(0x18u); // 2 independent channels (0001) + 16 bps (100) + 0

        // UTF-8 coded frame number
        if (blk < 0x80u) {
            frame.push_back(static_cast<uint8_t>(blk));
        } else if (blk < 0x800u) {
            frame.push_back(static_cast<uint8_t>(0xC0u | (blk >> 6)));
            frame.push_back(static_cast<uint8_t>(0x80u | (blk & 0x3Fu)));
        } else {
            frame.push_back(static_cast<uint8_t>(0xE0u | (blk >> 12)));
            frame.push_back(static_cast<uint8_t>(0x80u | ((blk >> 6) & 0x3Fu)));
            frame.push_back(static_cast<uint8_t>(0x80u | (blk & 0x3Fu)));
        }
        frame.push_back(flac_crc8(frame.data(), frame.size()));

        // Subframe 0 (Left) — VERBATIM (0x02)
        frame.push_back(0x02u);
        for (uint32_t i = 0; i < kBlockSize; ++i) {
            const double t = static_cast<double>(static_cast<uint64_t>(blk) * kBlockSize + i) /
                             static_cast<double>(sample_rate);
            const int16_t s = static_cast<int16_t>(std::llround(0.45 * std::sin(kTwoPi * freq_hz * t) * 32767.0));
            const uint16_t u = static_cast<uint16_t>(s);
            frame.push_back(static_cast<uint8_t>((u >> 8) & 0xFFu));
            frame.push_back(static_cast<uint8_t>(u & 0xFFu));
        }
        // Subframe 1 (Right) — VERBATIM (0x02)
        frame.push_back(0x02u);
        for (uint32_t i = 0; i < kBlockSize; ++i) {
            const double t = static_cast<double>(static_cast<uint64_t>(blk) * kBlockSize + i) /
                             static_cast<double>(sample_rate);
            const int16_t s = static_cast<int16_t>(std::llround(0.45 * std::cos(kTwoPi * freq_hz * t) * 32767.0));
            const uint16_t u = static_cast<uint16_t>(s);
            frame.push_back(static_cast<uint8_t>((u >> 8) & 0xFFu));
            frame.push_back(static_cast<uint8_t>(u & 0xFFu));
        }

        const uint16_t crc16 = flac_crc16(frame.data(), frame.size());
        frame.push_back(static_cast<uint8_t>((crc16 >> 8) & 0xFFu));
        frame.push_back(static_cast<uint8_t>(crc16 & 0xFFu));

        out.insert(out.end(), frame.begin(), frame.end());
    }

    std::ofstream ofs(fs_from_utf8(path), std::ios::binary | std::ios::trunc);
    if (!ofs.is_open()) return false;
    ofs.write(reinterpret_cast<const char*>(out.data()), static_cast<std::streamsize>(out.size()));
    return ofs.good();
}

bool write_test_mp3_file(const std::string& path, int duration_ms) {
    if (duration_ms <= 0) return false;
    // MPEG-1 Layer III, 128 kbps, 44100 Hz, Stereo, no padding -> 417 bytes / 1152 PCM frames (~26.122 ms)
    const uint32_t total_pcm = static_cast<uint32_t>((44100ULL * static_cast<uint64_t>(duration_ms)) / 1000ULL);
    const uint32_t n_frames  = std::max<uint32_t>(4u, (total_pcm + 1151u) / 1152u);

    std::ofstream ofs(fs_from_utf8(path), std::ios::binary | std::ios::trunc);
    if (!ofs.is_open()) return false;

    // Prepend a minimal valid 32-byte ID3v2.3 header (10-byte header + 22 zero padding bytes)
    // to exercise ID3v2 skipping across RemoteTrackCache probing as well!
    uint8_t id3[32] = {0};
    id3[0] = 'I'; id3[1] = 'D'; id3[2] = '3';
    id3[3] = 3;   id3[4] = 0;   id3[5] = 0;
    id3[9] = 22; // synchsafe size = 22
    ofs.write(reinterpret_cast<const char*>(id3), sizeof(id3));

    std::vector<uint8_t> mp3_frame(417u, 0u);
    mp3_frame[0] = 0xFFu;
    mp3_frame[1] = 0xFBu; // MPEG1 Layer III, no CRC
    mp3_frame[2] = 0x90u; // 128 kbps, 44100 Hz, pad=0
    mp3_frame[3] = 0x00u; // Stereo
    for (uint32_t f = 0; f < n_frames; ++f) {
        ofs.write(reinterpret_cast<const char*>(mp3_frame.data()), static_cast<std::streamsize>(mp3_frame.size()));
    }
    return ofs.good();
}

bool write_test_opus_file(const std::string& path, int duration_ms, double freq_hz) {
    if (duration_ms <= 0) return false;
    constexpr int kSr       = 48000;
    constexpr int kCh       = 2;
    constexpr int kFrameSz  = 960; // 20 ms @ 48 kHz
    const int n_packets     = std::max(5, (duration_ms + 19) / 20);

    int err = 0;
    OpusEncoder* enc = opus_encoder_create(kSr, kCh, OPUS_APPLICATION_AUDIO, &err);
    if (!enc || err != OPUS_OK) {
        if (enc) opus_encoder_destroy(enc);
        return false;
    }
    opus_encoder_ctl(enc, OPUS_SET_BITRATE(128000));
    opus_int32 pre_skip = 0;
    opus_encoder_ctl(enc, OPUS_GET_LOOKAHEAD(&pre_skip));
    if (pre_skip < 0) pre_skip = 312;

    std::ofstream ofs(fs_from_utf8(path), std::ios::binary | std::ios::trunc);
    if (!ofs.is_open()) {
        opus_encoder_destroy(enc);
        return false;
    }

    ogg_stream_state os{};
    ogg_stream_init(&os, 0x58434D31);

    auto flush_pages = [&](bool force_flush) {
        ogg_page og{};
        while ((force_flush ? ogg_stream_flush(&os, &og) : ogg_stream_pageout(&os, &og)) != 0) {
            ofs.write(reinterpret_cast<const char*>(og.header), og.header_len);
            ofs.write(reinterpret_cast<const char*>(og.body), og.body_len);
        }
    };

    // Packet 0: RFC 7845 OpusHead (19 bytes)
    uint8_t opus_head[19] = {0};
    std::memcpy(opus_head, "OpusHead", 8);
    opus_head[8]  = 1;                                              // Version
    opus_head[9]  = static_cast<uint8_t>(kCh);                      // Channels
    opus_head[10] = static_cast<uint8_t>(pre_skip & 0xFF);
    opus_head[11] = static_cast<uint8_t>((pre_skip >> 8) & 0xFF);
    opus_head[12] = static_cast<uint8_t>(kSr & 0xFF);
    opus_head[13] = static_cast<uint8_t>((kSr >> 8) & 0xFF);
    opus_head[14] = static_cast<uint8_t>((kSr >> 16) & 0xFF);
    opus_head[15] = static_cast<uint8_t>((kSr >> 24) & 0xFF);

    ogg_packet op{};
    op.packet     = opus_head;
    op.bytes      = sizeof(opus_head);
    op.b_o_s      = 1;
    op.e_o_s      = 0;
    op.granulepos = 0;
    op.packetno   = 0;
    ogg_stream_packetin(&os, &op);
    flush_pages(true);

    // Packet 1: OpusTags
    const char vendor[] = "xcMusic-test";
    const uint32_t vlen = static_cast<uint32_t>(std::strlen(vendor));
    std::vector<uint8_t> tags(8 + 4 + vlen + 4, 0u);
    std::memcpy(tags.data(), "OpusTags", 8);
    std::memcpy(tags.data() + 8, &vlen, 4);
    std::memcpy(tags.data() + 12, vendor, vlen);

    op.packet     = tags.data();
    op.bytes      = static_cast<long>(tags.size());
    op.b_o_s      = 0;
    op.e_o_s      = 0;
    op.granulepos = 0;
    op.packetno   = 1;
    ogg_stream_packetin(&os, &op);
    flush_pages(true);

    constexpr double kTwoPi = 6.28318530717958647692;
    std::vector<float> pcm(static_cast<size_t>(kFrameSz * kCh), 0.0f);
    std::vector<uint8_t> pkt(4000, 0u);
    ogg_int64_t granule = 0;

    for (int p = 0; p < n_packets; ++p) {
        for (int i = 0; i < kFrameSz; ++i) {
            const double t = static_cast<double>(p * kFrameSz + i) / static_cast<double>(kSr);
            pcm[2 * i]     = static_cast<float>(0.45 * std::sin(kTwoPi * freq_hz * t));
            pcm[2 * i + 1] = static_cast<float>(0.45 * std::cos(kTwoPi * freq_hz * t));
        }
        int enc_bytes = opus_encode_float(enc, pcm.data(), kFrameSz, pkt.data(), static_cast<opus_int32>(pkt.size()));
        if (enc_bytes <= 0) {
            ogg_stream_clear(&os);
            opus_encoder_destroy(enc);
            return false;
        }
        granule += kFrameSz;
        op.packet     = pkt.data();
        op.bytes      = enc_bytes;
        op.b_o_s      = 0;
        op.e_o_s      = (p + 1 == n_packets) ? 1 : 0;
        op.granulepos = granule;
        op.packetno   = 2 + p;
        ogg_stream_packetin(&os, &op);
        flush_pages(false);
    }
    flush_pages(true);

    ogg_stream_clear(&os);
    opus_encoder_destroy(enc);
    return ofs.good();
}

bool write_test_vorbis_file(const std::string& path,
                            int sample_rate,
                            int duration_ms,
                            double freq_hz) {
#ifdef XCMUSIC_HAS_VORBISENC
    if (sample_rate <= 0 || duration_ms <= 0) return false;
    std::ofstream ofs(fs_from_utf8(path), std::ios::binary | std::ios::trunc);
    if (!ofs.is_open()) return false;

    vorbis_info vi{};
    vorbis_info_init(&vi);
    if (vorbis_encode_init_vbr(&vi, 2, sample_rate, 0.4f) != 0) {
        vorbis_info_clear(&vi);
        return false;
    }

    vorbis_comment vc{};
    vorbis_comment_init(&vc);
    vorbis_comment_add_tag(&vc, "ENCODER", "xcMusic-test");

    vorbis_dsp_state vd{};
    vorbis_block vb{};
    vorbis_analysis_init(&vd, &vi);
    vorbis_block_init(&vd, &vb);

    ogg_stream_state os{};
    ogg_stream_init(&os, 0x58434D32);

    ogg_packet hdr{}, hdr_comm{}, hdr_code{};
    vorbis_analysis_headerout(&vd, &vc, &hdr, &hdr_comm, &hdr_code);
    ogg_stream_packetin(&os, &hdr);
    ogg_stream_packetin(&os, &hdr_comm);
    ogg_stream_packetin(&os, &hdr_code);

    ogg_page og{};
    while (ogg_stream_flush(&os, &og) != 0) {
        ofs.write(reinterpret_cast<const char*>(og.header), og.header_len);
        ofs.write(reinterpret_cast<const char*>(og.body), og.body_len);
    }

    const int total_frames = static_cast<int>((static_cast<int64_t>(sample_rate) * duration_ms) / 1000);
    constexpr double kTwoPi = 6.28318530717958647692;
    int emitted = 0;
    bool eos = false;

    while (!eos) {
        if (emitted < total_frames) {
            const int chunk = std::min(1024, total_frames - emitted);
            float** buf = vorbis_analysis_buffer(&vd, chunk);
            for (int i = 0; i < chunk; ++i) {
                const double t = static_cast<double>(emitted + i) / static_cast<double>(sample_rate);
                buf[0][i] = static_cast<float>(0.45 * std::sin(kTwoPi * freq_hz * t));
                buf[1][i] = static_cast<float>(0.45 * std::cos(kTwoPi * freq_hz * t));
            }
            vorbis_analysis_wrote(&vd, chunk);
            emitted += chunk;
        } else {
            vorbis_analysis_wrote(&vd, 0);
        }

        while (vorbis_analysis_blockout(&vd, &vb) == 1) {
            vorbis_analysis(&vb, nullptr);
            vorbis_bitrate_addblock(&vb);
            ogg_packet op{};
            while (vorbis_bitrate_flushpacket(&vd, &op) == 1) {
                ogg_stream_packetin(&os, &op);
                while (!eos && ogg_stream_pageout(&os, &og) != 0) {
                    ofs.write(reinterpret_cast<const char*>(og.header), og.header_len);
                    ofs.write(reinterpret_cast<const char*>(og.body), og.body_len);
                    if (ogg_page_eos(&og)) eos = true;
                }
            }
        }
    }

    ogg_stream_clear(&os);
    vorbis_block_clear(&vb);
    vorbis_dsp_clear(&vd);
    vorbis_comment_clear(&vc);
    vorbis_info_clear(&vi);
    return ofs.good();
#else
    (void)path;
    (void)sample_rate;
    (void)duration_ms;
    (void)freq_hz;
    return false;
#endif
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
