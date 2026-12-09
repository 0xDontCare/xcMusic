#include "net/net_socket.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <windows.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>
#endif

#include "mbedtls/net_sockets.h"
#include "mbedtls/ssl.h"

namespace xcm::net {

namespace {

#ifdef _WIN32
SOCKET to_native_sock(intptr_t raw) noexcept {
    return (raw == NetSocket::kInvalid) ? INVALID_SOCKET : static_cast<SOCKET>(raw);
}
intptr_t from_native_sock(SOCKET s) noexcept {
    return (s == INVALID_SOCKET) ? NetSocket::kInvalid : static_cast<intptr_t>(s);
}
#else
int to_native_sock(intptr_t raw) noexcept {
    return static_cast<int>(raw);
}
intptr_t from_native_sock(int s) noexcept {
    return (s < 0) ? NetSocket::kInvalid : static_cast<intptr_t>(s);
}
#endif

std::string ipv4_to_string(const struct in_addr& addr) {
    uint32_t host_u32 = ntohl(addr.s_addr);
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%u.%u.%u.%u",
                  (host_u32 >> 24) & 0xFFu,
                  (host_u32 >> 16) & 0xFFu,
                  (host_u32 >> 8)  & 0xFFu,
                  host_u32 & 0xFFu);
    return std::string(buf);
}

bool parse_ipv4_literal(const std::string& ip, struct in_addr& out_addr) {
    unsigned int a = 0, b = 0, c = 0, d = 0;
    char tail = '\0';
    if (std::sscanf(ip.c_str(), "%u.%u.%u.%u%c", &a, &b, &c, &d, &tail) != 4) {
        return false;
    }
    if (a > 255u || b > 255u || c > 255u || d > 255u) {
        return false;
    }
    uint32_t host_u32 = (a << 24) | (b << 16) | (c << 8) | d;
    out_addr.s_addr = htonl(host_u32);
    return true;
}

int poll_single_fd(intptr_t raw_fd, bool want_write, int timeout_ms) noexcept {
    if (raw_fd == NetSocket::kInvalid) return -1;
#ifdef _WIN32
    WSAPOLLFD pfd{};
    pfd.fd     = to_native_sock(raw_fd);
    pfd.events = want_write ? POLLWRNORM : POLLRDNORM;
    int rc = WSAPoll(&pfd, 1, timeout_ms);
    if (rc <= 0) return rc;
    if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) {
        // Still report ready so caller recv/getsockopt observes EOF or error immediately
        return 1;
    }
    return (pfd.revents & pfd.events) ? 1 : 0;
#else
    struct pollfd pfd{};
    pfd.fd     = to_native_sock(raw_fd);
    pfd.events = want_write ? POLLOUT : POLLIN;
    for (;;) {
        int rc = ::poll(&pfd, 1, timeout_ms);
        if (rc < 0 && errno == EINTR) {
            continue;
        }
        if (rc <= 0) return rc;
        if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) {
            return 1;
        }
        return (pfd.revents & pfd.events) ? 1 : 0;
    }
#endif
}

} // namespace

bool ensure_network_initialized() {
    static std::once_flag s_once;
    static bool s_ok = false;
    std::call_once(s_once, []() {
#ifdef _WIN32
        WSADATA wsa{};
        s_ok = (WSAStartup(MAKEWORD(2, 2), &wsa) == 0);
#else
        std::signal(SIGPIPE, SIG_IGN);
        s_ok = true;
#endif
    });
    return s_ok;
}

void NetSocket::close() noexcept {
    if (fd_ == kInvalid) return;
#ifdef _WIN32
    ::closesocket(to_native_sock(fd_));
#else
    ::close(to_native_sock(fd_));
#endif
    fd_ = kInvalid;
}

bool NetSocket::set_nonblocking(bool nonblocking) noexcept {
    if (fd_ == kInvalid) return false;
#ifdef _WIN32
    u_long mode = nonblocking ? 1UL : 0UL;
    return ::ioctlsocket(to_native_sock(fd_), FIONBIO, &mode) == 0;
#else
    int flags = ::fcntl(to_native_sock(fd_), F_GETFL, 0);
    if (flags < 0) return false;
    if (nonblocking) flags |= O_NONBLOCK;
    else             flags &= ~O_NONBLOCK;
    return ::fcntl(to_native_sock(fd_), F_SETFL, flags) == 0;
#endif
}

bool NetSocket::set_nodelay(bool nodelay) noexcept {
    if (fd_ == kInvalid) return false;
    int flag = nodelay ? 1 : 0;
    return ::setsockopt(to_native_sock(fd_), IPPROTO_TCP, TCP_NODELAY,
                        reinterpret_cast<const char*>(&flag), sizeof(flag)) == 0;
}

bool NetSocket::set_reuseaddr(bool reuse) noexcept {
    if (fd_ == kInvalid) return false;
    int flag = reuse ? 1 : 0;
    return ::setsockopt(to_native_sock(fd_), SOL_SOCKET, SO_REUSEADDR,
                        reinterpret_cast<const char*>(&flag), sizeof(flag)) == 0;
}

bool NetSocket::set_io_timeouts(int timeout_ms) noexcept {
    if (fd_ == kInvalid) return false;
    if (timeout_ms < 0) timeout_ms = 0;
#ifdef _WIN32
    DWORD tv = static_cast<DWORD>(timeout_ms);
    bool r1 = ::setsockopt(to_native_sock(fd_), SOL_SOCKET, SO_RCVTIMEO,
                           reinterpret_cast<const char*>(&tv), sizeof(tv)) == 0;
    bool r2 = ::setsockopt(to_native_sock(fd_), SOL_SOCKET, SO_SNDTIMEO,
                           reinterpret_cast<const char*>(&tv), sizeof(tv)) == 0;
    return r1 && r2;
#else
    struct timeval tv{};
    tv.tv_sec  = timeout_ms / 1000;
    tv.tv_usec = (timeout_ms % 1000) * 1000;
    bool r1 = ::setsockopt(to_native_sock(fd_), SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)) == 0;
    bool r2 = ::setsockopt(to_native_sock(fd_), SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv)) == 0;
    return r1 && r2;
#endif
}

int NetSocket::wait_ready(bool want_write, int timeout_ms) const noexcept {
    return poll_single_fd(fd_, want_write, timeout_ms);
}

std::string get_local_hostname() {
    ensure_network_initialized();
#ifdef _WIN32
    wchar_t wbuf[MAX_COMPUTERNAME_LENGTH + 32] = {0};
    DWORD sz = static_cast<DWORD>(sizeof(wbuf) / sizeof(wbuf[0]) - 1);
    if (GetComputerNameW(wbuf, &sz) && sz > 0) {
        int u8_len = WideCharToMultiByte(CP_UTF8, 0, wbuf, static_cast<int>(sz),
                                         nullptr, 0, nullptr, nullptr);
        if (u8_len > 0) {
            std::string out(static_cast<size_t>(u8_len), '\0');
            WideCharToMultiByte(CP_UTF8, 0, wbuf, static_cast<int>(sz),
                                out.data(), u8_len, nullptr, nullptr);
            return out;
        }
    }
#endif
    char buf[256] = {0};
    if (::gethostname(buf, sizeof(buf) - 1) == 0 && buf[0] != '\0') {
        return std::string(buf);
    }
    return "xcMusic-Node";
}

namespace {

struct Ipv4InterfaceCache {
    std::mutex                             mtx;
    std::vector<LocalIpv4Interface>        entries;
    std::chrono::steady_clock::time_point  fetched_at{};
    bool                                   valid = false;
};

Ipv4InterfaceCache& ipv4_interface_cache() {
    static Ipv4InterfaceCache cache;
    return cache;
}

} // namespace

void invalidate_local_ipv4_cache() noexcept {
    auto& cache = ipv4_interface_cache();
    std::lock_guard<std::mutex> lk(cache.mtx);
    cache.valid = false;
}

std::vector<LocalIpv4Interface> list_local_ipv4_interfaces(bool force_refresh) {
    ensure_network_initialized();

    const auto now = std::chrono::steady_clock::now();
    {
        auto& cache = ipv4_interface_cache();
        std::lock_guard<std::mutex> lk(cache.mtx);
        if (!force_refresh && cache.valid &&
            (now - cache.fetched_at) < std::chrono::seconds(15)) {
            return cache.entries;
        }
    }

    std::vector<LocalIpv4Interface> result;
#ifdef _WIN32
    ULONG buf_len = 16384;
    std::vector<unsigned char> buf(buf_len);
    PIP_ADAPTER_ADDRESSES addrs = reinterpret_cast<PIP_ADAPTER_ADDRESSES>(buf.data());
    ULONG flags = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST |
                  GAA_FLAG_SKIP_DNS_SERVER | GAA_FLAG_INCLUDE_PREFIX;
    ULONG rc = GetAdaptersAddresses(AF_INET, flags, nullptr, addrs, &buf_len);
    if (rc == ERROR_BUFFER_OVERFLOW) {
        buf.resize(buf_len);
        addrs = reinterpret_cast<PIP_ADAPTER_ADDRESSES>(buf.data());
        rc = GetAdaptersAddresses(AF_INET, flags, nullptr, addrs, &buf_len);
    }
    if (rc == NO_ERROR) {
        for (PIP_ADAPTER_ADDRESSES cur = addrs; cur != nullptr; cur = cur->Next) {
            if (cur->OperStatus != IfOperStatusUp) continue;
            bool is_lo = (cur->IfType == IF_TYPE_SOFTWARE_LOOPBACK);

            std::string adapter_desc;
            if (cur->Description) {
                int u8_len = WideCharToMultiByte(CP_UTF8, 0, cur->Description, -1, nullptr, 0, nullptr, nullptr);
                if (u8_len > 1) {
                    adapter_desc.resize(static_cast<size_t>(u8_len - 1));
                    WideCharToMultiByte(CP_UTF8, 0, cur->Description, -1, adapter_desc.data(), u8_len - 1, nullptr, nullptr);
                }
            }
            std::string desc_low = adapter_desc;
            for (char& c : desc_low) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            bool is_virt = (desc_low.find("virtualbox") != std::string::npos ||
                            desc_low.find("vmware")     != std::string::npos ||
                            desc_low.find("hyper-v")    != std::string::npos ||
                            desc_low.find("vethernet")  != std::string::npos);

            for (PIP_ADAPTER_UNICAST_ADDRESS ua = cur->FirstUnicastAddress; ua != nullptr; ua = ua->Next) {
                if (!ua->Address.lpSockaddr || ua->Address.lpSockaddr->sa_family != AF_INET) continue;
                const auto* sin = reinterpret_cast<const sockaddr_in*>(ua->Address.lpSockaddr);
                uint32_t ip_h = ntohl(sin->sin_addr.s_addr);
                // Ignore unconfigured APIPA 169.254.0.0/16 fallback if desired? Keep it usable for ad-hoc link-local,
                // using /16 broadcast on 169.254.x.x and /24 fallback if OnLinkPrefixLength is 0 or >= 32 (e.g. 255).
                uint8_t prefix = ua->OnLinkPrefixLength;
                uint32_t mask_h = 0xFFFFFF00u;
                if (is_lo) {
                    mask_h = 0xFF000000u;
                } else if (prefix > 0 && prefix < 32) {
                    mask_h = (~0u) << (32 - prefix);
                } else if ((ip_h & 0xFFFF0000u) == 0xA9FE0000u) {
                    mask_h = 0xFFFF0000u;
                }
                uint32_t bcast_h = (ip_h & mask_h) | (~mask_h);
                struct in_addr bcast_addr{};
                bcast_addr.s_addr = htonl(bcast_h);

                LocalIpv4Interface iface;
                iface.name              = adapter_desc.empty() ? (cur->AdapterName ? cur->AdapterName : "eth") : adapter_desc;
                iface.ip                = ipv4_to_string(sin->sin_addr);
                iface.broadcast_ip      = is_lo ? "127.255.255.255" : ipv4_to_string(bcast_addr);
                iface.is_loopback       = is_lo;
                iface.is_virtual_bridge = is_virt;
                result.push_back(std::move(iface));
            }
        }
    }
#else
    struct ifaddrs* ifaddr = nullptr;
    if (::getifaddrs(&ifaddr) == 0 && ifaddr) {
        for (struct ifaddrs* ifa = ifaddr; ifa != nullptr; ifa = ifa->ifa_next) {
            if (!ifa->ifa_addr || ifa->ifa_addr->sa_family != AF_INET) continue;
            if ((ifa->ifa_flags & IFF_UP) == 0) continue;

            const auto* sin = reinterpret_cast<const struct sockaddr_in*>(ifa->ifa_addr);
            bool is_lo = ((ifa->ifa_flags & IFF_LOOPBACK) != 0);
            std::string ifname = ifa->ifa_name ? ifa->ifa_name : "";
            bool is_virt = (ifname.rfind("virbr", 0) == 0 ||
                            ifname.rfind("docker", 0) == 0 ||
                            ifname.rfind("br-", 0) == 0 ||
                            ifname.rfind("veth", 0) == 0 ||
                            ifname.rfind("cni", 0) == 0 ||
                            ifname.rfind("podman", 0) == 0 ||
                            ifname.rfind("vboxnet", 0) == 0 ||
                            ifname.rfind("vmnet", 0) == 0 ||
                            ifname.rfind("lxdbr", 0) == 0 ||
                            ifname.rfind("incusbr", 0) == 0 ||
                            ifname.rfind("waydroid", 0) == 0);

            std::string bcast = "255.255.255.255";
            if (!is_lo && (ifa->ifa_flags & IFF_BROADCAST) && ifa->ifa_broadaddr &&
                ifa->ifa_broadaddr->sa_family == AF_INET) {
                const auto* sb = reinterpret_cast<const struct sockaddr_in*>(ifa->ifa_broadaddr);
                bcast = ipv4_to_string(sb->sin_addr);
            } else if (!is_lo && ifa->ifa_netmask && ifa->ifa_netmask->sa_family == AF_INET) {
                const auto* sm = reinterpret_cast<const struct sockaddr_in*>(ifa->ifa_netmask);
                struct in_addr ba{};
                ba.s_addr = (sin->sin_addr.s_addr & sm->sin_addr.s_addr) | (~sm->sin_addr.s_addr);
                bcast = ipv4_to_string(ba);
            } else if (is_lo) {
                bcast = "127.0.0.1";
            }

            LocalIpv4Interface iface;
            iface.name              = std::move(ifname);
            iface.ip                = ipv4_to_string(sin->sin_addr);
            iface.broadcast_ip      = std::move(bcast);
            iface.is_loopback       = is_lo;
            iface.is_virtual_bridge = is_virt;
            result.push_back(std::move(iface));
        }
        ::freeifaddrs(ifaddr);
    }
#endif
    {
        auto& cache = ipv4_interface_cache();
        std::lock_guard<std::mutex> lk(cache.mtx);
        cache.entries    = result;
        cache.fetched_at = std::chrono::steady_clock::now();
        cache.valid      = true;
    }
    return result;
}

bool parse_host_port(const std::string& input, uint16_t default_port,
                     std::string& out_host, uint16_t& out_port) {
    size_t b = 0;
    size_t e = input.size();
    while (b < e && std::isspace(static_cast<unsigned char>(input[b]))) ++b;
    while (e > b && std::isspace(static_cast<unsigned char>(input[e - 1]))) --e;
    if (b >= e) return false;

    std::string s = input.substr(b, e - b);
    // Strip optional https:// or http:// prefix if user pasted a URL
    if (s.rfind("https://", 0) == 0) s.erase(0, 8);
    else if (s.rfind("http://", 0) == 0) s.erase(0, 7);
    size_t slash = s.find('/');
    if (slash != std::string::npos) s.erase(slash);

    out_port = default_port;
    if (!s.empty() && s.front() == '[') {
        size_t close_br = s.find(']');
        if (close_br == std::string::npos || close_br <= 1) return false;
        out_host = s.substr(1, close_br - 1);
        if (close_br + 1 < s.size()) {
            if (s[close_br + 1] != ':') return false;
            long p = std::strtol(s.c_str() + close_br + 2, nullptr, 10);
            if (p <= 0 || p > 65535) return false;
            out_port = static_cast<uint16_t>(p);
        }
        return !out_host.empty();
    }

    size_t colon = s.rfind(':');
    if (colon != std::string::npos && s.find(':') == colon) {
        out_host = s.substr(0, colon);
        std::string port_str = s.substr(colon + 1);
        if (port_str.empty()) return false;
        char* endp = nullptr;
        long p = std::strtol(port_str.c_str(), &endp, 10);
        if (!endp || *endp != '\0' || p <= 0 || p > 65535) return false;
        out_port = static_cast<uint16_t>(p);
    } else {
        out_host = s;
    }
    return !out_host.empty();
}

bool tcp_listen_ipv4(const std::string& bind_ip, uint16_t port,
                     NetSocket& out_listener, uint16_t& out_bound_port,
                     std::string* out_err) {
    ensure_network_initialized();
    out_listener.close();
    out_bound_port = 0;

    auto raw_s = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    NetSocket sock(from_native_sock(raw_s));
    if (!sock.valid()) {
        if (out_err) *out_err = "Failed to create TCP listener socket";
        return false;
    }

    if (port != 0) {
#ifdef _WIN32
        int excl = 1;
        ::setsockopt(to_native_sock(sock.raw()), SOL_SOCKET, SO_EXCLUSIVEADDRUSE,
                     reinterpret_cast<const char*>(&excl), sizeof(excl));
#else
        sock.set_reuseaddr(true);
#endif
    }
    sock.set_nonblocking(true);

    struct sockaddr_in sin{};
    sin.sin_family = AF_INET;
    sin.sin_port   = htons(port);
    if (bind_ip.empty() || bind_ip == "0.0.0.0") {
        sin.sin_addr.s_addr = htonl(INADDR_ANY);
    } else if (!parse_ipv4_literal(bind_ip, sin.sin_addr)) {
        if (out_err) *out_err = "Invalid bind IPv4 address: " + bind_ip;
        return false;
    }

    if (::bind(to_native_sock(sock.raw()), reinterpret_cast<const struct sockaddr*>(&sin), sizeof(sin)) != 0) {
        if (out_err) *out_err = "Failed to bind TCP port " + std::to_string(port);
        return false;
    }

    if (::listen(to_native_sock(sock.raw()), 32) != 0) {
        if (out_err) *out_err = "Failed to listen on TCP socket";
        return false;
    }

    struct sockaddr_in bound{};
#ifdef _WIN32
    int bound_len = sizeof(bound);
#else
    socklen_t bound_len = sizeof(bound);
#endif
    if (::getsockname(to_native_sock(sock.raw()), reinterpret_cast<struct sockaddr*>(&bound), &bound_len) == 0) {
        out_bound_port = ntohs(bound.sin_port);
    } else {
        out_bound_port = port;
    }

    out_listener = std::move(sock);
    return true;
}

bool tcp_accept(const NetSocket& listener, int timeout_ms,
                NetSocket& out_client, std::string& out_peer_ip, uint16_t& out_peer_port) {
    out_client.close();
    if (!listener.valid()) return false;

    int ready = listener.wait_ready(false, timeout_ms);
    if (ready <= 0) return false;

    struct sockaddr_in peer{};
#ifdef _WIN32
    int peer_len = sizeof(peer);
#else
    socklen_t peer_len = sizeof(peer);
#endif
    auto raw_c = ::accept(to_native_sock(listener.raw()),
                          reinterpret_cast<struct sockaddr*>(&peer), &peer_len);
    NetSocket client(from_native_sock(raw_c));
    if (!client.valid()) return false;

    client.set_nonblocking(false);
    client.set_nodelay(true);
    client.set_io_timeouts(5000);

    out_peer_ip   = ipv4_to_string(peer.sin_addr);
    out_peer_port = ntohs(peer.sin_port);
    out_client    = std::move(client);
    return true;
}

bool tcp_connect(const std::string& host, uint16_t port, int timeout_ms,
                 NetSocket& out_sock, std::string* out_resolved_ip,
                 std::string* out_err) {
    ensure_network_initialized();
    out_sock.close();
    if (host.empty() || port == 0) {
        if (out_err) *out_err = "Empty host or zero port";
        return false;
    }

    struct addrinfo hints{};
    hints.ai_family   = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;

    char port_str[16];
    std::snprintf(port_str, sizeof(port_str), "%u", static_cast<unsigned int>(port));

    struct addrinfo* res = nullptr;
    int gai_rc = ::getaddrinfo(host.c_str(), port_str, &hints, &res);
    if (gai_rc != 0 || !res) {
        if (out_err) *out_err = "Failed to resolve host: " + host;
        return false;
    }

    bool connected = false;
    bool timed_out = false;
    int  last_err  = 0;
    for (struct addrinfo* rp = res; rp != nullptr; rp = rp->ai_next) {
        auto raw_s = ::socket(rp->ai_family, rp->ai_socktype, rp->ai_protocol);
        NetSocket sock(from_native_sock(raw_s));
        if (!sock.valid()) continue;

        sock.set_nonblocking(true);
        sock.set_nodelay(true);

        int rc = ::connect(to_native_sock(sock.raw()), rp->ai_addr,
#ifdef _WIN32
                           static_cast<int>(rp->ai_addrlen)
#else
                           rp->ai_addrlen
#endif
        );

        bool in_progress = false;
        if (rc != 0) {
#ifdef _WIN32
            int werr = WSAGetLastError();
            in_progress = (werr == WSAEWOULDBLOCK || werr == WSAEINPROGRESS);
            if (!in_progress) last_err = werr;
#else
            in_progress = (errno == EINPROGRESS || errno == EWOULDBLOCK);
            if (!in_progress) last_err = errno;
#endif
        }

        if (rc == 0 || in_progress) {
            bool ok = (rc == 0);
            if (!ok) {
                int w = sock.wait_ready(true, timeout_ms);
                if (w > 0) {
                    int so_err = 0;
#ifdef _WIN32
                    int optlen = sizeof(so_err);
#else
                    socklen_t optlen = sizeof(so_err);
#endif
                    if (::getsockopt(to_native_sock(sock.raw()), SOL_SOCKET, SO_ERROR,
                                     reinterpret_cast<char*>(&so_err), &optlen) == 0) {
                        if (so_err == 0) ok = true;
                        else             last_err = so_err;
                    }
                } else if (w == 0) {
                    timed_out = true;
                }
            }
            if (ok) {
                sock.set_nonblocking(false);
                sock.set_io_timeouts(timeout_ms > 0 ? timeout_ms : 5000);
                if (out_resolved_ip && rp->ai_family == AF_INET) {
                    const auto* sin = reinterpret_cast<const struct sockaddr_in*>(rp->ai_addr);
                    *out_resolved_ip = ipv4_to_string(sin->sin_addr);
                }
                out_sock = std::move(sock);
                connected = true;
                break;
            }
        }
    }

    ::freeaddrinfo(res);
    if (!connected && out_err) {
        const std::string ep = host + ":" + std::to_string(port);
        bool refused = false;
        bool host_blocked = false;
#ifdef _WIN32
        refused      = (last_err == WSAECONNREFUSED);
        host_blocked = (last_err == WSAEHOSTUNREACH || last_err == WSAENETUNREACH || last_err == WSAEACCES);
        if (last_err == WSAETIMEDOUT) timed_out = true;
#else
        refused      = (last_err == ECONNREFUSED);
        host_blocked = (last_err == EHOSTUNREACH || last_err == ENETUNREACH || last_err == EACCES || last_err == EPERM);
        if (last_err == ETIMEDOUT) timed_out = true;
#endif
        if (refused) {
            *out_err = "Connection refused by " + ep + " (peer LAN service closed or on a different port)";
        } else if (host_blocked) {
            *out_err = "Host unreachable or blocked by peer firewall (" + ep + " — allow TCP " + std::to_string(port) + " on peer)";
        } else if (timed_out) {
            *out_err = "Connection timed out (" + ep + " — check peer firewall allows inbound TCP " + std::to_string(port) + ")";
        } else {
            *out_err = "Connection timed out or refused (" + ep + ")";
        }
    }
    return connected;
}

int tcp_raw_send(intptr_t raw_fd, const unsigned char* buf, size_t len) noexcept {
    if (raw_fd == NetSocket::kInvalid) return MBEDTLS_ERR_NET_INVALID_CONTEXT;
    if (len == 0) return 0;
#ifdef _WIN32
    int chunk = (len > 0x7FFFFFFFu) ? 0x7FFFFFFF : static_cast<int>(len);
    int n = ::send(to_native_sock(raw_fd), reinterpret_cast<const char*>(buf), chunk, 0);
    if (n < 0) {
        int err = WSAGetLastError();
        if (err == WSAEWOULDBLOCK) return MBEDTLS_ERR_SSL_WANT_WRITE;
        if (err == WSAECONNRESET)  return MBEDTLS_ERR_NET_CONN_RESET;
        return MBEDTLS_ERR_NET_SEND_FAILED;
    }
    return n;
#else
    for (;;) {
        ssize_t n = ::send(to_native_sock(raw_fd), buf, len, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) return MBEDTLS_ERR_SSL_WANT_WRITE;
            if (errno == EPIPE || errno == ECONNRESET)   return MBEDTLS_ERR_NET_CONN_RESET;
            return MBEDTLS_ERR_NET_SEND_FAILED;
        }
        return static_cast<int>(n);
    }
#endif
}

int tcp_raw_recv(intptr_t raw_fd, unsigned char* buf, size_t len, int timeout_ms) noexcept {
    if (raw_fd == NetSocket::kInvalid) return MBEDTLS_ERR_NET_INVALID_CONTEXT;
    if (len == 0) return 0;
    if (timeout_ms > 0) {
        int ready = poll_single_fd(raw_fd, false, timeout_ms);
        if (ready == 0) return MBEDTLS_ERR_SSL_TIMEOUT;
        if (ready < 0)  return MBEDTLS_ERR_NET_POLL_FAILED;
    }
#ifdef _WIN32
    int chunk = (len > 0x7FFFFFFFu) ? 0x7FFFFFFF : static_cast<int>(len);
    int n = ::recv(to_native_sock(raw_fd), reinterpret_cast<char*>(buf), chunk, 0);
    if (n < 0) {
        int err = WSAGetLastError();
        if (err == WSAEWOULDBLOCK) return MBEDTLS_ERR_SSL_WANT_READ;
        if (err == WSAETIMEDOUT)   return MBEDTLS_ERR_SSL_TIMEOUT;
        if (err == WSAECONNRESET)  return MBEDTLS_ERR_NET_CONN_RESET;
        return MBEDTLS_ERR_NET_RECV_FAILED;
    }
    return n; // 0 = clean EOF
#else
    for (;;) {
        ssize_t n = ::recv(to_native_sock(raw_fd), buf, len, 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) return MBEDTLS_ERR_SSL_WANT_READ;
            return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
        }
        return static_cast<int>(n);
    }
#endif
}

void tcp_shutdown_both(intptr_t raw_fd) noexcept {
    if (raw_fd == NetSocket::kInvalid) return;
#ifdef _WIN32
    ::shutdown(to_native_sock(raw_fd), SD_BOTH);
#else
    ::shutdown(to_native_sock(raw_fd), SHUT_RDWR);
#endif
}

bool udp_open_discovery(uint16_t bind_port, const std::string& multicast_group,
                        NetSocket& out_sock, uint16_t* out_bound_port,
                        std::string* out_err) {
    ensure_network_initialized();
    out_sock.close();

    auto raw_s = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    NetSocket sock(from_native_sock(raw_s));
    if (!sock.valid()) {
        if (out_err) *out_err = "Failed to create UDP discovery socket";
        return false;
    }

    sock.set_reuseaddr(true);
#ifdef SO_REUSEPORT
    {
        int one = 1;
        ::setsockopt(to_native_sock(sock.raw()), SOL_SOCKET, SO_REUSEPORT,
                     reinterpret_cast<const char*>(&one), sizeof(one));
    }
#endif
    {
        int bcast = 1;
        ::setsockopt(to_native_sock(sock.raw()), SOL_SOCKET, SO_BROADCAST,
                     reinterpret_cast<const char*>(&bcast), sizeof(bcast));
    }
    sock.set_nonblocking(true);

    struct sockaddr_in sin{};
    sin.sin_family      = AF_INET;
    sin.sin_port        = htons(bind_port);
    sin.sin_addr.s_addr = htonl(INADDR_ANY);

    if (::bind(to_native_sock(sock.raw()), reinterpret_cast<const struct sockaddr*>(&sin), sizeof(sin)) != 0) {
        if (out_err) *out_err = "Failed to bind UDP discovery port " + std::to_string(bind_port);
        return false;
    }

    if (!multicast_group.empty()) {
        udp_join_multicast_all_interfaces(sock, multicast_group);
        unsigned char ttl = 2;
        ::setsockopt(to_native_sock(sock.raw()), IPPROTO_IP, IP_MULTICAST_TTL,
                     reinterpret_cast<const char*>(&ttl), sizeof(ttl));
        unsigned char loop = 1;
        ::setsockopt(to_native_sock(sock.raw()), IPPROTO_IP, IP_MULTICAST_LOOP,
                     reinterpret_cast<const char*>(&loop), sizeof(loop));
    }

    if (out_bound_port) {
        struct sockaddr_in bound{};
#ifdef _WIN32
        int blen = sizeof(bound);
#else
        socklen_t blen = sizeof(bound);
#endif
        if (::getsockname(to_native_sock(sock.raw()), reinterpret_cast<struct sockaddr*>(&bound), &blen) == 0) {
            *out_bound_port = ntohs(bound.sin_port);
        } else {
            *out_bound_port = bind_port;
        }
    }

    out_sock = std::move(sock);
    return true;
}

void udp_join_multicast_all_interfaces(const NetSocket& sock,
                                       const std::string& multicast_group) noexcept {
    if (!sock.valid() || multicast_group.empty()) return;
    struct in_addr maddr{};
    if (!parse_ipv4_literal(multicast_group, maddr)) return;

    // 1. Default route interface membership
    {
        struct ip_mreq mreq{};
        mreq.imr_multiaddr        = maddr;
        mreq.imr_interface.s_addr = htonl(INADDR_ANY);
        ::setsockopt(to_native_sock(sock.raw()), IPPROTO_IP, IP_ADD_MEMBERSHIP,
                     reinterpret_cast<const char*>(&mreq), sizeof(mreq));
    }

    // 2. Explicit membership on every UP IPv4 interface so virtual bridges (virbr0/VMware/VPN)
    //    never prevent physical LAN Ethernet/Wi-Fi adapters from receiving multicast beacons!
    for (const auto& iface : list_local_ipv4_interfaces()) {
        if (iface.is_loopback || iface.ip.empty()) continue;
        struct ip_mreq mreq{};
        mreq.imr_multiaddr = maddr;
        if (parse_ipv4_literal(iface.ip, mreq.imr_interface)) {
            ::setsockopt(to_native_sock(sock.raw()), IPPROTO_IP, IP_ADD_MEMBERSHIP,
                         reinterpret_cast<const char*>(&mreq), sizeof(mreq));
        }
    }
}

void udp_send_multicast_all_interfaces(const NetSocket& sock,
                                       const std::string& multicast_group,
                                       uint16_t port,
                                       const void* data,
                                       size_t len) noexcept {
    if (!sock.valid() || multicast_group.empty() || !data || len == 0 || port == 0) return;

    bool sent_any_iface = false;
    for (const auto& iface : list_local_ipv4_interfaces()) {
        if (iface.is_loopback || iface.ip.empty()) continue;
        struct in_addr if_addr{};
        if (!parse_ipv4_literal(iface.ip, if_addr)) continue;
        if (::setsockopt(to_native_sock(sock.raw()), IPPROTO_IP, IP_MULTICAST_IF,
                         reinterpret_cast<const char*>(&if_addr), sizeof(if_addr)) == 0) {
            udp_send_to(sock, multicast_group, port, data, len);
            sent_any_iface = true;
        }
    }

    // Restore default multicast interface (`INADDR_ANY`)
    struct in_addr any_addr{};
    any_addr.s_addr = htonl(INADDR_ANY);
    ::setsockopt(to_native_sock(sock.raw()), IPPROTO_IP, IP_MULTICAST_IF,
                 reinterpret_cast<const char*>(&any_addr), sizeof(any_addr));

    if (!sent_any_iface) {
        udp_send_to(sock, multicast_group, port, data, len);
    }
}

bool udp_send_to(const NetSocket& sock, const std::string& ip, uint16_t port,
                 const void* data, size_t len) noexcept {
    if (!sock.valid() || !data || len == 0 || port == 0) return false;
    struct sockaddr_in dst{};
    dst.sin_family = AF_INET;
    dst.sin_port   = htons(port);
    if (!parse_ipv4_literal(ip, dst.sin_addr)) return false;

#ifdef _WIN32
    int sent = ::sendto(to_native_sock(sock.raw()), reinterpret_cast<const char*>(data),
                        static_cast<int>(len), 0,
                        reinterpret_cast<const struct sockaddr*>(&dst), sizeof(dst));
    return sent == static_cast<int>(len);
#else
    ssize_t sent = ::sendto(to_native_sock(sock.raw()), data, len, MSG_NOSIGNAL,
                            reinterpret_cast<const struct sockaddr*>(&dst), sizeof(dst));
    return sent == static_cast<ssize_t>(len);
#endif
}

int udp_recv_from(const NetSocket& sock, int timeout_ms,
                  void* buf, size_t buf_cap,
                  std::string& out_sender_ip, uint16_t& out_sender_port) noexcept {
    if (!sock.valid() || !buf || buf_cap == 0) return -1;
    if (timeout_ms >= 0) {
        int ready = sock.wait_ready(false, timeout_ms);
        if (ready <= 0) return ready;
    }

    struct sockaddr_in src{};
#ifdef _WIN32
    int slen = sizeof(src);
    int n = ::recvfrom(to_native_sock(sock.raw()), reinterpret_cast<char*>(buf),
                       static_cast<int>(buf_cap), 0,
                       reinterpret_cast<struct sockaddr*>(&src), &slen);
    if (n < 0) {
        int err = WSAGetLastError();
        if (err == WSAEWOULDBLOCK || err == WSAECONNRESET) return 0;
        return -1;
    }
#else
    socklen_t slen = sizeof(src);
    ssize_t n = ::recvfrom(to_native_sock(sock.raw()), buf, buf_cap, 0,
                           reinterpret_cast<struct sockaddr*>(&src), &slen);
    if (n < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) return 0;
        return -1;
    }
#endif
    out_sender_ip   = ipv4_to_string(src.sin_addr);
    out_sender_port = ntohs(src.sin_port);
    return static_cast<int>(n);
}

} // namespace xcm::net
