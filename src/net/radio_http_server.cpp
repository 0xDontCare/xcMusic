#include "net/radio_http_server.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <sstream>
#include <thread>

#include "mbedtls/error.h"
#include "mbedtls/net_sockets.h"
#include "mbedtls/pk.h"
#include "mbedtls/ssl.h"
#include "mbedtls/x509_crt.h"

namespace xcm::net {

namespace {

constexpr size_t kRadioMaxHeaderBytes     = 64u * 1024u;
constexpr size_t kRadioMaxBodyBytes       = 4u * 1024u * 1024u; // 4 MB max request body
constexpr int    kRadioMaxKeepAliveReqs   = 256;
constexpr size_t kRadioMaxConcurrentConns = 128;

bool iequals_ascii(const std::string& a, const char* b) noexcept {
    if (!b) return false;
    const size_t blen = std::strlen(b);
    if (a.size() != blen) return false;
    for (size_t i = 0; i < blen; ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) !=
            std::tolower(static_cast<unsigned char>(b[i]))) {
            return false;
        }
    }
    return true;
}

std::string trim_ascii(const std::string& s) {
    size_t b = 0;
    size_t e = s.size();
    while (b < e && (s[b] == ' ' || s[b] == '\t' || s[b] == '\r' || s[b] == '\n')) ++b;
    while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r' || s[e - 1] == '\n')) --e;
    return s.substr(b, e - b);
}

std::string find_header_ci(const std::vector<std::pair<std::string, std::string>>& hdrs,
                           const char* name) {
    for (const auto& kv : hdrs) {
        if (iequals_ascii(kv.first, name)) return kv.second;
    }
    return {};
}

const char* radio_http_reason(int status) noexcept {
    switch (status) {
        case 200: return "OK";
        case 201: return "Created";
        case 204: return "No Content";
        case 206: return "Partial Content";
        case 304: return "Not Modified";
        case 400: return "Bad Request";
        case 401: return "Unauthorized";
        case 403: return "Forbidden";
        case 404: return "Not Found";
        case 405: return "Method Not Allowed";
        case 409: return "Conflict";
        case 413: return "Payload Too Large";
        case 416: return "Range Not Satisfiable";
        case 429: return "Too Many Requests";
        case 500: return "Internal Server Error";
        case 503: return "Service Unavailable";
        default:  return "Response";
    }
}

bool parse_u64_strict(const std::string& s, uint64_t& out) {
    if (s.empty()) return false;
    uint64_t v = 0;
    auto [ptr, ec] = std::from_chars(s.data(), s.data() + s.size(), v);
    if (ec != std::errc() || ptr != s.data() + s.size()) return false;
    out = v;
    return true;
}

bool parse_hex_size(const std::string& line, size_t& out_len) {
    std::string trimmed = trim_ascii(line);
    size_t semi = trimmed.find(';');
    if (semi != std::string::npos) trimmed.resize(semi);
    trimmed = trim_ascii(trimmed);
    if (trimmed.empty()) return false;
    size_t v = 0;
    auto [ptr, ec] = std::from_chars(trimmed.data(), trimmed.data() + trimmed.size(), v, 16);
    if (ec != std::errc() || ptr != trimmed.data() + trimmed.size()) return false;
    out_len = v;
    return true;
}

// Interruptible receive helper: polls in <=50 ms slices so stop_flag tears down idle
// HTTP/1.1 Keep-Alive and TLS connections immediately (<60 ms) on both Linux and Windows 7
// even when WSAPoll/poll ignores cross-thread shutdown(SD_BOTH).
int tcp_raw_recv_interruptible(intptr_t raw_fd,
                               unsigned char* buf,
                               size_t len,
                               int total_timeout_ms,
                               const std::atomic<bool>* stop_flag) noexcept {
    if (stop_flag && stop_flag->load(std::memory_order_acquire)) {
        return MBEDTLS_ERR_NET_CONN_RESET;
    }
    if (!stop_flag || total_timeout_ms <= 50) {
        return tcp_raw_recv(raw_fd, buf, len, total_timeout_ms);
    }
    int rem_ms = total_timeout_ms;
    while (rem_ms > 0) {
        if (stop_flag->load(std::memory_order_acquire)) {
            return MBEDTLS_ERR_NET_CONN_RESET;
        }
        const int slice = std::min(50, rem_ms);
        const int rc = tcp_raw_recv(raw_fd, buf, len, slice);
        if (rc != MBEDTLS_ERR_SSL_TIMEOUT) {
            return rc;
        }
        rem_ms -= slice;
    }
    return MBEDTLS_ERR_SSL_TIMEOUT;
}

struct RadioBioCtx {
    intptr_t                 raw_fd     = NetSocket::kInvalid;
    int                      timeout_ms = 5000;
    const std::atomic<bool>* stop_flag  = nullptr;
};

int radio_bio_send(void* ctx, const unsigned char* buf, size_t len) {
    const auto* bio = static_cast<const RadioBioCtx*>(ctx);
    if (bio->stop_flag && bio->stop_flag->load(std::memory_order_acquire)) {
        return MBEDTLS_ERR_NET_CONN_RESET;
    }
    return tcp_raw_send(bio->raw_fd, buf, len);
}

int radio_bio_recv(void* ctx, unsigned char* buf, size_t len) {
    const auto* bio = static_cast<const RadioBioCtx*>(ctx);
    return tcp_raw_recv_interruptible(bio->raw_fd, buf, len, bio->timeout_ms, bio->stop_flag);
}

// Unified plain-TCP or mbedTLS stream I/O adapter
struct ConnIo {
    intptr_t                 raw_fd     = NetSocket::kInvalid;
    mbedtls_ssl_context*     ssl        = nullptr; // nullptr => plain TCP
    int                      timeout_ms = 15000;
    const std::atomic<bool>* stop_flag  = nullptr;

    bool is_stopping() const noexcept {
        return stop_flag && stop_flag->load(std::memory_order_acquire);
    }

    bool write_all(const void* data, size_t len) {
        const auto* p = static_cast<const unsigned char*>(data);
        size_t rem = len;
        while (rem > 0) {
            if (is_stopping()) return false;
            int rc = 0;
            if (ssl) {
                rc = mbedtls_ssl_write(ssl, p, rem);
                if (rc == MBEDTLS_ERR_SSL_WANT_READ ||
                    rc == MBEDTLS_ERR_SSL_WANT_WRITE ||
                    rc == MBEDTLS_ERR_SSL_ASYNC_IN_PROGRESS ||
                    rc == MBEDTLS_ERR_SSL_CRYPTO_IN_PROGRESS) {
                    continue;
                }
            } else {
                rc = tcp_raw_send(raw_fd, p, rem);
            }
            if (rc > 0) {
                p   += static_cast<size_t>(rc);
                rem -= static_cast<size_t>(rc);
                continue;
            }
            return false;
        }
        return true;
    }

    int read_some(unsigned char* buf, size_t cap) {
        if (is_stopping()) return MBEDTLS_ERR_NET_CONN_RESET;
        if (ssl) {
            for (;;) {
                if (is_stopping()) return MBEDTLS_ERR_NET_CONN_RESET;
                int rc = mbedtls_ssl_read(ssl, buf, cap);
                if (rc >= 0) return rc;
                if (rc == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY) return 0;
                if (rc == MBEDTLS_ERR_SSL_WANT_READ ||
                    rc == MBEDTLS_ERR_SSL_WANT_WRITE ||
                    rc == MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET ||
                    rc == MBEDTLS_ERR_SSL_ASYNC_IN_PROGRESS ||
                    rc == MBEDTLS_ERR_SSL_CRYPTO_IN_PROGRESS) {
                    continue;
                }
                return rc;
            }
        }
        return tcp_raw_recv_interruptible(raw_fd, buf, cap, timeout_ms, stop_flag);
    }

    bool read_until_header_end(std::string& rx_buf, size_t& out_hdr_end) {
        for (;;) {
            const size_t pos = rx_buf.find("\r\n\r\n");
            if (pos != std::string::npos) {
                out_hdr_end = pos;
                return true;
            }
            if (rx_buf.size() >= kRadioMaxHeaderBytes) return false;
            unsigned char tmp[4096];
            const int n = read_some(tmp, sizeof(tmp));
            if (n <= 0) return false;
            rx_buf.append(reinterpret_cast<const char*>(tmp), static_cast<size_t>(n));
        }
    }

    bool write_http_chunk(const uint8_t* data, size_t len) {
        if (len == 0) return true;
        char hdr[32];
        const int hlen = std::snprintf(hdr, sizeof(hdr), "%zx\r\n", len);
        if (hlen <= 0) return false;
        if (!write_all(hdr, static_cast<size_t>(hlen))) return false;
        if (!write_all(data, len)) return false;
        return write_all("\r\n", 2);
    }
};

} // namespace

void RadioHttpResponse::set_header(std::string key, std::string value) {
    for (auto& kv : headers) {
        if (iequals_ascii(kv.first, key.c_str())) {
            kv.second = std::move(value);
            return;
        }
    }
    headers.emplace_back(std::move(key), std::move(value));
}

std::string RadioHttpResponse::get_header(const char* name) const {
    return find_header_ci(headers, name);
}

// =============================================================================
// RadioHttpServer Implementation
// =============================================================================
struct RadioHttpServer::Impl {
    bool               use_tls    = false;
    bool               tls_inited = false;
    mbedtls_ssl_config conf{};
    mbedtls_x509_crt   own_cert{};
    mbedtls_pk_context own_key{};

    NetSocket          listener;
    HandlerFn          handler;
    std::thread        accept_thread;

    struct WorkerSlot {
        std::thread       thread;
        std::atomic<bool> finished{false};
    };

    std::mutex                               workers_mtx;
    std::vector<std::unique_ptr<WorkerSlot>> worker_threads;
    std::vector<intptr_t>                    active_fds;
    std::atomic<bool>                        stop_flag{false};

    ~Impl() {
        if (tls_inited) {
            mbedtls_ssl_config_free(&conf);
            mbedtls_pk_free(&own_key);
            mbedtls_x509_crt_free(&own_cert);
        }
    }

    void reap_finished_workers_locked() {
        auto it = worker_threads.begin();
        while (it != worker_threads.end()) {
            if (*it && (*it)->finished.load(std::memory_order_acquire)) {
                if ((*it)->thread.joinable()) {
                    (*it)->thread.join();
                }
                it = worker_threads.erase(it);
            } else {
                ++it;
            }
        }
    }

    void register_active_fd(intptr_t fd) {
        std::lock_guard<std::mutex> lk(workers_mtx);
        active_fds.push_back(fd);
    }

    void unregister_active_fd(intptr_t fd) {
        std::lock_guard<std::mutex> lk(workers_mtx);
        active_fds.erase(std::remove(active_fds.begin(), active_fds.end(), fd), active_fds.end());
    }

    void serve_connection(ConnIo& io,
                          const std::string& peer_ip,
                          uint16_t peer_port,
                          const std::string& tls_ver) {
        std::string rx_buf;
        rx_buf.reserve(4096);

        for (int req_idx = 0; req_idx < kRadioMaxKeepAliveReqs && !stop_flag.load(std::memory_order_acquire); ++req_idx) {
            size_t hdr_end = 0;
            if (!io.read_until_header_end(rx_buf, hdr_end)) {
                break;
            }

            std::string hdr_block = rx_buf.substr(0, hdr_end);
            rx_buf.erase(0, hdr_end + 4);

            std::istringstream iss(hdr_block);
            std::string req_line;
            if (!std::getline(iss, req_line)) break;
            if (!req_line.empty() && req_line.back() == '\r') req_line.pop_back();

            const size_t sp1 = req_line.find(' ');
            const size_t sp2 = (sp1 == std::string::npos) ? std::string::npos : req_line.find(' ', sp1 + 1);
            if (sp1 == std::string::npos || sp2 == std::string::npos) break;

            HttpRequest req;
            req.method      = req_line.substr(0, sp1);
            req.raw_target  = req_line.substr(sp1 + 1, sp2 - sp1 - 1);
            req.peer_ip     = peer_ip;
            req.peer_port   = peer_port;
            req.tls_version = tls_ver;

            const size_t qpos = req.raw_target.find('?');
            if (qpos == std::string::npos) {
                req.path = req.raw_target;
            } else {
                req.path  = req.raw_target.substr(0, qpos);
                req.query = req.raw_target.substr(qpos + 1);
            }

            std::string line;
            while (std::getline(iss, line)) {
                if (!line.empty() && line.back() == '\r') line.pop_back();
                if (line.empty()) continue;
                const size_t colon = line.find(':');
                if (colon == std::string::npos) continue;
                req.headers.emplace_back(trim_ascii(line.substr(0, colon)),
                                         trim_ascii(line.substr(colon + 1)));
            }

            // Honor X-Forwarded-For first hop when running in plain HTTP Reverse-Proxy mode
            if (!use_tls) {
                std::string xff = req.get_header("X-Forwarded-For");
                if (!xff.empty()) {
                    const size_t comma = xff.find(',');
                    std::string first_ip = trim_ascii((comma == std::string::npos) ? xff : xff.substr(0, comma));
                    if (!first_ip.empty()) {
                        req.peer_ip = std::move(first_ip);
                    }
                }
            }

            uint64_t content_len = 0;
            const std::string cl_hdr = req.get_header("Content-Length");
            if (!cl_hdr.empty()) {
                if (!parse_u64_strict(cl_hdr, content_len) || content_len > kRadioMaxBodyBytes) {
                    break;
                }
            }

            if (content_len > 0) {
                req.body.reserve(static_cast<size_t>(content_len));
                if (!rx_buf.empty()) {
                    const size_t take = std::min<size_t>(rx_buf.size(), static_cast<size_t>(content_len));
                    req.body.append(rx_buf.data(), take);
                    rx_buf.erase(0, take);
                }
                bool body_ok = true;
                while (req.body.size() < static_cast<size_t>(content_len)) {
                    unsigned char tmp[8192];
                    const size_t need = std::min<size_t>(
                        sizeof(tmp), static_cast<size_t>(content_len) - req.body.size());
                    const int n = io.read_some(tmp, need);
                    if (n <= 0) {
                        body_ok = false;
                        break;
                    }
                    req.body.append(reinterpret_cast<const char*>(tmp), static_cast<size_t>(n));
                }
                if (!body_ok) break;
            }

            RadioHttpResponse resp;
            if (req.method == "OPTIONS") {
                resp.status = 204;
                resp.content_type.clear();
                resp.set_header("Access-Control-Allow-Origin", "*");
                resp.set_header("Access-Control-Allow-Methods", "GET, POST, HEAD, OPTIONS");
                resp.set_header("Access-Control-Allow-Headers", "Authorization, Content-Type, Range");
                resp.set_header("Access-Control-Max-Age", "600");
            } else if (handler) {
                handler(req, resp);
            } else {
                resp.status = 404;
                resp.body   = "{\"ok\":false,\"error\":\"not_found\"}";
            }

            // Ensure standard CORS header is present on responses
            if (resp.get_header("Access-Control-Allow-Origin").empty()) {
                resp.set_header("Access-Control-Allow-Origin", "*");
            }

            const std::string conn_hdr = req.get_header("Connection");
            const bool keep_alive = !resp.is_live_stream &&
                                    !iequals_ascii(conn_hdr, "close") &&
                                    (req_idx + 1 < kRadioMaxKeepAliveReqs) &&
                                    !stop_flag.load(std::memory_order_acquire);

            std::ostringstream oss;
            oss << "HTTP/1.1 " << resp.status << ' ' << radio_http_reason(resp.status) << "\r\n";
            if (!resp.content_type.empty()) {
                oss << "Content-Type: " << resp.content_type << "\r\n";
            }
            if (resp.is_live_stream) {
                oss << "Transfer-Encoding: chunked\r\n";
                oss << "Connection: close\r\n";
                if (resp.get_header("Cache-Control").empty()) {
                    oss << "Cache-Control: no-store, no-cache, must-revalidate, max-age=0, private\r\n";
                }
                if (resp.get_header("Pragma").empty()) {
                    oss << "Pragma: no-cache\r\n";
                }
                if (resp.get_header("Expires").empty()) {
                    oss << "Expires: 0\r\n";
                }
                if (resp.get_header("Accept-Ranges").empty()) {
                    oss << "Accept-Ranges: none\r\n";
                }
                if (resp.get_header("X-Accel-Buffering").empty()) {
                    oss << "X-Accel-Buffering: no\r\n";
                }
            } else {
                const uint64_t resp_len = resp.use_stream_producer
                                              ? resp.stream_content_length
                                              : static_cast<uint64_t>(resp.body.size());
                oss << "Content-Length: " << resp_len << "\r\n";
                oss << "Connection: " << (keep_alive ? "keep-alive" : "close") << "\r\n";
            }
            for (const auto& kv : resp.headers) {
                if (iequals_ascii(kv.first, "Content-Type") ||
                    iequals_ascii(kv.first, "Content-Length") ||
                    iequals_ascii(kv.first, "Transfer-Encoding") ||
                    iequals_ascii(kv.first, "Connection")) {
                    continue;
                }
                oss << kv.first << ": " << kv.second << "\r\n";
            }
            oss << "\r\n";

            const std::string raw_hdr = oss.str();
            if (!io.write_all(raw_hdr.data(), raw_hdr.size())) {
                break;
            }

            if (req.method != "HEAD") {
                if (resp.is_live_stream && resp.stream_producer) {
                    const bool ok = resp.stream_producer(
                        [&](const uint8_t* chunk, size_t chunk_len) -> bool {
                            if (chunk_len == 0) return true;
                            if (stop_flag.load(std::memory_order_acquire)) return false;
                            return io.write_http_chunk(chunk, chunk_len);
                        },
                        stop_flag);
                    if (ok && !stop_flag.load(std::memory_order_acquire)) {
                        (void)io.write_all("0\r\n\r\n", 5);
                    }
                    break; // Always close after live stream finishes
                } else if (resp.use_stream_producer && resp.stream_producer) {
                    uint64_t written = 0;
                    const bool ok = resp.stream_producer(
                        [&](const uint8_t* chunk, size_t chunk_len) -> bool {
                            if (chunk_len == 0) return true;
                            if (stop_flag.load(std::memory_order_acquire)) return false;
                            if (!io.write_all(chunk, chunk_len)) return false;
                            written += chunk_len;
                            return true;
                        },
                        stop_flag);
                    if (!ok || written != resp.stream_content_length) {
                        break;
                    }
                } else if (!resp.body.empty()) {
                    if (!io.write_all(resp.body.data(), resp.body.size())) {
                        break;
                    }
                }
            }

            if (!keep_alive) {
                break;
            }
        }
    }

    void handle_client(NetSocket client_sock, std::string peer_ip, uint16_t peer_port) {
        const intptr_t raw_fd = client_sock.raw();
        client_sock.set_nodelay(true);
        client_sock.set_io_timeouts(1000);
        register_active_fd(raw_fd);

        if (use_tls) {
            mbedtls_ssl_context ssl;
            mbedtls_ssl_init(&ssl);
            RadioBioCtx bio{raw_fd, 5000, &stop_flag};
            if (mbedtls_ssl_setup(&ssl, &conf) == 0) {
                mbedtls_ssl_set_bio(&ssl, &bio, radio_bio_send, radio_bio_recv, nullptr);
                int hs_rc = 0;
                while (!stop_flag.load(std::memory_order_acquire) &&
                       (hs_rc = mbedtls_ssl_handshake(&ssl)) != 0) {
                    if (hs_rc == MBEDTLS_ERR_SSL_WANT_READ ||
                        hs_rc == MBEDTLS_ERR_SSL_WANT_WRITE ||
                        hs_rc == MBEDTLS_ERR_SSL_ASYNC_IN_PROGRESS ||
                        hs_rc == MBEDTLS_ERR_SSL_CRYPTO_IN_PROGRESS) {
                        continue;
                    }
                    break;
                }
                if (hs_rc == 0 && !stop_flag.load(std::memory_order_acquire)) {
                    bio.timeout_ms = 15000;
                    const char* ver_str = mbedtls_ssl_get_version(&ssl);
                    ConnIo io{raw_fd, &ssl, 15000, &stop_flag};
                    serve_connection(io, peer_ip, peer_port, ver_str ? ver_str : "TLS");
                    if (!stop_flag.load(std::memory_order_acquire)) {
                        mbedtls_ssl_close_notify(&ssl);
                    }
                }
            }
            mbedtls_ssl_free(&ssl);
        } else {
            ConnIo io{raw_fd, nullptr, 15000, &stop_flag};
            serve_connection(io, peer_ip, peer_port, "");
        }

        unregister_active_fd(raw_fd);
        client_sock.close();
    }
};

RadioHttpServer::RadioHttpServer() = default;
RadioHttpServer::~RadioHttpServer() {
    stop();
}

bool RadioHttpServer::start(const RadioServerConfig& cfg,
                            HandlerFn handler,
                            std::string* out_err) {
    stop();
    if (!ensure_network_initialized()) {
        if (out_err) *out_err = "Failed to initialize network subsystem";
        return false;
    }

    auto impl = std::make_unique<Impl>();
    impl->use_tls = cfg.use_tls;
    impl->handler = std::move(handler);

    if (cfg.use_tls) {
        if (!ensure_crypto_initialized()) {
            if (out_err) *out_err = "Failed to initialize mbedTLS crypto subsystem";
            return false;
        }
        if (cfg.cert_pem.empty() || cfg.privkey_pem.empty()) {
            if (out_err) *out_err = "HTTPS mode requires valid PEM certificate and private key";
            return false;
        }

        mbedtls_ssl_config_init(&impl->conf);
        mbedtls_x509_crt_init(&impl->own_cert);
        mbedtls_pk_init(&impl->own_key);
        impl->tls_inited = true;

        if (mbedtls_x509_crt_parse(&impl->own_cert,
                                   reinterpret_cast<const unsigned char*>(cfg.cert_pem.c_str()),
                                   cfg.cert_pem.size() + 1) != 0) {
            if (out_err) *out_err = "Failed to parse radio HTTPS PEM certificate";
            return false;
        }
        if (mbedtls_pk_parse_key(&impl->own_key,
                                 reinterpret_cast<const unsigned char*>(cfg.privkey_pem.c_str()),
                                 cfg.privkey_pem.size() + 1,
                                 nullptr, 0,
                                 global_csprng_fill, nullptr) != 0) {
            if (out_err) *out_err = "Failed to parse radio HTTPS PEM private key";
            return false;
        }
        if (mbedtls_ssl_config_defaults(&impl->conf,
                                        MBEDTLS_SSL_IS_SERVER,
                                        MBEDTLS_SSL_TRANSPORT_STREAM,
                                        MBEDTLS_SSL_PRESET_DEFAULT) != 0) {
            if (out_err) *out_err = "Failed to configure mbedTLS defaults for radio HTTPS";
            return false;
        }
        mbedtls_ssl_conf_rng(&impl->conf, global_csprng_fill, nullptr);
        mbedtls_ssl_conf_min_tls_version(&impl->conf, MBEDTLS_SSL_VERSION_TLS1_2);
        mbedtls_ssl_conf_max_tls_version(&impl->conf, MBEDTLS_SSL_VERSION_TLS1_3);
        mbedtls_ssl_conf_authmode(&impl->conf, MBEDTLS_SSL_VERIFY_NONE);
        if (mbedtls_ssl_conf_own_cert(&impl->conf, &impl->own_cert, &impl->own_key) != 0) {
            if (out_err) *out_err = "Failed to attach radio HTTPS certificate and private key";
            return false;
        }
    }

    const std::string bind_ip = cfg.bind_ip.empty() ? "0.0.0.0" : cfg.bind_ip;
    uint16_t actual_port = 0;
    if (!tcp_listen_ipv4(bind_ip, cfg.port, impl->listener, actual_port, out_err)) {
        return false;
    }

    running_.store(true, std::memory_order_release);
    use_tls_.store(cfg.use_tls, std::memory_order_release);
    bound_port_.store(actual_port, std::memory_order_release);
    impl_ = std::move(impl);

    Impl* raw_impl = impl_.get();
    raw_impl->accept_thread = std::thread([this, raw_impl]() {
        while (!raw_impl->stop_flag.load(std::memory_order_acquire)) {
            NetSocket client_sock;
            std::string peer_ip;
            uint16_t peer_port = 0;
            if (!tcp_accept(raw_impl->listener, 50, client_sock, peer_ip, peer_port)) {
                std::lock_guard<std::mutex> lk(raw_impl->workers_mtx);
                raw_impl->reap_finished_workers_locked();
                continue;
            }
            if (raw_impl->stop_flag.load(std::memory_order_acquire)) {
                client_sock.close();
                break;
            }

            std::lock_guard<std::mutex> lk(raw_impl->workers_mtx);
            raw_impl->reap_finished_workers_locked();
            if (raw_impl->active_fds.size() >= kRadioMaxConcurrentConns) {
                client_sock.close();
                continue;
            }

            auto slot = std::make_unique<Impl::WorkerSlot>();
            Impl::WorkerSlot* slot_ptr = slot.get();
            slot->thread = std::thread(
                [raw_impl, slot_ptr, cs = std::move(client_sock),
                 ip = std::move(peer_ip), peer_port]() mutable {
                    raw_impl->handle_client(std::move(cs), std::move(ip), peer_port);
                    slot_ptr->finished.store(true, std::memory_order_release);
                });
            raw_impl->worker_threads.push_back(std::move(slot));
        }
    });

    return true;
}

void RadioHttpServer::signal_stop() noexcept {
    running_.store(false, std::memory_order_release);
    use_tls_.store(false, std::memory_order_release);
    bound_port_.store(0, std::memory_order_release);
    if (!impl_) return;

    impl_->stop_flag.store(true, std::memory_order_release);
    tcp_shutdown_both(impl_->listener.raw());
    {
        std::lock_guard<std::mutex> lk(impl_->workers_mtx);
        for (intptr_t fd : impl_->active_fds) {
            tcp_shutdown_both(fd);
        }
    }
}

void RadioHttpServer::stop() {
    signal_stop();
    if (!impl_) return;

    impl_->listener.close();

    if (impl_->accept_thread.joinable()) {
        impl_->accept_thread.join();
    }

    {
        std::lock_guard<std::mutex> lk(impl_->workers_mtx);
        for (intptr_t fd : impl_->active_fds) {
            tcp_shutdown_both(fd);
        }
    }

    std::vector<std::unique_ptr<Impl::WorkerSlot>> to_join;
    {
        std::lock_guard<std::mutex> lk(impl_->workers_mtx);
        to_join.swap(impl_->worker_threads);
    }
    for (auto& slot : to_join) {
        if (slot && slot->thread.joinable()) {
            slot->thread.join();
        }
    }
    impl_.reset();
}

// =============================================================================
// Plain HTTP/1.1 One-Shot Client Helper (Content-Length + Chunked)
// =============================================================================
bool plain_http_request_oneshot(const PlainHttpClientOptions& opts,
                                const std::string& method,
                                const std::string& target,
                                const std::vector<std::pair<std::string, std::string>>& headers,
                                const std::string& body,
                                HttpsClientResult& out_res,
                                const HttpsClientConnection::BodySinkFn& custom_sink) {
    out_res = HttpsClientResult{};
    if (!ensure_network_initialized()) {
        out_res.error_msg = "Failed to initialize networking";
        return false;
    }

    NetSocket sock;
    std::string resolved_ip;
    if (!tcp_connect(opts.host, opts.port, opts.connect_timeout_ms, sock, &resolved_ip, &out_res.error_msg)) {
        return false;
    }
    sock.set_nodelay(true);

    ConnIo io{sock.raw(), nullptr, opts.io_timeout_ms, nullptr};

    std::ostringstream req;
    req << method << ' ' << target << " HTTP/1.1\r\n";
    req << "Host: " << opts.host << ':' << opts.port << "\r\n";
    req << "Connection: close\r\n";
    if (!body.empty() || method == "POST" || method == "PUT") {
        req << "Content-Length: " << body.size() << "\r\n";
    }
    for (const auto& kv : headers) {
        req << kv.first << ": " << kv.second << "\r\n";
    }
    req << "\r\n";
    const std::string req_hdr = req.str();
    if (!io.write_all(req_hdr.data(), req_hdr.size()) ||
        (!body.empty() && !io.write_all(body.data(), body.size()))) {
        out_res.error_msg = "Failed to write HTTP request";
        return false;
    }

    std::string rx_buf;
    rx_buf.reserve(4096);
    size_t hdr_end = 0;
    if (!io.read_until_header_end(rx_buf, hdr_end)) {
        out_res.error_msg = "Timed out or closed reading HTTP response headers";
        return false;
    }

    std::string hdr_block = rx_buf.substr(0, hdr_end);
    rx_buf.erase(0, hdr_end + 4);

    std::istringstream iss(hdr_block);
    std::string status_line;
    if (!std::getline(iss, status_line)) {
        out_res.error_msg = "Malformed HTTP status line";
        return false;
    }
    if (!status_line.empty() && status_line.back() == '\r') status_line.pop_back();
    const size_t sp1 = status_line.find(' ');
    if (sp1 == std::string::npos) {
        out_res.error_msg = "Malformed HTTP status line";
        return false;
    }
    out_res.status = std::atoi(status_line.c_str() + sp1 + 1);

    std::string line;
    while (std::getline(iss, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) continue;
        const size_t colon = line.find(':');
        if (colon == std::string::npos) continue;
        out_res.headers.emplace_back(trim_ascii(line.substr(0, colon)),
                                     trim_ascii(line.substr(colon + 1)));
    }

    auto emit_body_bytes = [&](const uint8_t* ptr, size_t n) -> bool {
        if (n == 0) return true;
        out_res.bytes_streamed += n;
        if (custom_sink) {
            return custom_sink(ptr, n);
        }
        out_res.body.append(reinterpret_cast<const char*>(ptr), n);
        if (opts.max_stream_bytes > 0 && out_res.body.size() >= opts.max_stream_bytes) {
            return false; // Stop cleanly once caller-requested sample bytes collected
        }
        return true;
    };

    if (method != "HEAD" && out_res.status != 204 && out_res.status != 304) {
        const std::string te_hdr = out_res.get_header("Transfer-Encoding");
        const std::string cl_hdr = out_res.get_header("Content-Length");
        const bool is_chunked = (te_hdr.find("chunked") != std::string::npos ||
                                 te_hdr.find("Chunked") != std::string::npos);

        if (is_chunked) {
            auto ensure_bytes = [&](size_t need) -> bool {
                while (rx_buf.size() < need) {
                    unsigned char tmp[4096];
                    const int n = io.read_some(tmp, sizeof(tmp));
                    if (n <= 0) return false;
                    rx_buf.append(reinterpret_cast<const char*>(tmp), static_cast<size_t>(n));
                }
                return true;
            };
            auto read_crlf_line = [&](std::string& out_line) -> bool {
                for (;;) {
                    const size_t crlf = rx_buf.find("\r\n");
                    if (crlf != std::string::npos) {
                        out_line = rx_buf.substr(0, crlf);
                        rx_buf.erase(0, crlf + 2);
                        return true;
                    }
                    unsigned char tmp[4096];
                    const int n = io.read_some(tmp, sizeof(tmp));
                    if (n <= 0) return false;
                    rx_buf.append(reinterpret_cast<const char*>(tmp), static_cast<size_t>(n));
                }
            };

            for (;;) {
                std::string sz_line;
                if (!read_crlf_line(sz_line)) break;
                size_t chunk_len = 0;
                if (!parse_hex_size(sz_line, chunk_len)) break;
                if (chunk_len == 0) break;
                if (!ensure_bytes(chunk_len + 2)) break;
                const bool keep_going = emit_body_bytes(
                    reinterpret_cast<const uint8_t*>(rx_buf.data()), chunk_len);
                rx_buf.erase(0, chunk_len + 2);
                if (!keep_going) break;
            }
        } else if (!cl_hdr.empty()) {
            uint64_t expected = 0;
            if (parse_u64_strict(cl_hdr, expected)) {
                uint64_t remaining = expected;
                if (!rx_buf.empty() && remaining > 0) {
                    const size_t take = static_cast<size_t>(std::min<uint64_t>(rx_buf.size(), remaining));
                    const bool keep = emit_body_bytes(reinterpret_cast<const uint8_t*>(rx_buf.data()), take);
                    remaining -= take;
                    if (!keep) remaining = 0;
                }
                while (remaining > 0) {
                    unsigned char tmp[8192];
                    const size_t ask = static_cast<size_t>(std::min<uint64_t>(sizeof(tmp), remaining));
                    const int n = io.read_some(tmp, ask);
                    if (n <= 0) break;
                    const bool keep = emit_body_bytes(tmp, static_cast<size_t>(n));
                    remaining -= static_cast<uint64_t>(n);
                    if (!keep) break;
                }
            }
        } else {
            if (!rx_buf.empty()) {
                if (!emit_body_bytes(reinterpret_cast<const uint8_t*>(rx_buf.data()), rx_buf.size())) {
                    out_res.transport_ok = true;
                    return true;
                }
            }
            for (;;) {
                unsigned char tmp[4096];
                const int n = io.read_some(tmp, sizeof(tmp));
                if (n <= 0) break;
                if (!emit_body_bytes(tmp, static_cast<size_t>(n))) break;
            }
        }
    }

    out_res.transport_ok = true;
    return true;
}

} // namespace xcm::net
