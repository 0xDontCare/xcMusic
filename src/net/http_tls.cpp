#include "net/http_tls.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sstream>

#include "mbedtls/error.h"
#include "mbedtls/pk.h"
#include "mbedtls/ssl.h"
#include "mbedtls/x509_crt.h"

namespace xcm::net {

namespace {

constexpr size_t kMaxHttpHeaderBytes   = 64u * 1024u;
constexpr size_t kMaxBufferedBodyBytes = 32u * 1024u * 1024u; // 32 MB for JSON/API bodies (streams use sink)
constexpr int    kMaxKeepAliveReqs     = 512;
constexpr size_t kMaxConcurrentClients = 32;

bool iequals_ascii(const std::string& a, const char* b) noexcept {
    if (!b) return false;
    size_t blen = std::strlen(b);
    if (a.size() != blen) return false;
    for (size_t i = 0; i < blen; ++i) {
        unsigned char ca = static_cast<unsigned char>(a[i]);
        unsigned char cb = static_cast<unsigned char>(b[i]);
        if (std::tolower(ca) != std::tolower(cb)) return false;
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
        if (iequals_ascii(kv.first, name)) {
            return kv.second;
        }
    }
    return {};
}

const char* http_status_reason(int status) noexcept {
    switch (status) {
        case 200: return "OK";
        case 201: return "Created";
        case 204: return "No Content";
        case 206: return "Partial Content";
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

struct BioContext {
    intptr_t raw_fd     = NetSocket::kInvalid;
    int      timeout_ms = 5000;
};

int bio_send_cb(void* ctx, const unsigned char* buf, size_t len) {
    const auto* bio = static_cast<const BioContext*>(ctx);
    return tcp_raw_send(bio->raw_fd, buf, len);
}

int bio_recv_cb(void* ctx, unsigned char* buf, size_t len) {
    const auto* bio = static_cast<const BioContext*>(ctx);
    return tcp_raw_recv(bio->raw_fd, buf, len, bio->timeout_ms);
}

// Accept self-signed TOFU peer certificates during the X.509 verify step while still allowing
// mbedTLS to enforce cryptographic CertificateVerify transcript signatures; exact SHA-256 DER
// certificate pinning / HMAC-PIN verification is enforced immediately post-handshake.
int tofu_accept_verify_cb(void* data, mbedtls_x509_crt* crt, int depth, uint32_t* flags) {
    (void)data;
    (void)crt;
    (void)depth;
    if (flags) {
        *flags = 0;
    }
    return 0;
}

bool ssl_write_all(mbedtls_ssl_context* ssl, const void* data, size_t len) {
    const unsigned char* p = static_cast<const unsigned char*>(data);
    size_t rem = len;
    while (rem > 0) {
        int rc = mbedtls_ssl_write(ssl, p, rem);
        if (rc > 0) {
            p   += static_cast<size_t>(rc);
            rem -= static_cast<size_t>(rc);
            continue;
        }
        if (rc == MBEDTLS_ERR_SSL_WANT_READ ||
            rc == MBEDTLS_ERR_SSL_WANT_WRITE ||
            rc == MBEDTLS_ERR_SSL_ASYNC_IN_PROGRESS ||
            rc == MBEDTLS_ERR_SSL_CRYPTO_IN_PROGRESS) {
            continue;
        }
        return false;
    }
    return true;
}

int ssl_read_some(mbedtls_ssl_context* ssl, unsigned char* buf, size_t cap) {
    for (;;) {
        int rc = mbedtls_ssl_read(ssl, buf, cap);
        if (rc >= 0) return rc;
        if (rc == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY) return 0;
        // TLS 1.3 post-handshake NewSessionTicket messages return WANT_READ internally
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

bool read_until_header_end(mbedtls_ssl_context* ssl, std::string& rx_buf, size_t& out_hdr_end) {
    for (;;) {
        size_t pos = rx_buf.find("\r\n\r\n");
        if (pos != std::string::npos) {
            out_hdr_end = pos;
            return true;
        }
        if (rx_buf.size() >= kMaxHttpHeaderBytes) {
            return false;
        }
        unsigned char tmp[4096];
        int n = ssl_read_some(ssl, tmp, sizeof(tmp));
        if (n <= 0) {
            return false;
        }
        rx_buf.append(reinterpret_cast<const char*>(tmp), static_cast<size_t>(n));
    }
}

bool parse_uint64_strict(const std::string& s, uint64_t& out) {
    if (s.empty()) return false;
    const char* b = s.data();
    const char* e = b + s.size();
    uint64_t v = 0;
    auto [ptr, ec] = std::from_chars(b, e, v);
    if (ec != std::errc() || ptr != e) return false;
    out = v;
    return true;
}

std::string lowercase_hex_copy(const std::string& s) {
    std::string out = s;
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return out;
}

} // namespace

std::string HttpRequest::get_header(const char* name) const {
    return find_header_ci(headers, name);
}

void HttpResponse::set_header(std::string key, std::string value) {
    for (auto& kv : headers) {
        if (iequals_ascii(kv.first, key.c_str())) {
            kv.second = std::move(value);
            return;
        }
    }
    headers.emplace_back(std::move(key), std::move(value));
}

std::string HttpResponse::get_header(const char* name) const {
    return find_header_ci(headers, name);
}

std::string HttpsClientResult::get_header(const char* name) const {
    return find_header_ci(headers, name);
}

RangeParseResult resolve_http_byte_range(const std::string& range_header,
                                         uint64_t total_size,
                                         uint64_t& out_first_byte,
                                         uint64_t& out_last_byte) {
    std::string h = trim_ascii(range_header);
    if (h.empty()) return RangeParseResult::NoRangeHeader;

    if (h.size() < 6 || (std::memcmp(h.data(), "bytes=", 6) != 0 &&
                         std::memcmp(h.data(), "BYTES=", 6) != 0)) {
        return RangeParseResult::NoRangeHeader;
    }
    if (total_size == 0) {
        return RangeParseResult::Unsatisfiable;
    }

    std::string spec = trim_ascii(h.substr(6));
    // Reject multi-part ranges cleanly (clients use single contiguous byte ranges)
    if (spec.find(',') != std::string::npos) {
        return RangeParseResult::Unsatisfiable;
    }
    size_t dash = spec.find('-');
    if (dash == std::string::npos) {
        return RangeParseResult::Unsatisfiable;
    }

    std::string lhs = trim_ascii(spec.substr(0, dash));
    std::string rhs = trim_ascii(spec.substr(dash + 1));

    if (lhs.empty()) {
        // Suffix byte-range-spec: "bytes=-500"
        uint64_t suffix_len = 0;
        if (!parse_uint64_strict(rhs, suffix_len) || suffix_len == 0) {
            return RangeParseResult::Unsatisfiable;
        }
        if (suffix_len >= total_size) {
            out_first_byte = 0;
        } else {
            out_first_byte = total_size - suffix_len;
        }
        out_last_byte = total_size - 1;
        return RangeParseResult::Satisfiable;
    }

    uint64_t first = 0;
    if (!parse_uint64_strict(lhs, first) || first >= total_size) {
        return RangeParseResult::Unsatisfiable;
    }

    uint64_t last = total_size - 1;
    if (!rhs.empty()) {
        uint64_t parsed_last = 0;
        if (!parse_uint64_strict(rhs, parsed_last) || parsed_last < first) {
            return RangeParseResult::Unsatisfiable;
        }
        last = std::min<uint64_t>(parsed_last, total_size - 1);
    }

    out_first_byte = first;
    out_last_byte  = last;
    return RangeParseResult::Satisfiable;
}

// =============================================================================
// HttpsServer Implementation
// =============================================================================
struct HttpsServer::Impl {
    mbedtls_ssl_config  conf{};
    mbedtls_x509_crt    own_cert{};
    mbedtls_pk_context  own_key{};
    bool                tls_inited = false;

    NetSocket           listener;
    HandlerFn           handler;
    std::thread         accept_thread;

    struct WorkerSlot {
        std::thread       thread;
        std::atomic<bool> finished{false};
    };

    std::mutex                               workers_mtx;
    std::vector<std::unique_ptr<WorkerSlot>> worker_threads;
    std::vector<intptr_t>                    active_fds;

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

    ~Impl() {
        if (tls_inited) {
            mbedtls_ssl_config_free(&conf);
            mbedtls_pk_free(&own_key);
            mbedtls_x509_crt_free(&own_cert);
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

    void handle_client(NetSocket client_sock, std::string peer_ip, uint16_t peer_port,
                       std::atomic<bool>& running_flag) {
        const intptr_t raw_fd = client_sock.raw();
        register_active_fd(raw_fd);

        mbedtls_ssl_context ssl;
        mbedtls_ssl_init(&ssl);

        BioContext bio{raw_fd, 5000};
        if (mbedtls_ssl_setup(&ssl, &conf) == 0) {
            mbedtls_ssl_set_bio(&ssl, &bio, bio_send_cb, bio_recv_cb, nullptr);

            int hs_rc = 0;
            while ((hs_rc = mbedtls_ssl_handshake(&ssl)) != 0) {
                if (hs_rc == MBEDTLS_ERR_SSL_WANT_READ ||
                    hs_rc == MBEDTLS_ERR_SSL_WANT_WRITE ||
                    hs_rc == MBEDTLS_ERR_SSL_ASYNC_IN_PROGRESS ||
                    hs_rc == MBEDTLS_ERR_SSL_CRYPTO_IN_PROGRESS) {
                    continue;
                }
                break;
            }

            if (hs_rc == 0) {
                std::string peer_fp;
                const mbedtls_x509_crt* peer_crt = mbedtls_ssl_get_peer_cert(&ssl);
                if (peer_crt && peer_crt->raw.p && peer_crt->raw.len > 0) {
                    peer_fp = compute_sha256_hex(peer_crt->raw.p, peer_crt->raw.len);
                }
                const char* ver_str = mbedtls_ssl_get_version(&ssl);
                std::string tls_ver = ver_str ? ver_str : "";

                // Longer idle/read timeout once TLS handshake succeeds for Keep-Alive
                bio.timeout_ms = 15000;
                std::string rx_buf;
                rx_buf.reserve(4096);

                for (int req_idx = 0; req_idx < kMaxKeepAliveReqs && running_flag.load(); ++req_idx) {
                    size_t hdr_end = 0;
                    if (!read_until_header_end(&ssl, rx_buf, hdr_end)) {
                        break;
                    }

                    std::string hdr_block = rx_buf.substr(0, hdr_end);
                    rx_buf.erase(0, hdr_end + 4);

                    std::istringstream iss(hdr_block);
                    std::string req_line;
                    if (!std::getline(iss, req_line)) break;
                    if (!req_line.empty() && req_line.back() == '\r') req_line.pop_back();

                    size_t sp1 = req_line.find(' ');
                    size_t sp2 = (sp1 == std::string::npos) ? std::string::npos : req_line.find(' ', sp1 + 1);
                    if (sp1 == std::string::npos || sp2 == std::string::npos) break;

                    HttpRequest req;
                    req.method                = req_line.substr(0, sp1);
                    req.raw_target            = req_line.substr(sp1 + 1, sp2 - sp1 - 1);
                    req.peer_ip               = peer_ip;
                    req.peer_port             = peer_port;
                    req.peer_cert_fingerprint = peer_fp;
                    req.tls_version           = tls_ver;

                    size_t qpos = req.raw_target.find('?');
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
                        size_t colon = line.find(':');
                        if (colon == std::string::npos) continue;
                        req.headers.emplace_back(trim_ascii(line.substr(0, colon)),
                                                 trim_ascii(line.substr(colon + 1)));
                    }

                    uint64_t content_len = 0;
                    std::string cl_hdr = req.get_header("Content-Length");
                    if (!cl_hdr.empty()) {
                        if (!parse_uint64_strict(cl_hdr, content_len) ||
                            content_len > kMaxBufferedBodyBytes) {
                            break;
                        }
                    }

                    if (content_len > 0) {
                        req.body.reserve(static_cast<size_t>(content_len));
                        if (!rx_buf.empty()) {
                            size_t take = std::min<size_t>(rx_buf.size(), static_cast<size_t>(content_len));
                            req.body.append(rx_buf.data(), take);
                            rx_buf.erase(0, take);
                        }
                        bool body_ok = true;
                        while (req.body.size() < static_cast<size_t>(content_len)) {
                            unsigned char tmp[8192];
                            size_t need = std::min<size_t>(sizeof(tmp),
                                                           static_cast<size_t>(content_len) - req.body.size());
                            int n = ssl_read_some(&ssl, tmp, need);
                            if (n <= 0) {
                                body_ok = false;
                                break;
                            }
                            req.body.append(reinterpret_cast<const char*>(tmp), static_cast<size_t>(n));
                        }
                        if (!body_ok) break;
                    }

                    std::string conn_hdr = req.get_header("Connection");
                    bool keep_alive = !iequals_ascii(conn_hdr, "close") &&
                                      (req_idx + 1 < kMaxKeepAliveReqs) &&
                                      running_flag.load();

                    HttpResponse resp;
                    if (handler) {
                        handler(req, resp);
                    } else {
                        resp.status = 404;
                        resp.body   = "{\"ok\":false,\"error\":\"not_found\"}";
                    }

                    uint64_t resp_len = resp.use_stream_producer
                                            ? resp.stream_content_length
                                            : static_cast<uint64_t>(resp.body.size());

                    std::ostringstream oss;
                    oss << "HTTP/1.1 " << resp.status << ' ' << http_status_reason(resp.status) << "\r\n";
                    if (!resp.content_type.empty()) {
                        oss << "Content-Type: " << resp.content_type << "\r\n";
                    }
                    oss << "Content-Length: " << resp_len << "\r\n";
                    oss << "Connection: " << (keep_alive ? "keep-alive" : "close") << "\r\n";
                    for (const auto& kv : resp.headers) {
                        if (iequals_ascii(kv.first, "Content-Type") ||
                            iequals_ascii(kv.first, "Content-Length") ||
                            iequals_ascii(kv.first, "Connection")) {
                            continue;
                        }
                        oss << kv.first << ": " << kv.second << "\r\n";
                    }
                    oss << "\r\n";

                    std::string raw_hdr = oss.str();
                    if (!ssl_write_all(&ssl, raw_hdr.data(), raw_hdr.size())) {
                        break;
                    }

                    if (req.method != "HEAD") {
                        if (resp.use_stream_producer && resp.stream_producer) {
                            uint64_t written = 0;
                            bool stream_ok = resp.stream_producer(
                                [&](const uint8_t* chunk, size_t chunk_len) -> bool {
                                    if (chunk_len == 0) return true;
                                    if (!running_flag.load()) return false;
                                    if (!ssl_write_all(&ssl, chunk, chunk_len)) return false;
                                    written += chunk_len;
                                    return true;
                                });
                            if (!stream_ok || written != resp_len) {
                                break;
                            }
                        } else if (!resp.body.empty()) {
                            if (!ssl_write_all(&ssl, resp.body.data(), resp.body.size())) {
                                break;
                            }
                        }
                    }

                    if (!keep_alive) {
                        break;
                    }
                }
                mbedtls_ssl_close_notify(&ssl);
            }
        }

        mbedtls_ssl_free(&ssl);
        unregister_active_fd(raw_fd);
        client_sock.close();
    }
};

HttpsServer::HttpsServer() = default;
HttpsServer::~HttpsServer() {
    stop();
}

bool HttpsServer::start(const NodeIdentityMaterial& identity,
                        const std::string& bind_ip,
                        uint16_t port,
                        HandlerFn handler,
                        std::string* out_err) {
    stop();
    if (!ensure_crypto_initialized() || !ensure_network_initialized()) {
        if (out_err) *out_err = "Failed to initialize crypto/network subsystems";
        return false;
    }

    auto impl = std::make_unique<Impl>();
    mbedtls_ssl_config_init(&impl->conf);
    mbedtls_x509_crt_init(&impl->own_cert);
    mbedtls_pk_init(&impl->own_key);
    impl->tls_inited = true;
    impl->handler    = std::move(handler);

    if (mbedtls_x509_crt_parse(&impl->own_cert,
                               reinterpret_cast<const unsigned char*>(identity.cert_pem.c_str()),
                               identity.cert_pem.size() + 1) != 0) {
        if (out_err) *out_err = "Failed to parse server X.509 PEM certificate";
        return false;
    }
    if (mbedtls_pk_parse_key(&impl->own_key,
                             reinterpret_cast<const unsigned char*>(identity.privkey_pem.c_str()),
                             identity.privkey_pem.size() + 1,
                             nullptr, 0,
                             global_csprng_fill, nullptr) != 0) {
        if (out_err) *out_err = "Failed to parse server ECDSA PEM private key";
        return false;
    }

    if (mbedtls_ssl_config_defaults(&impl->conf,
                                    MBEDTLS_SSL_IS_SERVER,
                                    MBEDTLS_SSL_TRANSPORT_STREAM,
                                    MBEDTLS_SSL_PRESET_DEFAULT) != 0) {
        if (out_err) *out_err = "Failed to configure mbedTLS server defaults";
        return false;
    }

    mbedtls_ssl_conf_rng(&impl->conf, global_csprng_fill, nullptr);
    mbedtls_ssl_conf_min_tls_version(&impl->conf, MBEDTLS_SSL_VERSION_TLS1_2);
    mbedtls_ssl_conf_max_tls_version(&impl->conf, MBEDTLS_SSL_VERSION_TLS1_3);

    // Request optional client certificate so mutual-TLS peers prove key ownership;
    // pass own_cert as non-NULL anchor + tofu_accept_verify_cb so self-signed peer certs complete handshake.
    mbedtls_ssl_conf_authmode(&impl->conf, MBEDTLS_SSL_VERIFY_OPTIONAL);
    mbedtls_ssl_conf_ca_chain(&impl->conf, &impl->own_cert, nullptr);
    mbedtls_ssl_conf_verify(&impl->conf, tofu_accept_verify_cb, nullptr);

    if (mbedtls_ssl_conf_own_cert(&impl->conf, &impl->own_cert, &impl->own_key) != 0) {
        if (out_err) *out_err = "Failed to bind server certificate & private key";
        return false;
    }

    uint16_t actual_port = 0;
    if (!tcp_listen_ipv4(bind_ip, port, impl->listener, actual_port, out_err)) {
        return false;
    }

    running_.store(true);
    bound_port_.store(actual_port);
    impl_ = std::move(impl);

    Impl* raw_impl = impl_.get();
    raw_impl->accept_thread = std::thread([this, raw_impl]() {
        while (running_.load()) {
            NetSocket client_sock;
            std::string peer_ip;
            uint16_t peer_port = 0;
            if (!tcp_accept(raw_impl->listener, 500, client_sock, peer_ip, peer_port)) {
                std::lock_guard<std::mutex> lk(raw_impl->workers_mtx);
                raw_impl->reap_finished_workers_locked();
                continue;
            }
            if (!running_.load()) {
                client_sock.close();
                break;
            }

            std::lock_guard<std::mutex> lk(raw_impl->workers_mtx);
            raw_impl->reap_finished_workers_locked();
            if (raw_impl->active_fds.size() >= kMaxConcurrentClients) {
                client_sock.close();
                continue;
            }

            auto slot = std::make_unique<Impl::WorkerSlot>();
            Impl::WorkerSlot* slot_ptr = slot.get();
            slot->thread = std::thread(
                [this, raw_impl, slot_ptr, cs = std::move(client_sock),
                 ip = std::move(peer_ip), peer_port]() mutable {
                    raw_impl->handle_client(std::move(cs), std::move(ip), peer_port, running_);
                    slot_ptr->finished.store(true, std::memory_order_release);
                });
            raw_impl->worker_threads.push_back(std::move(slot));
        }
    });

    return true;
}

void HttpsServer::stop() {
    running_.store(false);
    bound_port_.store(0);
    if (!impl_) return;

    tcp_shutdown_both(impl_->listener.raw());
    impl_->listener.close();
    if (impl_->accept_thread.joinable()) {
        impl_->accept_thread.join();
    }

    // Wake up any blocked client reads cleanly via socket shutdown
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
// HttpsClientConnection Implementation
// =============================================================================
struct HttpsClientConnection::Impl {
    mbedtls_ssl_context ssl{};
    mbedtls_ssl_config  conf{};
    mbedtls_x509_crt    ca_dummy{};
    mbedtls_x509_crt    client_cert{};
    mbedtls_pk_context  client_key{};
    bool                tls_inited  = false;
    bool                connected   = false;

    NetSocket              sock;
    std::atomic<intptr_t>  active_fd{NetSocket::kInvalid};
    BioContext             bio{};
    std::string            host_hdr;
    std::string            server_fp;
    std::string            tls_ver;
    std::string            rx_buf;

    ~Impl() {
        teardown();
    }

    void teardown() noexcept {
        active_fd.store(NetSocket::kInvalid, std::memory_order_release);
        if (connected) {
            mbedtls_ssl_close_notify(&ssl);
            connected = false;
        }
        sock.close();
        if (tls_inited) {
            mbedtls_ssl_free(&ssl);
            mbedtls_ssl_config_free(&conf);
            mbedtls_pk_free(&client_key);
            mbedtls_x509_crt_free(&client_cert);
            mbedtls_x509_crt_free(&ca_dummy);
            tls_inited = false;
        }
        rx_buf.clear();
    }
};

HttpsClientConnection::HttpsClientConnection()
    : impl_(std::make_unique<Impl>()) {}

HttpsClientConnection::~HttpsClientConnection() = default;

bool HttpsClientConnection::is_open() const noexcept {
    return impl_ && impl_->connected && impl_->sock.valid();
}

const std::string& HttpsClientConnection::server_cert_fingerprint() const noexcept {
    static const std::string kEmpty;
    return impl_ ? impl_->server_fp : kEmpty;
}

const std::string& HttpsClientConnection::tls_version() const noexcept {
    static const std::string kEmpty;
    return impl_ ? impl_->tls_ver : kEmpty;
}

void HttpsClientConnection::close() noexcept {
    if (impl_) {
        impl_->teardown();
    }
}

void HttpsClientConnection::abort_io() noexcept {
    if (!impl_) return;
    const intptr_t fd = impl_->active_fd.load(std::memory_order_acquire);
    if (fd != NetSocket::kInvalid) {
        tcp_shutdown_both(fd);
    }
}

bool HttpsClientConnection::connect(const HttpsClientOptions& opts, std::string* out_err) {
    close();
    if (!ensure_crypto_initialized() || !ensure_network_initialized()) {
        if (out_err) *out_err = "Crypto/network initialization failed";
        return false;
    }

    if (!tcp_connect(opts.host, opts.port, opts.connect_timeout_ms, impl_->sock, nullptr, out_err)) {
        return false;
    }
    impl_->active_fd.store(impl_->sock.raw(), std::memory_order_release);

    mbedtls_ssl_init(&impl_->ssl);
    mbedtls_ssl_config_init(&impl_->conf);
    mbedtls_x509_crt_init(&impl_->ca_dummy);
    mbedtls_x509_crt_init(&impl_->client_cert);
    mbedtls_pk_init(&impl_->client_key);
    impl_->tls_inited = true;

    if (mbedtls_ssl_config_defaults(&impl_->conf,
                                    MBEDTLS_SSL_IS_CLIENT,
                                    MBEDTLS_SSL_TRANSPORT_STREAM,
                                    MBEDTLS_SSL_PRESET_DEFAULT) != 0) {
        if (out_err) *out_err = "Failed to setup mbedTLS client config";
        close();
        return false;
    }

    mbedtls_ssl_conf_rng(&impl_->conf, global_csprng_fill, nullptr);
    mbedtls_ssl_conf_min_tls_version(&impl_->conf, MBEDTLS_SSL_VERSION_TLS1_2);
    mbedtls_ssl_conf_max_tls_version(&impl_->conf, MBEDTLS_SSL_VERSION_TLS1_3);
    mbedtls_ssl_conf_authmode(&impl_->conf, MBEDTLS_SSL_VERIFY_OPTIONAL);
    mbedtls_ssl_conf_verify(&impl_->conf, tofu_accept_verify_cb, nullptr);

    if (opts.client_identity &&
        !opts.client_identity->cert_pem.empty() &&
        !opts.client_identity->privkey_pem.empty()) {
        if (mbedtls_x509_crt_parse(&impl_->client_cert,
                reinterpret_cast<const unsigned char*>(opts.client_identity->cert_pem.c_str()),
                opts.client_identity->cert_pem.size() + 1) != 0 ||
            mbedtls_pk_parse_key(&impl_->client_key,
                reinterpret_cast<const unsigned char*>(opts.client_identity->privkey_pem.c_str()),
                opts.client_identity->privkey_pem.size() + 1,
                nullptr, 0, global_csprng_fill, nullptr) != 0) {
            if (out_err) *out_err = "Failed to parse client identity cert/key";
            close();
            return false;
        }
        mbedtls_ssl_conf_ca_chain(&impl_->conf, &impl_->client_cert, nullptr);
        if (mbedtls_ssl_conf_own_cert(&impl_->conf, &impl_->client_cert, &impl_->client_key) != 0) {
            if (out_err) *out_err = "Failed to bind client mutual-TLS certificate";
            close();
            return false;
        }
    }

    if (mbedtls_ssl_setup(&impl_->ssl, &impl_->conf) != 0) {
        if (out_err) *out_err = "Failed to setup mbedTLS SSL context";
        close();
        return false;
    }

    impl_->bio.raw_fd     = impl_->sock.raw();
    impl_->bio.timeout_ms = (opts.io_timeout_ms > 0) ? opts.io_timeout_ms : 5000;
    mbedtls_ssl_set_bio(&impl_->ssl, &impl_->bio, bio_send_cb, bio_recv_cb, nullptr);

    int hs_rc = 0;
    while ((hs_rc = mbedtls_ssl_handshake(&impl_->ssl)) != 0) {
        if (hs_rc == MBEDTLS_ERR_SSL_WANT_READ ||
            hs_rc == MBEDTLS_ERR_SSL_WANT_WRITE ||
            hs_rc == MBEDTLS_ERR_SSL_ASYNC_IN_PROGRESS ||
            hs_rc == MBEDTLS_ERR_SSL_CRYPTO_IN_PROGRESS) {
            continue;
        }
        char ebuf[128] = {0};
        mbedtls_strerror(hs_rc, ebuf, sizeof(ebuf));
        if (out_err) *out_err = std::string("TLS handshake failed: ") + ebuf;
        close();
        return false;
    }

    const mbedtls_x509_crt* srv_crt = mbedtls_ssl_get_peer_cert(&impl_->ssl);
    if (!srv_crt || !srv_crt->raw.p || srv_crt->raw.len == 0) {
        if (out_err) *out_err = "Server did not present an X.509 certificate";
        close();
        return false;
    }

    impl_->server_fp = compute_sha256_hex(srv_crt->raw.p, srv_crt->raw.len);
    const char* ver_str = mbedtls_ssl_get_version(&impl_->ssl);
    impl_->tls_ver  = ver_str ? ver_str : "";
    impl_->host_hdr = opts.host + ":" + std::to_string(opts.port);

    if (!opts.expected_server_cert_fp.empty()) {
        std::string expected_lc = lowercase_hex_copy(opts.expected_server_cert_fp);
        if (!constant_time_equal(impl_->server_fp, expected_lc)) {
            if (out_err) *out_err = "TLS certificate fingerprint mismatch (possible MITM or re-installed peer)";
            impl_->sock.close();
            impl_->connected = false;
            return false;
        }
    }

    impl_->connected = true;
    return true;
}

bool HttpsClientConnection::request(
    const std::string& method,
    const std::string& target,
    const std::vector<std::pair<std::string, std::string>>& headers,
    const std::string& body,
    HttpsClientResult& out_res,
    const BodySinkFn& custom_sink) {
    out_res = HttpsClientResult{};
    if (!is_open()) {
        out_res.error_msg = "HTTPS connection is not open";
        return false;
    }

    out_res.server_cert_fingerprint = impl_->server_fp;
    out_res.tls_version             = impl_->tls_ver;

    std::ostringstream oss;
    oss << method << ' ' << (target.empty() ? "/" : target) << " HTTP/1.1\r\n";
    oss << "Host: " << impl_->host_hdr << "\r\n";
    oss << "Connection: keep-alive\r\n";
    if (!body.empty()) {
        oss << "Content-Length: " << body.size() << "\r\n";
    }
    for (const auto& kv : headers) {
        if (iequals_ascii(kv.first, "Host") ||
            iequals_ascii(kv.first, "Connection") ||
            iequals_ascii(kv.first, "Content-Length")) {
            continue;
        }
        oss << kv.first << ": " << kv.second << "\r\n";
    }
    oss << "\r\n";

    std::string raw_hdr = oss.str();
    if (!ssl_write_all(&impl_->ssl, raw_hdr.data(), raw_hdr.size()) ||
        (!body.empty() && !ssl_write_all(&impl_->ssl, body.data(), body.size()))) {
        out_res.error_msg = "Failed to send HTTPS request";
        close();
        return false;
    }

    size_t hdr_end = 0;
    if (!read_until_header_end(&impl_->ssl, impl_->rx_buf, hdr_end)) {
        out_res.error_msg = "Failed to read HTTPS response headers";
        close();
        return false;
    }

    std::string hdr_block = impl_->rx_buf.substr(0, hdr_end);
    impl_->rx_buf.erase(0, hdr_end + 4);

    std::istringstream iss(hdr_block);
    std::string status_line;
    if (!std::getline(iss, status_line)) {
        out_res.error_msg = "Malformed HTTP status line";
        close();
        return false;
    }
    if (!status_line.empty() && status_line.back() == '\r') status_line.pop_back();
    size_t sp1 = status_line.find(' ');
    if (sp1 == std::string::npos || sp1 + 4 > status_line.size()) {
        out_res.error_msg = "Malformed HTTP status code";
        close();
        return false;
    }
    out_res.status = std::atoi(status_line.c_str() + sp1 + 1);

    std::string line;
    while (std::getline(iss, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) continue;
        size_t colon = line.find(':');
        if (colon == std::string::npos) continue;
        out_res.headers.emplace_back(trim_ascii(line.substr(0, colon)),
                                     trim_ascii(line.substr(colon + 1)));
    }

    bool server_wants_close = iequals_ascii(out_res.get_header("Connection"), "close");

    if (method != "HEAD" && out_res.status != 204 && out_res.status != 304) {
        std::string cl_hdr = out_res.get_header("Content-Length");
        bool has_cl = !cl_hdr.empty();
        uint64_t content_len = 0;
        if (has_cl && !parse_uint64_strict(cl_hdr, content_len)) {
            out_res.error_msg = "Invalid Content-Length header";
            close();
            return false;
        }
        if (!custom_sink && has_cl && content_len > kMaxBufferedBodyBytes) {
            out_res.error_msg = "Response body exceeds buffered limit";
            close();
            return false;
        }

        auto deliver = [&](const uint8_t* ptr, size_t n) -> bool {
            if (n == 0) return true;
            out_res.bytes_streamed += n;
            if (custom_sink) {
                return custom_sink(ptr, n);
            }
            if (out_res.body.size() + n > kMaxBufferedBodyBytes) return false;
            out_res.body.append(reinterpret_cast<const char*>(ptr), n);
            return true;
        };

        if (!custom_sink && has_cl && content_len > 0) {
            out_res.body.reserve(static_cast<size_t>(content_len));
        }

        if (has_cl) {
            uint64_t rem = content_len;
            if (!impl_->rx_buf.empty() && rem > 0) {
                size_t take = std::min<size_t>(impl_->rx_buf.size(), static_cast<size_t>(rem));
                bool ok = deliver(reinterpret_cast<const uint8_t*>(impl_->rx_buf.data()), take);
                impl_->rx_buf.erase(0, take);
                rem -= take;
                if (!ok) {
                    out_res.error_msg = "Aborted by body sink";
                    close();
                    return false;
                }
            }
            while (rem > 0) {
                unsigned char tmp[16384];
                size_t want = std::min<size_t>(sizeof(tmp), static_cast<size_t>(rem));
                int n = ssl_read_some(&impl_->ssl, tmp, want);
                if (n <= 0) {
                    out_res.error_msg = "Truncated HTTPS response body";
                    close();
                    return false;
                }
                if (!deliver(tmp, static_cast<size_t>(n))) {
                    out_res.error_msg = "Aborted by body sink";
                    close();
                    return false;
                }
                rem -= static_cast<size_t>(n);
            }
        } else if (server_wants_close) {
            if (!impl_->rx_buf.empty()) {
                bool ok = deliver(reinterpret_cast<const uint8_t*>(impl_->rx_buf.data()),
                                  impl_->rx_buf.size());
                impl_->rx_buf.clear();
                if (!ok) {
                    close();
                    return false;
                }
            }
            for (;;) {
                unsigned char tmp[16384];
                int n = ssl_read_some(&impl_->ssl, tmp, sizeof(tmp));
                if (n == 0) break;
                if (n < 0 || !deliver(tmp, static_cast<size_t>(n))) {
                    close();
                    return false;
                }
            }
        }
    }

    if (server_wants_close) {
        close();
    }

    out_res.transport_ok = true;
    return true;
}

bool https_request_oneshot(const HttpsClientOptions& opts,
                           const std::string& method,
                           const std::string& target,
                           const std::vector<std::pair<std::string, std::string>>& headers,
                           const std::string& body,
                           HttpsClientResult& out_res,
                           const HttpsClientConnection::BodySinkFn& custom_sink) {
    out_res = HttpsClientResult{};
    HttpsClientConnection conn;
    std::string err;
    if (!conn.connect(opts, &err)) {
        out_res.error_msg = err;
        if (!opts.expected_server_cert_fp.empty() && !conn.server_cert_fingerprint().empty() &&
            !constant_time_equal(conn.server_cert_fingerprint(), opts.expected_server_cert_fp)) {
            out_res.cert_pin_mismatch       = true;
            out_res.server_cert_fingerprint = conn.server_cert_fingerprint();
        }
        return false;
    }
    return conn.request(method, target, headers, body, out_res, custom_sink);
}

} // namespace xcm::net
