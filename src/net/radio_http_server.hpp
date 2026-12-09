#pragma once

#include "net/http_tls.hpp"
#include "net/net_identity.hpp"
#include "net/net_socket.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace xcm::net {

struct RadioHttpResponse {
    using ChunkSinkFn      = std::function<bool(const uint8_t* data, size_t len)>;
    using StreamProducerFn = std::function<bool(const ChunkSinkFn& sink, const std::atomic<bool>& stop_flag)>;

    int         status       = 200;
    std::string content_type = "application/json; charset=utf-8";
    std::vector<std::pair<std::string, std::string>> headers;
    std::string body;

    // Mode 2: Fixed-length streaming (e.g., audio file downloads & HTTP 206 byte ranges)
    bool             use_stream_producer   = false;
    uint64_t         stream_content_length = 0;

    // Mode 3: Indefinite chunked live streaming (Ogg/Opus live radio & SSE text/event-stream)
    bool             is_live_stream        = false;

    StreamProducerFn stream_producer;

    void set_header(std::string key, std::string value);
    std::string get_header(const char* name) const;
};

struct RadioServerConfig {
    std::string bind_ip   = "0.0.0.0";
    uint16_t    port      = 42880;
    bool        use_tls   = false;
    std::string cert_pem;    // Required when use_tls == true
    std::string privkey_pem; // Required when use_tls == true
};

/**
 * Dual-Mode HTTP/1.1 & Direct mbedTLS HTTPS Server isolated for Track N2 Live Radio
 * and Companion API (separate from LAN Mesh HttpsServer).
 *
 * Supports:
 *  - Reverse-Proxy HTTP mode (plain TCP) & Direct HTTPS mode (TLS 1.2/1.3 via mbedTLS)
 *  - HTTP/1.1 Keep-Alive for JSON API calls
 *  - Fixed-length streamed responses (RFC 9110 Range downloads)
 *  - Indefinite Transfer-Encoding: chunked live streams (/stream.ogg & SSE /radio/v1/events)
 *  - Clean CORS headers and X-Forwarded-* awareness
 */
class RadioHttpServer {
public:
    using HandlerFn = std::function<void(const HttpRequest& req, RadioHttpResponse& resp)>;

    RadioHttpServer();
    ~RadioHttpServer();

    RadioHttpServer(const RadioHttpServer&) = delete;
    RadioHttpServer& operator=(const RadioHttpServer&) = delete;

    bool start(const RadioServerConfig& cfg,
               HandlerFn handler,
               std::string* out_err = nullptr);

    void signal_stop() noexcept;
    void stop();

    bool     is_running() const noexcept { return running_.load(std::memory_order_acquire); }
    bool     is_tls() const noexcept { return use_tls_.load(std::memory_order_acquire); }
    uint16_t bound_port() const noexcept { return bound_port_.load(std::memory_order_acquire); }

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    std::atomic<bool>     running_{false};
    std::atomic<bool>     use_tls_{false};
    std::atomic<uint16_t> bound_port_{0};
};

// Simple one-shot HTTP (plain TCP) client helper complementing https_request_oneshot()
// for automated tests and loopback checks (supports Content-Length + Transfer-Encoding: chunked).
struct PlainHttpClientOptions {
    std::string host;
    uint16_t    port               = 42880;
    int         connect_timeout_ms = 2000;
    int         io_timeout_ms      = 5000;
    size_t      max_stream_bytes   = 0; // If >0 and custom_sink is nullptr, stops reading after N decoded bytes
};

bool plain_http_request_oneshot(const PlainHttpClientOptions& opts,
                                const std::string& method,
                                const std::string& target,
                                const std::vector<std::pair<std::string, std::string>>& headers,
                                const std::string& body,
                                HttpsClientResult& out_res,
                                const HttpsClientConnection::BodySinkFn& custom_sink = nullptr);

} // namespace xcm::net
