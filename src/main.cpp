#include "audio/audio_engine.hpp"
#include "core/app_paths.hpp"
#include "core/version.hpp"
#include "db/database.hpp"
#include "mpris/mpris_service.h"
#include "ui/app_window.hpp"
#include "ui/theme_loader.hpp"

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

namespace {

void print_help(const char* argv0) {
    std::printf(
        "xcMusic %s — Native Linux/Wayland High-Density Music Player + Classical DSP AutoDJ\n"
        "Usage: %s [options] [audio_file_or_folder ...]\n\n"
        "Options:\n"
        "  -h, --help            Show this help message and exit\n"
        "  -v, --version         Print version information and exit\n"
        "  --portable            Store xcmusic.db alongside the executable instead of XDG_DATA_HOME\n"
        "  --db-path <path>      Use an explicit SQLite database file path\n"
        "  --print-paths         Print resolved runtime paths (DB, bundled/user themes, license) and exit\n",
        XCMUSIC_VERSION_STRING, argv0);
}

std::string find_license_path() {
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path exe_dir(xcm::executable_directory());
    const fs::path candidates[] = {
        exe_dir / "LICENSE.md",
        exe_dir.parent_path() / "LICENSE.md",
        fs::absolute("LICENSE.md", ec)
    };
    for (const auto& cand : candidates) {
        std::error_code cec;
        if (!cand.empty() && fs::is_regular_file(cand, cec)) {
            return fs::weakly_canonical(cand, cec).string();
        }
    }
    return {};
}

} // namespace

int main(int argc, char* argv[]) {
    xcm::DbPathOptions db_opts{};
    bool print_paths_only = false;
    std::vector<std::string> launch_paths;

    for (int i = 1; i < argc; ++i) {
        const char* arg = argv[i];
        if (std::strcmp(arg, "-h") == 0 || std::strcmp(arg, "--help") == 0) {
            print_help(argv[0]);
            return 0;
        }
        if (std::strcmp(arg, "-v") == 0 || std::strcmp(arg, "--version") == 0) {
            std::printf("xcMusic %s (%s)\n", XCMUSIC_VERSION_STRING, XCMUSIC_BUILD_DATE);
            return 0;
        }
        if (std::strcmp(arg, "--portable") == 0) {
            db_opts.portable_mode = true;
            continue;
        }
        if (std::strcmp(arg, "--print-paths") == 0) {
            print_paths_only = true;
            continue;
        }
        if (std::strcmp(arg, "--db-path") == 0) {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "[xcMusic] --db-path requires a file path argument.\n");
                return 2;
            }
            db_opts.explicit_db_path = argv[++i];
            continue;
        }
        if (std::strncmp(arg, "--db-path=", 10) == 0) {
            db_opts.explicit_db_path = arg + 10;
            continue;
        }
        if (arg[0] == '-') {
            std::fprintf(stderr, "[xcMusic] Unknown option: %s (try --help)\n", arg);
            return 2;
        }
        launch_paths.emplace_back(arg);
    }

    const xcm::ResolvedDbPath db_res = xcm::resolve_database_path(db_opts);
    if (db_res.db_path.empty()) {
        std::fprintf(stderr, "[xcMusic] Failed to resolve database path.\n");
        return 1;
    }

    if (print_paths_only) {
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
                                                      : (db_opts.portable_mode ? "portable" : "xdg"));
        std::printf("  Bundled themes : %s (%zu file(s) loaded, %zu total)\n",
                    xcm::ThemeRegistry::bundled_themes_dir().c_str(),
                    bundled_loaded,
                    themes.themes().size());
        std::printf("  User themes    : %s\n", xcm::ThemeRegistry::user_themes_dir().c_str());
        std::printf("  License file   : %s\n", lic_path.empty() ? "(not found)" : lic_path.c_str());
        return 0;
    }
    if (db_res.migrated_legacy && !db_res.migration_note.empty()) {
        std::printf("[xcMusic] %s\n", db_res.migration_note.c_str());
    }

    xcm::DatabaseManager db;
    if (!db.open(db_res.db_path)) {
        std::fprintf(stderr, "[xcMusic] Failed to open SQLite database at '%s'.\n", db_res.db_path.c_str());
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
        return 1;
    }

    xcm_mpris_service_t* mpris = xcm_mpris_create();

    xcm::AppWindow window;
    if (!window.init("xcMusic", 1360, 820, &audio, &db, mpris)) {
        xcm_mpris_destroy(mpris);
        return 1;
    }

    // Enqueue optional command-line files or directories and start playing the first added track
    if (!launch_paths.empty()) {
        namespace fs = std::filesystem;
        std::error_code ec;
        bool played_first = false;
        for (const std::string& p : launch_paths) {
            if (fs::is_directory(p, ec)) {
                const size_t before_sz = window.state().queue_track_indices.size();
                if (window.state().add_directory_to_queue(p) > 0 && !played_first) {
                    window.state().queue_jump_to(static_cast<int>(before_sz));
                    played_first = true;
                }
            } else if (fs::is_regular_file(p, ec)) {
                if (window.state().enqueue_external_file(p, !played_first) >= 0) {
                    played_first = true;
                }
            }
        }
    }

    const int rc = window.run_loop();
    xcm_mpris_destroy(mpris);
    return rc;
}
