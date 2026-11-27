#include "audio/decoder.hpp"
#include "platform/platform_fs.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <miniaudio.h>
#include <opus/opusfile.h>
#include <vector>
#include <vorbis/vorbisfile.h>

namespace xcm {

namespace {

// =============================================================================
// Magic Byte & MPEG Frame Header Validation Helpers
// =============================================================================
struct MpegHeaderInfo {
    bool valid          = false;
    int  frame_bytes    = 0;
    int  sample_rate_hz = 0;
    int  bitrate_kbps   = 0;
};

MpegHeaderInfo parse_mpeg_frame_header(const uint8_t* h) {
    MpegHeaderInfo res{};
    // 11-bit frame sync: 0xFF and top 3 bits of h[1] == 0xE0
    if (h[0] != 0xFF || (h[1] & 0xE0) != 0xE0) {
        return res;
    }

    int version_id = (h[1] >> 3) & 0x03; // 0=MPEG2.5, 1=reserved, 2=MPEG2, 3=MPEG1
    int layer_id   = (h[1] >> 1) & 0x03; // 0=reserved, 1=Layer III, 2=Layer II, 3=Layer I
    int br_idx     = (h[2] >> 4) & 0x0F; // 0=free, 15=bad
    int sr_idx     = (h[2] >> 2) & 0x03; // 3=reserved
    int padding    = (h[2] >> 1) & 0x01;

    if (version_id == 1 || layer_id == 0 || br_idx == 0 || br_idx == 15 || sr_idx == 3) {
        return res;
    }

    static const int kSampleRates[4][3] = {
        {11025, 12000, 8000},  // MPEG 2.5
        {0,     0,     0},     // Reserved
        {22050, 24000, 16000}, // MPEG 2
        {44100, 48000, 32000}  // MPEG 1
    };

    // Bitrate tables in kbps
    static const int kBitrateMpeg1Layer3[16] = {
        0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 0
    };
    static const int kBitrateMpeg1Layer2[16] = {
        0, 32, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 384, 0
    };
    static const int kBitrateMpeg1Layer1[16] = {
        0, 32, 64, 96, 128, 160, 192, 224, 256, 288, 320, 352, 384, 416, 448, 0
    };
    static const int kBitrateMpeg2Layer1[16] = {
        0, 32, 48, 56, 64, 80, 96, 112, 128, 144, 160, 176, 192, 224, 256, 0
    };
    static const int kBitrateMpeg2Layer23[16] = {
        0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160, 0
    };

    int sr = kSampleRates[version_id][sr_idx];
    if (sr <= 0) return res;

    int br = 0;
    if (version_id == 3) { // MPEG 1
        if (layer_id == 1)      br = kBitrateMpeg1Layer3[br_idx];
        else if (layer_id == 2) br = kBitrateMpeg1Layer2[br_idx];
        else                    br = kBitrateMpeg1Layer1[br_idx];
    } else { // MPEG 2 / 2.5
        if (layer_id == 3)      br = kBitrateMpeg2Layer1[br_idx];
        else                    br = kBitrateMpeg2Layer23[br_idx];
    }
    if (br <= 0) return res;

    int frame_len = 0;
    if (layer_id == 3) { // Layer I
        frame_len = ((12 * br * 1000 / sr) + padding) * 4;
    } else if (layer_id == 1 && version_id != 3) { // MPEG 2/2.5 Layer III
        frame_len = (72 * br * 1000 / sr) + padding;
    } else {
        frame_len = (144 * br * 1000 / sr) + padding;
    }

    if (frame_len < 24 || frame_len > 4608) {
        return res;
    }

    res.valid          = true;
    res.frame_bytes    = frame_len;
    res.sample_rate_hz = sr;
    res.bitrate_kbps   = br;
    return res;
}

// =============================================================================
// Modular Codec Backend 1: Ogg Opus (opusfile via UTF-8/UTF-16 FILE* callbacks)
// =============================================================================
namespace opus_io {

int read_cb(void* stream, unsigned char* ptr, int nbytes) {
    if (!stream || nbytes <= 0) return 0;
    size_t got = std::fread(ptr, 1, static_cast<size_t>(nbytes), static_cast<std::FILE*>(stream));
    return static_cast<int>(got);
}

int seek_cb(void* stream, opus_int64 offset, int whence) {
    if (!stream) return -1;
#ifdef _WIN32
    return _fseeki64(static_cast<std::FILE*>(stream), static_cast<__int64>(offset), whence);
#else
    return fseeko(static_cast<std::FILE*>(stream), static_cast<off_t>(offset), whence);
#endif
}

opus_int64 tell_cb(void* stream) {
    if (!stream) return -1;
#ifdef _WIN32
    return static_cast<opus_int64>(_ftelli64(static_cast<std::FILE*>(stream)));
#else
    return static_cast<opus_int64>(ftello(static_cast<std::FILE*>(stream)));
#endif
}

int close_cb(void* stream) {
    if (!stream) return 0;
    return std::fclose(static_cast<std::FILE*>(stream));
}

const OpusFileCallbacks kCallbacks = {
    &read_cb,
    &seek_cb,
    &tell_cb,
    &close_cb
};

} // namespace opus_io

class OpusCodecBackend final : public ICodecBackend {
public:
    ~OpusCodecBackend() override { close(); }

    bool supports_format(AudioCodecFormat fmt) const noexcept override {
        return fmt == AudioCodecFormat::OggOpus;
    }

    bool open(const std::string& filepath,
              uint32_t target_sample_rate,
              const AudioFormatProbe& probe,
              AudioStreamInfo& out_info,
              uint64_t& out_total_frames) override {
        close();
        target_sr_ = (target_sample_rate > 0) ? target_sample_rate : 48000;

        std::FILE* fp = fopen_utf8(filepath, "rb");
        if (!fp) {
            return false;
        }
        int err = 0;
        opus_file_ = op_open_callbacks(fp, &opus_io::kCallbacks, nullptr, 0, &err);
        if (!opus_file_ || err != 0) {
            if (!opus_file_) {
                std::fclose(fp);
            }
            close();
            return false;
        }

        ogg_int64_t pcm_total = op_pcm_total(opus_file_, -1);
        if (pcm_total <= 0) {
            close();
            return false;
        }

        double dur = static_cast<double>(pcm_total) / 48000.0;
        opus_int32 br = op_bitrate(opus_file_, -1);
        const OpusHead* head = op_head(opus_file_, -1);

        out_info.sample_rate_hz = 48000;
        out_info.channels       = head ? std::clamp(head->channel_count, 1, 2) : 2;
        out_info.bitrate_kbps   = (br > 0) ? static_cast<int>(br / 1000) : 160;
        out_info.duration_sec   = dur;
        out_info.format         = probe.format;
        out_info.mime_type      = probe.mime_type;
        out_info.codec_name     = probe.codec_name;
        out_total_frames        = static_cast<uint64_t>(dur * target_sr_);
        return true;
    }

    size_t read_stereo_frames(float* out_lr, size_t frame_count) override {
        if (!opus_file_ || !out_lr || frame_count == 0) return 0;
        size_t total_got = 0;
        while (total_got < frame_count) {
            int ret = op_read_float_stereo(
                opus_file_,
                &out_lr[2 * total_got],
                static_cast<int>((frame_count - total_got) * 2)
            );
            if (ret <= 0) break;
            total_got += static_cast<size_t>(ret);
        }
        return total_got;
    }

    bool seek_to_frame(uint64_t /*target_frame*/, double target_sec) override {
        if (!opus_file_) return false;
        return op_pcm_seek(opus_file_, static_cast<ogg_int64_t>(target_sec * 48000.0)) == 0;
    }

    void close() override {
        if (opus_file_) {
            op_free(opus_file_);
            opus_file_ = nullptr;
        }
    }

private:
    OggOpusFile* opus_file_ = nullptr;
    uint32_t     target_sr_ = 48000;
};

// =============================================================================
// Modular Codec Backend 2: Ogg Vorbis (libvorbisfile)
// =============================================================================
class VorbisCodecBackend final : public ICodecBackend {
public:
    ~VorbisCodecBackend() override { close(); }

    bool supports_format(AudioCodecFormat fmt) const noexcept override {
        return fmt == AudioCodecFormat::OggVorbis;
    }

    bool open(const std::string& filepath,
              uint32_t target_sample_rate,
              const AudioFormatProbe& probe,
              AudioStreamInfo& out_info,
              uint64_t& out_total_frames) override {
        close();
        target_sr_ = (target_sample_rate > 0) ? target_sample_rate : 44100;

        std::FILE* fp = fopen_utf8(filepath, "rb");
        if (!fp) {
            return false;
        }
        vorbis_file_ = new OggVorbis_File{};
        if (ov_open_callbacks(fp, vorbis_file_, nullptr, 0, OV_CALLBACKS_DEFAULT) != 0) {
            std::fclose(fp);
            delete vorbis_file_;
            vorbis_file_ = nullptr;
            return false;
        }

        vorbis_info* vi = ov_info(vorbis_file_, -1);
        double dur = ov_time_total(vorbis_file_, -1);
        if (!vi || vi->channels <= 0 || vi->rate <= 0 || dur <= 0.0) {
            close();
            return false;
        }

        out_info.sample_rate_hz = static_cast<int>(vi->rate);
        out_info.channels       = std::clamp(vi->channels, 1, 2);
        out_info.bitrate_kbps   = (vi->bitrate_nominal > 0)
                                      ? static_cast<int>(vi->bitrate_nominal / 1000)
                                      : 192;
        out_info.duration_sec   = dur;
        out_info.format         = probe.format;
        out_info.mime_type      = probe.mime_type;
        out_info.codec_name     = probe.codec_name;
        target_sr_              = (target_sample_rate > 0) ? target_sample_rate : static_cast<uint32_t>(vi->rate);
        out_total_frames        = static_cast<uint64_t>(dur * target_sr_);
        return true;
    }

    size_t read_stereo_frames(float* out_lr, size_t frame_count) override {
        if (!vorbis_file_ || !out_lr || frame_count == 0) return 0;
        size_t total_got = 0;
        while (total_got < frame_count) {
            float** pcm = nullptr;
            int bitstream = 0;
            long ret = ov_read_float(vorbis_file_, &pcm,
                                     static_cast<int>(frame_count - total_got),
                                     &bitstream);
            if (ret <= 0) break;
            vorbis_info* vi = ov_info(vorbis_file_, bitstream);
            int ch = vi ? vi->channels : 2;
            for (long i = 0; i < ret; ++i) {
                float l = pcm[0][i];
                float r = (ch > 1) ? pcm[1][i] : l;
                out_lr[2 * (total_got + i)]     = l;
                out_lr[2 * (total_got + i) + 1] = r;
            }
            total_got += static_cast<size_t>(ret);
        }
        return total_got;
    }

    bool seek_to_frame(uint64_t /*target_frame*/, double target_sec) override {
        if (!vorbis_file_) return false;
        return ov_time_seek(vorbis_file_, target_sec) == 0;
    }

    void close() override {
        if (vorbis_file_) {
            ov_clear(vorbis_file_);
            delete vorbis_file_;
            vorbis_file_ = nullptr;
        }
    }

private:
    OggVorbis_File* vorbis_file_ = nullptr;
    uint32_t        target_sr_   = 44100;
};

// =============================================================================
// Modular Codec Backend 3: Miniaudio Multi-Codec (FLAC, WAV, MP3, AIFF)
// =============================================================================
class MiniaudioCodecBackend final : public ICodecBackend {
public:
    ~MiniaudioCodecBackend() override { close(); }

    bool supports_format(AudioCodecFormat fmt) const noexcept override {
        return fmt == AudioCodecFormat::Flac ||
               fmt == AudioCodecFormat::Wav ||
               fmt == AudioCodecFormat::Aiff ||
               fmt == AudioCodecFormat::MpegAudio;
    }

    bool open(const std::string& filepath,
              uint32_t target_sample_rate,
              const AudioFormatProbe& probe,
              AudioStreamInfo& out_info,
              uint64_t& out_total_frames) override {
        close();

        ma_dec_ = new ma_decoder{};
        // target_sample_rate == 0 preserves native stream sample rate (used by ReplayGain 2.0 scanner)
        ma_decoder_config cfg = ma_decoder_config_init(ma_format_f32, 2, target_sample_rate);
#ifdef _WIN32
        const std::wstring wpath = utf8_to_wide(filepath);
        const ma_result init_rc = wpath.empty()
                                      ? MA_INVALID_ARGS
                                      : ma_decoder_init_file_w(wpath.c_str(), &cfg, ma_dec_);
#else
        const ma_result init_rc = ma_decoder_init_file(filepath.c_str(), &cfg, ma_dec_);
#endif
        if (init_rc != MA_SUCCESS) {
            delete ma_dec_;
            ma_dec_ = nullptr;
            return false;
        }
        target_sr_ = (target_sample_rate > 0)
                         ? target_sample_rate
                         : ((ma_dec_->outputSampleRate > 0) ? ma_dec_->outputSampleRate : 44100u);

        ma_uint64 len_frames = 0;
        ma_decoder_get_length_in_pcm_frames(ma_dec_, &len_frames);
        if (len_frames == 0) {
            // Verify we can actually decode at least 1 PCM frame if length wasn't in header
            float test_frame[2] = {0.0f, 0.0f};
            ma_uint64 got = 0;
            if (ma_decoder_read_pcm_frames(ma_dec_, test_frame, 1, &got) != MA_SUCCESS || got == 0) {
                close();
                return false;
            }
            ma_decoder_seek_to_pcm_frame(ma_dec_, 0);
        }

        std::error_code ec;
        uint64_t fsize = std::filesystem::file_size(fs_from_utf8(filepath), ec);
        double dur = (len_frames > 0)
                         ? (static_cast<double>(len_frames) / static_cast<double>(target_sr_))
                         : 0.0;
        if (dur <= 0.0) {
            close();
            return false;
        }

        int br_kbps = (dur > 0.05 && fsize > 0)
                          ? static_cast<int>((static_cast<double>(fsize) * 8.0) / (dur * 1000.0))
                          : 320;

        out_info.sample_rate_hz = static_cast<int>(target_sr_);
        out_info.channels       = 2;
        out_info.bitrate_kbps   = std::max(8, br_kbps);
        out_info.duration_sec   = dur;
        out_info.format         = probe.format;
        out_info.mime_type      = probe.mime_type;
        out_info.codec_name     = probe.codec_name;
        out_total_frames        = len_frames;
        return true;
    }

    size_t read_stereo_frames(float* out_lr, size_t frame_count) override {
        if (!ma_dec_ || !out_lr || frame_count == 0) return 0;
        ma_uint64 frames_read = 0;
        ma_decoder_read_pcm_frames(ma_dec_, out_lr, frame_count, &frames_read);
        return static_cast<size_t>(frames_read);
    }

    bool seek_to_frame(uint64_t target_frame, double /*target_sec*/) override {
        if (!ma_dec_) return false;
        return ma_decoder_seek_to_pcm_frame(ma_dec_, target_frame) == MA_SUCCESS;
    }

    void close() override {
        if (ma_dec_) {
            ma_decoder_uninit(ma_dec_);
            delete ma_dec_;
            ma_dec_ = nullptr;
        }
    }

private:
    ma_decoder* ma_dec_    = nullptr;
    uint32_t    target_sr_ = 44100;
};

// Factory table for modular codec instantiation
using CodecBackendFactory = std::unique_ptr<ICodecBackend> (*)();

static const CodecBackendFactory kCodecBackendFactories[] = {
    []() -> std::unique_ptr<ICodecBackend> { return std::make_unique<OpusCodecBackend>(); },
    []() -> std::unique_ptr<ICodecBackend> { return std::make_unique<VorbisCodecBackend>(); },
    []() -> std::unique_ptr<ICodecBackend> { return std::make_unique<MiniaudioCodecBackend>(); }
};

} // namespace

// =============================================================================
// TrackDecoder Implementation
// =============================================================================
TrackDecoder::TrackDecoder() = default;

TrackDecoder::~TrackDecoder() {
    close();
}

AudioFormatProbe TrackDecoder::probe_magic_signature(const std::string& filepath) {
    AudioFormatProbe probe{};
    std::error_code ec;
    const std::filesystem::path fpath = fs_from_utf8(filepath);
    if (filepath.empty() ||
        !std::filesystem::exists(fpath, ec) ||
        !std::filesystem::is_regular_file(fpath, ec)) {
        return probe;
    }

    std::ifstream ifs(fpath, std::ios::binary);
    if (!ifs.is_open()) {
        return probe;
    }

    uint8_t hdr[512] = {0};
    ifs.read(reinterpret_cast<char*>(hdr), sizeof(hdr));
    std::streamsize nread = ifs.gcount();
    if (nread < 12) {
        return probe;
    }

    // Skip leading ID3v2 tag(s) if present ("ID3" + version + flags + 4-byte synchsafe size)
    uint64_t stream_offset = 0;
    while (nread >= 10 && hdr[0] == 'I' && hdr[1] == 'D' && hdr[2] == '3' &&
           hdr[3] < 0xFF && hdr[4] < 0xFF &&
           (hdr[6] & 0x80) == 0 && (hdr[7] & 0x80) == 0 &&
           (hdr[8] & 0x80) == 0 && (hdr[9] & 0x80) == 0) {
        uint32_t tag_sz = (static_cast<uint32_t>(hdr[6] & 0x7F) << 21) |
                          (static_cast<uint32_t>(hdr[7] & 0x7F) << 14) |
                          (static_cast<uint32_t>(hdr[8] & 0x7F) << 7)  |
                          static_cast<uint32_t>(hdr[9] & 0x7F);
        uint32_t footer_sz = (hdr[5] & 0x10) ? 10U : 0U;
        stream_offset += 10ULL + tag_sz + footer_sz;

        ifs.clear();
        ifs.seekg(static_cast<std::streamoff>(stream_offset), std::ios::beg);
        if (!ifs.good()) {
            return probe;
        }
        std::memset(hdr, 0, sizeof(hdr));
        ifs.read(reinterpret_cast<char*>(hdr), sizeof(hdr));
        nread = ifs.gcount();
        if (nread < 4) {
            return probe;
        }
    }

    // 1. Native FLAC ("fLaC")
    if (nread >= 4 && std::memcmp(hdr, "fLaC", 4) == 0) {
        probe.format          = AudioCodecFormat::Flac;
        probe.mime_type       = "audio/flac";
        probe.codec_name      = "FLAC";
        probe.signature_valid = true;
        return probe;
    }

    // 2. RIFF / RF64 WAVE ("RIFF....WAVE" or "RF64....WAVE")
    if (nread >= 12 &&
        (std::memcmp(hdr, "RIFF", 4) == 0 || std::memcmp(hdr, "RF64", 4) == 0) &&
        std::memcmp(hdr + 8, "WAVE", 4) == 0) {
        probe.format          = AudioCodecFormat::Wav;
        probe.mime_type       = "audio/x-wav";
        probe.codec_name      = "WAV (PCM/IEEE)";
        probe.signature_valid = true;
        return probe;
    }

    // 3. AIFF / AIFC ("FORM....AIFF" or "FORM....AIFC")
    if (nread >= 12 &&
        std::memcmp(hdr, "FORM", 4) == 0 &&
        (std::memcmp(hdr + 8, "AIFF", 4) == 0 || std::memcmp(hdr + 8, "AIFC", 4) == 0)) {
        probe.format          = AudioCodecFormat::Aiff;
        probe.mime_type       = "audio/aiff";
        probe.codec_name      = "AIFF";
        probe.signature_valid = true;
        return probe;
    }

    // 4. Ogg Container ("OggS"): inspect first packet payload for Vorbis vs Opus vs FLAC
    if (nread >= 35 && std::memcmp(hdr, "OggS", 4) == 0) {
        uint8_t num_segs = hdr[26];
        size_t pkt_offset = 27U + static_cast<size_t>(num_segs);
        if (pkt_offset + 8 <= static_cast<size_t>(nread)) {
            const uint8_t* pkt = hdr + pkt_offset;
            if (pkt[0] == 0x01 && std::memcmp(pkt + 1, "vorbis", 6) == 0) {
                probe.format          = AudioCodecFormat::OggVorbis;
                probe.mime_type       = "audio/ogg";
                probe.codec_name      = "Ogg Vorbis";
                probe.signature_valid = true;
                return probe;
            }
            if (std::memcmp(pkt, "OpusHead", 8) == 0) {
                probe.format          = AudioCodecFormat::OggOpus;
                probe.mime_type       = "audio/opus";
                probe.codec_name      = "Ogg Opus";
                probe.signature_valid = true;
                return probe;
            }
            if (pkt[0] == 0x7F && std::memcmp(pkt + 1, "FLAC", 4) == 0) {
                probe.format          = AudioCodecFormat::Flac;
                probe.mime_type       = "audio/ogg";
                probe.codec_name      = "Ogg FLAC";
                probe.signature_valid = true;
                return probe;
            }
        }
        return probe;
    }

    // 5. MPEG Audio (MP3 / MP2 / MP1): scan up to 8 KB from stream_offset for valid frame sync
    ifs.clear();
    ifs.seekg(static_cast<std::streamoff>(stream_offset), std::ios::beg);
    std::vector<uint8_t> scan_buf(8192, 0);
    ifs.read(reinterpret_cast<char*>(scan_buf.data()), static_cast<std::streamsize>(scan_buf.size()));
    size_t scan_bytes = static_cast<size_t>(ifs.gcount());

    for (size_t pos = 0; pos + 4 <= scan_bytes; ++pos) {
        // Skip null padding bytes rapidly
        if (scan_buf[pos] != 0xFF) continue;

        MpegHeaderInfo h1 = parse_mpeg_frame_header(&scan_buf[pos]);
        if (!h1.valid) continue;

        // Verify next frame sync at pos + h1.frame_bytes (or accept if file/buffer ends before next frame)
        size_t next_pos = pos + static_cast<size_t>(h1.frame_bytes);
        bool second_ok = false;
        if (next_pos + 4 <= scan_bytes) {
            MpegHeaderInfo h2 = parse_mpeg_frame_header(&scan_buf[next_pos]);
            second_ok = (h2.valid && h2.sample_rate_hz == h1.sample_rate_hz);
        } else {
            // Check by seeking to stream_offset + next_pos in the file
            ifs.clear();
            ifs.seekg(static_cast<std::streamoff>(stream_offset + next_pos), std::ios::beg);
            uint8_t next_hdr[4] = {0};
            ifs.read(reinterpret_cast<char*>(next_hdr), 4);
            if (ifs.gcount() == 4) {
                MpegHeaderInfo h2 = parse_mpeg_frame_header(next_hdr);
                second_ok = (h2.valid && h2.sample_rate_hz == h1.sample_rate_hz);
            }
        }

        if (second_ok) {
            probe.format          = AudioCodecFormat::MpegAudio;
            probe.mime_type       = "audio/mpeg";
            probe.codec_name      = "MPEG Audio (MP3)";
            probe.signature_valid = true;
            return probe;
        }
    }

    return probe;
}

bool TrackDecoder::is_decodable_audio_file(const std::string& filepath,
                                           AudioStreamInfo* out_info,
                                           std::string* out_error) {
    TrackDecoder dec;
    if (!dec.open(filepath, 44100)) {
        if (out_error) {
            *out_error = dec.last_error();
        }
        return false;
    }
    if (out_info) {
        *out_info = dec.stream_info();
    }
    return true;
}

bool TrackDecoder::open(const std::string& filepath, uint32_t target_sample_rate) {
    close();
    target_sample_rate_ = target_sample_rate;
    current_frame_      = 0;
    total_frames_       = 0;
    last_error_.clear();

    std::error_code ec;
    const std::filesystem::path fpath = fs_from_utf8(filepath);
    if (filepath.empty() ||
        !std::filesystem::exists(fpath, ec) ||
        !std::filesystem::is_regular_file(fpath, ec)) {
        last_error_ = "File does not exist or is not a regular file: " + filepath;
        return false;
    }

    // 1. Validate magic signature / MIME type first (ignoring deceptive file extensions)
    AudioFormatProbe probe = probe_magic_signature(filepath);
    if (!probe.signature_valid || probe.format == AudioCodecFormat::Unknown) {
        last_error_ = "Incompatible or unrecognized audio file signature: " +
                      fs_to_utf8(fpath.filename());
        return false;
    }

    // 2. Iterate through modular codec backends supporting the detected signature
    for (CodecBackendFactory factory : kCodecBackendFactories) {
        std::unique_ptr<ICodecBackend> backend = factory();
        if (!backend || !backend->supports_format(probe.format)) {
            continue;
        }

        AudioStreamInfo candidate_info{};
        uint64_t candidate_frames = 0;
        if (backend->open(filepath, target_sample_rate, probe, candidate_info, candidate_frames)) {
            active_backend_     = std::move(backend);
            info_               = std::move(candidate_info);
            target_sample_rate_ = (target_sample_rate > 0)
                                      ? target_sample_rate
                                      : static_cast<uint32_t>(std::max(8000, info_.sample_rate_hz));
            total_frames_       = candidate_frames;
            return true;
        }
    }

    last_error_ = std::string("Failed to decode ") + probe.codec_name + " stream in: " +
                  fs_to_utf8(fpath.filename());
    return false;
}

void TrackDecoder::close() {
    if (active_backend_) {
        active_backend_->close();
        active_backend_.reset();
    }
    current_frame_ = 0;
    total_frames_  = 0;
    info_          = AudioStreamInfo{};
}

size_t TrackDecoder::read_stereo_frames(float* out_lr, size_t frame_count) {
    if (!out_lr || frame_count == 0 || !active_backend_) {
        return 0;
    }
    size_t got = active_backend_->read_stereo_frames(out_lr, frame_count);
    current_frame_ += got;
    return got;
}

bool TrackDecoder::seek_to_second(double sec) {
    if (!active_backend_) return false;
    if (sec < 0.0) sec = 0.0;
    uint64_t target_frame = static_cast<uint64_t>(sec * target_sample_rate_);
    if (total_frames_ > 0 && target_frame > total_frames_) {
        target_frame = total_frames_;
        sec = static_cast<double>(total_frames_) / static_cast<double>(target_sample_rate_);
    }
    if (active_backend_->seek_to_frame(target_frame, sec)) {
        current_frame_ = target_frame;
        return true;
    }
    return false;
}

double TrackDecoder::current_time_sec() const noexcept {
    return static_cast<double>(current_frame_) / static_cast<double>(target_sample_rate_);
}

} // namespace xcm
