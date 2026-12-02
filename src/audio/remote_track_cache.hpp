#pragma once

#include "net/http_tls.hpp"

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace xcm::net {
class LanMeshService;
}

namespace xcm {

struct RemoteTrackCacheConfig {
    size_t chunk_size_bytes   = 256u * 1024u; // 256 KB sparse chunks
    size_t max_cached_chunks  = 32u;          // 8 MB bounded LRU cap per open stream
    size_t lookahead_chunks   = 4u;           // 1 MB continuous forward lookahead
    int    read_timeout_ms    = 8000;         // Max wait during open / seek / pre-stage
    int    connect_timeout_ms = 3000;
    int    io_timeout_ms      = 8000;
    int    max_retries        = 2;            // Transparent Keep-Alive reconnect retries
};

struct RemoteRangeFetchResult {
    bool                 ok          = false;
    bool                 fatal_error = false; // e.g. 401/403/404/416 — fail immediately without retry
    int                  http_status = 0;
    uint64_t             total_size  = 0;     // Extracted from Content-Range or Content-Length
    std::vector<uint8_t> data;
    std::string          error_msg;
};

struct RemoteCacheStats {
    uint64_t total_size_bytes      = 0;
    size_t   chunk_size_bytes      = 0;
    size_t   max_cached_chunks     = 0;
    size_t   cached_chunks         = 0;
    size_t   cached_bytes          = 0;
    uint64_t http_requests         = 0;
    uint64_t keepalive_reuses      = 0;
    uint64_t bytes_downloaded      = 0;
    uint64_t cache_hits            = 0;
    uint64_t cache_misses          = 0;
    uint64_t evictions             = 0;
    uint64_t nonblocking_underruns = 0;
};

/**
 * Real-time-safe sparse 256 KB chunked LRU cache with a dedicated background
 * HTTP/1.1 Keep-Alive TLS 1.3 byte-range (206 Partial Content) prefetcher.
 *
 * Guarantees:
 *  - All TCP/TLS socket I/O happens exclusively on the cache's own background thread
 *    (and initial chunk-0 probe during open() on a non-RT thread).
 *  - During AudioEngine::render_dsp_block(), DSP threads check is_ready_for_dsp() and
 *    operate with dsp_nonblocking=true so codec reads hit RAM exclusively and never block
 *    on network sockets or stall miniaudio's real-time audio callback.
 *  - Memory usage is strictly bounded by max_cached_chunks * chunk_size_bytes via O(1) LRU.
 */
class RemoteTrackCache {
public:
    using CustomRangeFetchFn = std::function<RemoteRangeFetchResult(uint64_t first_byte, uint64_t last_byte)>;

    /**
     * RAII helper toggling non-blocking DSP read mode on a RemoteTrackCache.
     */
    class ScopedDspNonBlocking {
    public:
        ScopedDspNonBlocking(RemoteTrackCache* cache, bool nonblocking) noexcept
            : cache_(cache), prev_(false) {
            if (cache_) {
                prev_ = cache_->set_dsp_nonblocking(nonblocking);
            }
        }
        ~ScopedDspNonBlocking() {
            if (cache_) {
                cache_->set_dsp_nonblocking(prev_);
            }
        }
        ScopedDspNonBlocking(const ScopedDspNonBlocking&) = delete;
        ScopedDspNonBlocking& operator=(const ScopedDspNonBlocking&) = delete;

    private:
        RemoteTrackCache* cache_ = nullptr;
        bool              prev_  = false;
    };

    RemoteTrackCache();
    ~RemoteTrackCache();

    RemoteTrackCache(const RemoteTrackCache&) = delete;
    RemoteTrackCache& operator=(const RemoteTrackCache&) = delete;

    /**
     * Opens a paired LAN peer's shared track stream (`GET /xcmusic/v1/stream/<remote_track_id>`),
     * synchronously fetching Chunk 0 over TLS 1.3 to validate permissions/length and starting the
     * background Keep-Alive byte-range prefetcher.
     */
    bool open_lan_stream(net::LanMeshService* lan_svc,
                         const std::string& peer_uuid,
                         uint64_t remote_track_id,
                         const RemoteTrackCacheConfig& cfg = {});

    /**
     * Opens a cache backed by a custom range fetcher callback (used for deterministic unit tests).
     */
    bool open_custom(uint64_t known_total_size,
                     CustomRangeFetchFn fetch_fn,
                     const RemoteTrackCacheConfig& cfg = {});

    /**
     * Cancels any in-flight socket I/O immediately, joins the background prefetch thread,
     * closes the Keep-Alive TLS connection, and releases cached chunks.
     */
    void close() noexcept;

    bool is_open() const noexcept { return open_.load(std::memory_order_acquire); }
    bool has_failed() const noexcept { return hard_failed_.load(std::memory_order_acquire); }
    uint64_t total_size() const noexcept { return total_size_.load(std::memory_order_acquire); }
    size_t chunk_size() const noexcept { return cfg_.chunk_size_bytes; }

    std::string last_error() const;
    std::string peer_uuid() const;
    uint64_t    remote_track_id() const noexcept { return remote_track_id_; }

    /**
     * Updates or queries the decoder's current byte cursor (used by DSP readiness checks).
     */
    void     set_active_cursor(uint64_t byte_offset) noexcept {
        active_cursor_.store(byte_offset, std::memory_order_relaxed);
    }
    uint64_t active_cursor() const noexcept {
        return active_cursor_.load(std::memory_order_relaxed);
    }

    /**
     * Toggles non-blocking read mode (returns previous mode).
     * When true, read_at() never waits on condition variables or sockets.
     */
    bool set_dsp_nonblocking(bool nonblocking) noexcept {
        return dsp_nonblocking_.exchange(nonblocking, std::memory_order_acq_rel);
    }
    bool is_dsp_nonblocking() const noexcept {
        return dsp_nonblocking_.load(std::memory_order_acquire);
    }

    /**
     * Non-blocking O(1) RAM readiness check for AudioEngine::render_dsp_block().
     * Returns true iff all bytes in [offset, min(total_size, offset + min_bytes)) are
     * currently resident in RAM (or offset >= total_size for genuine EOF).
     * If false, wakes the background prefetcher for the missing chunk(s) immediately.
     */
    bool has_bytes_cached(uint64_t offset, size_t min_bytes) noexcept;
    bool is_ready_for_dsp(size_t min_bytes = 128u * 1024u) noexcept {
        return has_bytes_cached(active_cursor_.load(std::memory_order_relaxed), min_bytes);
    }

    /**
     * Non-blocking hint informing the prefetcher that the decoder jumped to `byte_offset`.
     */
    void hint_read_position(uint64_t byte_offset) noexcept;

    /**
     * Blocking pre-stage helper (called on UiAsyncWorker / non-RT load/seek threads)
     * ensuring [byte_offset, min(total_size, byte_offset + min_bytes)) is loaded in RAM
     * before AudioEngine starts decoding from that region (e.g. AutoDJ Deck B in_cue).
     */
    bool prestage_range(uint64_t byte_offset, size_t min_bytes, int timeout_ms = 5000);

    /**
     * Reads up to `len` bytes starting at `offset` into `dst`.
     * When dsp_nonblocking is true, serves purely from RAM without blocking.
     * When dsp_nonblocking is false (open/seek/prestage), waits on the background
     * prefetcher thread up to cfg.read_timeout_ms if a chunk is missing.
     */
    size_t read_at(uint64_t offset, uint8_t* dst, size_t len);

    RemoteCacheStats stats() const noexcept;

    // Parses RFC 9110 "Content-Range: bytes A-B/TOTAL" -> true if TOTAL was parsed.
    static bool parse_content_range_total(const std::string& header, uint64_t& out_total);

private:
    struct ChunkEntry {
        std::vector<uint8_t>          data;
        std::list<uint64_t>::iterator lru_it;
    };

    RemoteRangeFetchResult fetch_range_network(uint64_t first_byte, uint64_t last_byte);
    RemoteRangeFetchResult fetch_chunk_io(uint64_t chunk_idx);
    void prefetch_loop();
    void enqueue_urgent_locked(uint64_t chunk_idx);
    void touch_lru_locked(ChunkEntry& entry);
    void insert_chunk_locked(uint64_t chunk_idx, std::vector<uint8_t>&& bytes);
    uint64_t total_chunks_unlocked() const noexcept;

    RemoteTrackCacheConfig cfg_{};
    net::LanMeshService*   lan_svc_         = nullptr;
    std::string            peer_uuid_;
    uint64_t               remote_track_id_ = 0;
    CustomRangeFetchFn     custom_fetch_fn_;

    // Persistent Keep-Alive TLS 1.3 connection (accessed by open() before thread start,
    // then exclusively owned by prefetch_thread_; close() wakes it via conn_.abort_io()).
    net::HttpsClientConnection conn_;
    std::string                conn_host_;
    uint16_t                   conn_port_ = 0;

    mutable std::mutex                               mtx_;
    std::condition_variable                          prefetch_cv_;
    std::condition_variable                          ready_cv_;
    std::unordered_map<uint64_t, ChunkEntry>         chunks_;
    std::list<uint64_t>                              lru_order_;
    size_t                                           cached_bytes_          = 0;
    std::deque<uint64_t>                             urgent_queue_;
    bool                                             has_inflight_chunk_    = false;
    uint64_t                                         inflight_chunk_        = 0;
    uint64_t                                         prefetch_anchor_chunk_ = 0;
    std::string                                      last_error_;

    std::thread                                      prefetch_thread_;
    std::atomic<bool>                                open_{false};
    std::atomic<bool>                                stop_requested_{false};
    std::atomic<bool>                                hard_failed_{false};
    std::atomic<bool>                                dsp_nonblocking_{false};
    std::atomic<uint64_t>                            total_size_{0};
    std::atomic<uint64_t>                            active_cursor_{0};

    std::atomic<uint64_t>                            stats_http_requests_{0};
    std::atomic<uint64_t>                            stats_keepalive_reuses_{0};
    std::atomic<uint64_t>                            stats_bytes_downloaded_{0};
    std::atomic<uint64_t>                            stats_cache_hits_{0};
    std::atomic<uint64_t>                            stats_cache_misses_{0};
    std::atomic<uint64_t>                            stats_evictions_{0};
    std::atomic<uint64_t>                            stats_nonblocking_underruns_{0};
};

} // namespace xcm
