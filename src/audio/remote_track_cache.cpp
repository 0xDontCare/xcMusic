#include "audio/remote_track_cache.hpp"
#include "net/lan_service.hpp"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <cstring>

namespace xcm {

namespace {

int64_t now_steady_ms() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

} // namespace

RemoteTrackCache::RemoteTrackCache() = default;

RemoteTrackCache::~RemoteTrackCache() {
    close();
}

bool RemoteTrackCache::parse_content_range_total(const std::string& header, uint64_t& out_total) {
    out_total = 0;
    if (header.empty()) return false;
    const size_t slash = header.rfind('/');
    if (slash == std::string::npos || slash + 1 >= header.size()) return false;
    std::string tail = header.substr(slash + 1);
    while (!tail.empty() && (tail.front() == ' ' || tail.front() == '\t')) tail.erase(tail.begin());
    while (!tail.empty() && (tail.back() == ' ' || tail.back() == '\t' || tail.back() == '\r' || tail.back() == '\n')) {
        tail.pop_back();
    }
    if (tail.empty() || tail == "*") return false;
    uint64_t parsed = 0;
    auto [ptr, ec] = std::from_chars(tail.data(), tail.data() + tail.size(), parsed);
    if (ec != std::errc() || ptr != tail.data() + tail.size() || parsed == 0) {
        return false;
    }
    out_total = parsed;
    return true;
}

uint64_t RemoteTrackCache::total_chunks_unlocked() const noexcept {
    const uint64_t sz = total_size_.load(std::memory_order_acquire);
    if (sz == 0 || cfg_.chunk_size_bytes == 0) return 0;
    return (sz + cfg_.chunk_size_bytes - 1u) / cfg_.chunk_size_bytes;
}

std::string RemoteTrackCache::last_error() const {
    std::lock_guard<std::mutex> lk(mtx_);
    return last_error_;
}

std::string RemoteTrackCache::peer_uuid() const {
    std::lock_guard<std::mutex> lk(mtx_);
    return peer_uuid_;
}

RemoteCacheStats RemoteTrackCache::stats() const noexcept {
    RemoteCacheStats s{};
    {
        std::lock_guard<std::mutex> lk(mtx_);
        s.chunk_size_bytes  = cfg_.chunk_size_bytes;
        s.max_cached_chunks = cfg_.max_cached_chunks;
        s.cached_chunks     = chunks_.size();
        s.cached_bytes      = cached_bytes_;
    }
    s.total_size_bytes      = total_size_.load(std::memory_order_acquire);
    s.http_requests         = stats_http_requests_.load(std::memory_order_relaxed);
    s.keepalive_reuses      = stats_keepalive_reuses_.load(std::memory_order_relaxed);
    s.bytes_downloaded      = stats_bytes_downloaded_.load(std::memory_order_relaxed);
    s.cache_hits            = stats_cache_hits_.load(std::memory_order_relaxed);
    s.cache_misses          = stats_cache_misses_.load(std::memory_order_relaxed);
    s.evictions             = stats_evictions_.load(std::memory_order_relaxed);
    s.nonblocking_underruns = stats_nonblocking_underruns_.load(std::memory_order_relaxed);
    return s;
}

void RemoteTrackCache::touch_lru_locked(ChunkEntry& entry) {
    if (entry.lru_it != lru_order_.begin()) {
        lru_order_.splice(lru_order_.begin(), lru_order_, entry.lru_it);
    }
}

void RemoteTrackCache::enqueue_urgent_locked(uint64_t chunk_idx) {
    const uint64_t n_chunks = total_chunks_unlocked();
    if (n_chunks == 0 || chunk_idx >= n_chunks) return;
    if (chunks_.find(chunk_idx) != chunks_.end()) return;
    if (has_inflight_chunk_ && inflight_chunk_ == chunk_idx) return;
    for (uint64_t existing : urgent_queue_) {
        if (existing == chunk_idx) return;
    }
    urgent_queue_.push_back(chunk_idx);
}

void RemoteTrackCache::insert_chunk_locked(uint64_t chunk_idx, std::vector<uint8_t>&& bytes) {
    if (auto existing = chunks_.find(chunk_idx); existing != chunks_.end()) {
        cached_bytes_ -= existing->second.data.size();
        existing->second.data = std::move(bytes);
        cached_bytes_ += existing->second.data.size();
        touch_lru_locked(existing->second);
        return;
    }

    const size_t max_chunks = std::max<size_t>(1u, cfg_.max_cached_chunks);
    while (chunks_.size() >= max_chunks && !lru_order_.empty()) {
        const uint64_t win_lo = prefetch_anchor_chunk_;
        const uint64_t win_hi = prefetch_anchor_chunk_ + cfg_.lookahead_chunks;

        // Prefer evicting the least-recently-used chunk outside chunk 0 and active lookahead window
        auto victim_it = lru_order_.end();
        for (auto rit = lru_order_.rbegin(); rit != lru_order_.rend(); ++rit) {
            const uint64_t cid = *rit;
            const bool is_header = (cid == 0 && max_chunks >= 2u);
            const bool in_window = (cid >= win_lo && cid <= win_hi);
            if (!is_header && !in_window) {
                victim_it = std::next(rit).base();
                break;
            }
        }
        if (victim_it == lru_order_.end()) {
            victim_it = std::prev(lru_order_.end());
        }

        const uint64_t victim_cid = *victim_it;
        lru_order_.erase(victim_it);
        if (auto mit = chunks_.find(victim_cid); mit != chunks_.end()) {
            cached_bytes_ -= mit->second.data.size();
            chunks_.erase(mit);
        }
        stats_evictions_.fetch_add(1, std::memory_order_relaxed);
    }

    lru_order_.push_front(chunk_idx);
    ChunkEntry entry;
    entry.data   = std::move(bytes);
    entry.lru_it = lru_order_.begin();
    cached_bytes_ += entry.data.size();
    chunks_.emplace(chunk_idx, std::move(entry));
}

RemoteRangeFetchResult RemoteTrackCache::fetch_range_network(uint64_t first_byte, uint64_t last_byte) {
    RemoteRangeFetchResult out{};
    if (!lan_svc_ || peer_uuid_.empty() || remote_track_id_ == 0) {
        out.fatal_error = true;
        out.error_msg   = "LAN Mesh service unavailable";
        return out;
    }

    const std::string target = "/xcmusic/v1/stream/" + std::to_string(remote_track_id_);
    char range_buf[96];
    std::snprintf(range_buf, sizeof(range_buf), "bytes=%llu-%llu",
                  static_cast<unsigned long long>(first_byte),
                  static_cast<unsigned long long>(last_byte));

    const int max_attempts = std::max(1, cfg_.max_retries + 1);
    for (int attempt = 0; attempt < max_attempts; ++attempt) {
        if (stop_requested_.load(std::memory_order_acquire)) {
            out.fatal_error = true;
            out.error_msg   = "Stream cancelled";
            return out;
        }

        net::PairedPeerEndpoint ep;
        if (!lan_svc_->resolve_paired_peer_endpoint(peer_uuid_, ep)) {
            out.fatal_error = true;
            out.error_msg   = "Paired LAN peer is offline, muted, or unpaired";
            return out;
        }

        // Reconnect if no open Keep-Alive socket or peer moved to a new IP/port
        bool reused_conn = false;
        if (conn_.is_open() && conn_host_ == ep.host && conn_port_ == ep.https_port) {
            reused_conn = true;
        } else {
            conn_.close();
            conn_host_.clear();
            conn_port_ = 0;

            net::HttpsClientOptions opts;
            opts.host                    = ep.host;
            opts.port                    = ep.https_port;
            opts.connect_timeout_ms      = cfg_.connect_timeout_ms;
            opts.io_timeout_ms           = cfg_.io_timeout_ms;
            opts.client_identity         = &ep.local_identity;
            opts.expected_server_cert_fp = ep.cert_fingerprint;

            std::string cerr;
            if (!conn_.connect(opts, &cerr)) {
                out.error_msg = cerr.empty() ? "Failed to connect to LAN peer" : cerr;
                if (attempt + 1 < max_attempts && !stop_requested_.load(std::memory_order_acquire)) {
                    continue;
                }
                lan_svc_->report_peer_stream_result(peer_uuid_, false);
                return out;
            }
            conn_host_ = ep.host;
            conn_port_ = ep.https_port;
        }

        const std::vector<std::pair<std::string, std::string>> hdrs = {
            {"X-XCM-Peer-UUID", ep.local_identity.node_uuid},
            {"Authorization",   "Bearer " + ep.auth_token_hex},
            {"Range",           range_buf}
        };

        std::vector<uint8_t> buf;
        const size_t expected_cap = static_cast<size_t>(std::min<uint64_t>(
            (last_byte >= first_byte) ? (last_byte - first_byte + 1u) : 0u,
            cfg_.chunk_size_bytes));
        buf.reserve(expected_cap);

        const int64_t t0 = now_steady_ms();
        net::HttpsClientResult res;
        const bool req_ok = conn_.request(
            "GET", target, hdrs, {}, res,
            [&](const uint8_t* ptr, size_t len) -> bool {
                if (stop_requested_.load(std::memory_order_acquire)) return false;
                if (buf.size() + len > std::max<size_t>(cfg_.chunk_size_bytes * 2u, 1024u * 1024u)) {
                    return false;
                }
                buf.insert(buf.end(), ptr, ptr + len);
                return true;
            });
        const float rtt_ms = static_cast<float>(std::max<int64_t>(1, now_steady_ms() - t0));

        if (!req_ok || !res.transport_ok) {
            conn_.close();
            conn_host_.clear();
            conn_port_ = 0;
            out.error_msg = res.error_msg.empty() ? "TLS stream read interrupted" : res.error_msg;
            // Reused Keep-Alive socket may have been closed by peer idle timeout — retry cleanly
            if (attempt + 1 < max_attempts && !stop_requested_.load(std::memory_order_acquire)) {
                continue;
            }
            lan_svc_->report_peer_stream_result(peer_uuid_, false);
            return out;
        }

        stats_http_requests_.fetch_add(1, std::memory_order_relaxed);
        if (reused_conn) {
            stats_keepalive_reuses_.fetch_add(1, std::memory_order_relaxed);
        }

        out.http_status = res.status;
        if (res.status == 206) {
            uint64_t parsed_total = 0;
            if (parse_content_range_total(res.get_header("Content-Range"), parsed_total)) {
                out.total_size = parsed_total;
            } else {
                out.total_size = first_byte + buf.size();
            }
            out.data = std::move(buf);
            out.ok   = true;
            stats_bytes_downloaded_.fetch_add(out.data.size(), std::memory_order_relaxed);
            lan_svc_->report_peer_stream_result(peer_uuid_, true, rtt_ms);
            return out;
        }
        if (res.status == 200) {
            // Peer ignored Range header and sent full small payload
            out.total_size = buf.size();
            if (first_byte < buf.size()) {
                const size_t slice_end = static_cast<size_t>(std::min<uint64_t>(last_byte + 1u, buf.size()));
                std::vector<uint8_t> slice(buf.begin() + static_cast<std::ptrdiff_t>(first_byte),
                                           buf.begin() + static_cast<std::ptrdiff_t>(slice_end));
                out.data = std::move(slice);
                out.ok   = true;
                stats_bytes_downloaded_.fetch_add(out.data.size(), std::memory_order_relaxed);
                lan_svc_->report_peer_stream_result(peer_uuid_, true, rtt_ms);
                return out;
            }
            out.fatal_error = true;
            out.error_msg   = "Requested byte range beyond 200 OK body";
            return out;
        }

        // Permanent HTTP rejections (401/403 unshared folder / 404 deleted / 416 bad range)
        out.fatal_error = true;
        if (res.status == 403) {
            out.error_msg = "Remote folder is no longer shared on LAN (HTTP 403)";
        } else if (res.status == 404) {
            out.error_msg = "Remote track no longer exists on peer (HTTP 404)";
        } else {
            out.error_msg = "LAN peer returned HTTP " + std::to_string(res.status);
        }
        if (res.status >= 500 && attempt + 1 < max_attempts && !stop_requested_.load(std::memory_order_acquire)) {
            out.fatal_error = false;
            continue;
        }
        lan_svc_->report_peer_stream_result(peer_uuid_, false);
        return out;
    }

    return out;
}

RemoteRangeFetchResult RemoteTrackCache::fetch_chunk_io(uint64_t chunk_idx) {
    const uint64_t csz   = cfg_.chunk_size_bytes;
    const uint64_t total = total_size_.load(std::memory_order_acquire);
    const uint64_t first = chunk_idx * csz;
    uint64_t last        = first + csz - 1u;
    if (total > 0 && last >= total) {
        last = total - 1u;
    }

    if (custom_fetch_fn_) {
        RemoteRangeFetchResult res = custom_fetch_fn_(first, last);
        if (res.ok) {
            stats_http_requests_.fetch_add(1, std::memory_order_relaxed);
            stats_bytes_downloaded_.fetch_add(res.data.size(), std::memory_order_relaxed);
        }
        return res;
    }
    return fetch_range_network(first, last);
}

bool RemoteTrackCache::open_lan_stream(net::LanMeshService* lan_svc,
                                       const std::string& peer_uuid,
                                       uint64_t remote_track_id,
                                       const RemoteTrackCacheConfig& cfg) {
    close();
    if (!lan_svc || peer_uuid.empty() || remote_track_id == 0) {
        std::lock_guard<std::mutex> lk(mtx_);
        last_error_ = "Invalid LAN stream parameters";
        return false;
    }

    cfg_                   = cfg;
    cfg_.chunk_size_bytes  = std::clamp<size_t>(cfg_.chunk_size_bytes, 16u * 1024u, 2u * 1024u * 1024u);
    cfg_.max_cached_chunks = std::max<size_t>(2u, cfg_.max_cached_chunks);
    cfg_.lookahead_chunks  = std::min<size_t>(cfg_.lookahead_chunks, cfg_.max_cached_chunks - 1u);

    lan_svc_         = lan_svc;
    peer_uuid_       = peer_uuid;
    remote_track_id_ = remote_track_id;
    custom_fetch_fn_ = nullptr;
    stop_requested_.store(false, std::memory_order_release);
    hard_failed_.store(false, std::memory_order_release);
    dsp_nonblocking_.store(false, std::memory_order_release);
    active_cursor_.store(0, std::memory_order_relaxed);

    // Synchronously fetch Chunk 0 to verify peer availability, permissions, and exact file size
    RemoteRangeFetchResult c0 = fetch_range_network(0, cfg_.chunk_size_bytes - 1u);
    if (!c0.ok || c0.data.empty() || c0.total_size == 0) {
        conn_.close();
        conn_host_.clear();
        conn_port_ = 0;
        std::lock_guard<std::mutex> lk(mtx_);
        last_error_ = c0.error_msg.empty() ? "Failed to open remote LAN stream" : c0.error_msg;
        hard_failed_.store(true, std::memory_order_release);
        return false;
    }

    total_size_.store(c0.total_size, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lk(mtx_);
        last_error_.clear();
        prefetch_anchor_chunk_ = 0;
        insert_chunk_locked(0, std::move(c0.data));
        // Eagerly enqueue the final chunk for multi-chunk files so Ogg Vorbis / Opus / MP3
        // tail duration probing hits RAM with zero extra delay on Keep-Alive!
        const uint64_t n_chunks = total_chunks_unlocked();
        if (n_chunks > 1 && cfg_.max_cached_chunks >= 3u) {
            enqueue_urgent_locked(n_chunks - 1u);
        }
    }

    open_.store(true, std::memory_order_release);
    prefetch_thread_ = std::thread(&RemoteTrackCache::prefetch_loop, this);
    return true;
}

bool RemoteTrackCache::open_custom(uint64_t known_total_size,
                                   CustomRangeFetchFn fetch_fn,
                                   const RemoteTrackCacheConfig& cfg) {
    close();
    if (!fetch_fn) {
        std::lock_guard<std::mutex> lk(mtx_);
        last_error_ = "Missing custom range fetcher";
        return false;
    }

    cfg_                   = cfg;
    cfg_.chunk_size_bytes  = std::clamp<size_t>(cfg_.chunk_size_bytes, 4u * 1024u, 2u * 1024u * 1024u);
    cfg_.max_cached_chunks = std::max<size_t>(2u, cfg_.max_cached_chunks);
    cfg_.lookahead_chunks  = std::min<size_t>(cfg_.lookahead_chunks, cfg_.max_cached_chunks - 1u);

    lan_svc_         = nullptr;
    peer_uuid_.clear();
    remote_track_id_ = 0;
    custom_fetch_fn_ = std::move(fetch_fn);
    stop_requested_.store(false, std::memory_order_release);
    hard_failed_.store(false, std::memory_order_release);
    dsp_nonblocking_.store(false, std::memory_order_release);
    active_cursor_.store(0, std::memory_order_relaxed);
    total_size_.store(known_total_size, std::memory_order_release);

    const uint64_t c0_last = (known_total_size > 0)
                                 ? std::min<uint64_t>(known_total_size - 1u, cfg_.chunk_size_bytes - 1u)
                                 : (cfg_.chunk_size_bytes - 1u);
    RemoteRangeFetchResult c0 = custom_fetch_fn_(0, c0_last);
    if (!c0.ok || c0.data.empty()) {
        std::lock_guard<std::mutex> lk(mtx_);
        last_error_ = c0.error_msg.empty() ? "Custom range fetch chunk 0 failed" : c0.error_msg;
        hard_failed_.store(true, std::memory_order_release);
        return false;
    }
    stats_http_requests_.fetch_add(1, std::memory_order_relaxed);
    stats_bytes_downloaded_.fetch_add(c0.data.size(), std::memory_order_relaxed);

    const uint64_t eff_total = (c0.total_size > 0) ? c0.total_size
                                                   : (known_total_size > 0 ? known_total_size : c0.data.size());
    total_size_.store(eff_total, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lk(mtx_);
        last_error_.clear();
        prefetch_anchor_chunk_ = 0;
        insert_chunk_locked(0, std::move(c0.data));
    }

    open_.store(true, std::memory_order_release);
    prefetch_thread_ = std::thread(&RemoteTrackCache::prefetch_loop, this);
    return true;
}

void RemoteTrackCache::close() noexcept {
    stop_requested_.store(true, std::memory_order_release);
    open_.store(false, std::memory_order_release);
    conn_.abort_io();
    prefetch_cv_.notify_all();
    ready_cv_.notify_all();

    if (prefetch_thread_.joinable()) {
        prefetch_thread_.join();
    }

    conn_.close();
    conn_host_.clear();
    conn_port_ = 0;

    std::lock_guard<std::mutex> lk(mtx_);
    chunks_.clear();
    lru_order_.clear();
    urgent_queue_.clear();
    cached_bytes_          = 0;
    has_inflight_chunk_    = false;
    inflight_chunk_        = 0;
    prefetch_anchor_chunk_ = 0;
    total_size_.store(0, std::memory_order_release);
    active_cursor_.store(0, std::memory_order_relaxed);
    lan_svc_         = nullptr;
    custom_fetch_fn_ = nullptr;
}

void RemoteTrackCache::prefetch_loop() {
    auto last_activity = std::chrono::steady_clock::now();

    while (!stop_requested_.load(std::memory_order_acquire)) {
        bool     have_job  = false;
        uint64_t job_chunk = 0;

        {
            std::unique_lock<std::mutex> lk(mtx_);
            const uint64_t n_chunks = total_chunks_unlocked();

            auto pick_next_job = [&]() -> bool {
                if (stop_requested_.load(std::memory_order_acquire) ||
                    hard_failed_.load(std::memory_order_acquire) || n_chunks == 0) {
                    return false;
                }
                while (!urgent_queue_.empty()) {
                    const uint64_t cid = urgent_queue_.front();
                    urgent_queue_.pop_front();
                    if (cid < n_chunks && chunks_.find(cid) == chunks_.end()) {
                        job_chunk = cid;
                        return true;
                    }
                }
                const uint64_t start = std::min(prefetch_anchor_chunk_, n_chunks - 1u);
                const uint64_t end   = std::min<uint64_t>(n_chunks, start + cfg_.lookahead_chunks + 1u);
                for (uint64_t cid = start; cid < end; ++cid) {
                    if (chunks_.find(cid) == chunks_.end()) {
                        job_chunk = cid;
                        return true;
                    }
                }
                return false;
            };

            if (!pick_next_job()) {
                prefetch_cv_.wait_for(lk, std::chrono::milliseconds(500));
                if (stop_requested_.load(std::memory_order_acquire)) {
                    break;
                }
                // Release idle TLS connection after 8 seconds of pause/inactivity to free server worker slots
                if (!custom_fetch_fn_ && conn_.is_open()) {
                    const auto idle_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now() - last_activity).count();
                    if (idle_ms >= 8000) {
                        lk.unlock();
                        conn_.close();
                        conn_host_.clear();
                        conn_port_ = 0;
                    }
                }
                continue;
            }

            have_job            = true;
            has_inflight_chunk_ = true;
            inflight_chunk_     = job_chunk;
        }

        if (!have_job) continue;

        RemoteRangeFetchResult fetched = fetch_chunk_io(job_chunk);
        last_activity = std::chrono::steady_clock::now();

        {
            std::lock_guard<std::mutex> lk(mtx_);
            has_inflight_chunk_ = false;
            inflight_chunk_     = 0;

            if (stop_requested_.load(std::memory_order_acquire)) {
                break;
            }

            if (fetched.ok && !fetched.data.empty()) {
                insert_chunk_locked(job_chunk, std::move(fetched.data));
            } else {
                hard_failed_.store(true, std::memory_order_release);
                last_error_ = fetched.error_msg.empty()
                                  ? ("Failed to fetch remote chunk " + std::to_string(job_chunk))
                                  : fetched.error_msg;
            }
        }
        ready_cv_.notify_all();
    }
}

bool RemoteTrackCache::has_bytes_cached(uint64_t offset, size_t min_bytes) noexcept {
    if (!open_.load(std::memory_order_acquire) ||
        stop_requested_.load(std::memory_order_acquire) ||
        hard_failed_.load(std::memory_order_acquire)) {
        return false;
    }
    const uint64_t total = total_size_.load(std::memory_order_acquire);
    if (total == 0) return false;
    if (offset >= total) return true; // Genuine EOF

    const uint64_t need_bytes = std::max<uint64_t>(1u, static_cast<uint64_t>(min_bytes));
    const uint64_t end_byte   = std::min<uint64_t>(total, offset + need_bytes);
    const uint64_t c0         = offset / cfg_.chunk_size_bytes;
    const uint64_t c1         = (end_byte - 1u) / cfg_.chunk_size_bytes;

    bool all_present = true;
    bool wake        = false;
    {
        std::lock_guard<std::mutex> lk(mtx_);
        if (prefetch_anchor_chunk_ != c0) {
            prefetch_anchor_chunk_ = c0;
            wake = true;
        }
        for (uint64_t cid = c0; cid <= c1; ++cid) {
            if (chunks_.find(cid) == chunks_.end()) {
                all_present = false;
                enqueue_urgent_locked(cid);
                wake = true;
            }
        }
    }
    if (wake) {
        prefetch_cv_.notify_one();
    }
    return all_present;
}

void RemoteTrackCache::hint_read_position(uint64_t byte_offset) noexcept {
    active_cursor_.store(byte_offset, std::memory_order_relaxed);
    if (!open_.load(std::memory_order_acquire)) return;
    const uint64_t total = total_size_.load(std::memory_order_acquire);
    if (total == 0 || cfg_.chunk_size_bytes == 0) return;

    const uint64_t clamped = (byte_offset < total) ? byte_offset : (total - 1u);
    const uint64_t cid     = clamped / cfg_.chunk_size_bytes;
    bool wake = false;
    {
        std::lock_guard<std::mutex> lk(mtx_);
        if (prefetch_anchor_chunk_ != cid) {
            prefetch_anchor_chunk_ = cid;
            wake = true;
        }
        if (chunks_.find(cid) == chunks_.end()) {
            enqueue_urgent_locked(cid);
            wake = true;
        }
    }
    if (wake) {
        prefetch_cv_.notify_one();
    }
}

bool RemoteTrackCache::prestage_range(uint64_t byte_offset, size_t min_bytes, int timeout_ms) {
    if (!open_.load(std::memory_order_acquire) || hard_failed_.load(std::memory_order_acquire)) {
        return false;
    }
    const uint64_t total = total_size_.load(std::memory_order_acquire);
    if (total == 0) return false;
    if (byte_offset >= total) return true;

    const size_t max_prestage = std::max<size_t>(
        cfg_.chunk_size_bytes,
        (cfg_.max_cached_chunks > 1u ? (cfg_.max_cached_chunks - 1u) : 1u) * cfg_.chunk_size_bytes);
    const uint64_t eff_bytes = std::min<uint64_t>(
        std::max<uint64_t>(1u, static_cast<uint64_t>(min_bytes)),
        static_cast<uint64_t>(max_prestage));
    const uint64_t end_byte = std::min<uint64_t>(total, byte_offset + eff_bytes);
    const uint64_t c0       = byte_offset / cfg_.chunk_size_bytes;
    const uint64_t c1       = (end_byte - 1u) / cfg_.chunk_size_bytes;

    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(std::max(50, timeout_ms));

    std::unique_lock<std::mutex> lk(mtx_);
    prefetch_anchor_chunk_ = c0;
    for (uint64_t cid = c0; cid <= c1; ++cid) {
        enqueue_urgent_locked(cid);
    }
    prefetch_cv_.notify_one();

    auto range_ready = [&]() -> bool {
        for (uint64_t cid = c0; cid <= c1; ++cid) {
            if (chunks_.find(cid) == chunks_.end()) return false;
        }
        return true;
    };

    while (!range_ready()) {
        if (stop_requested_.load(std::memory_order_acquire) ||
            hard_failed_.load(std::memory_order_acquire)) {
            return false;
        }
        if (ready_cv_.wait_until(lk, deadline) == std::cv_status::timeout) {
            return range_ready();
        }
    }
    return true;
}

size_t RemoteTrackCache::read_at(uint64_t offset, uint8_t* dst, size_t len) {
    if (!dst || len == 0 || !open_.load(std::memory_order_acquire)) {
        return 0;
    }
    const uint64_t total = total_size_.load(std::memory_order_acquire);
    if (offset >= total) {
        active_cursor_.store(total, std::memory_order_relaxed);
        return 0;
    }

    const size_t to_read = static_cast<size_t>(std::min<uint64_t>(len, total - offset));
    size_t copied        = 0;

    while (copied < to_read) {
        const uint64_t cur_off    = offset + copied;
        const uint64_t chunk_idx  = cur_off / cfg_.chunk_size_bytes;
        const size_t   in_chunk   = static_cast<size_t>(cur_off % cfg_.chunk_size_bytes);
        const size_t   want_here  = std::min<size_t>(to_read - copied, cfg_.chunk_size_bytes - in_chunk);

        std::unique_lock<std::mutex> lk(mtx_);
        auto it = chunks_.find(chunk_idx);
        if (it == chunks_.end()) {
            stats_cache_misses_.fetch_add(1, std::memory_order_relaxed);
            prefetch_anchor_chunk_ = chunk_idx;
            enqueue_urgent_locked(chunk_idx);
            prefetch_cv_.notify_one();

            if (dsp_nonblocking_.load(std::memory_order_acquire)) {
                stats_nonblocking_underruns_.fetch_add(1, std::memory_order_relaxed);
                break;
            }

            const auto deadline = std::chrono::steady_clock::now() +
                                  std::chrono::milliseconds(std::max(100, cfg_.read_timeout_ms));
            while (chunks_.find(chunk_idx) == chunks_.end()) {
                if (stop_requested_.load(std::memory_order_acquire) ||
                    hard_failed_.load(std::memory_order_acquire)) {
                    break;
                }
                if (ready_cv_.wait_until(lk, deadline) == std::cv_status::timeout) {
                    break;
                }
            }
            it = chunks_.find(chunk_idx);
            if (it == chunks_.end()) {
                break;
            }
        } else {
            stats_cache_hits_.fetch_add(1, std::memory_order_relaxed);
        }

        const std::vector<uint8_t>& cdata = it->second.data;
        if (in_chunk >= cdata.size()) {
            break;
        }
        const size_t avail = std::min<size_t>(want_here, cdata.size() - in_chunk);
        std::memcpy(dst + copied, cdata.data() + in_chunk, avail);
        touch_lru_locked(it->second);
        copied += avail;

        const uint64_t next_anchor = (offset + copied) / cfg_.chunk_size_bytes;
        if (next_anchor != prefetch_anchor_chunk_) {
            prefetch_anchor_chunk_ = next_anchor;
            prefetch_cv_.notify_one();
        }
        if (avail < want_here) {
            break;
        }
    }

    active_cursor_.store(offset + copied, std::memory_order_relaxed);
    return copied;
}

} // namespace xcm
