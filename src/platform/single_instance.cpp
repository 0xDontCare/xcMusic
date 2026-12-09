#include "platform/single_instance.hpp"

#include "platform/platform_fs.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>

#ifdef _WIN32
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif
#ifndef WINVER
#define WINVER 0x0601
#endif
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <poll.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#include <xxhash.h>
#endif

namespace xcm {

namespace {

constexpr size_t kMaxIpcPayloadBytes = 64 * 1024;
constexpr size_t kMaxForwardedPaths  = 512;

std::string sanitize_instance_id(const std::string& raw) {
    std::string out;
    out.reserve(std::min<size_t>(raw.size(), 48));
    for (unsigned char c : raw) {
        if (std::isalnum(c) || c == '_' || c == '-') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('_');
        }
        if (out.size() >= 48) break;
    }
    if (out.empty()) out = "xcMusic";
    return out;
}

std::string encode_ipc_payload(InstanceMode requester_mode,
                               const std::vector<std::string>& launch_paths) {
    std::string out;
    out.reserve(64 + launch_paths.size() * 64);
    out += "XCM1\n";
    if (requester_mode == InstanceMode::Headless) {
        out += "HEADLESS_PROBE\nEND\n";
        return out;
    }
    out += "ACTIVATE\n";
    size_t count = 0;
    for (const std::string& p : launch_paths) {
        if (p.empty() || count >= kMaxForwardedPaths) continue;
        const std::string hdr = "P " + std::to_string(p.size()) + "\n";
        if (out.size() + hdr.size() + p.size() + 8 > kMaxIpcPayloadBytes) {
            break;
        }
        out += hdr;
        out += p;
        out.push_back('\n');
        ++count;
    }
    out += "END\n";
    return out;
}

bool decode_ipc_payload(const std::string& raw,
                        SingleInstanceMessage& out_msg,
                        bool& out_is_headless_probe) {
    out_msg = SingleInstanceMessage{};
    out_msg.activate_window = false;
    out_is_headless_probe   = false;

    size_t pos = 0;
    auto read_line = [&](std::string& line) -> bool {
        if (pos >= raw.size()) return false;
        size_t nl = raw.find('\n', pos);
        if (nl == std::string::npos) {
            line = raw.substr(pos);
            pos  = raw.size();
        } else {
            line = raw.substr(pos, nl - pos);
            pos  = nl + 1;
        }
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        return true;
    };

    std::string header;
    if (!read_line(header) || header != "XCM1") {
        return false;
    }

    std::string line;
    while (read_line(line)) {
        if (line == "END") {
            return true;
        }
        if (line == "HEADLESS_PROBE") {
            out_is_headless_probe = true;
            continue;
        }
        if (line == "ACTIVATE") {
            out_msg.activate_window = true;
            continue;
        }
        if (line.size() >= 3 && line[0] == 'P' && line[1] == ' ') {
            char* end_p = nullptr;
            unsigned long long len = std::strtoull(line.c_str() + 2, &end_p, 10);
            if (end_p == line.c_str() + 2 || *end_p != '\0' ||
                len > kMaxIpcPayloadBytes || pos + static_cast<size_t>(len) > raw.size()) {
                return false;
            }
            std::string path = raw.substr(pos, static_cast<size_t>(len));
            pos += static_cast<size_t>(len);
            if (pos < raw.size() && raw[pos] == '\n') {
                ++pos;
            }
            if (!path.empty() && out_msg.launch_paths.size() < kMaxForwardedPaths) {
                out_msg.launch_paths.push_back(std::move(path));
            }
        }
    }
    return false;
}

bool has_complete_ipc_frame(const std::string& raw) {
    SingleInstanceMessage dummy{};
    bool probe = false;
    return decode_ipc_payload(raw, dummy, probe);
}

SecondaryHandshakeResult parse_ipc_reply(const std::string& raw_reply) {
    SecondaryHandshakeResult res{};
    std::string line = raw_reply;
    const size_t nl = line.find('\n');
    if (nl != std::string::npos) line.resize(nl);
    if (!line.empty() && line.back() == '\r') line.pop_back();

    if (line.rfind("OK", 0) == 0) {
        res.status = SecondaryHandshakeStatus::ForwardedToGui;
    } else if (line == "BUSY GUI") {
        res.status = SecondaryHandshakeStatus::BusyGui;
    } else if (line == "BUSY HEADLESS") {
        res.status = SecondaryHandshakeStatus::BusyHeadless;
    } else if (line.rfind("HANDOFF ", 0) == 0) {
        res.status       = SecondaryHandshakeStatus::HandoffFromHeadless;
        res.handoff_json = line.substr(8);
    } else {
        res.status = SecondaryHandshakeStatus::IpcFailed;
    }
    return res;
}

#ifdef _WIN32

std::wstring build_win_mutex_name(const std::string& instance_id) {
    return utf8_to_wide("Local\\xcMusic_SingleInstance_" + sanitize_instance_id(instance_id));
}

std::wstring build_win_pipe_name(const std::string& instance_id) {
    DWORD sess_id = 0;
    ProcessIdToSessionId(GetCurrentProcessId(), &sess_id);
    const std::string name = "\\\\.\\pipe\\xcMusic_IPC_s" +
                             std::to_string(static_cast<unsigned long>(sess_id)) + "_" +
                             sanitize_instance_id(instance_id);
    return utf8_to_wide(name);
}

#else

void compute_linux_paths(const std::string& instance_id,
                         std::string& out_dir,
                         std::string& out_lock_path,
                         std::string& out_sock_path) {
    const std::string sid = sanitize_instance_id(instance_id);
    const unsigned long uid = static_cast<unsigned long>(::geteuid());

    std::string base_dir;
    if (const char* xdg_rt = std::getenv("XDG_RUNTIME_DIR"); xdg_rt && xdg_rt[0] != '\0') {
        std::error_code ec;
        if (std::filesystem::is_directory(xdg_rt, ec) && ::access(xdg_rt, W_OK | X_OK) == 0) {
            base_dir = std::string(xdg_rt) + "/xcMusic";
        }
    }
    if (base_dir.empty()) {
        base_dir = "/tmp/xcMusic-" + std::to_string(uid);
    }

    std::string sock_cand = base_dir + "/" + sid + ".sock";
    if (sock_cand.size() >= sizeof(sockaddr_un::sun_path) - 2) {
        char short_buf[64];
        const uint32_t h = XXH32(sid.data(), sid.size(), 0x58434D31U);
        std::snprintf(short_buf, sizeof(short_buf), "/tmp/xcm-%lu-%08x", uid, h);
        out_dir       = "/tmp";
        out_lock_path = std::string(short_buf) + ".lock";
        out_sock_path = std::string(short_buf) + ".sock";
        return;
    }

    out_dir       = base_dir;
    out_lock_path = base_dir + "/" + sid + ".lock";
    out_sock_path = std::move(sock_cand);
}

bool send_all_unix(int fd, const char* data, size_t len, int timeout_ms) {
    size_t sent = 0;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (sent < len) {
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) return false;
        const int rem = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count());
        pollfd pfd{};
        pfd.fd     = fd;
        pfd.events = POLLOUT;
        int pr = ::poll(&pfd, 1, std::max(1, rem));
        if (pr <= 0) {
            if (pr < 0 && errno == EINTR) continue;
            return false;
        }
        int flags = 0;
#ifdef MSG_NOSIGNAL
        flags = MSG_NOSIGNAL;
#endif
        ssize_t n = ::send(fd, data + sent, len - sent, flags);
        if (n > 0) {
            sent += static_cast<size_t>(n);
        } else if (n < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)) {
            continue;
        } else {
            return false;
        }
    }
    return true;
}

#endif

} // namespace

SingleInstanceGuard::~SingleInstanceGuard() {
    release();
}

void SingleInstanceGuard::set_handoff_callback(HandoffCallback cb) {
    std::lock_guard<std::mutex> lock(handoff_mutex_);
    handoff_cb_ = std::move(cb);
}

std::string SingleInstanceGuard::handle_incoming_payload(const std::string& raw_payload) {
    SingleInstanceMessage msg{};
    bool is_headless_probe = false;
    if (!decode_ipc_payload(raw_payload, msg, is_headless_probe)) {
        return "ERR\n";
    }

    const auto primary_mode = static_cast<InstanceMode>(mode_.load(std::memory_order_acquire));
    if (is_headless_probe) {
        return (primary_mode == InstanceMode::Headless) ? "BUSY HEADLESS\n" : "BUSY GUI\n";
    }

    if (primary_mode == InstanceMode::Headless) {
        HandoffCallback cb;
        {
            std::lock_guard<std::mutex> lock(handoff_mutex_);
            cb = handoff_cb_;
        }
        std::string json = cb ? cb() : "{}";
        for (char& c : json) {
            if (c == '\r' || c == '\n') c = ' ';
        }
        return "HANDOFF " + json + "\n";
    }

    {
        std::lock_guard<std::mutex> lock(msg_mutex_);
        pending_messages_.push_back(std::move(msg));
    }
    return "OK\n";
}

bool SingleInstanceGuard::forward_to_primary(const std::vector<std::string>& launch_paths,
                                             const std::string& instance_id,
                                             int timeout_ms) {
    const auto res = connect_to_primary(InstanceMode::Gui, launch_paths, instance_id, timeout_ms);
    return res.status == SecondaryHandshakeStatus::ForwardedToGui;
}

std::vector<SingleInstanceMessage> SingleInstanceGuard::poll_messages() {
    std::lock_guard<std::mutex> lock(msg_mutex_);
    std::vector<SingleInstanceMessage> out;
    out.swap(pending_messages_);
    return out;
}

#ifdef _WIN32

bool SingleInstanceGuard::try_acquire_primary(const std::string& instance_id,
                                              InstanceMode mode) {
    release();

    instance_id_ = instance_id.empty() ? "xcMusic" : instance_id;
    mode_.store(static_cast<uint8_t>(mode), std::memory_order_release);
    const std::wstring wmutex = build_win_mutex_name(instance_id_);
    HANDLE h_mtx = CreateMutexW(nullptr, FALSE, wmutex.c_str());
    if (!h_mtx) {
        return false;
    }
    const DWORD last_err = GetLastError();
    if (last_err == ERROR_ALREADY_EXISTS) {
        CloseHandle(h_mtx);
        return false;
    }

    HANDLE h_stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!h_stop) {
        CloseHandle(h_mtx);
        return false;
    }

    pipe_name_ = build_win_pipe_name(instance_id_);
    HANDLE h_init_pipe = CreateNamedPipeW(
        pipe_name_.c_str(),
        PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
        4,
        65536,
        65536,
        0,
        nullptr);

    mutex_handle_        = h_mtx;
    stop_event_          = h_stop;
    initial_pipe_handle_ = (h_init_pipe != INVALID_HANDLE_VALUE) ? h_init_pipe : nullptr;
    stop_requested_.store(false, std::memory_order_release);
    is_primary_.store(true, std::memory_order_release);
    listener_thread_ = std::thread(&SingleInstanceGuard::listener_loop, this);
    return true;
}

void SingleInstanceGuard::listener_loop() {
    HANDLE h_stop = static_cast<HANDLE>(stop_event_);
    HANDLE h_precreated = static_cast<HANDLE>(initial_pipe_handle_);
    initial_pipe_handle_ = nullptr;

    while (!stop_requested_.load(std::memory_order_acquire)) {
        HANDLE h_pipe = INVALID_HANDLE_VALUE;
        if (h_precreated != nullptr && h_precreated != INVALID_HANDLE_VALUE) {
            h_pipe = h_precreated;
            h_precreated = nullptr;
        } else {
            h_pipe = CreateNamedPipeW(
                pipe_name_.c_str(),
                PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
                PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
                4,
                65536,
                65536,
                0,
                nullptr);
        }
        if (h_pipe == INVALID_HANDLE_VALUE) {
            if (WaitForSingleObject(h_stop, 50) == WAIT_OBJECT_0) break;
            continue;
        }

        HANDLE h_io_ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!h_io_ev) {
            CloseHandle(h_pipe);
            break;
        }

        OVERLAPPED ov{};
        ov.hEvent = h_io_ev;
        BOOL connected = ConnectNamedPipe(h_pipe, &ov);
        if (!connected) {
            const DWORD err = GetLastError();
            if (err == ERROR_IO_PENDING) {
                HANDLE wait_handles[2] = {h_stop, h_io_ev};
                DWORD wr = WaitForMultipleObjects(2, wait_handles, FALSE, INFINITE);
                if (wr == WAIT_OBJECT_0) {
                    CancelIoEx(h_pipe, &ov);
                    DWORD dummy = 0;
                    GetOverlappedResult(h_pipe, &ov, &dummy, TRUE);
                    CloseHandle(h_io_ev);
                    CloseHandle(h_pipe);
                    break;
                }
                DWORD dummy = 0;
                connected = (wr == WAIT_OBJECT_0 + 1) && GetOverlappedResult(h_pipe, &ov, &dummy, FALSE);
            } else if (err == ERROR_PIPE_CONNECTED) {
                connected = TRUE;
            }
        }

        if (connected && !stop_requested_.load(std::memory_order_acquire)) {
            std::string payload;
            payload.reserve(512);
            char buf[2048];
            const auto read_deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(800);

            while (payload.size() < kMaxIpcPayloadBytes) {
                ResetEvent(h_io_ev);
                OVERLAPPED rov{};
                rov.hEvent = h_io_ev;
                DWORD nread = 0;
                BOOL ok = ReadFile(h_pipe, buf, sizeof(buf), &nread, &rov);
                if (!ok) {
                    const DWORD rerr = GetLastError();
                    if (rerr == ERROR_IO_PENDING) {
                        const auto now = std::chrono::steady_clock::now();
                        if (now >= read_deadline) {
                            CancelIoEx(h_pipe, &rov);
                            break;
                        }
                        DWORD rem = static_cast<DWORD>(
                            std::chrono::duration_cast<std::chrono::milliseconds>(read_deadline - now).count());
                        HANDLE rhandles[2] = {h_stop, h_io_ev};
                        DWORD wr = WaitForMultipleObjects(2, rhandles, FALSE, std::max<DWORD>(1, rem));
                        if (wr != WAIT_OBJECT_0 + 1) {
                            CancelIoEx(h_pipe, &rov);
                            break;
                        }
                        if (!GetOverlappedResult(h_pipe, &rov, &nread, FALSE)) {
                            break;
                        }
                    } else {
                        break;
                    }
                }
                if (nread == 0) break;
                payload.append(buf, static_cast<size_t>(nread));
                if (has_complete_ipc_frame(payload)) {
                    break;
                }
            }

            std::string reply = payload.empty() ? "ERR\n" : handle_incoming_payload(payload);

            size_t reply_off = 0;
            while (reply_off < reply.size()) {
                ResetEvent(h_io_ev);
                OVERLAPPED wov{};
                wov.hEvent = h_io_ev;
                DWORD nwritten = 0;
                const DWORD chunk = static_cast<DWORD>(reply.size() - reply_off);
                if (!WriteFile(h_pipe, reply.data() + reply_off, chunk, &nwritten, &wov)) {
                    if (GetLastError() == ERROR_IO_PENDING) {
                        if (WaitForSingleObject(h_io_ev, 1000) == WAIT_OBJECT_0 &&
                            GetOverlappedResult(h_pipe, &wov, &nwritten, FALSE)) {
                            // ok
                        } else {
                            CancelIoEx(h_pipe, &wov);
                            break;
                        }
                    } else {
                        break;
                    }
                }
                if (nwritten == 0) break;
                reply_off += static_cast<size_t>(nwritten);
            }
            FlushFileBuffers(h_pipe);
            DisconnectNamedPipe(h_pipe);
        }

        CloseHandle(h_io_ev);
        CloseHandle(h_pipe);
    }
}

SecondaryHandshakeResult SingleInstanceGuard::connect_to_primary(InstanceMode requester_mode,
                                                                 const std::vector<std::string>& launch_paths,
                                                                 const std::string& instance_id,
                                                                 int timeout_ms) {
    if (requester_mode == InstanceMode::Gui) {
        // Allow the existing primary window to take foreground focus cleanly on Windows 7+
        AllowSetForegroundWindow(ASFW_ANY);
    }

    const std::wstring wpipe = build_win_pipe_name(instance_id.empty() ? "xcMusic" : instance_id);
    const std::string payload = encode_ipc_payload(requester_mode, launch_paths);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(std::max(100, timeout_ms));

    HANDLE h_pipe = INVALID_HANDLE_VALUE;
    while (std::chrono::steady_clock::now() < deadline) {
        h_pipe = CreateFileW(
            wpipe.c_str(),
            GENERIC_READ | GENERIC_WRITE,
            0,
            nullptr,
            OPEN_EXISTING,
            0,
            nullptr);
        if (h_pipe != INVALID_HANDLE_VALUE) {
            break;
        }
        const DWORD err = GetLastError();
        if (err == ERROR_PIPE_BUSY) {
            WaitNamedPipeW(wpipe.c_str(), 100);
        } else {
            Sleep(25);
        }
    }
    if (h_pipe == INVALID_HANDLE_VALUE) {
        return SecondaryHandshakeResult{};
    }

    size_t total_written = 0;
    while (total_written < payload.size()) {
        DWORD chunk = 0;
        if (!WriteFile(h_pipe,
                       payload.data() + total_written,
                       static_cast<DWORD>(payload.size() - total_written),
                       &chunk,
                       nullptr) ||
            chunk == 0) {
            CloseHandle(h_pipe);
            return SecondaryHandshakeResult{};
        }
        total_written += static_cast<size_t>(chunk);
    }
    FlushFileBuffers(h_pipe);

    std::string reply;
    char rbuf[2048];
    while (reply.size() < kMaxIpcPayloadBytes) {
        DWORD nread = 0;
        if (!ReadFile(h_pipe, rbuf, sizeof(rbuf), &nread, nullptr) || nread == 0) {
            break;
        }
        reply.append(rbuf, static_cast<size_t>(nread));
        if (reply.find('\n') != std::string::npos) {
            break;
        }
    }
    CloseHandle(h_pipe);
    return parse_ipc_reply(reply);
}

void SingleInstanceGuard::release() {
    stop_requested_.store(true, std::memory_order_release);
    if (stop_event_) {
        SetEvent(static_cast<HANDLE>(stop_event_));
    }
    if (listener_thread_.joinable()) {
        listener_thread_.join();
    }
    if (stop_event_) {
        CloseHandle(static_cast<HANDLE>(stop_event_));
        stop_event_ = nullptr;
    }
    if (initial_pipe_handle_) {
        CloseHandle(static_cast<HANDLE>(initial_pipe_handle_));
        initial_pipe_handle_ = nullptr;
    }
    if (mutex_handle_) {
        CloseHandle(static_cast<HANDLE>(mutex_handle_));
        mutex_handle_ = nullptr;
    }
    is_primary_.store(false, std::memory_order_release);
    pipe_name_.clear();
}

#else

bool SingleInstanceGuard::try_acquire_primary(const std::string& instance_id,
                                              InstanceMode mode) {
    release();

    instance_id_ = instance_id.empty() ? "xcMusic" : instance_id;
    mode_.store(static_cast<uint8_t>(mode), std::memory_order_release);
    std::string dir_path;
    compute_linux_paths(instance_id_, dir_path, lock_path_, socket_path_);

    if (!dir_path.empty() && dir_path != "/tmp") {
        std::error_code ec;
        std::filesystem::create_directories(dir_path, ec);
        ::chmod(dir_path.c_str(), 0700);
    }

    lock_fd_ = ::open(lock_path_.c_str(), O_CREAT | O_RDWR | O_CLOEXEC, 0600);
    if (lock_fd_ < 0) {
        return false;
    }

    if (::flock(lock_fd_, LOCK_EX | LOCK_NB) != 0) {
        ::close(lock_fd_);
        lock_fd_ = -1;
        return false;
    }

    // We exclusively hold flock(): any leftover Unix socket file is guaranteed stale from a crash.
    ::unlink(socket_path_.c_str());

    listen_fd_ = ::socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (listen_fd_ < 0) {
        release();
        return false;
    }

    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    std::snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", socket_path_.c_str());
    if (::bind(listen_fd_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        release();
        return false;
    }
    ::chmod(socket_path_.c_str(), 0600);

    if (::listen(listen_fd_, 8) != 0) {
        release();
        return false;
    }

    if (::pipe(wake_pipe_) != 0) {
        release();
        return false;
    }
    for (int k = 0; k < 2; ++k) {
        int fl = ::fcntl(wake_pipe_[k], F_GETFL, 0);
        if (fl >= 0) ::fcntl(wake_pipe_[k], F_SETFL, fl | O_NONBLOCK);
        int fdfl = ::fcntl(wake_pipe_[k], F_GETFD, 0);
        if (fdfl >= 0) ::fcntl(wake_pipe_[k], F_SETFD, fdfl | FD_CLOEXEC);
    }

    stop_requested_.store(false, std::memory_order_release);
    is_primary_.store(true, std::memory_order_release);
    listener_thread_ = std::thread(&SingleInstanceGuard::listener_loop, this);
    return true;
}

void SingleInstanceGuard::listener_loop() {
    while (!stop_requested_.load(std::memory_order_acquire)) {
        pollfd pfds[2]{};
        pfds[0].fd     = listen_fd_;
        pfds[0].events = POLLIN;
        pfds[1].fd     = wake_pipe_[0];
        pfds[1].events = POLLIN;

        int pr = ::poll(pfds, 2, 500);
        if (pr <= 0) continue;

        if (pfds[1].revents & POLLIN) {
            char drain[32];
            while (::read(wake_pipe_[0], drain, sizeof(drain)) > 0) {}
            if (stop_requested_.load(std::memory_order_acquire)) break;
        }

        if (!(pfds[0].revents & POLLIN)) continue;

        while (!stop_requested_.load(std::memory_order_acquire)) {
            int cfd = ::accept(listen_fd_, nullptr, nullptr);
            if (cfd < 0) {
                if (errno == EINTR) continue;
                break;
            }
            int cfl = ::fcntl(cfd, F_GETFL, 0);
            if (cfl >= 0) ::fcntl(cfd, F_SETFL, cfl | O_NONBLOCK);
            int cfdfl = ::fcntl(cfd, F_GETFD, 0);
            if (cfdfl >= 0) ::fcntl(cfd, F_SETFD, cfdfl | FD_CLOEXEC);

            std::string payload;
            payload.reserve(512);
            char buf[2048];
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(800);

            while (payload.size() < kMaxIpcPayloadBytes && !stop_requested_.load(std::memory_order_acquire)) {
                const auto now = std::chrono::steady_clock::now();
                if (now >= deadline) break;
                int rem = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count());
                pollfd cpfd{};
                cpfd.fd     = cfd;
                cpfd.events = POLLIN;
                int cpr = ::poll(&cpfd, 1, std::max(1, rem));
                if (cpr <= 0) {
                    if (cpr < 0 && errno == EINTR) continue;
                    break;
                }
                ssize_t n = ::recv(cfd, buf, sizeof(buf), 0);
                if (n > 0) {
                    payload.append(buf, static_cast<size_t>(n));
                    if (has_complete_ipc_frame(payload)) {
                        break;
                    }
                } else if (n == 0) {
                    break;
                } else if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) {
                    continue;
                } else {
                    break;
                }
            }

            std::string reply = payload.empty() ? "ERR\n" : handle_incoming_payload(payload);
            (void)send_all_unix(cfd, reply.data(), reply.size(), 1500);
            ::close(cfd);
        }
    }
}

SecondaryHandshakeResult SingleInstanceGuard::connect_to_primary(InstanceMode requester_mode,
                                                                 const std::vector<std::string>& launch_paths,
                                                                 const std::string& instance_id,
                                                                 int timeout_ms) {
    std::string dir_path, lock_path, sock_path;
    compute_linux_paths(instance_id.empty() ? "xcMusic" : instance_id, dir_path, lock_path, sock_path);

    const std::string payload = encode_ipc_payload(requester_mode, launch_paths);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(std::max(100, timeout_ms));

    int fd = -1;
    while (std::chrono::steady_clock::now() < deadline) {
        fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
        if (fd < 0) return SecondaryHandshakeResult{};

        sockaddr_un addr{};
        addr.sun_family = AF_UNIX;
        std::snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", sock_path.c_str());

        if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0) {
            break;
        }
        if (errno == EINPROGRESS) {
            pollfd pfd{};
            pfd.fd     = fd;
            pfd.events = POLLOUT;
            if (::poll(&pfd, 1, 150) > 0) {
                int so_err = 0;
                socklen_t slen = sizeof(so_err);
                if (::getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &slen) == 0 && so_err == 0) {
                    break;
                }
            }
        }
        ::close(fd);
        fd = -1;
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    if (fd < 0) {
        return SecondaryHandshakeResult{};
    }

    const auto now = std::chrono::steady_clock::now();
    int rem_ms = std::max(200, static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count()));
    if (!send_all_unix(fd, payload.data(), payload.size(), rem_ms)) {
        ::close(fd);
        return SecondaryHandshakeResult{};
    }

    std::string reply;
    char rbuf[2048];
    while (reply.size() < kMaxIpcPayloadBytes) {
        const auto tnow = std::chrono::steady_clock::now();
        if (tnow >= deadline) break;
        const int rrem = std::max(1, static_cast<int>(
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - tnow).count()));
        pollfd rpfd{};
        rpfd.fd     = fd;
        rpfd.events = POLLIN;
        const int pr = ::poll(&rpfd, 1, rrem);
        if (pr <= 0) {
            if (pr < 0 && errno == EINTR) continue;
            break;
        }
        const ssize_t n = ::recv(fd, rbuf, sizeof(rbuf), 0);
        if (n > 0) {
            reply.append(rbuf, static_cast<size_t>(n));
            if (reply.find('\n') != std::string::npos) break;
        } else if (n == 0) {
            break;
        } else if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) {
            continue;
        } else {
            break;
        }
    }
    ::close(fd);
    return parse_ipc_reply(reply);
}

void SingleInstanceGuard::release() {
    stop_requested_.store(true, std::memory_order_release);
    if (wake_pipe_[1] >= 0) {
        const char b = 'W';
        ssize_t ignored = ::write(wake_pipe_[1], &b, 1);
        (void)ignored;
    }
    if (listener_thread_.joinable()) {
        listener_thread_.join();
    }
    if (wake_pipe_[0] >= 0) {
        ::close(wake_pipe_[0]);
        wake_pipe_[0] = -1;
    }
    if (wake_pipe_[1] >= 0) {
        ::close(wake_pipe_[1]);
        wake_pipe_[1] = -1;
    }
    if (listen_fd_ >= 0) {
        ::close(listen_fd_);
        listen_fd_ = -1;
    }
    if (is_primary_.load(std::memory_order_acquire) && !socket_path_.empty()) {
        ::unlink(socket_path_.c_str());
    }
    if (lock_fd_ >= 0) {
        ::flock(lock_fd_, LOCK_UN);
        ::close(lock_fd_);
        lock_fd_ = -1;
    }
    is_primary_.store(false, std::memory_order_release);
    socket_path_.clear();
    lock_path_.clear();
}

#endif

} // namespace xcm
