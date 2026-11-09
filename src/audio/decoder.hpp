#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

struct ma_decoder;
struct OggVorbis_File;
struct OggOpusFile;

namespace xcm {

struct AudioStreamInfo {
    int    sample_rate_hz = 44100;
    int    channels       = 2;
    int    bitrate_kbps   = 320;
    double duration_sec   = 0.0;
    bool   is_synth_demo  = false;
};

class TrackDecoder {
public:
    TrackDecoder();
    ~TrackDecoder();

    TrackDecoder(const TrackDecoder&) = delete;
    TrackDecoder& operator=(const TrackDecoder&) = delete;

    /**
     * Opens an audio file (MP3, FLAC, WAV, Ogg Vorbis, Opus).
     * If allow_synth_fallback is true and the file does not exist on disk,
     * initializes a deterministic stereo synth generator pitched to bpm & camelot_key.
     */
    bool open(const std::string& filepath,
              uint32_t target_sample_rate = 44100,
              float fallback_bpm = 124.0f,
              uint8_t fallback_camelot_key = 8,
              double fallback_duration_sec = 240.0,
              bool allow_synth_fallback = true);

    void close();

    /**
     * Reads up to frame_count stereo interleaved float frames [L, R, L, R...].
     * Returns actual frames read (0 on EOF).
     */
    size_t read_stereo_frames(float* out_lr, size_t frame_count);

    bool   seek_to_second(double sec);
    double current_time_sec() const noexcept;
    double duration_sec() const noexcept { return info_.duration_sec; }
    bool   is_open() const noexcept { return backend_ != Backend::None; }
    const AudioStreamInfo& stream_info() const noexcept { return info_; }

private:
    enum class Backend {
        None,
        Miniaudio, // MP3, FLAC, WAV
        Vorbis,    // .ogg (libvorbisfile)
        Opus,      // .opus (opusfile)
        SynthDemo  // Procedural multi-band audio generator for non-existent demo paths
    };

    size_t read_synth_frames(float* out_lr, size_t frame_count);

    Backend          backend_            = Backend::None;
    uint32_t         target_sample_rate_ = 44100;
    uint64_t         current_frame_      = 0;
    uint64_t         total_frames_       = 0;
    AudioStreamInfo  info_{};

    // Native codec handles
    ma_decoder*      ma_dec_      = nullptr;
    OggVorbis_File*  vorbis_file_ = nullptr;
    OggOpusFile*     opus_file_   = nullptr;

    // Synth demo state
    float            synth_bpm_         = 124.0f;
    float            synth_root_hz_     = 220.0f;
    uint32_t         synth_prng_state_  = 0x12345678U;
};

} // namespace xcm
