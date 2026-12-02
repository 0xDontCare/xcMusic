#pragma once

#include "net/net_identity.hpp"
#include "net/net_socket.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace xcm::net {

struct HttpRequest {
    std::string method;
    std::string raw_target;
    std::string path;
    std::string query;
    std::vector<std::pair<std::string, std::string>> headers;
    std::string body;

    // Transport / Mutual TLS peer metadata
    std::string peer_ip;
    uint16_t    peer_port             = 0;
    std::string peer_cert_fingerprint; // Lowercase 64-char SHA-256 hex if client presented X.509 cert
    std::string tls_version;           // e.g. "TLSv1.3"

    std::string get_header(const char* name) const;
};

struct HttpResponse {
    using ChunkSinkFn      = std::function<bool(const uint8_t* data, size_t len)>;
    using StreamProducerFn = std::function<bool(const ChunkSinkFn& sink)>;

    int         status       = 200;
    std::string content_type = "application/json; charset=utf-8";
    std::vector<std::pair<std::string, std::string>> headers;
    std::string body;

    // Optional zero-copy / chunked-buffer streaming producer for large audio Range responses
    bool             use_stream_producer   = false;
    uint64_t         stream_content_length = 0;
    StreamProducerFn stream_producer;

    void set_header(std::string key, std::string value);
    std::string get_header(const char* name) const;
};

// RFC 9110 single-range parser: supports "bytes=A-B", "bytes=A-", and "bytes=-Suffix"
enum class RangeParseResult : uint8_t {
    NoRangeHeader = 0,
    Satisfiable   = 1,
    Unsatisfiable = 2 // Respond with 416 Range Not Satisfiable
};

RangeParseResult resolve_http_byte_range(const std::string& range_header,
                                         uint64_t total_size,
                                         uint64_t& out_first_byte,
                                         uint64_t& out_last_byte);

class HttpsServer {
public:
    using HandlerFn = std::function<void(const HttpRequest& req, HttpResponse& resp)>;

    HttpsServer();
    ~HttpsServer();

    HttpsServer(const HttpsServer&) = delete;
    HttpsServer& operator=(const HttpsServer&) = delete;

    bool start(const NodeIdentityMaterial& identity,
               const std::string& bind_ip,
               uint16_t port,
               HandlerFn handler,
               std::string* out_err = nullptr);

    void stop();

    bool     is_running() const noexcept { return running_.load(); }
    uint16_t bound_port() const noexcept { return bound_port_.load(); }

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    std::atomic<bool>     running_{false};
    std::atomic<uint16_t> bound_port_{0};
};

struct HttpsClientOptions {
    std::string                 host;
    uint16_t                    port                    = 42871;
    int                         connect_timeout_ms      = 1500;
    int                         io_timeout_ms           = 5000;
    const NodeIdentityMaterial* client_identity         = nullptr; // Optional mutual-TLS client cert
    std::string                 expected_server_cert_fp;           // Non-empty = strict TOFU pin check
};

struct HttpsClientResult {
    bool        transport_ok            = false;
    bool        cert_pin_mismatch       = false;
    int         status                  = 0;
    std::vector<std::pair<std::string, std::string>> headers;
    std::string body;
    uint64_t    bytes_streamed          = 0;
    std::string server_cert_fingerprint;
    std::string tls_version;
    std::string error_msg;

    std::string get_header(const char* name) const;
};

// Persistent Keep-Alive HTTPS/TLS 1.3 connection (reusable across sequential API / Range requests)
class HttpsClientConnection {
public:
    using BodySinkFn = std::function<bool(const uint8_t* data, size_t len)>;

    HttpsClientConnection();
    ~HttpsClientConnection();

    HttpsClientConnection(const HttpsClientConnection&) = delete;
    HttpsClientConnection& operator=(const HttpsClientConnection&) = delete;

    bool connect(const HttpsClientOptions& opts, std::string* out_err = nullptr);
    void close() noexcept;
    void abort_io() noexcept; // Thread-safe socket shutdown to cancel an in-flight request immediately
    bool is_open() const noexcept;

    const std::string& server_cert_fingerprint() const noexcept;
    const std::string& tls_version() const noexcept;

    bool request(const std::string& method,
                 const std::string& target,
                 const std::vector<std::pair<std::string, std::string>>& headers,
                 const std::string& body,
                 HttpsClientResult& out_res,
                 const BodySinkFn& custom_sink = nullptr);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Convenience one-shot HTTPS request helper
bool https_request_oneshot(const HttpsClientOptions& opts,
                           const std::string& method,
                           const std::string& target,
                           const std::vector<std::pair<std::string, std::string>>& headers,
                           const std::string& body,
                           HttpsClientResult& out_res,
                           const HttpsClientConnection::BodySinkFn& custom_sink = nullptr);

} // namespace xcm::net
