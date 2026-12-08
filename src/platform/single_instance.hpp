#pragma once

#include <atomic>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace xcm {

struct SingleInstanceMessage {
    bool                     activate_window = true;
    std::vector<std::string> launch_paths; // Resolved UTF-8 paths forwarded from a secondary launch
};

/**
 * Cross-platform single-instance lock + local IPC argument forwarder (Phase 19).
 *
 *  - Linux:   flock()-protected lockfile + AF_UNIX stream socket under
 *             $XDG_RUNTIME_DIR/xcMusic/ (fallback: /tmp/xcMusic-<uid>/).
 *  - Windows: Named Win32 mutex (Local\xcMusic_SingleInstance_<id>) + overlapped Named Pipe
 *             (\\.\pipe\xcMusic_IPC_s<session>_<id>), Windows 7 SP1+ compatible.
 */
class SingleInstanceGuard {
public:
    SingleInstanceGuard() = default;
    ~SingleInstanceGuard();

    SingleInstanceGuard(const SingleInstanceGuard&) = delete;
    SingleInstanceGuard& operator=(const SingleInstanceGuard&) = delete;

    /**
     * Attempts to become the primary instance for `instance_id` (default: "xcMusic").
     * Returns true if acquired (starting the background IPC listener thread), or false
     * if another primary instance is already active.
     */
    bool try_acquire_primary(const std::string& instance_id = "xcMusic");

    /**
     * Sends an activation request plus optional resolved UTF-8 file/folder launch paths
     * to the active primary instance for `instance_id`, waiting up to `timeout_ms` for ACK.
     */
    static bool forward_to_primary(const std::vector<std::string>& launch_paths,
                                   const std::string& instance_id = "xcMusic",
                                   int timeout_ms = 2000);

    /**
     * Drains all pending IPC messages received from secondary instances (non-blocking).
     */
    std::vector<SingleInstanceMessage> poll_messages();

    /**
     * Stops the IPC listener thread and releases OS lock/socket/pipe handles.
     */
    void release();

    bool is_primary() const noexcept { return is_primary_.load(std::memory_order_acquire); }

private:
    void listener_loop();
    void enqueue_payload(const std::string& raw_payload);

    std::string                        instance_id_;
    std::atomic<bool>                  is_primary_{false};
    std::atomic<bool>                  stop_requested_{false};
    std::thread                        listener_thread_;
    std::mutex                         msg_mutex_;
    std::vector<SingleInstanceMessage> pending_messages_;

#ifdef _WIN32
    void*        mutex_handle_        = nullptr; // HANDLE
    void*        stop_event_          = nullptr; // HANDLE (manual-reset)
    void*        initial_pipe_handle_ = nullptr; // HANDLE (pre-created before listener starts)
    std::wstring pipe_name_;
#else
    int         lock_fd_      = -1;
    int         listen_fd_    = -1;
    int         wake_pipe_[2] = {-1, -1};
    std::string lock_path_;
    std::string socket_path_;
#endif
};

} // namespace xcm
