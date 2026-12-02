#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace xcm::net {

struct LocalIpv4Interface {
    std::string name;
    std::string ip;
    std::string broadcast_ip;
    bool        is_loopback       = false;
    bool        is_virtual_bridge = false;
};

class NetSocket {
public:
    static constexpr intptr_t kInvalid = -1;

    NetSocket() = default;
    explicit NetSocket(intptr_t raw) noexcept : fd_(raw) {}
    ~NetSocket() { close(); }

    NetSocket(const NetSocket&) = delete;
    NetSocket& operator=(const NetSocket&) = delete;

    NetSocket(NetSocket&& other) noexcept : fd_(other.fd_) { other.fd_ = kInvalid; }
    NetSocket& operator=(NetSocket&& other) noexcept {
        if (this != &other) {
            close();
            fd_ = other.fd_;
            other.fd_ = kInvalid;
        }
        return *this;
    }

    bool     valid() const noexcept { return fd_ != kInvalid; }
    intptr_t raw()   const noexcept { return fd_; }
    intptr_t release() noexcept {
        intptr_t r = fd_;
        fd_ = kInvalid;
        return r;
    }
    void close() noexcept;

    bool set_nonblocking(bool nonblocking) noexcept;
    bool set_nodelay(bool nodelay) noexcept;
    bool set_reuseaddr(bool reuse) noexcept;
    bool set_io_timeouts(int timeout_ms) noexcept;

    // Wait for readability (want_write=false) or writability (want_write=true).
    // Returns >0 when ready, 0 on timeout, <0 on error.
    int wait_ready(bool want_write, int timeout_ms) const noexcept;

private:
    intptr_t fd_ = kInvalid;
};

bool ensure_network_initialized();
std::string get_local_hostname();
std::vector<LocalIpv4Interface> list_local_ipv4_interfaces(bool force_refresh = false);
void invalidate_local_ipv4_cache() noexcept;
bool parse_host_port(const std::string& input, uint16_t default_port,
                     std::string& out_host, uint16_t& out_port);

bool tcp_listen_ipv4(const std::string& bind_ip, uint16_t port,
                     NetSocket& out_listener, uint16_t& out_bound_port,
                     std::string* out_err = nullptr);

bool tcp_accept(const NetSocket& listener, int timeout_ms,
                NetSocket& out_client, std::string& out_peer_ip, uint16_t& out_peer_port);

bool tcp_connect(const std::string& host, uint16_t port, int timeout_ms,
                 NetSocket& out_sock, std::string* out_resolved_ip = nullptr,
                 std::string* out_err = nullptr);

// Low-level blocking/nonblocking send/recv/shutdown helpers (used by mbedTLS BIO callbacks)
int  tcp_raw_send(intptr_t raw_fd, const unsigned char* buf, size_t len) noexcept;
int  tcp_raw_recv(intptr_t raw_fd, unsigned char* buf, size_t len, int timeout_ms) noexcept;
void tcp_shutdown_both(intptr_t raw_fd) noexcept;

// UDP Discovery (Multicast + Broadcast)
bool udp_open_discovery(uint16_t bind_port, const std::string& multicast_group,
                        NetSocket& out_sock, uint16_t* out_bound_port = nullptr,
                        std::string* out_err = nullptr);

void udp_join_multicast_all_interfaces(const NetSocket& sock,
                                       const std::string& multicast_group) noexcept;

void udp_send_multicast_all_interfaces(const NetSocket& sock,
                                       const std::string& multicast_group,
                                       uint16_t port,
                                       const void* data,
                                       size_t len) noexcept;

bool udp_send_to(const NetSocket& sock, const std::string& ip, uint16_t port,
                 const void* data, size_t len) noexcept;

// Returns bytes received (>0), 0 on timeout/empty, or <0 on error.
int udp_recv_from(const NetSocket& sock, int timeout_ms,
                  void* buf, size_t buf_cap,
                  std::string& out_sender_ip, uint16_t& out_sender_port) noexcept;

} // namespace xcm::net
