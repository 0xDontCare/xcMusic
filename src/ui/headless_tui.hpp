#pragma once

#include "platform/single_instance.hpp"
#include "ui/ui_state.hpp"

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

namespace xcm {

class AudioEngine;
class DatabaseManager;

struct HeadlessOptions {
    bool                     auto_broadcast  = false; // --broadcast
    uint16_t                 radio_port      = 0;     // --radio-port <port>
    std::string              public_url;              // --public-url <url>
    bool                     force_no_audio  = false; // --no-audio
    bool                     non_interactive = false; // --non-interactive
    std::string              db_path;                 // Recorded for Headless -> GUI handoff
    std::vector<std::string> launch_paths;
};

struct HeadlessHandoffState {
    bool        valid               = false;
    std::string db_path;
    int         playback_status     = 0; // 0=Stopped, 1=Playing, 2=Paused
    double      elapsed_sec         = 0.0;
    int         active_queue_pos    = 0;
    uint64_t    active_track_id     = 0;
    std::string active_filepath;
    bool        shuffle_enabled     = false;
    int         repeat_mode         = 1;
    bool        autodj_enabled      = false;
    int         autodj_source_idx   = 0;
    bool        autodj_allow_fx     = true;
    bool        music_square_en     = false;
    float       ms_valence          = 0.50f;
    float       ms_arousal          = 0.50f;
    float       ms_sharpness        = 0.35f;
    bool        broadcast_active    = false;
    uint16_t    radio_port_override = 0;
    std::string radio_public_url;
    bool        mute_local_speakers = false;
    std::string radio_bind_address;
    uint16_t    radio_active_port   = 0;
    int         radio_bitrate_kbps  = 0;
    bool        radio_public_stream = true;
    int         radio_tls_mode      = 0;
};

// Serializes / parses live Headless -> GUI state transfer JSON
std::string          serialize_handoff_state(const HeadlessHandoffState& st);
HeadlessHandoffState parse_handoff_state(const std::string& json_str);
HeadlessHandoffState capture_handoff_state_from_ui(const UiState& state,
                                                   const std::string& db_path,
                                                   uint16_t radio_port_override = 0,
                                                   const std::string& radio_public_url = {});
void apply_handoff_state_to_ui(UiState& state, const HeadlessHandoffState& st);

/**
 * Cross-platform zero-dependency Headless Terminal / CMD Server Controller (Milestone N2.2).
 *
 *  - Linux:   POSIX termios + ANSI escape dashboard (with clean signal restore & non-TTY systemd daemon mode).
 *  - Windows: Native Win32 Console API (Windows 7 SP1+ cmd.exe / PowerShell compatible, zero VT100 requirement).
 *  - Supports single-key controls, inline user creation + Unicode/ASCII QR pairing display,
 *    user listing/revocation, and seamless Headless -> GUI state transfer over SingleInstanceGuard.
 */
class HeadlessTui {
public:
    HeadlessTui() = default;
    ~HeadlessTui() = default;

    // Runs the headless event loop until 'Q', SIGINT/SIGTERM/Ctrl+C, or GUI takeover handoff.
    // Returns 0 on graceful exit.
    int run(AudioEngine* audio,
            DatabaseManager* db,
            SingleInstanceGuard* single_instance,
            const HeadlessOptions& opts,
            std::atomic<bool>* external_stop = nullptr);

    // Pure string formatter exposed for unit testing dashboard content without a TTY
    static std::string format_dashboard_text(const UiState& state,
                                             int cols = 80,
                                             const std::string& status_banner = {});

    static bool is_stdin_stdout_tty();
};

} // namespace xcm
