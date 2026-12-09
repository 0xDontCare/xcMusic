#include "net/radio_broadcaster.hpp"

#include "audio/audio_engine.hpp"

#include <ogg/ogg.h>
#include <opus/opus.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

namespace xcm::net {

namespace {

constexpr int    kOpusSampleRate       = 48000;
constexpr int    kOpusChannels         = 2;
constexpr int    kOpusFrameSamples     = 960; // 20 ms at 48 kHz
constexpr int    kFramesPerOggPage     = 5;   // 100 ms per flushed Ogg page (low latency + clean join boundaries)
constexpr size_t kMaxBufferedPages     = 96;  // ~9.6 s fan-out ring tolerance
constexpr size_t kPreRollAudioPages    = 2;   // ~200 ms instant pre-roll for newly joining listeners

inline void write_u16_le(uint8_t* dst, uint16_t v) noexcept {
    dst[0] = static_cast<uint8_t>(v & 0xFFu);
    dst[1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
}

inline void write_u32_le(uint8_t* dst, uint32_t v) noexcept {
    dst[0] = static_cast<uint8_t>(v & 0xFFu);
    dst[1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    dst[2] = static_cast<uint8_t>((v >> 16) & 0xFFu);
    dst[3] = static_cast<uint8_t>((v >> 24) & 0xFFu);
}

inline void write_i64_le(uint8_t* dst, int64_t v) noexcept {
    const uint64_t u = static_cast<uint64_t>(v);
    for (int i = 0; i < 8; ++i) {
        dst[i] = static_cast<uint8_t>((u >> (i * 8)) & 0xFFu);
    }
}

std::vector<uint8_t> build_opus_head_packet(uint16_t preskip, uint32_t input_sr) {
    std::vector<uint8_t> pkt(19, 0);
    std::memcpy(pkt.data(), "OpusHead", 8);
    pkt[8] = 1; // RFC 7845 Version 1
    pkt[9] = static_cast<uint8_t>(kOpusChannels);
    write_u16_le(&pkt[10], preskip);
    write_u32_le(&pkt[12], input_sr);
    write_u16_le(&pkt[16], 0); // Output gain 0 dB
    pkt[18] = 0;               // Channel mapping family 0 (stereo L/R)
    return pkt;
}

std::vector<uint8_t> build_opus_tags_packet(const RadioTrackMeta& meta) {
    const std::string vendor = "xcMusic Radio";
    std::vector<std::string> comments;
    if (!meta.title.empty())        comments.push_back("TITLE=" + meta.title);
    if (!meta.artist.empty())       comments.push_back("ARTIST=" + meta.artist);
    if (!meta.album.empty())        comments.push_back("ALBUM=" + meta.album);
    if (!meta.station_name.empty()) comments.push_back("STATION=" + meta.station_name);
    if (comments.empty())           comments.push_back("TITLE=xcMusic Live Radio");

    size_t total = 8 + 4 + vendor.size() + 4;
    for (const auto& c : comments) {
        total += 4 + c.size();
    }

    std::vector<uint8_t> pkt;
    pkt.reserve(total);
    auto append_bytes = [&](const void* data, size_t n) {
        const auto* p = static_cast<const uint8_t*>(data);
        pkt.insert(pkt.end(), p, p + n);
    };
    auto append_u32 = [&](uint32_t v) {
        uint8_t b[4];
        write_u32_le(b, v);
        append_bytes(b, 4);
    };

    append_bytes("OpusTags", 8);
    append_u32(static_cast<uint32_t>(vendor.size()));
    append_bytes(vendor.data(), vendor.size());
    append_u32(static_cast<uint32_t>(comments.size()));
    for (const auto& c : comments) {
        append_u32(static_cast<uint32_t>(c.size()));
        append_bytes(c.data(), c.size());
    }
    return pkt;
}

// 4-point cubic Hermite interpolation (Catmull-Rom)
inline float hermite4(float y0, float y1, float y2, float y3, float t) noexcept {
    const float c0 = y1;
    const float c1 = 0.5f * (y2 - y0);
    const float c2 = y0 - 2.5f * y1 + 2.0f * y2 - 0.5f * y3;
    const float c3 = 0.5f * (y3 - y0) + 1.5f * (y1 - y2);
    return ((c3 * t + c2) * t + c1) * t + c0;
}

class StereoHermiteResampler {
public:
    explicit StereoHermiteResampler(double in_rate, double out_rate)
        : ratio_(in_rate / out_rate) {
        // Seed 2 zero frames so y0/y1 are valid immediately
        buf_.assign(4, 0.0f);
        pos_ = 1.0;
    }

    void push(const float* interleaved_lr, size_t frames) {
        if (!interleaved_lr || frames == 0) return;
        buf_.insert(buf_.end(), interleaved_lr, interleaved_lr + frames * 2u);
    }

    size_t buffered_input_frames() const noexcept {
        const size_t total = buf_.size() / 2u;
        const size_t consumed = static_cast<size_t>(std::max(0.0, std::floor(pos_)));
        return (total > consumed + 2u) ? (total - consumed - 2u) : 0u;
    }

    void clear_excess(size_t max_keep_frames) {
        const size_t total = buf_.size() / 2u;
        const size_t cur = static_cast<size_t>(std::max(0.0, std::floor(pos_)));
        if (total > cur + max_keep_frames + 4u) {
            const size_t drop = (total - max_keep_frames - 4u);
            if (drop > 0 && drop < total - 3u) {
                buf_.erase(buf_.begin(), buf_.begin() + static_cast<std::ptrdiff_t>(drop * 2u));
                pos_ = std::max(1.0, pos_ - static_cast<double>(drop));
            }
        }
    }

    size_t resample(float* out_lr, size_t max_out_frames) {
        const size_t total_frames = buf_.size() / 2u;
        size_t produced = 0;
        while (produced < max_out_frames) {
            const size_t idx = static_cast<size_t>(pos_);
            if (idx < 1u || idx + 2u >= total_frames) {
                break;
            }
            const float frac = static_cast<float>(pos_ - static_cast<double>(idx));
            const size_t i0 = (idx - 1u) * 2u;
            const size_t i1 = idx * 2u;
            const size_t i2 = (idx + 1u) * 2u;
            const size_t i3 = (idx + 2u) * 2u;
            out_lr[produced * 2u]      = hermite4(buf_[i0],     buf_[i1],     buf_[i2],     buf_[i3],     frac);
            out_lr[produced * 2u + 1u] = hermite4(buf_[i0 + 1], buf_[i1 + 1], buf_[i2 + 1], buf_[i3 + 1], frac);
            ++produced;
            pos_ += ratio_;
        }

        // Compact already-consumed prefix while keeping 1 history frame before floor(pos_)
        const size_t idx = static_cast<size_t>(pos_);
        if (idx > 256u) {
            const size_t drop = idx - 1u;
            buf_.erase(buf_.begin(), buf_.begin() + static_cast<std::ptrdiff_t>(drop * 2u));
            pos_ -= static_cast<double>(drop);
        }
        return produced;
    }

private:
    double             ratio_ = 44100.0 / 48000.0;
    double             pos_   = 1.0;
    std::vector<float> buf_;
};

} // namespace

RadioBroadcaster::~RadioBroadcaster() {
    stop();
}

bool RadioBroadcaster::start(AudioEngine* audio,
                             int bitrate_kbps,
                             const RadioTrackMeta& initial_meta,
                             std::string* out_err) {
    stop();
    if (!audio) {
        if (out_err) *out_err = "AudioEngine is null";
        return false;
    }

    // Smoke-test Opus encoder creation before spawning thread so errors return synchronously
    int opus_err = OPUS_OK;
    OpusEncoder* probe_enc = opus_encoder_create(kOpusSampleRate, kOpusChannels, OPUS_APPLICATION_AUDIO, &opus_err);
    if (!probe_enc || opus_err != OPUS_OK) {
        if (out_err) *out_err = "Failed to initialize libopus encoder (err=" + std::to_string(opus_err) + ")";
        return false;
    }
    opus_int32 lookahead = 312;
    opus_encoder_ctl(probe_enc, OPUS_GET_LOOKAHEAD(&lookahead));
    opus_encoder_destroy(probe_enc);

    audio_ = audio;
    bitrate_kbps_.store(std::clamp(bitrate_kbps, 96, 192), std::memory_order_relaxed);
    preskip_samples_.store(std::max<int>(0, static_cast<int>(lookahead)), std::memory_order_relaxed);
    pages_encoded_.store(0, std::memory_order_relaxed);
    bytes_encoded_.store(0, std::memory_order_relaxed);

    {
        std::lock_guard<std::mutex> lk(meta_mtx_);
        pending_meta_ = initial_meta;
        ++meta_version_;
    }
    {
        std::lock_guard<std::mutex> lk(ring_mtx_);
        page_ring_.clear();
        current_bos_headers_.clear();
        current_chain_first_seq_ = 0;
        next_page_seq_           = 1;
    }

    audio_->set_broadcast_tap_active(true);
    running_.store(true, std::memory_order_release);
    encode_thread_ = std::thread(&RadioBroadcaster::encode_loop, this);
    return true;
}

void RadioBroadcaster::stop() {
    running_.store(false, std::memory_order_release);
    ring_cv_.notify_all();
    if (encode_thread_.joinable()) {
        encode_thread_.join();
    }
    if (audio_) {
        audio_->set_broadcast_tap_active(false);
        audio_ = nullptr;
    }
    {
        std::lock_guard<std::mutex> lk(ring_mtx_);
        page_ring_.clear();
        current_bos_headers_.clear();
    }
    ring_cv_.notify_all();
}

void RadioBroadcaster::set_bitrate_kbps(int bitrate_kbps) noexcept {
    bitrate_kbps_.store(std::clamp(bitrate_kbps, 96, 192), std::memory_order_relaxed);
}

void RadioBroadcaster::update_track_metadata(const RadioTrackMeta& meta) {
    std::lock_guard<std::mutex> lk(meta_mtx_);
    if (!meta.same_track_as(pending_meta_) || meta.station_name != pending_meta_.station_name) {
        pending_meta_ = meta;
        ++meta_version_;
    }
}

void RadioBroadcaster::set_listener_count_callback(ListenerCountCb cb) {
    std::lock_guard<std::mutex> lk(meta_mtx_);
    listener_cb_ = std::move(cb);
}

void RadioBroadcaster::push_page_locked(OggPagePacket&& pkt) {
    pkt.seq = next_page_seq_++;
    pages_encoded_.fetch_add(1, std::memory_order_relaxed);
    bytes_encoded_.fetch_add(pkt.header.size() + pkt.body.size(), std::memory_order_relaxed);

    if (pkt.is_bos) {
        current_bos_headers_.clear();
        current_chain_first_seq_ = pkt.seq;
    }
    if (pkt.is_header) {
        current_bos_headers_.push_back(pkt);
    }

    page_ring_.push_back(std::move(pkt));
    while (page_ring_.size() > kMaxBufferedPages) {
        page_ring_.pop_front();
    }
}

void RadioBroadcaster::encode_loop() {
    int opus_err = OPUS_OK;
    OpusEncoder* enc = opus_encoder_create(kOpusSampleRate, kOpusChannels, OPUS_APPLICATION_AUDIO, &opus_err);
    if (!enc || opus_err != OPUS_OK) {
        running_.store(false, std::memory_order_release);
        ring_cv_.notify_all();
        return;
    }

    int applied_bitrate = bitrate_kbps_.load(std::memory_order_relaxed);
    opus_encoder_ctl(enc, OPUS_SET_BITRATE(applied_bitrate * 1000));
    opus_encoder_ctl(enc, OPUS_SET_COMPLEXITY(5));
    opus_encoder_ctl(enc, OPUS_SET_SIGNAL(OPUS_SIGNAL_MUSIC));

    opus_int32 lookahead = 312;
    opus_encoder_ctl(enc, OPUS_GET_LOOKAHEAD(&lookahead));
    const int preskip = std::max<int>(0, static_cast<int>(lookahead));
    preskip_samples_.store(preskip, std::memory_order_relaxed);

    const double src_sr = static_cast<double>(audio_ ? audio_->sample_rate() : 44100.0f);
    const bool need_resample = (std::fabs(src_sr - static_cast<double>(kOpusSampleRate)) > 1.0);
    StereoHermiteResampler resampler(src_sr, static_cast<double>(kOpusSampleRate));

    uint32_t serialno = static_cast<uint32_t>(
        std::chrono::steady_clock::now().time_since_epoch().count() & 0x7FFFFFFFu);
    if (serialno == 0) serialno = 0x58434D01u;

    ogg_stream_state os{};
    bool os_active = false;
    int64_t packetno = 0;
    int64_t granulepos = 0;
    int frames_in_cur_page = 0;
    bool cur_chain_has_audio = false;

    RadioTrackMeta active_meta;
    uint64_t applied_meta_ver = 0;

    auto flush_ogg_pages = [&](bool is_header_page, uint32_t samples_in_page) {
        ogg_page og{};
        bool pushed_any = false;
        {
            std::lock_guard<std::mutex> lk(ring_mtx_);
            while (ogg_stream_flush(&os, &og) != 0) {
                OggPagePacket pkt;
                pkt.serialno    = serialno;
                pkt.samples_48k = is_header_page ? 0u : samples_in_page;
                pkt.is_header   = is_header_page;
                pkt.is_bos      = (ogg_page_bos(&og) != 0);
                pkt.is_eos      = (ogg_page_eos(&og) != 0);
                pkt.header.assign(og.header, og.header + og.header_len);
                pkt.body.assign(og.body, og.body + og.body_len);
                push_page_locked(std::move(pkt));
                samples_in_page = 0;
                pushed_any = true;
            }
        }
        if (pushed_any) {
            ring_cv_.notify_all();
        }
    };

    auto begin_new_chain = [&](const RadioTrackMeta& meta) {
        if (os_active) {
            ogg_stream_clear(&os);
            os_active = false;
        }
        ++serialno;
        if (serialno == 0) serialno = 1;
        ogg_stream_init(&os, static_cast<int>(serialno));
        os_active           = true;
        packetno            = 0;
        granulepos          = preskip;
        frames_in_cur_page  = 0;
        cur_chain_has_audio = false;

        std::vector<uint8_t> head_pkt = build_opus_head_packet(
            static_cast<uint16_t>(preskip), static_cast<uint32_t>(std::lround(src_sr)));
        ogg_packet op_head{};
        op_head.packet     = head_pkt.data();
        op_head.bytes      = static_cast<long>(head_pkt.size());
        op_head.b_o_s      = 1;
        op_head.e_o_s      = 0;
        op_head.granulepos = 0;
        op_head.packetno   = packetno++;
        ogg_stream_packetin(&os, &op_head);
        flush_ogg_pages(true, 0);

        std::vector<uint8_t> tags_pkt = build_opus_tags_packet(meta);
        ogg_packet op_tags{};
        op_tags.packet     = tags_pkt.data();
        op_tags.bytes      = static_cast<long>(tags_pkt.size());
        op_tags.b_o_s      = 0;
        op_tags.e_o_s      = 0;
        op_tags.granulepos = 0;
        op_tags.packetno   = packetno++;
        ogg_stream_packetin(&os, &op_tags);
        flush_ogg_pages(true, 0);
    };

    {
        std::lock_guard<std::mutex> lk(meta_mtx_);
        active_meta      = pending_meta_;
        applied_meta_ver = meta_version_;
    }
    begin_new_chain(active_meta);

    float pcm_in[2048 * 2];
    float pcm_48k[kOpusFrameSamples * kOpusChannels];
    unsigned char opus_out[4000];
    std::vector<float> direct_48k_buf;
    direct_48k_buf.reserve(4096 * 2);

    auto next_frame_tp = std::chrono::steady_clock::now();
    constexpr auto kFrameStep = std::chrono::milliseconds(20);

    while (running_.load(std::memory_order_acquire)) {
        // Apply live bitrate updates immediately
        const int cur_br = bitrate_kbps_.load(std::memory_order_relaxed);
        if (cur_br != applied_bitrate) {
            applied_bitrate = cur_br;
            opus_encoder_ctl(enc, OPUS_SET_BITRATE(applied_bitrate * 1000));
        }

        // Check for track change -> schedule clean Ogg bitstream chaining (EOS + fresh BOS)
        bool pending_chain_switch = false;
        RadioTrackMeta next_meta;
        uint64_t next_meta_ver = applied_meta_ver;
        {
            std::lock_guard<std::mutex> lk(meta_mtx_);
            if (meta_version_ != applied_meta_ver) {
                next_meta     = pending_meta_;
                next_meta_ver = meta_version_;
                pending_chain_switch = true;
            }
        }

        // Pull available PCM from AudioEngine Pre-EQ Broadcast SPSC ring
        if (audio_) {
            size_t pulled = audio_->pop_broadcast_frames(pcm_in, 2048);
            while (pulled > 0) {
                if (need_resample) {
                    resampler.push(pcm_in, pulled);
                } else {
                    direct_48k_buf.insert(direct_48k_buf.end(), pcm_in, pcm_in + pulled * 2u);
                }
                if (need_resample && resampler.buffered_input_frames() > 8820u) break;
                if (!need_resample && direct_48k_buf.size() > 9600u * 2u) break;
                pulled = audio_->pop_broadcast_frames(pcm_in, 2048);
            }
        }

        // Bound backlog to ~350 ms so stream stays tightly synced with live host playback
        if (need_resample) {
            resampler.clear_excess(15000u);
        } else if (direct_48k_buf.size() > 16800u * 2u) {
            const size_t drop_samples = direct_48k_buf.size() - 9600u * 2u;
            direct_48k_buf.erase(direct_48k_buf.begin(),
                                 direct_48k_buf.begin() + static_cast<std::ptrdiff_t>(drop_samples));
        }

        bool have_audio_frame = false;
        if (need_resample) {
            const size_t got = resampler.resample(pcm_48k, kOpusFrameSamples);
            if (got == kOpusFrameSamples) {
                have_audio_frame = true;
            } else if (got > 0) {
                // Zero-pad partial tail only if host paused/stopped
                std::memset(&pcm_48k[got * 2u], 0, (kOpusFrameSamples - got) * 2u * sizeof(float));
                have_audio_frame = true;
            }
        } else {
            if (direct_48k_buf.size() >= static_cast<size_t>(kOpusFrameSamples * 2)) {
                std::memcpy(pcm_48k, direct_48k_buf.data(), kOpusFrameSamples * 2u * sizeof(float));
                direct_48k_buf.erase(direct_48k_buf.begin(),
                                     direct_48k_buf.begin() + (kOpusFrameSamples * 2));
                have_audio_frame = true;
            }
        }

        if (!have_audio_frame) {
            // Keep stream alive with digital silence frames when paused/stopped or briefly buffering
            std::memset(pcm_48k, 0, sizeof(pcm_48k));
        }

        const int enc_bytes = opus_encode_float(enc, pcm_48k, kOpusFrameSamples, opus_out, sizeof(opus_out));
        if (enc_bytes > 0) {
            if (pending_chain_switch && !cur_chain_has_audio) {
                active_meta      = std::move(next_meta);
                applied_meta_ver = next_meta_ver;
                pending_chain_switch = false;
                begin_new_chain(active_meta);
            }
            const bool close_chain_now = pending_chain_switch && cur_chain_has_audio;
            granulepos += kOpusFrameSamples;

            ogg_packet op{};
            op.packet     = opus_out;
            op.bytes      = enc_bytes;
            op.b_o_s      = 0;
            op.e_o_s      = close_chain_now ? 1 : 0;
            op.granulepos = granulepos;
            op.packetno   = packetno++;
            ogg_stream_packetin(&os, &op);
            ++frames_in_cur_page;
            cur_chain_has_audio = true;

            if (close_chain_now || frames_in_cur_page >= kFramesPerOggPage) {
                const uint32_t page_samples = static_cast<uint32_t>(frames_in_cur_page * kOpusFrameSamples);
                frames_in_cur_page = 0;
                flush_ogg_pages(false, page_samples);
            }

            if (close_chain_now) {
                active_meta      = std::move(next_meta);
                applied_meta_ver = next_meta_ver;
                begin_new_chain(active_meta);
            }
        }

        // Exact 20 ms drift-free wall-clock pacing (gently catches up if >120 ms buffered)
        const size_t backlog_frames = need_resample
            ? resampler.buffered_input_frames()
            : (direct_48k_buf.size() / 2u);
        const auto step = (backlog_frames > 5500u)
            ? std::chrono::milliseconds(16)
            : kFrameStep;
        next_frame_tp += step;
        const auto now = std::chrono::steady_clock::now();
        if (now > next_frame_tp + std::chrono::milliseconds(200)) {
            next_frame_tp = now;
        } else if (next_frame_tp > now) {
            std::this_thread::sleep_until(next_frame_tp);
        }
    }

    // Emit clean EOS before stopping so connected clients observe EOF cleanly
    if (os_active) {
        std::memset(pcm_48k, 0, sizeof(pcm_48k));
        const int enc_bytes = opus_encode_float(enc, pcm_48k, kOpusFrameSamples, opus_out, sizeof(opus_out));
        if (enc_bytes > 0) {
            granulepos += kOpusFrameSamples;
            ogg_packet op{};
            op.packet     = opus_out;
            op.bytes      = enc_bytes;
            op.b_o_s      = 0;
            op.e_o_s      = 1;
            op.granulepos = granulepos;
            op.packetno   = packetno++;
            ogg_stream_packetin(&os, &op);
            ++frames_in_cur_page;
            flush_ogg_pages(false, static_cast<uint32_t>(frames_in_cur_page * kOpusFrameSamples));
        }
        ogg_stream_clear(&os);
    }
    opus_encoder_destroy(enc);
}

bool RadioBroadcaster::emit_patched_page(const OggPagePacket& src,
                                         uint32_t& io_pageno,
                                         int64_t& io_granule,
                                         int preskip,
                                         const ChunkSinkFn& sink,
                                         bool strip_chain_boundaries,
                                         uint32_t forced_serial) const {
    if (src.header.size() < 27u) return false;
    std::vector<uint8_t> hdr = src.header;

    if (strip_chain_boundaries) {
        // Unchained continuous Ogg mode: strip BOS (0x02) and EOS (0x04) flags and keep one serialno
        hdr[5] = static_cast<uint8_t>(hdr[5] & ~0x06u);
        if (forced_serial != 0) {
            write_u32_le(&hdr[14], forced_serial);
        }
    } else if (src.is_bos) {
        io_pageno  = 0;
        io_granule = 0;
    }

    int64_t page_granule = 0;
    if (src.is_header && !strip_chain_boundaries) {
        page_granule = 0;
    } else {
        if (io_granule == 0) {
            io_granule = preskip;
        }
        io_granule += static_cast<int64_t>(src.samples_48k);
        page_granule = io_granule;
    }

    // Patch granulepos (offset 6..13) and page_sequence_number (offset 18..21)
    write_i64_le(&hdr[6], page_granule);
    write_u32_le(&hdr[18], io_pageno++);
    hdr[22] = hdr[23] = hdr[24] = hdr[25] = 0;

    ogg_page pg{};
    pg.header     = hdr.data();
    pg.header_len = static_cast<long>(hdr.size());
    pg.body       = const_cast<unsigned char*>(src.body.data());
    pg.body_len   = static_cast<long>(src.body.size());
    ogg_page_checksum_set(&pg);

    if (!sink(hdr.data(), hdr.size())) return false;
    if (!src.body.empty() && !sink(src.body.data(), src.body.size())) return false;
    return true;
}

bool RadioBroadcaster::stream_to_listener(const ChunkSinkFn& sink,
                                          const std::atomic<bool>* external_stop,
                                          bool continuous_unchained) {
    if (!sink || !running_.load(std::memory_order_acquire)) return false;

    auto notify_count = [this](int cnt) {
        ListenerCountCb cb;
        {
            std::lock_guard<std::mutex> lk(meta_mtx_);
            cb = listener_cb_;
        }
        if (cb) cb(cnt);
    };

    const int joined = active_listeners_.fetch_add(1, std::memory_order_acq_rel) + 1;
    notify_count(joined);

    struct ListenerGuard {
        std::atomic<int>* counter;
        decltype(notify_count)& notify;
        ~ListenerGuard() {
            const int left = counter->fetch_sub(1, std::memory_order_acq_rel) - 1;
            notify(std::max(0, left));
        }
    } guard{&active_listeners_, notify_count};

    auto should_stop = [&]() -> bool {
        return !running_.load(std::memory_order_acquire) ||
               (external_stop && external_stop->load(std::memory_order_acquire));
    };

    std::vector<OggPagePacket> init_headers;
    std::vector<OggPagePacket> init_audio;
    uint64_t next_seq = 0;
    uint32_t active_serial = 0;

    {
        std::unique_lock<std::mutex> lk(ring_mtx_);
        ring_cv_.wait_for(lk, std::chrono::milliseconds(1500), [&]() {
            return should_stop() || current_bos_headers_.size() >= 2u;
        });
        if (should_stop() || current_bos_headers_.size() < 2u) {
            return false;
        }
        init_headers  = current_bos_headers_;
        active_serial = init_headers[0].serialno;

        // Grab up to kPreRollAudioPages recent audio pages from the same logical bitstream
        for (auto it = page_ring_.rbegin(); it != page_ring_.rend(); ++it) {
            if (it->serialno != active_serial) break;
            if (it->is_header) continue;
            init_audio.push_back(*it);
            if (init_audio.size() >= kPreRollAudioPages) break;
        }
        std::reverse(init_audio.begin(), init_audio.end());

        if (!init_audio.empty()) {
            next_seq = init_audio.back().seq + 1;
        } else {
            next_seq = init_headers.back().seq + 1;
        }
    }

    uint32_t out_pageno  = 0;
    int64_t  out_granule = 0;
    const int preskip    = preskip_samples_.load(std::memory_order_relaxed);

    for (const auto& h : init_headers) {
        if (!emit_patched_page(h, out_pageno, out_granule, preskip, sink, false, active_serial)) return false;
    }
    for (const auto& a : init_audio) {
        if (!emit_patched_page(a, out_pageno, out_granule, preskip, sink,
                               continuous_unchained, active_serial)) {
            return false;
        }
    }

    while (!should_stop()) {
        std::vector<OggPagePacket> batch;
        bool resync_headers = false;
        std::vector<OggPagePacket> fresh_headers;

        {
            std::unique_lock<std::mutex> lk(ring_mtx_);
            ring_cv_.wait_for(lk, std::chrono::milliseconds(250), [&]() {
                return should_stop() ||
                       (!page_ring_.empty() && page_ring_.back().seq >= next_seq);
            });
            if (should_stop()) break;
            if (page_ring_.empty() || page_ring_.back().seq < next_seq) {
                continue;
            }

            if (page_ring_.front().seq > next_seq) {
                // Slow listener fell behind ring buffer: resync cleanly to current chain headers
                resync_headers = !continuous_unchained;
                fresh_headers  = current_bos_headers_;
                next_seq       = page_ring_.back().seq + 1;
                if (!page_ring_.empty() && !page_ring_.back().is_header &&
                    !fresh_headers.empty() && page_ring_.back().serialno == fresh_headers[0].serialno) {
                    batch.push_back(page_ring_.back());
                }
            } else {
                for (const auto& p : page_ring_) {
                    if (p.seq >= next_seq) {
                        batch.push_back(p);
                    }
                }
                if (!batch.empty()) {
                    next_seq = batch.back().seq + 1;
                }
            }
        }

        if (resync_headers) {
            for (const auto& h : fresh_headers) {
                if (!emit_patched_page(h, out_pageno, out_granule, preskip, sink, false, 0)) return false;
            }
        }
        for (const auto& p : batch) {
            if (continuous_unchained && p.is_header) {
                // Skip subsequent OpusHead/OpusTags chain headers in continuous single-stream mode
                continue;
            }
            if (!emit_patched_page(p, out_pageno, out_granule, preskip, sink,
                                   continuous_unchained, active_serial)) {
                return false;
            }
        }
    }

    return true;
}

} // namespace xcm::net
