#pragma once

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace xcm {
class AudioEngine;
}

namespace xcm::net {

struct RadioTrackMeta {
    uint64_t    track_id = 0;
    std::string title;
    std::string artist;
    std::string album;
    std::string station_name;

    bool same_track_as(const RadioTrackMeta& o) const noexcept {
        return track_id == o.track_id &&
               title == o.title &&
               artist == o.artist &&
               album == o.album;
    }
};

/**
 * RFC 7845 Live Ogg/Opus Broadcaster (Track N2, Milestone N2.1).
 *
 * Consumes lock-free Pre-EQ stereo float PCM from AudioEngine::pop_broadcast_frames(),
 * resamples cleanly to 48 kHz stereo (4-point cubic Hermite), encodes live 20 ms Opus
 * frames (96..192 kbps via libopus), encapsulates them into chained Ogg/Opus bitstreams
 * (emitting fresh BOS OpusHead + OpusTags on track changes), and fans out pages to any
 * number of concurrent HTTP/HTTPS listeners with per-listener sequence/granule patching
 * and Ogg CRC32 recomputation so mid-stream joins decode cleanly with zero OGG_HOLE errors.
 */
class RadioBroadcaster {
public:
    using ChunkSinkFn        = std::function<bool(const uint8_t* data, size_t len)>;
    using ListenerCountCb    = std::function<void(int active_listeners)>;

    RadioBroadcaster() = default;
    ~RadioBroadcaster();

    RadioBroadcaster(const RadioBroadcaster&) = delete;
    RadioBroadcaster& operator=(const RadioBroadcaster&) = delete;

    bool start(AudioEngine* audio,
               int bitrate_kbps = 128,
               const RadioTrackMeta& initial_meta = {},
               std::string* out_err = nullptr);
    void stop();

    bool is_running() const noexcept { return running_.load(std::memory_order_acquire); }

    void set_bitrate_kbps(int bitrate_kbps) noexcept;
    int  bitrate_kbps() const noexcept { return bitrate_kbps_.load(std::memory_order_relaxed); }

    void update_track_metadata(const RadioTrackMeta& meta);
    void set_listener_count_callback(ListenerCountCb cb);

    int      active_listener_count() const noexcept { return active_listeners_.load(std::memory_order_relaxed); }
    uint64_t pages_encoded() const noexcept { return pages_encoded_.load(std::memory_order_relaxed); }
    uint64_t bytes_encoded() const noexcept { return bytes_encoded_.load(std::memory_order_relaxed); }

    /**
     * Streams live RFC 7845 Ogg/Opus pages to a single connected listener until `sink`
     * returns false (disconnect), `external_stop` becomes true, or the broadcaster stops.
     *
     * When `continuous_unchained` is true, subsequent logical bitstream boundaries (EOS/BOS
     * header pages emitted on track changes) are stripped and rewritten onto the initial
     * logical serial number with continuous sequence/granule numbers so players that do not
     * support chained Ogg streams (such as ExoPlayer/Media3 and Chromium) play seamlessly
     * across track changes without EOF or reconnection stalls.
     */
    bool stream_to_listener(const ChunkSinkFn& sink,
                            const std::atomic<bool>* external_stop = nullptr,
                            bool continuous_unchained = false);

private:
    struct OggPagePacket {
        uint64_t             seq          = 0;
        uint32_t             serialno     = 0;
        uint32_t             samples_48k  = 0;
        bool                 is_header    = false;
        bool                 is_bos       = false;
        bool                 is_eos       = false;
        std::vector<uint8_t> header;
        std::vector<uint8_t> body;
    };

    void encode_loop();
    void push_page_locked(OggPagePacket&& pkt);
    bool emit_patched_page(const OggPagePacket& src,
                           uint32_t& io_pageno,
                           int64_t& io_granule,
                           int preskip,
                           const ChunkSinkFn& sink,
                           bool strip_chain_boundaries = false,
                           uint32_t forced_serial = 0) const;

    AudioEngine*             audio_           = nullptr;
    std::atomic<bool>        running_{false};
    std::atomic<int>         bitrate_kbps_{128};
    std::atomic<int>         active_listeners_{0};
    std::atomic<uint64_t>    pages_encoded_{0};
    std::atomic<uint64_t>    bytes_encoded_{0};
    std::atomic<int>         preskip_samples_{312};

    std::mutex               meta_mtx_;
    RadioTrackMeta           pending_meta_;
    uint64_t                 meta_version_    = 0;
    ListenerCountCb          listener_cb_;

    std::mutex               ring_mtx_;
    std::condition_variable  ring_cv_;
    std::deque<OggPagePacket> page_ring_;
    std::vector<OggPagePacket> current_bos_headers_;
    uint64_t                 current_chain_first_seq_ = 0;
    uint64_t                 next_page_seq_           = 1;

    std::thread              encode_thread_;
};

} // namespace xcm::net
