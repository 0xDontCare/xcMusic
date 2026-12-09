#pragma once

#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace xcm {

enum class InstanceMode : uint8_t {
    Gui      = 0,
    Headless = 1
};

enum class SecondaryHandshakeStatus : uint8_t {
    IpcFailed           = 0, // Could not reach primary IPC endpoint
    ForwardedToGui      = 1, // Primary is GUI -> paths forwarded & window activated
    HandoffFromHeadless = 2, // Primary was Headless -> transferred state JSON & shutting down
    BusyGui             = 3, // Primary is GUI (refusing secondary headless launch)
    BusyHeadless        = 4  // Primary is Headless (refusing secondary headless launch)
};

struct SecondaryHandshakeResult {
    SecondaryHandshakeStatus status = SecondaryHandshakeStatus::IpcFailed;
    std::string              handoff_json;
};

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

    using HandoffCallback = std::function<std::string()>;

    /**
     * Attempts to become the primary instance for `instance_id` (default: "xcMusic").
     * Returns true if acquired (starting the background IPC listener thread), or false
     * if another primary instance is already active.
     */
    bool try_acquire_primary(const std::string& instance_id = "xcMusic",
                             InstanceMode mode = InstanceMode::Gui);

    /**
     * Registers a callback invoked on a Headless primary when a GUI launch requests
     * state transfer & takeover. Must return a single-line JSON string representing
     * the flushed runtime state and initiate graceful headless shutdown.
     */
    void set_handoff_callback(HandoffCallback cb);

    /**
     * Connects to the active primary instance:
     *  - GUI requester -> GUI primary: forwards launch_paths & activates window (ForwardedToGui)
     *  - GUI requester -> Headless primary: requests state transfer & shutdown (HandoffFromHeadless)
     *  - Headless requester -> any primary: refuses coexistence (BusyGui / BusyHeadless)
     */
    static SecondaryHandshakeResult connect_to_primary(InstanceMode requester_mode,
                                                       const std::vector<std::string>& launch_paths,
                                                       const std::string& instance_id = "xcMusic",
                                                       int timeout_ms = 5000);

    /**
     * Legacy convenience wrapper forwarding launch_paths from a GUI secondary launch.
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
    void        listener_loop();
    std::string handle_incoming_payload(const std::string& raw_payload);

    std::string                        instance_id_;
    std::atomic<uint8_t>               mode_{static_cast<uint8_t>(InstanceMode::Gui)};
    std::atomic<bool>                  is_primary_{false};
    std::atomic<bool>                  stop_requested_{false};
    std::thread                        listener_thread_;
    std::mutex                         msg_mutex_;
    std::vector<SingleInstanceMessage> pending_messages_;
    std::mutex                         handoff_mutex_;
    HandoffCallback                    handoff_cb_;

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
