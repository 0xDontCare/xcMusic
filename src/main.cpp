#include "audio/audio_engine.hpp"
#include "core/app_paths.hpp"
#include "core/version.hpp"
#include "db/database.hpp"
#include "mpris/mpris_service.h"
#include "platform/platform_fs.hpp"
#include "platform/single_instance.hpp"
#include "ui/app_window.hpp"
#include "ui/theme_loader.hpp"

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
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
void attach_parent_console_if_needed() {
    // Only attach to interactive parent console when stdout is not already redirected
    // (preserves pipe/file redirection in automated test runners while avoiding console popup)
    HANDLE h_out = GetStdHandle(STD_OUTPUT_HANDLE);
    if (h_out == nullptr || h_out == INVALID_HANDLE_VALUE) {
        if (AttachConsole(ATTACH_PARENT_PROCESS)) {
            std::FILE* dummy = nullptr;
            dummy = std::freopen("CONOUT$", "w", stdout);
            dummy = std::freopen("CONOUT$", "w", stderr);
            (void)dummy;
        }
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
        "  -h, --help            Show this help message and exit\n"
        "  -v, --version         Print version information and exit\n"
        "  --portable            Store xcmusic.db alongside the executable instead of %s\n"
        "  --db-path <path>      Use an explicit SQLite database file path\n"
        "  --print-paths         Print resolved runtime paths (DB, bundled/user themes, license) and exit\n",
        XCMUSIC_VERSION_STRING, platform_desc, argv0, data_dir_label);
    std::fflush(stdout);
}

std::string find_license_path() {
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path exe_dir = xcm::fs_from_utf8(xcm::executable_directory());
    const fs::path candidates[] = {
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

    const xcm::ResolvedDbPath db_res = xcm::resolve_database_path(db_opts);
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

    // Enforce single running xcMusic instance per machine/user (Phase 19):
    // info-only CLI flags (--help, --version, --print-paths) already exited above.
    xcm::SingleInstanceGuard single_instance;
    if (!single_instance.try_acquire_primary("xcMusic")) {
        if (!xcm::SingleInstanceGuard::forward_to_primary(resolved_launch_paths, "xcMusic", 2500)) {
#ifdef _WIN32
            attach_parent_console_if_needed();
#endif
            std::fprintf(stderr, "[xcMusic] Another instance is already running (could not reach IPC endpoint).\n");
            return 0;
        }
        return 0;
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

    // Read persisted output backend & buffer latency before opening the hardware audio device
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
        !audio.start_device(initial_backend_idx, initial_latency_ms)) {
        db.close();
        single_instance.release();
        return 1;
    }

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
