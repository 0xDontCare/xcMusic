#include "audio/decoder.hpp"
#include "audio/remote_track_cache.hpp"
#include "db/database.hpp"
#include "net/lan_service.hpp"
#include "platform/platform_fs.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <limits>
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
// Shared Remote Stream Cursor & Callbacks (Opus, Vorbis, Miniaudio VFS)
// =============================================================================
struct RemoteCursor {
    std::shared_ptr<RemoteTrackCache> cache;
    uint64_t                          pos = 0;

    bool seek(int64_t offset, int whence) noexcept {
        if (!cache) return false;
        const uint64_t total = cache->total_size();
        int64_t base = 0;
        if (whence == SEEK_SET) {
            base = 0;
        } else if (whence == SEEK_CUR) {
            base = static_cast<int64_t>(pos);
        } else if (whence == SEEK_END) {
            base = static_cast<int64_t>(total);
        } else {
            return false;
        }
        const int64_t target = base + offset;
        if (target < 0 || static_cast<uint64_t>(target) > total) {
            return false;
        }
        pos = static_cast<uint64_t>(target);
        cache->hint_read_position(pos);
        return true;
    }
};

namespace opus_remote_io {

int read_cb(void* stream, unsigned char* ptr, int nbytes) {
    auto* cur = static_cast<RemoteCursor*>(stream);
    if (!cur || !cur->cache || !ptr || nbytes <= 0) return 0;
    const size_t got = cur->cache->read_at(cur->pos, ptr, static_cast<size_t>(nbytes));
    cur->pos += got;
    cur->cache->set_active_cursor(cur->pos);
    if (got == 0 && cur->cache->has_failed()) {
        return -1;
    }
    return static_cast<int>(got);
}

int seek_cb(void* stream, opus_int64 offset, int whence) {
    auto* cur = static_cast<RemoteCursor*>(stream);
    return (cur && cur->seek(static_cast<int64_t>(offset), whence)) ? 0 : -1;
}

opus_int64 tell_cb(void* stream) {
    auto* cur = static_cast<RemoteCursor*>(stream);
    return cur ? static_cast<opus_int64>(cur->pos) : -1;
}

int close_cb(void* stream) {
    delete static_cast<RemoteCursor*>(stream);
    return 0;
}

const OpusFileCallbacks kCallbacks = {
    &read_cb,
    &seek_cb,
    &tell_cb,
    &close_cb
};

} // namespace opus_remote_io

namespace vorbis_remote_io {

size_t read_cb(void* ptr, size_t size, size_t nmemb, void* datasource) {
    auto* cur = static_cast<RemoteCursor*>(datasource);
    if (!cur || !cur->cache || !ptr || size == 0 || nmemb == 0) return 0;
    const size_t total_bytes = size * nmemb;
    const size_t got         = cur->cache->read_at(cur->pos, static_cast<uint8_t*>(ptr), total_bytes);
    const size_t items       = got / size;
    cur->pos += items * size;
    cur->cache->set_active_cursor(cur->pos);
    return items;
}

int seek_cb(void* datasource, ogg_int64_t offset, int whence) {
    auto* cur = static_cast<RemoteCursor*>(datasource);
    return (cur && cur->seek(static_cast<int64_t>(offset), whence)) ? 0 : -1;
}

int close_cb(void* datasource) {
    delete static_cast<RemoteCursor*>(datasource);
    return 0;
}

long tell_cb(void* datasource) {
    auto* cur = static_cast<RemoteCursor*>(datasource);
    if (!cur) return -1L;
    const uint64_t clamped = std::min<uint64_t>(cur->pos, static_cast<uint64_t>(std::numeric_limits<long>::max()));
    return static_cast<long>(clamped);
}

const ov_callbacks kCallbacks = {
    &read_cb,
    &seek_cb,
    &close_cb,
    &tell_cb
};

} // namespace vorbis_remote_io

// Standard-layout VFS shim for miniaudio (FLAC / WAV / AIFF / MP3)
struct RemoteMaVfs {
    ma_vfs_callbacks cb;
    RemoteCursor*    ctx;
};

namespace ma_remote_vfs {

ma_result on_open(ma_vfs* pVFS, const char* /*pFilePath*/, ma_uint32 /*openMode*/, ma_vfs_file* pFile) {
    auto* vfs = reinterpret_cast<RemoteMaVfs*>(pVFS);
    if (!vfs || !vfs->ctx || !vfs->ctx->cache || !pFile) return MA_INVALID_ARGS;
    vfs->ctx->pos = 0;
    vfs->ctx->cache->hint_read_position(0);
    *pFile = static_cast<ma_vfs_file>(vfs->ctx);
    return MA_SUCCESS;
}

ma_result on_open_w(ma_vfs* pVFS, const wchar_t* /*pFilePath*/, ma_uint32 openMode, ma_vfs_file* pFile) {
    return on_open(pVFS, nullptr, openMode, pFile);
}

ma_result on_close(ma_vfs* /*pVFS*/, ma_vfs_file /*file*/) {
    // Ownership of RemoteCursor stays with MiniaudioCodecBackend::close()
    return MA_SUCCESS;
}

ma_result on_read(ma_vfs* /*pVFS*/, ma_vfs_file file, void* pDst, size_t sizeInBytes, size_t* pBytesRead) {
    if (pBytesRead) *pBytesRead = 0;
    auto* cur = static_cast<RemoteCursor*>(file);
    if (!cur || !cur->cache || !pDst) return MA_INVALID_ARGS;
    const uint64_t total = cur->cache->total_size();
    if (cur->pos >= total) {
        return MA_AT_END;
    }
    const size_t got = cur->cache->read_at(cur->pos, static_cast<uint8_t*>(pDst), sizeInBytes);
    cur->pos += got;
    cur->cache->set_active_cursor(cur->pos);
    if (pBytesRead) *pBytesRead = got;
    if (got == 0) {
        return cur->cache->has_failed() ? MA_IO_ERROR : MA_AT_END;
    }
    return MA_SUCCESS;
}

ma_result on_write(ma_vfs* /*pVFS*/, ma_vfs_file /*file*/, const void* /*pSrc*/,
                   size_t /*sizeInBytes*/, size_t* /*pBytesWritten*/) {
    return MA_NOT_IMPLEMENTED;
}

ma_result on_seek(ma_vfs* /*pVFS*/, ma_vfs_file file, ma_int64 offset, ma_seek_origin origin) {
    auto* cur = static_cast<RemoteCursor*>(file);
    if (!cur) return MA_INVALID_ARGS;
    int whence = SEEK_SET;
    if (origin == ma_seek_origin_current)      whence = SEEK_CUR;
    else if (origin == ma_seek_origin_end)     whence = SEEK_END;
    else if (origin == ma_seek_origin_start)   whence = SEEK_SET;
    else                                       return MA_BAD_SEEK;
    return cur->seek(static_cast<int64_t>(offset), whence) ? MA_SUCCESS : MA_BAD_SEEK;
}

ma_result on_tell(ma_vfs* /*pVFS*/, ma_vfs_file file, ma_int64* pCursor) {
    auto* cur = static_cast<RemoteCursor*>(file);
    if (!cur || !pCursor) return MA_INVALID_ARGS;
    *pCursor = static_cast<ma_int64>(cur->pos);
    return MA_SUCCESS;
}

ma_result on_info(ma_vfs* /*pVFS*/, ma_vfs_file file, ma_file_info* pInfo) {
    auto* cur = static_cast<RemoteCursor*>(file);
    if (!cur || !cur->cache || !pInfo) return MA_INVALID_ARGS;
    pInfo->sizeInBytes = cur->cache->total_size();
    return MA_SUCCESS;
}

RemoteMaVfs* create_vfs(std::shared_ptr<RemoteTrackCache> cache) {
    auto* vfs = new RemoteMaVfs{};
    vfs->cb.onOpen  = &on_open;
    vfs->cb.onOpenW = &on_open_w;
    vfs->cb.onClose = &on_close;
    vfs->cb.onRead  = &on_read;
    vfs->cb.onWrite = &on_write;
    vfs->cb.onSeek  = &on_seek;
    vfs->cb.onTell  = &on_tell;
    vfs->cb.onInfo  = &on_info;
    vfs->ctx        = new RemoteCursor{std::move(cache), 0};
    return vfs;
}

void destroy_vfs(RemoteMaVfs* vfs) {
    if (!vfs) return;
    delete vfs->ctx;
    delete vfs;
}

} // namespace ma_remote_vfs

// =============================================================================
// Modular Codec Backend 1: Ogg Opus (opusfile via UTF-8/UTF-16 FILE* or RemoteTrackCache)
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

    bool open_remote(std::shared_ptr<RemoteTrackCache> cache,
                     uint32_t target_sample_rate,
                     const AudioFormatProbe& probe,
                     double /*duration_hint_sec*/,
                     AudioStreamInfo& out_info,
                     uint64_t& out_total_frames) override {
        close();
        if (!cache || !cache->is_open()) return false;
        target_sr_ = (target_sample_rate > 0) ? target_sample_rate : 48000;

        auto* cur = new RemoteCursor{std::move(cache), 0};
        int err = 0;
        opus_file_ = op_open_callbacks(cur, &opus_remote_io::kCallbacks, nullptr, 0, &err);
        if (!opus_file_ || err != 0) {
            if (!opus_file_) {
                delete cur;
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

    bool open_remote(std::shared_ptr<RemoteTrackCache> cache,
                     uint32_t target_sample_rate,
                     const AudioFormatProbe& probe,
                     double /*duration_hint_sec*/,
                     AudioStreamInfo& out_info,
                     uint64_t& out_total_frames) override {
        close();
        if (!cache || !cache->is_open()) return false;
        target_sr_ = (target_sample_rate > 0) ? target_sample_rate : 44100;

        auto* cur = new RemoteCursor{std::move(cache), 0};
        vorbis_file_ = new OggVorbis_File{};
        if (ov_open_callbacks(cur, vorbis_file_, nullptr, 0, vorbis_remote_io::kCallbacks) != 0) {
            delete cur;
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

    bool open_remote(std::shared_ptr<RemoteTrackCache> cache,
                     uint32_t target_sample_rate,
                     const AudioFormatProbe& probe,
                     double duration_hint_sec,
                     AudioStreamInfo& out_info,
                     uint64_t& out_total_frames) override {
        close();
        if (!cache || !cache->is_open()) return false;

        const uint64_t fsize = cache->total_size();
        remote_vfs_ = ma_remote_vfs::create_vfs(std::move(cache));
        ma_dec_     = new ma_decoder{};

        ma_decoder_config cfg = ma_decoder_config_init(ma_format_f32, 2, target_sample_rate);
        if (probe.format == AudioCodecFormat::Flac) {
            cfg.encodingFormat = ma_encoding_format_flac;
        } else if (probe.format == AudioCodecFormat::Wav || probe.format == AudioCodecFormat::Aiff) {
            cfg.encodingFormat = ma_encoding_format_wav;
        } else if (probe.format == AudioCodecFormat::MpegAudio) {
            cfg.encodingFormat = ma_encoding_format_mp3;
        }

        if (ma_decoder_init_vfs(&remote_vfs_->cb, "xcm_remote", &cfg, ma_dec_) != MA_SUCCESS) {
            delete ma_dec_;
            ma_dec_ = nullptr;
            ma_remote_vfs::destroy_vfs(remote_vfs_);
            remote_vfs_ = nullptr;
            return false;
        }

        target_sr_ = (target_sample_rate > 0)
                         ? target_sample_rate
                         : ((ma_dec_->outputSampleRate > 0) ? ma_dec_->outputSampleRate : 44100u);

        ma_uint64 len_frames = 0;
        if (probe.format == AudioCodecFormat::MpegAudio && duration_hint_sec > 0.1) {
            // Avoid dr_mp3 full-file frame scan over HTTP 206 when catalog duration is already known
            float test_frame[2] = {0.0f, 0.0f};
            ma_uint64 got = 0;
            if (ma_decoder_read_pcm_frames(ma_dec_, test_frame, 1, &got) != MA_SUCCESS || got == 0) {
                close();
                return false;
            }
            ma_decoder_seek_to_pcm_frame(ma_dec_, 0);
            len_frames = static_cast<ma_uint64>(std::llround(duration_hint_sec * static_cast<double>(target_sr_)));
        } else {
            ma_decoder_get_length_in_pcm_frames(ma_dec_, &len_frames);
            if (len_frames == 0) {
                float test_frame[2] = {0.0f, 0.0f};
                ma_uint64 got = 0;
                if (ma_decoder_read_pcm_frames(ma_dec_, test_frame, 1, &got) != MA_SUCCESS || got == 0) {
                    close();
                    return false;
                }
                ma_decoder_seek_to_pcm_frame(ma_dec_, 0);
                if (duration_hint_sec > 0.1) {
                    len_frames = static_cast<ma_uint64>(std::llround(duration_hint_sec * static_cast<double>(target_sr_)));
                }
            }
        }

        double dur = (len_frames > 0)
                         ? (static_cast<double>(len_frames) / static_cast<double>(target_sr_))
                         : duration_hint_sec;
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
        if (remote_vfs_) {
            ma_remote_vfs::destroy_vfs(remote_vfs_);
            remote_vfs_ = nullptr;
        }
    }

private:
    ma_decoder*  ma_dec_     = nullptr;
    RemoteMaVfs* remote_vfs_ = nullptr;
    uint32_t     target_sr_  = 44100;
};

// Factory table for modular codec instantiation
using CodecBackendFactory = std::unique_ptr<ICodecBackend> (*)();

static const CodecBackendFactory kCodecBackendFactories[] = {
    []() -> std::unique_ptr<ICodecBackend> { return std::make_unique<OpusCodecBackend>(); },
    []() -> std::unique_ptr<ICodecBackend> { return std::make_unique<VorbisCodecBackend>(); },
    []() -> std::unique_ptr<ICodecBackend> { return std::make_unique<MiniaudioCodecBackend>(); }
};

using ProbeReadAtFn = std::function<size_t(uint64_t offset, uint8_t* dst, size_t len)>;

AudioFormatProbe probe_magic_signature_reader(const ProbeReadAtFn& read_at) {
    AudioFormatProbe probe{};
    if (!read_at) return probe;

    uint8_t hdr[512] = {0};
    size_t nread = read_at(0, hdr, sizeof(hdr));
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

        std::memset(hdr, 0, sizeof(hdr));
        nread = read_at(stream_offset, hdr, sizeof(hdr));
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
        if (pkt_offset + 8 <= nread) {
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
    std::vector<uint8_t> scan_buf(8192, 0);
    size_t scan_bytes = read_at(stream_offset, scan_buf.data(), scan_buf.size());

    for (size_t pos = 0; pos + 4 <= scan_bytes; ++pos) {
        if (scan_buf[pos] != 0xFF) continue;

        MpegHeaderInfo h1 = parse_mpeg_frame_header(&scan_buf[pos]);
        if (!h1.valid) continue;

        size_t next_pos = pos + static_cast<size_t>(h1.frame_bytes);
        bool second_ok = false;
        if (next_pos + 4 <= scan_bytes) {
            MpegHeaderInfo h2 = parse_mpeg_frame_header(&scan_buf[next_pos]);
            second_ok = (h2.valid && h2.sample_rate_hz == h1.sample_rate_hz);
        } else {
            uint8_t next_hdr[4] = {0};
            if (read_at(stream_offset + next_pos, next_hdr, 4) == 4) {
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

    return probe_magic_signature_reader([&ifs](uint64_t offset, uint8_t* dst, size_t len) -> size_t {
        ifs.clear();
        ifs.seekg(static_cast<std::streamoff>(offset), std::ios::beg);
        if (!ifs.good()) return 0;
        ifs.read(reinterpret_cast<char*>(dst), static_cast<std::streamsize>(len));
        return static_cast<size_t>(std::max<std::streamsize>(0, ifs.gcount()));
    });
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

bool TrackDecoder::open_remote(std::shared_ptr<RemoteTrackCache> cache,
                               uint32_t target_sample_rate,
                               double duration_hint_sec,
                               const std::string& display_name) {
    close();
    target_sample_rate_ = target_sample_rate;
    current_frame_      = 0;
    total_frames_       = 0;
    last_error_.clear();

    if (!cache || !cache->is_open()) {
        last_error_ = "RemoteTrackCache is not open";
        return false;
    }

    // Blocking reads allowed while probing container magic bytes & opening codec header
    RemoteTrackCache::ScopedDspNonBlocking blk_guard(cache.get(), false);

    AudioFormatProbe probe = probe_magic_signature_reader(
        [&cache](uint64_t offset, uint8_t* dst, size_t len) -> size_t {
            return cache->read_at(offset, dst, len);
        });
    if (!probe.signature_valid || probe.format == AudioCodecFormat::Unknown) {
        last_error_ = "Incompatible or unrecognized remote audio signature: " +
                      (display_name.empty() ? std::string("LAN stream") : display_name);
        return false;
    }

    for (CodecBackendFactory factory : kCodecBackendFactories) {
        std::unique_ptr<ICodecBackend> backend = factory();
        if (!backend || !backend->supports_format(probe.format)) {
            continue;
        }

        AudioStreamInfo candidate_info{};
        uint64_t candidate_frames = 0;
        if (backend->open_remote(cache, target_sample_rate, probe, duration_hint_sec,
                                 candidate_info, candidate_frames)) {
            active_backend_     = std::move(backend);
            remote_cache_       = std::move(cache);
            info_               = std::move(candidate_info);
            target_sample_rate_ = (target_sample_rate > 0)
                                      ? target_sample_rate
                                      : static_cast<uint32_t>(std::max(8000, info_.sample_rate_hz));
            total_frames_       = candidate_frames;
            return true;
        }
    }

    last_error_ = std::string("Failed to decode remote ") + probe.codec_name + " stream: " +
                  (display_name.empty() ? std::string("LAN stream") : display_name);
    return false;
}

bool TrackDecoder::open_uri(const std::string& filepath_or_uri,
                            net::LanMeshService* lan_svc,
                            uint32_t target_sample_rate,
                            double duration_hint_sec) {
    std::string peer_uuid;
    uint64_t remote_tid = 0;
    std::string filename;
    if (!DatabaseManager::parse_remote_stream_uri(filepath_or_uri, peer_uuid, remote_tid, &filename)) {
        return open(filepath_or_uri, target_sample_rate);
    }

    close();
    if (!lan_svc || !lan_svc->is_enabled()) {
        last_error_ = "LAN Library Federation is disabled or unavailable for remote streaming.";
        return false;
    }

    auto cache = std::make_shared<RemoteTrackCache>();
    if (!cache->open_lan_stream(lan_svc, peer_uuid, remote_tid)) {
        last_error_ = cache->last_error();
        if (last_error_.empty()) {
            last_error_ = "Failed to connect to LAN peer for stream: " + filepath_or_uri;
        }
        return false;
    }

    if (!open_remote(cache, target_sample_rate, duration_hint_sec, filename)) {
        cache->close();
        return false;
    }
    return true;
}

void TrackDecoder::close() {
    if (active_backend_) {
        active_backend_->close();
        active_backend_.reset();
    }
    if (remote_cache_) {
        remote_cache_->close();
        remote_cache_.reset();
    }
    current_frame_ = 0;
    total_frames_  = 0;
    info_          = AudioStreamInfo{};
}

bool TrackDecoder::is_remote_ready_for_dsp(size_t min_bytes) const noexcept {
    if (!remote_cache_) return true;
    return remote_cache_->is_ready_for_dsp(min_bytes);
}

bool TrackDecoder::is_remote_stream_failed() const noexcept {
    return remote_cache_ && remote_cache_->has_failed();
}

std::string TrackDecoder::remote_error() const {
    return remote_cache_ ? remote_cache_->last_error() : std::string();
}

void TrackDecoder::set_remote_dsp_nonblocking(bool nonblocking) noexcept {
    if (remote_cache_) {
        remote_cache_->set_dsp_nonblocking(nonblocking);
    }
}

bool TrackDecoder::prestage_for_second(double target_sec, double window_sec, int timeout_ms) {
    if (!active_backend_) return false;
    if (!remote_cache_) return true;

    RemoteTrackCache::ScopedDspNonBlocking guard(remote_cache_.get(), false);
    if (target_sec > 0.005 || current_frame_ != 0) {
        if (!seek_to_second(std::max(0.0, target_sec))) {
            return false;
        }
    }

    const uint64_t cur_byte = remote_cache_->active_cursor();
    const uint64_t fsize    = remote_cache_->total_size();
    double bytes_per_sec    = 176400.0; // Default 44.1 kHz 16-bit stereo WAV
    if (info_.duration_sec > 0.1 && fsize > 0) {
        bytes_per_sec = static_cast<double>(fsize) / info_.duration_sec;
    } else if (info_.bitrate_kbps > 0) {
        bytes_per_sec = static_cast<double>(info_.bitrate_kbps) * 125.0;
    }

    const double clamped_win = std::clamp(window_sec, 1.0, 12.0);
    const size_t want_bytes  = std::clamp<size_t>(
        static_cast<size_t>(std::ceil(bytes_per_sec * clamped_win)),
        512u * 1024u,
        2u * 1024u * 1024u);

    return remote_cache_->prestage_range(cur_byte, want_bytes, timeout_ms);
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

    if (remote_cache_) {
        RemoteTrackCache::ScopedDspNonBlocking guard(remote_cache_.get(), false);
        if (info_.duration_sec > 0.1 && remote_cache_->total_size() > 0) {
            const double frac = std::clamp(sec / info_.duration_sec, 0.0, 1.0);
            const uint64_t est_byte = static_cast<uint64_t>(
                frac * static_cast<double>(remote_cache_->total_size()));
            remote_cache_->hint_read_position(est_byte);
        }
        if (active_backend_->seek_to_frame(target_frame, sec)) {
            current_frame_ = target_frame;
            remote_cache_->prestage_range(remote_cache_->active_cursor(), 256u * 1024u, 4000);
            return true;
        }
        return false;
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
