#include "audio/audio_engine.hpp"
#include "core/app_paths.hpp"
#include "core/version.hpp"
#include "db/database.hpp"
#include "mpris/mpris_service.h"
#include "platform/platform_fs.hpp"
#include "platform/single_instance.hpp"
#include "ui/app_window.hpp"
#include "ui/headless_tui.hpp"
#include "ui/theme_loader.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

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
#include <shellapi.h>
#endif

namespace {

#ifdef _WIN32
bool is_redirected_win_handle(HANDLE h) noexcept {
    if (!h || h == INVALID_HANDLE_VALUE) return false;
    const DWORD ft = GetFileType(h);
    return (ft == FILE_TYPE_PIPE || ft == FILE_TYPE_DISK);
}

void attach_parent_console_if_needed(bool need_stdin = false, bool interactive_headless = false) {
    // Preserve redirected pipe/file handles (e.g. > file.log, CI harnesses, or xcMusic-cli.exe pipes).
    HANDLE h_out = GetStdHandle(STD_OUTPUT_HANDLE);
    HANDLE h_err = GetStdHandle(STD_ERROR_HANDLE);
    HANDLE h_in  = GetStdHandle(STD_INPUT_HANDLE);
    const bool out_redir = is_redirected_win_handle(h_out);
    const bool err_redir = is_redirected_win_handle(h_err);
    const bool in_redir  = is_redirected_win_handle(h_in);

    if (out_redir && (!need_stdin || in_redir)) {
        return;
    }

    if (GetConsoleWindow() == nullptr) {
        wchar_t cli_host[8] = {0};
        const DWORD env_n = GetEnvironmentVariableW(L"XCMUSIC_CLI_HOST", cli_host, 8);
        const bool from_cli_shim = (env_n == 1 && cli_host[0] == L'1');

        bool attached = false;
        if (interactive_headless && !from_cli_shim) {
            // Launched directly as SUBSYSTEM:WINDOWS `xcMusic.exe --headless` from cmd.exe/Explorer:
            // cmd.exe does NOT wait for GUI-subsystem processes and would fight over console keystrokes.
            // Allocate a dedicated console window so all interactive TUI controls work cleanly!
            attached = (AllocConsole() != 0);
            if (attached) {
                SetConsoleTitleW(L"xcMusic Headless Server");
            }
        } else {
            attached = (AttachConsole(ATTACH_PARENT_PROCESS) != 0);
            if (!attached && interactive_headless) {
                attached = (AllocConsole() != 0);
                if (attached) {
                    SetConsoleTitleW(L"xcMusic Headless Server");
                }
            }
        }
        if (!attached) {
            return;
        }
    }

    // Rebind Win32 standard handles and MinGW CRT stdio streams to the live attached console
    if (!out_redir || !err_redir) {
        HANDLE h_con_out = CreateFileW(L"CONOUT$",
                                       GENERIC_READ | GENERIC_WRITE,
                                       FILE_SHARE_READ | FILE_SHARE_WRITE,
                                       nullptr,
                                       OPEN_EXISTING,
                                       0,
                                       nullptr);
        if (h_con_out != INVALID_HANDLE_VALUE) {
            if (!out_redir) SetStdHandle(STD_OUTPUT_HANDLE, h_con_out);
            if (!err_redir) SetStdHandle(STD_ERROR_HANDLE, h_con_out);
        }
        std::FILE* dummy = nullptr;
        if (!out_redir) {
            dummy = std::freopen("CONOUT$", "w", stdout);
            std::setvbuf(stdout, nullptr, _IONBF, 0);
        }
        if (!err_redir) {
            dummy = std::freopen("CONOUT$", "w", stderr);
            std::setvbuf(stderr, nullptr, _IONBF, 0);
        }
        (void)dummy;
    }

    if (need_stdin && !in_redir) {
        HANDLE h_con_in = CreateFileW(L"CONIN$",
                                      GENERIC_READ | GENERIC_WRITE,
                                      FILE_SHARE_READ | FILE_SHARE_WRITE,
                                      nullptr,
                                      OPEN_EXISTING,
                                      0,
                                      nullptr);
        if (h_con_in != INVALID_HANDLE_VALUE) {
            SetStdHandle(STD_INPUT_HANDLE, h_con_in);
        }
        std::FILE* dummy = std::freopen("CONIN$", "r", stdin);
        (void)dummy;
    }
}
#endif

void print_help(const char* argv0) {
#ifdef _WIN32
    attach_parent_console_if_needed();
    const char* data_dir_label = "%LOCALAPPDATA%\\xcMusic";
    const char* platform_desc  = "Native Windows 7+ / Linux High-Density Music Player + Classical DSP AutoDJ";
#else
    const char* data_dir_label = "XDG_DATA_HOME";
    const char* platform_desc  = "Native Linux/Wayland High-Density Music Player + Classical DSP AutoDJ";
#endif
    std::printf(
        "xcMusic %s — %s\n"
        "Usage: %s [options] [audio_file_or_folder ...]\n\n"
        "Options:\n"
        "  -h, --help              Show this help message and exit\n"
        "  -v, --version           Print version information and exit\n"
        "  --portable              Store xcmusic.db alongside the executable instead of %s\n"
        "  --db-path <path>        Use an explicit SQLite database file path\n"
        "  --print-paths           Print resolved runtime paths (DB, bundled/user themes, license) and exit\n"
        "\nLive Radio & Headless Server Mode:\n"
        "  --headless              Run in terminal/CMD server mode without GUI/window initialization\n"
        "  --broadcast             Automatically start Live Ogg/Opus Radio broadcast on launch\n"
        "  --radio-port <port>     Override Live Radio & Companion API port (default: 42880)\n"
        "  --public-url <url>      External URL advertised in Web Listener & QR pairing codes\n"
        "  --no-audio              Use software-clocked Null Audio Sink (no local soundcard required)\n"
        "  --non-interactive       Force line-oriented daemon logging (auto-enabled when stdin is not a TTY)\n",
        XCMUSIC_VERSION_STRING, platform_desc, argv0, data_dir_label);
    std::fflush(stdout);
}

std::string find_license_path() {
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path exe_dir = xcm::fs_from_utf8(xcm::executable_directory());
    const fs::path candidates[] = {
        exe_dir / "LICENSE",
        exe_dir.parent_path() / "LICENSE",
        fs::absolute(xcm::fs_from_utf8("LICENSE"), ec),
        exe_dir / "LICENSE.md",
        exe_dir.parent_path() / "LICENSE.md",
        fs::absolute(xcm::fs_from_utf8("LICENSE.md"), ec)
    };
    for (const auto& cand : candidates) {
        std::error_code cec;
        if (!cand.empty() && fs::is_regular_file(cand, cec)) {
            fs::path canon = fs::weakly_canonical(cand, cec);
            return xcm::fs_to_utf8(cec ? cand : canon);
        }
    }
    return {};
}

bool parse_port_arg(const std::string& raw, uint16_t& out_port) {
    if (raw.empty()) return false;
    char* endp = nullptr;
    const long v = std::strtol(raw.c_str(), &endp, 10);
    if (!endp || *endp != '\0' || v < 1 || v > 65535) return false;
    out_port = static_cast<uint16_t>(v);
    return true;
}

} // namespace

int main(int argc, char* argv[]) {
    std::vector<std::string> utf8_args;
#ifdef _WIN32
    int wargc = 0;
    if (LPWSTR* wargv = CommandLineToArgvW(GetCommandLineW(), &wargc)) {
        utf8_args.reserve(static_cast<size_t>(wargc));
        for (int i = 0; i < wargc; ++i) {
            utf8_args.push_back(xcm::wide_to_utf8(wargv[i]));
        }
        LocalFree(wargv);
    }
#endif
    if (utf8_args.empty()) {
        utf8_args.reserve(static_cast<size_t>(std::max(0, argc)));
        for (int i = 0; i < argc; ++i) {
            utf8_args.emplace_back(argv[i] ? argv[i] : "");
        }
    }

    const char* prog_name = !utf8_args.empty() ? utf8_args[0].c_str() : "xcMusic";
    xcm::DbPathOptions db_opts{};
    bool print_paths_only = false;
    bool headless_mode    = false;
    xcm::HeadlessOptions headless_opts{};
    std::vector<std::string> launch_paths;

    for (size_t i = 1; i < utf8_args.size(); ++i) {
        const std::string& arg_str = utf8_args[i];
        const char* arg = arg_str.c_str();
        if (arg_str == "-h" || arg_str == "--help") {
            print_help(prog_name);
            return 0;
        }
        if (arg_str == "-v" || arg_str == "--version") {
#ifdef _WIN32
            attach_parent_console_if_needed();
#endif
            std::printf("xcMusic %s (%s)\n", XCMUSIC_VERSION_STRING, XCMUSIC_BUILD_DATE);
            std::fflush(stdout);
            return 0;
        }
        if (arg_str == "--portable") {
            db_opts.portable_mode = true;
            continue;
        }
        if (arg_str == "--print-paths") {
            print_paths_only = true;
            continue;
        }
        if (arg_str == "--headless") {
            headless_mode = true;
            continue;
        }
        if (arg_str == "--broadcast") {
            headless_opts.auto_broadcast = true;
            continue;
        }
        if (arg_str == "--no-audio") {
            headless_opts.force_no_audio = true;
            continue;
        }
        if (arg_str == "--non-interactive") {
            headless_opts.non_interactive = true;
            continue;
        }
        if (arg_str == "--radio-port") {
            if (i + 1 >= utf8_args.size() || !parse_port_arg(utf8_args[i + 1], headless_opts.radio_port)) {
#ifdef _WIN32
                attach_parent_console_if_needed();
#endif
                std::fprintf(stderr, "[xcMusic] --radio-port requires a valid TCP port (1..65535).\n");
                return 2;
            }
            ++i;
            continue;
        }
        if (std::strncmp(arg, "--radio-port=", 13) == 0) {
            if (!parse_port_arg(arg + 13, headless_opts.radio_port)) {
#ifdef _WIN32
                attach_parent_console_if_needed();
#endif
                std::fprintf(stderr, "[xcMusic] --radio-port requires a valid TCP port (1..65535).\n");
                return 2;
            }
            continue;
        }
        if (arg_str == "--public-url") {
            if (i + 1 >= utf8_args.size()) {
#ifdef _WIN32
                attach_parent_console_if_needed();
#endif
                std::fprintf(stderr, "[xcMusic] --public-url requires a URL argument.\n");
                return 2;
            }
            headless_opts.public_url = utf8_args[++i];
            continue;
        }
        if (std::strncmp(arg, "--public-url=", 13) == 0) {
            headless_opts.public_url = arg + 13;
            continue;
        }
        if (arg_str == "--db-path") {
            if (i + 1 >= utf8_args.size()) {
#ifdef _WIN32
                attach_parent_console_if_needed();
#endif
                std::fprintf(stderr, "[xcMusic] --db-path requires a file path argument.\n");
                return 2;
            }
            db_opts.explicit_db_path = utf8_args[++i];
            continue;
        }
        if (std::strncmp(arg, "--db-path=", 10) == 0) {
            db_opts.explicit_db_path = arg + 10;
            continue;
        }
        if (!arg_str.empty() && arg[0] == '-') {
#ifdef _WIN32
            attach_parent_console_if_needed();
#endif
            std::fprintf(stderr, "[xcMusic] Unknown option: %s (try --help)\n", arg);
            return 2;
        }
        launch_paths.push_back(arg_str);
    }

    xcm::ResolvedDbPath db_res = xcm::resolve_database_path(db_opts);
    if (db_res.db_path.empty()) {
        std::fprintf(stderr, "[xcMusic] Failed to resolve database path.\n");
        return 1;
    }

    if (print_paths_only) {
#ifdef _WIN32
        attach_parent_console_if_needed();
        const char* default_mode_tag = "appdata";
#else
        const char* default_mode_tag = "xdg";
#endif
        auto& themes = xcm::ThemeRegistry::instance();
        themes.reload();
        size_t bundled_loaded = 0;
        for (const auto& t : themes.themes()) {
            if (t.is_builtin && !t.source_path.empty()) {
                bundled_loaded++;
            }
        }
        const std::string lic_path = find_license_path();
        std::printf("xcMusic %s (%s)\n", XCMUSIC_VERSION_STRING, XCMUSIC_BUILD_DATE);
        std::printf("  Executable dir : %s\n", xcm::executable_directory().c_str());
        std::printf("  Database path  : %s (%s)\n",
                    db_res.db_path.c_str(),
                    !db_opts.explicit_db_path.empty() ? "explicit"
                                                      : (db_opts.portable_mode ? "portable" : default_mode_tag));
        std::printf("  Bundled themes : %s (%zu file(s) loaded, %zu total)\n",
                    xcm::ThemeRegistry::bundled_themes_dir().c_str(),
                    bundled_loaded,
                    themes.themes().size());
        std::printf("  User themes    : %s\n", xcm::ThemeRegistry::user_themes_dir().c_str());
        std::printf("  License file   : %s\n", lic_path.empty() ? "(not found)" : lic_path.c_str());
        std::fflush(stdout);
        return 0;
    }

    // Resolve relative CLI paths against this process's working directory before single-instance IPC handoff
    std::vector<std::string> resolved_launch_paths;
    resolved_launch_paths.reserve(launch_paths.size());
    {
        namespace fs = std::filesystem;
        for (const std::string& p : launch_paths) {
            std::error_code ec;
            fs::path fp = xcm::fs_from_utf8(p);
            if (!fp.empty()) {
                fs::path abs_fp = fs::absolute(fp, ec);
                resolved_launch_paths.push_back(xcm::fs_to_utf8(ec ? fp : abs_fp));
            }
        }
    }

    // =========================================================================
    // Single-Instance Arbitration & Seamless Headless -> GUI State Handoff
    // =========================================================================
    xcm::SingleInstanceGuard single_instance;
    xcm::HeadlessHandoffState transferred_state{};
    const xcm::InstanceMode requested_mode = headless_mode ? xcm::InstanceMode::Headless : xcm::InstanceMode::Gui;

    if (!single_instance.try_acquire_primary("xcMusic", requested_mode)) {
        const auto hs = xcm::SingleInstanceGuard::connect_to_primary(
            requested_mode, resolved_launch_paths, "xcMusic", 5000);

        if (headless_mode) {
#ifdef _WIN32
            attach_parent_console_if_needed();
#endif
            if (hs.status == xcm::SecondaryHandshakeStatus::BusyHeadless) {
                std::fprintf(stderr,
                             "[xcMusic] Error: Another headless xcMusic instance is already running. "
                             "Two headless instances cannot coexist.\n");
            } else if (hs.status == xcm::SecondaryHandshakeStatus::BusyGui) {
                std::fprintf(stderr,
                             "[xcMusic] Error: A desktop GUI xcMusic instance is already running. "
                             "Close it before starting headless mode.\n");
            } else {
                std::fprintf(stderr,
                             "[xcMusic] Error: Another xcMusic instance is already running.\n");
            }
            return 1;
        }

        // GUI launch against an existing primary instance:
        if (hs.status == xcm::SecondaryHandshakeStatus::ForwardedToGui) {
            return 0;
        }
        if (hs.status == xcm::SecondaryHandshakeStatus::HandoffFromHeadless) {
            transferred_state = xcm::parse_handoff_state(hs.handoff_json);
            // Wait cleanly for exiting headless instance to release OS lock, sockets, and SQLite handles
            bool acquired = false;
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(10000);
            while (std::chrono::steady_clock::now() < deadline) {
                if (single_instance.try_acquire_primary("xcMusic", xcm::InstanceMode::Gui)) {
                    acquired = true;
                    break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(30));
            }
            if (!acquired) {
                std::fprintf(stderr,
                             "[xcMusic] Timed out waiting for headless instance to release lock during GUI handoff.\n");
                return 1;
            }
            // Adopt headless DB path unless the user passed an explicit --db-path override
            // so queue, library, paired radio users, and broadcast settings stay 100% consistent.
            if (transferred_state.valid && !transferred_state.db_path.empty() &&
                db_opts.explicit_db_path.empty()) {
                db_res.db_path = transferred_state.db_path;
            }
        } else {
#ifdef _WIN32
            attach_parent_console_if_needed();
#endif
            std::fprintf(stderr, "[xcMusic] Another instance is already running (could not reach IPC endpoint).\n");
            return 0;
        }
    }

    if (db_res.migrated_legacy && !db_res.migration_note.empty()) {
        std::printf("[xcMusic] %s\n", db_res.migration_note.c_str());
    }

    xcm::DatabaseManager db;
    if (!db.open(db_res.db_path)) {
        std::fprintf(stderr, "[xcMusic] Failed to open SQLite database at '%s'.\n", db_res.db_path.c_str());
        single_instance.release();
        return 1;
    }

    // Read persisted output backend & buffer latency before opening the audio engine
    int initial_backend_idx = 0;
    int initial_latency_ms  = 12;
    {
        xcm::DbSessionState saved_sess{};
        if (db.load_session_state(saved_sess)) {
            initial_backend_idx = saved_sess.audio_backend_idx;
            initial_latency_ms  = saved_sess.buffer_latency_ms;
        }
    }

    xcm::AudioEngine audio;
    if (!audio.init_dsp_buffers(44100.0f) ||
        !audio.start_device(initial_backend_idx, initial_latency_ms, headless_opts.force_no_audio)) {
        db.close();
        single_instance.release();
        return 1;
    }

    // =========================================================================
    // Headless Terminal / CMD Server Mode (Milestone N2.2 — zero GUI/GPU init!)
    // =========================================================================
    if (headless_mode) {
#ifdef _WIN32
        attach_parent_console_if_needed(!headless_opts.non_interactive, !headless_opts.non_interactive);
#endif
        headless_opts.db_path      = db_res.db_path;
        headless_opts.launch_paths = std::move(resolved_launch_paths);

        xcm::HeadlessTui tui;
        const int rc = tui.run(&audio, &db, &single_instance, headless_opts);
        audio.shutdown();
        db.close();
        single_instance.release();
        return rc;
    }

    // =========================================================================
    // Desktop GUI Mode (Linux SDL3/Wayland or Windows 7+ Native Win32/Direct3D)
    // =========================================================================
    xcm_mpris_service_t* mpris = xcm_mpris_create();

    xcm::AppWindow window;
    if (!window.init("xcMusic", 1360, 820, &audio, &db, mpris)) {
        window.shutdown();
        xcm_mpris_destroy(mpris);
        audio.shutdown();
        db.close();
        single_instance.release();
        return 1;
    }
    window.set_single_instance(&single_instance);

    if (headless_opts.radio_port != 0 || !headless_opts.public_url.empty()) {
        window.state().radio_service.apply_cli_overrides(headless_opts.radio_port, headless_opts.public_url);
        window.state().sync_radio_ui_buffers_from_config();
    }

    if (transferred_state.valid) {
        xcm::apply_handoff_state_to_ui(window.state(), transferred_state);
    } else if (headless_opts.auto_broadcast) {
        std::string err;
        if (!window.state().radio_service.start_broadcast(&err)) {
            window.state().radio_ui_status_msg = "Broadcast startup failed: " + err;
        }
    }

    // Enqueue optional command-line files or directories and start playing the first added track
    window.enqueue_launch_paths(resolved_launch_paths);

    const int rc = window.run_loop();
    window.set_single_instance(nullptr);
    window.shutdown();
    xcm_mpris_destroy(mpris);
    audio.shutdown();
    db.close();
    single_instance.release();
    return rc;
}
