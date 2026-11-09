#include "audio/decoder.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <miniaudio.h>
#include <opus/opusfile.h>
#include <vorbis/vorbisfile.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

namespace xcm {

namespace {

std::string get_lowercase_ext(const std::string& path) {
    auto dot = path.find_last_of('.');
    if (dot == std::string::npos) return "";
    std::string ext = path.substr(dot);
    for (char& c : ext) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return ext;
}

float camelot_to_root_freq_hz(uint8_t camelot_key) {
    // Map Camelot 0..23 to musical root frequencies between 110 Hz (A2) and 207.65 Hz (G#3)
    static const float kRoots[12] = {
        130.81f, 138.59f, 146.83f, 155.56f, 164.81f, 174.61f,
        185.00f, 196.00f, 207.65f, 110.00f, 116.54f, 123.47f
    };
    return kRoots[camelot_key % 12];
}

} // namespace

TrackDecoder::TrackDecoder() = default;

TrackDecoder::~TrackDecoder() {
    close();
}

bool TrackDecoder::open(const std::string& filepath,
                        uint32_t target_sample_rate,
                        float fallback_bpm,
                        uint8_t fallback_camelot_key,
                        double fallback_duration_sec,
                        bool allow_synth_fallback) {
    close();
    target_sample_rate_ = (target_sample_rate > 0) ? target_sample_rate : 44100;
    current_frame_ = 0;

    std::error_code ec;
    bool file_exists = !filepath.empty() &&
                       std::filesystem::exists(filepath, ec) &&
                       std::filesystem::is_regular_file(filepath, ec);

    if (file_exists) {
        std::string ext = get_lowercase_ext(filepath);

        // 1. Try Ogg Vorbis (.ogg)
        if (ext == ".ogg") {
            vorbis_file_ = new OggVorbis_File{};
            if (ov_fopen(filepath.c_str(), vorbis_file_) == 0) {
                vorbis_info* vi = ov_info(vorbis_file_, -1);
                double dur = ov_time_total(vorbis_file_, -1);
                if (dur <= 0.0) dur = fallback_duration_sec;
                info_.sample_rate_hz = vi ? static_cast<int>(vi->rate) : static_cast<int>(target_sample_rate_);
                info_.channels       = vi ? vi->channels : 2;
                info_.bitrate_kbps   = (vi && vi->bitrate_nominal > 0) ? static_cast<int>(vi->bitrate_nominal / 1000) : 256;
                info_.duration_sec   = dur;
                info_.is_synth_demo  = false;
                total_frames_        = static_cast<uint64_t>(dur * target_sample_rate_);
                backend_             = Backend::Vorbis;
                return true;
            }
            delete vorbis_file_;
            vorbis_file_ = nullptr;
        }

        // 2. Try Opus (.opus)
        if (ext == ".opus") {
            int err = 0;
            opus_file_ = op_open_file(filepath.c_str(), &err);
            if (opus_file_ && err == 0) {
                ogg_int64_t pcm_total = op_pcm_total(opus_file_, -1);
                double dur = (pcm_total > 0) ? (static_cast<double>(pcm_total) / 48000.0) : fallback_duration_sec;
                opus_int32 br = op_bitrate(opus_file_, -1);
                info_.sample_rate_hz = 48000;
                info_.channels       = 2;
                info_.bitrate_kbps   = (br > 0) ? static_cast<int>(br / 1000) : 192;
                info_.duration_sec   = dur;
                info_.is_synth_demo  = false;
                total_frames_        = static_cast<uint64_t>(dur * target_sample_rate_);
                backend_             = Backend::Opus;
                return true;
            }
            if (opus_file_) {
                op_free(opus_file_);
                opus_file_ = nullptr;
            }
        }

        // 3. Try miniaudio decoder (MP3, FLAC, WAV)
        ma_dec_ = new ma_decoder{};
        ma_decoder_config cfg = ma_decoder_config_init(ma_format_f32, 2, target_sample_rate_);
        if (ma_decoder_init_file(filepath.c_str(), &cfg, ma_dec_) == MA_SUCCESS) {
            ma_uint64 len_frames = 0;
            ma_decoder_get_length_in_pcm_frames(ma_dec_, &len_frames);
            double dur = (len_frames > 0)
                             ? (static_cast<double>(len_frames) / static_cast<double>(target_sample_rate_))
                             : fallback_duration_sec;
            uint64_t fsize = std::filesystem::file_size(filepath, ec);
            int br_kbps = (dur > 0.1 && fsize > 0)
                              ? static_cast<int>((fsize * 8.0) / (dur * 1000.0))
                              : 320;
            info_.sample_rate_hz = static_cast<int>(target_sample_rate_);
            info_.channels       = 2;
            info_.bitrate_kbps   = br_kbps;
            info_.duration_sec   = dur;
            info_.is_synth_demo  = false;
            total_frames_        = (len_frames > 0) ? len_frames : static_cast<uint64_t>(dur * target_sample_rate_);
            backend_             = Backend::Miniaudio;
            return true;
        }
        delete ma_dec_;
        ma_dec_ = nullptr;
    }

    if (!allow_synth_fallback) {
        return false;
    }

    // 4. Fallback to procedural multi-oscillator audio synthesizer synced to BPM & Camelot key
    synth_bpm_        = std::clamp(fallback_bpm, 70.0f, 180.0f);
    synth_root_hz_    = camelot_to_root_freq_hz(fallback_camelot_key);
    synth_prng_state_ = 0x58434D55U ^ static_cast<uint32_t>(fallback_camelot_key * 997U);

    double dur = (fallback_duration_sec > 1.0) ? fallback_duration_sec : 210.0;
    info_.sample_rate_hz = static_cast<int>(target_sample_rate_);
    info_.channels       = 2;
    info_.bitrate_kbps   = 320;
    info_.duration_sec   = dur;
    info_.is_synth_demo  = true;
    total_frames_        = static_cast<uint64_t>(dur * target_sample_rate_);
    backend_             = Backend::SynthDemo;
    return true;
}

void TrackDecoder::close() {
    if (ma_dec_) {
        ma_decoder_uninit(ma_dec_);
        delete ma_dec_;
        ma_dec_ = nullptr;
    }
    if (vorbis_file_) {
        ov_clear(vorbis_file_);
        delete vorbis_file_;
        vorbis_file_ = nullptr;
    }
    if (opus_file_) {
        op_free(opus_file_);
        opus_file_ = nullptr;
    }
    backend_ = Backend::None;
    current_frame_ = 0;
    total_frames_ = 0;
}

size_t TrackDecoder::read_stereo_frames(float* out_lr, size_t frame_count) {
    if (!out_lr || frame_count == 0 || backend_ == Backend::None) {
        return 0;
    }

    if (backend_ == Backend::Miniaudio) {
        ma_uint64 frames_read = 0;
        ma_decoder_read_pcm_frames(ma_dec_, out_lr, frame_count, &frames_read);
        current_frame_ += frames_read;
        return static_cast<size_t>(frames_read);
    }

    if (backend_ == Backend::Vorbis) {
        size_t total_got = 0;
        while (total_got < frame_count) {
            float** pcm = nullptr;
            int bitstream = 0;
            long ret = ov_read_float(vorbis_file_, &pcm, static_cast<int>(frame_count - total_got), &bitstream);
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
        current_frame_ += total_got;
        return total_got;
    }

    if (backend_ == Backend::Opus) {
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
        current_frame_ += total_got;
        return total_got;
    }

    if (backend_ == Backend::SynthDemo) {
        return read_synth_frames(out_lr, frame_count);
    }

    return 0;
}

size_t TrackDecoder::read_synth_frames(float* out_lr, size_t frame_count) {
    if (current_frame_ >= total_frames_) {
        return 0;
    }
    size_t avail = static_cast<size_t>(total_frames_ - current_frame_);
    size_t to_gen = std::min(frame_count, avail);

    const double sr = static_cast<double>(target_sample_rate_);
    const double beats_per_sec = static_cast<double>(synth_bpm_) / 60.0;
    const double f0 = static_cast<double>(synth_root_hz_);

    for (size_t i = 0; i < to_gen; ++i) {
        double t = static_cast<double>(current_frame_ + i) / sr;
        double beat_pos = t * beats_per_sec;
        double beat_frac = beat_pos - std::floor(beat_pos);
        int beat_idx = static_cast<int>(std::floor(beat_pos));

        // 1. Sub-bass 4-on-the-floor kick drum (45 Hz -> 110 Hz pitch envelope)
        double kick_env = std::exp(-beat_frac * 9.5);
        double kick_freq = 52.0 + 75.0 * std::exp(-beat_frac * 28.0);
        float kick = static_cast<float>(std::sin(2.0 * M_PI * kick_freq * beat_frac) * kick_env * 0.42);

        // 2. Off-beat bassline (16th-note groove on root & fifth)
        double note_mult = ((beat_idx % 8) >= 6) ? 1.5 : (((beat_idx % 4) == 3) ? 1.25 : 1.0);
        double bass_freq = (f0 * 0.5) * note_mult;
        double sub_frac = std::fmod(beat_pos * 2.0, 1.0);
        double bass_env = std::exp(-sub_frac * 4.5);
        float bass = static_cast<float>(
            (std::sin(2.0 * M_PI * bass_freq * t) +
             0.45 * std::sin(4.0 * M_PI * bass_freq * t) +
             0.20 * std::sin(6.0 * M_PI * bass_freq * t)) * bass_env * 0.22
        );

        // 3. Stereo warm minor7 chord pad (midrange 250 Hz - 2 kHz)
        float pad_l = static_cast<float>(
            0.10 * std::sin(2.0 * M_PI * f0 * 2.001 * t) +
            0.08 * std::sin(2.0 * M_PI * f0 * 2.400 * t) +
            0.07 * std::sin(2.0 * M_PI * f0 * 3.002 * t)
        );
        float pad_r = static_cast<float>(
            0.10 * std::sin(2.0 * M_PI * f0 * 1.999 * t) +
            0.08 * std::sin(2.0 * M_PI * f0 * 2.398 * t) +
            0.07 * std::sin(2.0 * M_PI * f0 * 3.596 * t)
        );

        // 4. Crisp off-beat hi-hat noise transient (4 kHz - 14 kHz)
        double hat_phase = std::fmod(beat_pos + 0.5, 1.0);
        double hat_env = std::exp(-hat_phase * 26.0);
        synth_prng_state_ = synth_prng_state_ * 1664525U + 1013904223U;
        float white = static_cast<float>(static_cast<int32_t>(synth_prng_state_)) / 2147483648.0f;
        float hat = white * static_cast<float>(hat_env * 0.14);

        out_lr[2 * i]     = std::clamp(kick + bass + pad_l + hat, -0.95f, 0.95f);
        out_lr[2 * i + 1] = std::clamp(kick + bass + pad_r - hat * 0.8f, -0.95f, 0.95f);
    }

    current_frame_ += to_gen;
    return to_gen;
}

bool TrackDecoder::seek_to_second(double sec) {
    if (sec < 0.0) sec = 0.0;
    uint64_t target_frame = static_cast<uint64_t>(sec * target_sample_rate_);
    if (total_frames_ > 0 && target_frame > total_frames_) {
        target_frame = total_frames_;
    }

    if (backend_ == Backend::Miniaudio && ma_dec_) {
        ma_decoder_seek_to_pcm_frame(ma_dec_, target_frame);
        current_frame_ = target_frame;
        return true;
    }
    if (backend_ == Backend::Vorbis && vorbis_file_) {
        ov_time_seek(vorbis_file_, sec);
        current_frame_ = target_frame;
        return true;
    }
    if (backend_ == Backend::Opus && opus_file_) {
        op_pcm_seek(opus_file_, static_cast<ogg_int64_t>(sec * 48000.0));
        current_frame_ = target_frame;
        return true;
    }
    if (backend_ == Backend::SynthDemo) {
        current_frame_ = target_frame;
        return true;
    }
    return false;
}

double TrackDecoder::current_time_sec() const noexcept {
    return static_cast<double>(current_frame_) / static_cast<double>(target_sample_rate_);
}

} // namespace xcm
