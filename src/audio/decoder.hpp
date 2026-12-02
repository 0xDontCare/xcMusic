#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

namespace xcm {

class RemoteTrackCache;
namespace net { class LanMeshService; }

enum class AudioCodecFormat : uint8_t {
    Unknown = 0,
    Flac,
    Wav,
    Aiff,
    OggVorbis,
    OggOpus,
    OggFlac,
    MpegAudio // MP3 / MP2 / MP1
};

struct AudioFormatProbe {
    AudioCodecFormat format          = AudioCodecFormat::Unknown;
    const char*      mime_type       = "application/octet-stream";
    const char*      codec_name      = "Unknown";
    bool             signature_valid = false;
};

struct AudioStreamInfo {
    int              sample_rate_hz = 44100;
    int              channels       = 2;
    int              bitrate_kbps   = 320;
    double           duration_sec   = 0.0;
    AudioCodecFormat format         = AudioCodecFormat::Unknown;
    std::string      mime_type      = "application/octet-stream";
    std::string      codec_name     = "Unknown";
};

/**
 * Abstract modular codec backend interface.
 * New audio codecs can be added in the future by implementing this interface
 * and registering the factory in TrackDecoder's codec table.
 */
class ICodecBackend {
public:
    virtual ~ICodecBackend() = default;

    virtual bool supports_format(AudioCodecFormat fmt) const noexcept = 0;
    virtual bool open(const std::string& filepath,
                      uint32_t target_sample_rate,
                      const AudioFormatProbe& probe,
                      AudioStreamInfo& out_info,
                      uint64_t& out_total_frames) = 0;
    virtual bool open_remote(std::shared_ptr<RemoteTrackCache> cache,
                             uint32_t target_sample_rate,
                             const AudioFormatProbe& probe,
                             double duration_hint_sec,
                             AudioStreamInfo& out_info,
                             uint64_t& out_total_frames) = 0;
    virtual size_t read_stereo_frames(float* out_lr, size_t frame_count) = 0;
    virtual bool   seek_to_frame(uint64_t target_frame, double target_sec) = 0;
    virtual void   close() = 0;
};

class TrackDecoder {
public:
    TrackDecoder();
    ~TrackDecoder();

    TrackDecoder(const TrackDecoder&) = delete;
    TrackDecoder& operator=(const TrackDecoder&) = delete;
    TrackDecoder(TrackDecoder&&) noexcept = default;
    TrackDecoder& operator=(TrackDecoder&&) noexcept = default;

    /**
     * Inspects the file header's magic bytes / container signature (skipping ID3v2 tags)
     * to determine the true underlying audio format and MIME type regardless of file extension.
     */
    static AudioFormatProbe probe_magic_signature(const std::string& filepath);

    /**
     * Validates that a file has a genuine audio magic signature AND can be opened
     * by a registered codec backend. Used by LibraryScanner and play_external_file
     * to reject incompatible or corrupted files before touching the database.
     */
    static bool is_decodable_audio_file(const std::string& filepath,
                                        AudioStreamInfo* out_info = nullptr,
                                        std::string* out_error = nullptr);

    /**
     * Opens an audio file after validating its signature and probing registered codec backends.
     * Returns false (without any synthesized fallback) if the file is missing or incompatible.
     */
    bool open(const std::string& filepath,
              uint32_t target_sample_rate = 44100);

    /**
     * Opens a remote audio stream backed by an already-opened RemoteTrackCache (256 KB sparse
     * chunked LRU + background Keep-Alive HTTP 206 prefetcher) across FLAC/WAV/MP3/AIFF/Vorbis/Opus.
     */
    bool open_remote(std::shared_ptr<RemoteTrackCache> cache,
                     uint32_t target_sample_rate = 44100,
                     double duration_hint_sec = 0.0,
                     const std::string& display_name = {});

    /**
     * Unified local-file or LAN stream URI (`xcm://peer/<uuid>/<track_id>/<file>`) opener.
     */
    bool open_uri(const std::string& filepath_or_uri,
                  net::LanMeshService* lan_svc,
                  uint32_t target_sample_rate = 44100,
                  double duration_hint_sec = 0.0);

    void close();

    /**
     * Reads up to frame_count stereo interleaved float frames [L, R, L, R...].
     * Returns actual frames read (0 on EOF or if closed).
     */
    size_t read_stereo_frames(float* out_lr, size_t frame_count);

    bool   seek_to_second(double sec);
    double current_time_sec() const noexcept;
    double duration_sec() const noexcept { return info_.duration_sec; }
    bool   is_open() const noexcept { return active_backend_ != nullptr; }

    // Remote streaming RT-safety & lookahead pre-staging helpers (Milestone N1.3)
    bool is_remote() const noexcept { return remote_cache_ != nullptr; }
    bool is_remote_ready_for_dsp(size_t min_bytes = 128u * 1024u) const noexcept;
    bool is_remote_stream_failed() const noexcept;
    std::string remote_error() const;
    bool prestage_for_second(double target_sec, double window_sec = 4.0, int timeout_ms = 5000);
    void set_remote_dsp_nonblocking(bool nonblocking) noexcept;
    std::shared_ptr<RemoteTrackCache> remote_cache() const noexcept { return remote_cache_; }

    const AudioStreamInfo& stream_info() const noexcept { return info_; }
    const std::string&     last_error() const noexcept { return last_error_; }

private:
    std::unique_ptr<ICodecBackend>    active_backend_;
    std::shared_ptr<RemoteTrackCache> remote_cache_;
    uint32_t                          target_sample_rate_ = 44100;
    uint64_t                          current_frame_      = 0;
    uint64_t                          total_frames_       = 0;
    AudioStreamInfo                   info_{};
    std::string                       last_error_;
};

} // namespace xcm
