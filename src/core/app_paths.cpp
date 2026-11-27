#include "core/app_paths.hpp"
#include "platform/platform_fs.hpp"

#include <cstdlib>
#include <filesystem>
#include <sqlite3.h>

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
#include <shlobj.h>
#else
#include <unistd.h>
#endif

namespace xcm {

namespace {

bool backup_sqlite_file_atomic(const std::filesystem::path& src_path,
                               const std::filesystem::path& dst_path,
                               std::string* out_error = nullptr) {
    namespace fs = std::filesystem;
    std::error_code ec;

    fs::path tmp_dst = dst_path;
    tmp_dst += ".migrating";
    fs::remove(tmp_dst, ec);

    const std::string src_u8 = fs_to_utf8(src_path);
    const std::string tmp_u8 = fs_to_utf8(tmp_dst);

    sqlite3* src_db = nullptr;
    if (sqlite3_open_v2(src_u8.c_str(), &src_db, SQLITE_OPEN_READONLY, nullptr) != SQLITE_OK) {
        if (out_error) {
            *out_error = src_db ? sqlite3_errmsg(src_db) : "Failed to open legacy database";
        }
        if (src_db) sqlite3_close(src_db);
        return false;
    }

    sqlite3* dst_db = nullptr;
    if (sqlite3_open_v2(tmp_u8.c_str(),
                        &dst_db,
                        SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE,
                        nullptr) != SQLITE_OK) {
        if (out_error) {
            *out_error = dst_db ? sqlite3_errmsg(dst_db) : "Failed to create migration target database";
        }
        if (dst_db) sqlite3_close(dst_db);
        sqlite3_close(src_db);
        fs::remove(tmp_dst, ec);
        return false;
    }

    bool ok = false;
    sqlite3_backup* backup = sqlite3_backup_init(dst_db, "main", src_db, "main");
    if (backup) {
        int rc = sqlite3_backup_step(backup, -1);
        int finish_rc = sqlite3_backup_finish(backup);
        ok = (rc == SQLITE_DONE && finish_rc == SQLITE_OK);
        if (!ok && out_error) {
            *out_error = sqlite3_errmsg(dst_db);
        }
    } else if (out_error) {
        *out_error = sqlite3_errmsg(dst_db);
    }

    sqlite3_close(dst_db);
    sqlite3_close(src_db);

    if (!ok) {
        fs::remove(tmp_dst, ec);
        return false;
    }

    fs::rename(tmp_dst, dst_path, ec);
    if (ec) {
        if (out_error) *out_error = ec.message();
        fs::remove(tmp_dst, ec);
        return false;
    }
    return true;
}

#ifdef _WIN32
std::filesystem::path resolve_win32_local_appdata_dir() {
    PWSTR known = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &known)) && known) {
        std::filesystem::path p(known);
        CoTaskMemFree(known);
        if (!p.empty()) return p;
    }
    if (const wchar_t* env_local = _wgetenv(L"LOCALAPPDATA"); env_local && env_local[0] != L'\0') {
        return std::filesystem::path(env_local);
    }
    if (const wchar_t* env_app = _wgetenv(L"APPDATA"); env_app && env_app[0] != L'\0') {
        return std::filesystem::path(env_app);
    }
    return {};
}
#endif

} // namespace

std::string executable_directory() {
    namespace fs = std::filesystem;
    std::error_code ec;
#ifdef _WIN32
    wchar_t wbuf[4096] = {0};
    DWORD len = GetModuleFileNameW(nullptr, wbuf, 4095);
    if (len > 0 && len < 4095) {
        fs::path exe_p = fs::weakly_canonical(fs::path(wbuf), ec);
        if (!ec && exe_p.has_parent_path()) {
            return fs_to_utf8(exe_p.parent_path());
        }
        return fs_to_utf8(fs::path(wbuf).parent_path());
    }
    return fs_to_utf8(fs::current_path(ec));
#else
    char buf[4096] = {0};
    ssize_t len = ::readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (len > 0) {
        buf[len] = '\0';
        fs::path exe_p = fs::weakly_canonical(fs::path(buf), ec);
        if (!ec && exe_p.has_parent_path()) {
            return exe_p.parent_path().string();
        }
        return fs::path(buf).parent_path().string();
    }
    return fs::current_path(ec).string();
#endif
}

ResolvedDbPath resolve_database_path(const DbPathOptions& opts) {
    namespace fs = std::filesystem;
    std::error_code ec;
    ResolvedDbPath res{};

    // 1. Explicit --db-path override (highest priority)
    if (!opts.explicit_db_path.empty()) {
        res.db_path = opts.explicit_db_path;
        if (res.db_path != ":memory:") {
            fs::path p = fs_from_utf8(res.db_path);
            if (p.has_parent_path()) {
                fs::create_directories(p.parent_path(), ec);
            }
        }
        return res;
    }

    // 2. Portable mode: store xcmusic.db alongside the executable
    if (opts.portable_mode) {
        fs::path base_dir = !opts.override_exe_dir.empty()
                                ? fs_from_utf8(opts.override_exe_dir)
                                : fs_from_utf8(executable_directory());
        fs::create_directories(base_dir, ec);
        res.db_path = fs_to_utf8(base_dir / "xcmusic.db");
        return res;
    }

    // 3. Default platform user-data directory:
    //    - Explicit test overrides (override_xdg_data_home / override_home) respected on all OSes
    //    - Windows 7+: %LOCALAPPDATA%\xcMusic\xcmusic.db
    //    - Linux/XDG:  $XDG_DATA_HOME/xcMusic/xcmusic.db -> $HOME/.local/share/xcMusic/xcmusic.db
    fs::path data_dir;
    if (!opts.override_xdg_data_home.empty()) {
        data_dir = fs_from_utf8(opts.override_xdg_data_home) / "xcMusic";
    } else if (!opts.override_home.empty()) {
        data_dir = fs_from_utf8(opts.override_home) / ".local" / "share" / "xcMusic";
    } else {
#ifdef _WIN32
        fs::path local_app = resolve_win32_local_appdata_dir();
        if (!local_app.empty()) {
            data_dir = local_app / L"xcMusic";
        } else {
            data_dir = !opts.override_cwd.empty() ? fs_from_utf8(opts.override_cwd) : fs::current_path(ec);
        }
#else
        std::string xdg_val;
        if (const char* env_xdg = std::getenv("XDG_DATA_HOME"); env_xdg && env_xdg[0] != '\0') {
            xdg_val = env_xdg;
        }
        if (!xdg_val.empty()) {
            data_dir = fs::path(xdg_val) / "xcMusic";
        } else if (const char* env_home = std::getenv("HOME"); env_home && env_home[0] != '\0') {
            data_dir = fs::path(env_home) / ".local" / "share" / "xcMusic";
        } else {
            data_dir = !opts.override_cwd.empty() ? fs_from_utf8(opts.override_cwd) : fs::current_path(ec);
        }
#endif
    }

    fs::create_directories(data_dir, ec);
    fs::path target_db = data_dir / "xcmusic.db";

    // Safe legacy ./xcmusic.db migration when user-data DB does not yet exist
    if (!fs::exists(target_db, ec)) {
        fs::path cwd = !opts.override_cwd.empty() ? fs_from_utf8(opts.override_cwd) : fs::current_path(ec);
        fs::path legacy_db = cwd / "xcmusic.db";
        std::error_code leg_ec;
        if (fs::exists(legacy_db, leg_ec) && fs::is_regular_file(legacy_db, leg_ec)) {
            bool same_file = false;
            fs::path canon_leg = fs::weakly_canonical(legacy_db, leg_ec);
            fs::path canon_tgt = fs::weakly_canonical(target_db, ec);
            if (!leg_ec && !ec && canon_leg == canon_tgt) {
                same_file = true;
            }
            if (!same_file) {
                std::string mig_err;
                if (backup_sqlite_file_atomic(legacy_db, target_db, &mig_err)) {
                    res.migrated_legacy = true;
                    res.migration_note =
                        "Migrated legacy " + fs_to_utf8(legacy_db) + " -> " + fs_to_utf8(target_db) +
                        " (original file preserved as backup).";
                } else {
                    res.migration_note =
                        "Legacy database migration failed (" + mig_err + "); creating fresh database at " +
                        fs_to_utf8(target_db);
                }
            }
        }
    }

    res.db_path = fs_to_utf8(target_db);
    return res;
}

} // namespace xcm
