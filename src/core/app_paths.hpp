#pragma once

#include <string>

namespace xcm {

struct DbPathOptions {
    bool        portable_mode = false;
    std::string explicit_db_path;
    // Optional overrides used for deterministic unit testing
    std::string override_xdg_data_home;
    std::string override_home;
    std::string override_exe_dir;
    std::string override_cwd;
};

struct ResolvedDbPath {
    std::string db_path;
    bool        migrated_legacy = false;
    std::string migration_note;
};

/**
 * Returns the directory containing the currently running executable (best-effort via /proc/self/exe).
 */
std::string executable_directory();

/**
 * Resolves the xcMusic SQLite database path:
 *  1. Explicit `--db-path <path>` (including `:memory:`) if non-empty.
 *  2. `--portable` mode: `<executable_dir>/xcmusic.db`.
 *  3. Default XDG mode: `$XDG_DATA_HOME/xcMusic/xcmusic.db` (or `$HOME/.local/share/xcMusic/xcmusic.db`),
 *     performing a crash-safe, WAL-aware SQLite backup migration from legacy `./xcmusic.db` if the
 *     XDG database does not yet exist (preserving the legacy file as a backup).
 */
ResolvedDbPath resolve_database_path(const DbPathOptions& opts = {});

} // namespace xcm
