#include "db/database.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <xxhash.h>

namespace xcm {

namespace {

int64_t current_unix_time() {
    using namespace std::chrono;
    return duration_cast<seconds>(system_clock::now().time_since_epoch()).count();
}

std::string safe_column_text(sqlite3_stmt* stmt, int col) {
    const unsigned char* txt = sqlite3_column_text(stmt, col);
    return txt ? reinterpret_cast<const char*>(txt) : "";
}

} // namespace

DatabaseManager::~DatabaseManager() {
    close();
}

bool DatabaseManager::open(const std::string& db_path) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (db_) {
        sqlite3_close(db_);
        db_ = nullptr;
    }

    int rc = sqlite3_open(db_path.c_str(), &db_);
    if (rc != SQLITE_OK) {
        std::fprintf(stderr, "[DatabaseManager] Failed to open %s: %s\n",
                     db_path.c_str(), db_ ? sqlite3_errmsg(db_) : "alloc error");
        if (db_) {
            sqlite3_close(db_);
            db_ = nullptr;
        }
        return false;
    }

    sqlite3_busy_timeout(db_, 3000);

    if (!execute_sql_unlocked("PRAGMA journal_mode = WAL;") ||
        !execute_sql_unlocked("PRAGMA synchronous = NORMAL;") ||
        !execute_sql_unlocked("PRAGMA foreign_keys = ON;")) {
        return false;
    }

    return initialize_schema();
}

void DatabaseManager::close() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (db_) {
        sqlite3_close(db_);
        db_ = nullptr;
    }
}

bool DatabaseManager::execute_sql_unlocked(const char* sql) {
    if (!db_) return false;
    char* err_msg = nullptr;
    int rc = sqlite3_exec(db_, sql, nullptr, nullptr, &err_msg);
    if (rc != SQLITE_OK) {
        std::fprintf(stderr, "[DatabaseManager] SQL error: %s\n", err_msg ? err_msg : "unknown");
        sqlite3_free(err_msg);
        return false;
    }
    return true;
}

bool DatabaseManager::initialize_schema() {
    static constexpr const char* kSchemaSql = R"SQL(
        CREATE TABLE IF NOT EXISTS library_folders (
            folder_id   INTEGER PRIMARY KEY AUTOINCREMENT,
            path        TEXT NOT NULL UNIQUE,
            added_at    INTEGER NOT NULL,
            last_scan   INTEGER DEFAULT 0
        );

        CREATE TABLE IF NOT EXISTS tracks (
            track_id        INTEGER PRIMARY KEY,
            filepath        TEXT NOT NULL UNIQUE,
            mtime           INTEGER NOT NULL,
            file_size       INTEGER NOT NULL DEFAULT 0,
            title           TEXT NOT NULL DEFAULT '',
            artist          TEXT NOT NULL DEFAULT '',
            artist_hash     INTEGER NOT NULL DEFAULT 0,
            album           TEXT NOT NULL DEFAULT '',
            album_hash      INTEGER NOT NULL DEFAULT 0,
            genre           TEXT NOT NULL DEFAULT '',
            year            INTEGER NOT NULL DEFAULT 0,
            track_num       INTEGER NOT NULL DEFAULT 0,
            disc_num        INTEGER NOT NULL DEFAULT 1,
            duration_sec    REAL NOT NULL DEFAULT 0.0,
            bitrate_kbps    INTEGER NOT NULL DEFAULT 0,
            sample_rate     INTEGER NOT NULL DEFAULT 0,
            channels        INTEGER NOT NULL DEFAULT 2,
            rating          INTEGER NOT NULL DEFAULT 0,
            play_count      INTEGER NOT NULL DEFAULT 0,
            last_played_at  INTEGER NOT NULL DEFAULT 0
        );

        CREATE INDEX IF NOT EXISTS idx_tracks_artist ON tracks(artist);
        CREATE INDEX IF NOT EXISTS idx_tracks_album  ON tracks(album);
        CREATE INDEX IF NOT EXISTS idx_tracks_title  ON tracks(title);

        CREATE TABLE IF NOT EXISTS autodj_analysis (
            track_id        INTEGER PRIMARY KEY REFERENCES tracks(track_id) ON DELETE CASCADE,
            status          INTEGER NOT NULL DEFAULT 0,
            nominal_bpm     REAL NOT NULL DEFAULT 0.0,
            camelot_key     INTEGER NOT NULL DEFAULT 0,
            global_energy   REAL NOT NULL DEFAULT 0.0,
            num_beats       INTEGER NOT NULL DEFAULT 0,
            beats_blob      BLOB,
            mir_version     INTEGER NOT NULL DEFAULT 2
        );

        CREATE TABLE IF NOT EXISTS autodj_cues (
            cue_id          INTEGER PRIMARY KEY AUTOINCREMENT,
            track_id        INTEGER NOT NULL REFERENCES tracks(track_id) ON DELETE CASCADE,
            section_type    INTEGER NOT NULL,
            beat_index      INTEGER NOT NULL,
            timestamp_sec   REAL NOT NULL,
            phrase_bars     INTEGER NOT NULL,
            camelot_key     INTEGER NOT NULL,
            rms_low         REAL NOT NULL,
            rms_mid         REAL NOT NULL,
            rms_high        REAL NOT NULL,
            vocal_prob      REAL NOT NULL,
            mfcc_blob       BLOB NOT NULL
        );

        CREATE INDEX IF NOT EXISTS idx_autodj_cues_track ON autodj_cues(track_id);

        CREATE TABLE IF NOT EXISTS playlists (
            playlist_id     INTEGER PRIMARY KEY AUTOINCREMENT,
            name            TEXT NOT NULL UNIQUE,
            created_at      INTEGER NOT NULL,
            updated_at      INTEGER NOT NULL
        );

        CREATE TABLE IF NOT EXISTS playlist_items (
            item_id         INTEGER PRIMARY KEY AUTOINCREMENT,
            playlist_id     INTEGER NOT NULL REFERENCES playlists(playlist_id) ON DELETE CASCADE,
            position        INTEGER NOT NULL,
            track_id        INTEGER NOT NULL REFERENCES tracks(track_id) ON DELETE CASCADE
        );

        CREATE INDEX IF NOT EXISTS idx_playlist_items_pl ON playlist_items(playlist_id, position);

        CREATE TABLE IF NOT EXISTS play_history (
            history_id      INTEGER PRIMARY KEY AUTOINCREMENT,
            track_id        INTEGER NOT NULL REFERENCES tracks(track_id) ON DELETE CASCADE,
            played_at       INTEGER NOT NULL,
            autodj_session  INTEGER NOT NULL DEFAULT 0
        );

        CREATE INDEX IF NOT EXISTS idx_play_history_time ON play_history(played_at DESC);

        CREATE TABLE IF NOT EXISTS player_session (
            session_id           INTEGER PRIMARY KEY CHECK (session_id = 1),
            volume_pct           REAL NOT NULL DEFAULT 82.0,
            pan_balance          REAL NOT NULL DEFAULT 0.0,
            elapsed_sec          REAL NOT NULL DEFAULT 0.0,
            active_queue_pos     INTEGER NOT NULL DEFAULT 0,
            selected_queue_pos   INTEGER NOT NULL DEFAULT 0,
            repeat_mode          INTEGER NOT NULL DEFAULT 1,
            shuffle_enabled      INTEGER NOT NULL DEFAULT 0,
            clock_show_remaining INTEGER NOT NULL DEFAULT 0,
            mini_vis_mode        INTEGER NOT NULL DEFAULT 0,
            vis_smoothing        REAL NOT NULL DEFAULT 0.72,
            theme_id             INTEGER NOT NULL DEFAULT 0,
            workspace_tab        INTEGER NOT NULL DEFAULT 0,
            top_deck_tab         INTEGER NOT NULL DEFAULT 0,
            library_nav          INTEGER NOT NULL DEFAULT 0,
            playlist_collapsed   INTEGER NOT NULL DEFAULT 0,
            eq_enabled           INTEGER NOT NULL DEFAULT 1,
            eq_auto              INTEGER NOT NULL DEFAULT 0,
            eq_preset_idx        INTEGER NOT NULL DEFAULT 0,
            preamp_db            REAL NOT NULL DEFAULT 0.0,
            eq_bands_blob        BLOB,
            sort_column_idx      INTEGER NOT NULL DEFAULT 0,
            sort_ascending       INTEGER NOT NULL DEFAULT 1,
            browser_current_dir  TEXT NOT NULL DEFAULT '',
            audio_backend_idx    INTEGER NOT NULL DEFAULT 0,
            buffer_latency_ms    INTEGER NOT NULL DEFAULT 12,
            gapless_playback     INTEGER NOT NULL DEFAULT 1,
            replaygain_enabled   INTEGER NOT NULL DEFAULT 1,
            close_to_tray        INTEGER NOT NULL DEFAULT 0,
            ui_scale_mode        INTEGER NOT NULL DEFAULT 0,
            table_column_mask    INTEGER NOT NULL DEFAULT 0
        );

        CREATE TABLE IF NOT EXISTS session_queue (
            position INTEGER PRIMARY KEY,
            track_id INTEGER NOT NULL
        );
    )SQL";

    if (!execute_sql_unlocked(kSchemaSql)) {
        return false;
    }

    // Migrate existing databases to add newer columns seamlessly
    sqlite3_exec(db_, "ALTER TABLE tracks ADD COLUMN disc_num INTEGER NOT NULL DEFAULT 1;",
                 nullptr, nullptr, nullptr);
    sqlite3_exec(db_, "ALTER TABLE player_session ADD COLUMN close_to_tray INTEGER NOT NULL DEFAULT 0;",
                 nullptr, nullptr, nullptr);
    sqlite3_exec(db_, "ALTER TABLE player_session ADD COLUMN ui_scale_mode INTEGER NOT NULL DEFAULT 0;",
                 nullptr, nullptr, nullptr);
    sqlite3_exec(db_, "ALTER TABLE player_session ADD COLUMN table_column_mask INTEGER NOT NULL DEFAULT 0;",
                 nullptr, nullptr, nullptr);
    sqlite3_exec(db_, "ALTER TABLE autodj_analysis ADD COLUMN mir_version INTEGER NOT NULL DEFAULT 1;",
                 nullptr, nullptr, nullptr);
    sqlite3_exec(db_, "UPDATE autodj_analysis SET status = 0, mir_version = 2 WHERE mir_version < 2;",
                 nullptr, nullptr, nullptr);
    return true;
}

// =============================================================================
// Watched Library Folders
// =============================================================================
bool DatabaseManager::add_library_folder(const std::string& path) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!db_ || path.empty()) return false;

    static constexpr const char* kSql =
        "INSERT OR IGNORE INTO library_folders(path, added_at, last_scan) VALUES (?1, ?2, 0);";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, kSql, -1, &stmt, nullptr) != SQLITE_OK) return false;

    sqlite3_bind_text(stmt, 1, path.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(stmt, 2, current_unix_time());
    bool ok = (sqlite3_step(stmt) == SQLITE_DONE);
    sqlite3_finalize(stmt);
    return ok;
}

bool DatabaseManager::remove_library_folder(const std::string& path) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!db_ || path.empty()) return false;

    static constexpr const char* kSql = "DELETE FROM library_folders WHERE path = ?1;";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, kSql, -1, &stmt, nullptr) != SQLITE_OK) return false;

    sqlite3_bind_text(stmt, 1, path.c_str(), -1, SQLITE_TRANSIENT);
    bool ok = (sqlite3_step(stmt) == SQLITE_DONE);
    sqlite3_finalize(stmt);
    return ok;
}

std::vector<DbFolderRecord> DatabaseManager::list_library_folders() {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<DbFolderRecord> out;
    if (!db_) return out;

    static constexpr const char* kSql =
        "SELECT folder_id, path, added_at, last_scan FROM library_folders ORDER BY folder_id ASC;";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, kSql, -1, &stmt, nullptr) != SQLITE_OK) return out;

    while (sqlite3_step(stmt) == SQLITE_ROW) {
        DbFolderRecord rec;
        rec.folder_id = sqlite3_column_int64(stmt, 0);
        rec.path      = safe_column_text(stmt, 1);
        rec.added_at  = sqlite3_column_int64(stmt, 2);
        rec.last_scan = sqlite3_column_int64(stmt, 3);
        out.push_back(std::move(rec));
    }
    sqlite3_finalize(stmt);
    return out;
}

bool DatabaseManager::update_folder_scan_time(const std::string& path, int64_t scan_time) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!db_) return false;

    static constexpr const char* kSql =
        "UPDATE library_folders SET last_scan = ?1 WHERE path = ?2;";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, kSql, -1, &stmt, nullptr) != SQLITE_OK) return false;

    sqlite3_bind_int64(stmt, 1, scan_time);
    sqlite3_bind_text(stmt, 2, path.c_str(), -1, SQLITE_TRANSIENT);
    bool ok = (sqlite3_step(stmt) == SQLITE_DONE);
    sqlite3_finalize(stmt);
    return ok;
}

// =============================================================================
// Tracks CRUD
// =============================================================================
bool DatabaseManager::upsert_track_unlocked(const DbTrackRecord& rec,
                                            sqlite3_stmt* stmt_track,
                                            sqlite3_stmt* stmt_mir) {
    sqlite3_reset(stmt_track);
    sqlite3_clear_bindings(stmt_track);

    sqlite3_bind_int64(stmt_track, 1,  static_cast<sqlite3_int64>(rec.track_id));
    sqlite3_bind_text(stmt_track,  2,  rec.filepath.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(stmt_track, 3,  rec.mtime);
    sqlite3_bind_int64(stmt_track, 4,  static_cast<sqlite3_int64>(rec.file_size));
    sqlite3_bind_text(stmt_track,  5,  rec.title.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt_track,  6,  rec.artist.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(stmt_track, 7,  static_cast<sqlite3_int64>(rec.artist_hash));
    sqlite3_bind_text(stmt_track,  8,  rec.album.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(stmt_track, 9,  static_cast<sqlite3_int64>(rec.album_hash));
    sqlite3_bind_text(stmt_track,  10, rec.genre.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(stmt_track,   11, rec.year);
    sqlite3_bind_int(stmt_track,   12, rec.track_num);
    sqlite3_bind_int(stmt_track,   13, std::max(1, rec.disc_num));
    sqlite3_bind_double(stmt_track,14, rec.duration_sec);
    sqlite3_bind_int(stmt_track,   15, rec.bitrate_kbps);
    sqlite3_bind_int(stmt_track,   16, rec.sample_rate);
    sqlite3_bind_int(stmt_track,   17, rec.channels);
    sqlite3_bind_int(stmt_track,   18, rec.rating);

    if (sqlite3_step(stmt_track) != SQLITE_DONE) {
        return false;
    }

    if (stmt_mir) {
        sqlite3_reset(stmt_mir);
        sqlite3_clear_bindings(stmt_mir);
        sqlite3_bind_int64(stmt_mir, 1, static_cast<sqlite3_int64>(rec.track_id));
        sqlite3_bind_int(stmt_mir,   2, rec.mir_status);
        sqlite3_bind_double(stmt_mir,3, static_cast<double>(rec.nominal_bpm));
        sqlite3_bind_int(stmt_mir,   4, static_cast<int>(rec.camelot_key));
        sqlite3_bind_double(stmt_mir,5, static_cast<double>(rec.global_energy));
        sqlite3_step(stmt_mir);
    }

    return true;
}

bool DatabaseManager::upsert_track(const DbTrackRecord& rec) {
    std::vector<DbTrackRecord> single = {rec};
    return upsert_tracks_batch(single);
}

bool DatabaseManager::upsert_tracks_batch(const std::vector<DbTrackRecord>& records) {
    if (records.empty()) return true;
    std::lock_guard<std::mutex> lock(mutex_);
    if (!db_) return false;

    static constexpr const char* kUpsertTrackSql = R"SQL(
        INSERT INTO tracks (
            track_id, filepath, mtime, file_size,
            title, artist, artist_hash, album, album_hash, genre,
            year, track_num, disc_num, duration_sec, bitrate_kbps, sample_rate, channels, rating
        ) VALUES (
            ?1, ?2, ?3, ?4,
            ?5, ?6, ?7, ?8, ?9, ?10,
            ?11, ?12, ?13, ?14, ?15, ?16, ?17, ?18
        )
        ON CONFLICT(filepath) DO UPDATE SET
            mtime        = excluded.mtime,
            file_size    = excluded.file_size,
            title        = excluded.title,
            artist       = excluded.artist,
            artist_hash  = excluded.artist_hash,
            album        = excluded.album,
            album_hash   = excluded.album_hash,
            genre        = excluded.genre,
            year         = excluded.year,
            track_num    = excluded.track_num,
            disc_num     = excluded.disc_num,
            duration_sec = excluded.duration_sec,
            bitrate_kbps = excluded.bitrate_kbps,
            sample_rate  = excluded.sample_rate,
            channels     = excluded.channels;
    )SQL";

    static constexpr const char* kUpsertMirSql = R"SQL(
        INSERT OR IGNORE INTO autodj_analysis (
            track_id, status, nominal_bpm, camelot_key, global_energy, num_beats
        ) VALUES (?1, ?2, ?3, ?4, ?5, 0);
    )SQL";

    sqlite3_stmt* stmt_track = nullptr;
    sqlite3_stmt* stmt_mir   = nullptr;
    if (sqlite3_prepare_v2(db_, kUpsertTrackSql, -1, &stmt_track, nullptr) != SQLITE_OK) {
        return false;
    }
    sqlite3_prepare_v2(db_, kUpsertMirSql, -1, &stmt_mir, nullptr);

    execute_sql_unlocked("BEGIN IMMEDIATE TRANSACTION;");
    for (const auto& rec : records) {
        upsert_track_unlocked(rec, stmt_track, stmt_mir);
    }
    bool ok = execute_sql_unlocked("COMMIT;");

    if (stmt_mir) sqlite3_finalize(stmt_mir);
    sqlite3_finalize(stmt_track);
    return ok;
}

std::vector<DbTrackRecord> DatabaseManager::load_all_tracks() {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<DbTrackRecord> out;
    if (!db_) return out;

    static constexpr const char* kQuerySql = R"SQL(
        SELECT
            t.track_id, t.filepath, t.mtime, t.file_size,
            t.title, t.artist, t.artist_hash, t.album, t.album_hash, t.genre,
            t.year, t.track_num, COALESCE(t.disc_num, 1), t.duration_sec, t.bitrate_kbps, t.sample_rate, t.channels,
            t.rating, t.play_count, t.last_played_at,
            COALESCE(a.status, 0),
            COALESCE(a.nominal_bpm, 120.0),
            COALESCE(a.camelot_key, 7),
            COALESCE(a.global_energy, 0.72),
            COALESCE(a.num_beats, 0),
            (SELECT AVG(c.vocal_prob) FROM autodj_cues c WHERE c.track_id = t.track_id)
        FROM tracks t
        LEFT JOIN autodj_analysis a ON a.track_id = t.track_id
        ORDER BY LOWER(t.artist) ASC, LOWER(t.album) ASC, COALESCE(t.disc_num, 1) ASC, t.track_num ASC, LOWER(t.title) ASC;
    )SQL";

    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, kQuerySql, -1, &stmt, nullptr) != SQLITE_OK) {
        return out;
    }

    while (sqlite3_step(stmt) == SQLITE_ROW) {
        DbTrackRecord r;
        r.track_id       = static_cast<uint64_t>(sqlite3_column_int64(stmt, 0));
        r.filepath       = safe_column_text(stmt, 1);
        r.mtime          = sqlite3_column_int64(stmt, 2);
        r.file_size      = static_cast<uint64_t>(sqlite3_column_int64(stmt, 3));
        r.title          = safe_column_text(stmt, 4);
        r.artist         = safe_column_text(stmt, 5);
        r.artist_hash    = static_cast<uint32_t>(sqlite3_column_int64(stmt, 6));
        r.album          = safe_column_text(stmt, 7);
        r.album_hash     = static_cast<uint32_t>(sqlite3_column_int64(stmt, 8));
        r.genre          = safe_column_text(stmt, 9);
        r.year           = sqlite3_column_int(stmt, 10);
        r.track_num      = sqlite3_column_int(stmt, 11);
        r.disc_num       = std::max(1, sqlite3_column_int(stmt, 12));
        r.duration_sec   = sqlite3_column_double(stmt, 13);
        r.bitrate_kbps   = sqlite3_column_int(stmt, 14);
        r.sample_rate    = sqlite3_column_int(stmt, 15);
        r.channels       = sqlite3_column_int(stmt, 16);
        r.rating         = sqlite3_column_int(stmt, 17);
        r.play_count     = sqlite3_column_int(stmt, 18);
        r.last_played_at = sqlite3_column_int64(stmt, 19);
        r.mir_status     = sqlite3_column_int(stmt, 20);
        r.nominal_bpm    = static_cast<float>(sqlite3_column_double(stmt, 21));
        r.camelot_key    = static_cast<uint8_t>(std::clamp(sqlite3_column_int(stmt, 22), 0, 23));
        r.global_energy  = static_cast<float>(sqlite3_column_double(stmt, 23));
        r.num_beats      = static_cast<uint32_t>(std::max(0, sqlite3_column_int(stmt, 24)));
        if (sqlite3_column_type(stmt, 25) != SQLITE_NULL) {
            r.vocal_activity = static_cast<float>(std::clamp(sqlite3_column_double(stmt, 25), 0.0, 1.0));
        } else {
            r.vocal_activity = 0.25f;
        }
        out.push_back(std::move(r));
    }

    sqlite3_finalize(stmt);
    return out;
}

bool DatabaseManager::update_track_rating(uint64_t track_id, int rating) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!db_) return false;

    static constexpr const char* kSql = "UPDATE tracks SET rating = ?1 WHERE track_id = ?2;";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, kSql, -1, &stmt, nullptr) != SQLITE_OK) return false;

    sqlite3_bind_int(stmt, 1, std::clamp(rating, 0, 5));
    sqlite3_bind_int64(stmt, 2, static_cast<sqlite3_int64>(track_id));
    bool ok = (sqlite3_step(stmt) == SQLITE_DONE);
    sqlite3_finalize(stmt);
    return ok;
}

int DatabaseManager::prune_missing_tracks() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!db_) return 0;

    std::vector<uint64_t> missing_ids;
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, "SELECT track_id, filepath FROM tracks;", -1, &stmt, nullptr) == SQLITE_OK) {
        while (sqlite3_step(stmt) == SQLITE_ROW) {
            uint64_t tid = static_cast<uint64_t>(sqlite3_column_int64(stmt, 0));
            std::string fp = safe_column_text(stmt, 1);
            std::error_code ec;
            if (fp.empty() || !std::filesystem::exists(fp, ec)) {
                missing_ids.push_back(tid);
            }
        }
        sqlite3_finalize(stmt);
    }

    if (missing_ids.empty()) return 0;

    sqlite3_stmt* del_stmt = nullptr;
    if (sqlite3_prepare_v2(db_, "DELETE FROM tracks WHERE track_id = ?1;", -1, &del_stmt, nullptr) != SQLITE_OK) {
        return 0;
    }

    execute_sql_unlocked("BEGIN IMMEDIATE TRANSACTION;");
    int pruned = 0;
    for (uint64_t tid : missing_ids) {
        sqlite3_reset(del_stmt);
        sqlite3_bind_int64(del_stmt, 1, static_cast<sqlite3_int64>(tid));
        if (sqlite3_step(del_stmt) == SQLITE_DONE) {
            pruned++;
        }
    }
    execute_sql_unlocked("COMMIT;");
    sqlite3_finalize(del_stmt);
    return pruned;
}

bool DatabaseManager::clear_all_tracks() {
    std::lock_guard<std::mutex> lock(mutex_);
    return execute_sql_unlocked("DELETE FROM tracks;");
}

// =============================================================================
// AutoDJ MIR Analysis & Structural Cues Persistence (Phase 5)
// =============================================================================
std::vector<DbTrackRecord> DatabaseManager::load_pending_mir_tracks(bool include_failed) {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<DbTrackRecord> out;
    if (!db_) return out;

    const char* sql = include_failed
        ? R"SQL(
            SELECT
                t.track_id, t.filepath, t.mtime, t.file_size,
                t.title, t.artist, t.artist_hash, t.album, t.album_hash, t.genre,
                t.year, t.track_num, COALESCE(t.disc_num, 1), t.duration_sec,
                t.bitrate_kbps, t.sample_rate, t.channels,
                COALESCE(a.status, 0), COALESCE(a.nominal_bpm, 120.0),
                COALESCE(a.camelot_key, 7), COALESCE(a.global_energy, 0.70)
            FROM tracks t
            LEFT JOIN autodj_analysis a ON a.track_id = t.track_id
            WHERE COALESCE(a.status, 0) != 1
            ORDER BY t.track_id ASC;
        )SQL"
        : R"SQL(
            SELECT
                t.track_id, t.filepath, t.mtime, t.file_size,
                t.title, t.artist, t.artist_hash, t.album, t.album_hash, t.genre,
                t.year, t.track_num, COALESCE(t.disc_num, 1), t.duration_sec,
                t.bitrate_kbps, t.sample_rate, t.channels,
                COALESCE(a.status, 0), COALESCE(a.nominal_bpm, 120.0),
                COALESCE(a.camelot_key, 7), COALESCE(a.global_energy, 0.70)
            FROM tracks t
            LEFT JOIN autodj_analysis a ON a.track_id = t.track_id
            WHERE COALESCE(a.status, 0) = 0
            ORDER BY t.track_id ASC;
        )SQL";

    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, sql, -1, &stmt, nullptr) != SQLITE_OK) {
        return out;
    }

    while (sqlite3_step(stmt) == SQLITE_ROW) {
        DbTrackRecord r;
        r.track_id      = static_cast<uint64_t>(sqlite3_column_int64(stmt, 0));
        r.filepath      = safe_column_text(stmt, 1);
        r.mtime         = sqlite3_column_int64(stmt, 2);
        r.file_size     = static_cast<uint64_t>(sqlite3_column_int64(stmt, 3));
        r.title         = safe_column_text(stmt, 4);
        r.artist        = safe_column_text(stmt, 5);
        r.artist_hash   = static_cast<uint32_t>(sqlite3_column_int64(stmt, 6));
        r.album         = safe_column_text(stmt, 7);
        r.album_hash    = static_cast<uint32_t>(sqlite3_column_int64(stmt, 8));
        r.genre         = safe_column_text(stmt, 9);
        r.year          = sqlite3_column_int(stmt, 10);
        r.track_num     = sqlite3_column_int(stmt, 11);
        r.disc_num      = std::max(1, sqlite3_column_int(stmt, 12));
        r.duration_sec  = sqlite3_column_double(stmt, 13);
        r.bitrate_kbps  = sqlite3_column_int(stmt, 14);
        r.sample_rate   = sqlite3_column_int(stmt, 15);
        r.channels      = sqlite3_column_int(stmt, 16);
        r.mir_status    = sqlite3_column_int(stmt, 17);
        r.nominal_bpm   = static_cast<float>(sqlite3_column_double(stmt, 18));
        r.camelot_key   = static_cast<uint8_t>(std::clamp(sqlite3_column_int(stmt, 19), 0, 23));
        r.global_energy = static_cast<float>(sqlite3_column_double(stmt, 20));
        out.push_back(std::move(r));
    }
    sqlite3_finalize(stmt);
    return out;
}

bool DatabaseManager::save_mir_analysis(const MirTrackAnalysis& analysis) {
    std::vector<MirTrackAnalysis> single = {analysis};
    return save_mir_analysis_batch(single);
}

bool DatabaseManager::save_mir_analysis_batch(const std::vector<MirTrackAnalysis>& batch) {
    if (batch.empty()) return true;
    std::lock_guard<std::mutex> lock(mutex_);
    if (!db_) return false;

    static constexpr const char* kUpsertAnalysisSql = R"SQL(
        INSERT INTO autodj_analysis (
            track_id, status, nominal_bpm, camelot_key, global_energy, num_beats, beats_blob, mir_version
        ) VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, 2)
        ON CONFLICT(track_id) DO UPDATE SET
            status        = excluded.status,
            nominal_bpm   = excluded.nominal_bpm,
            camelot_key   = excluded.camelot_key,
            global_energy = excluded.global_energy,
            num_beats     = excluded.num_beats,
            beats_blob    = excluded.beats_blob,
            mir_version   = 2;
    )SQL";

    static constexpr const char* kDeleteCuesSql =
        "DELETE FROM autodj_cues WHERE track_id = ?1;";

    static constexpr const char* kInsertCueSql = R"SQL(
        INSERT INTO autodj_cues (
            track_id, section_type, beat_index, timestamp_sec, phrase_bars,
            camelot_key, rms_low, rms_mid, rms_high, vocal_prob, mfcc_blob
        ) VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11);
    )SQL";

    sqlite3_stmt* stmt_ana = nullptr;
    sqlite3_stmt* stmt_del = nullptr;
    sqlite3_stmt* stmt_cue = nullptr;

    if (sqlite3_prepare_v2(db_, kUpsertAnalysisSql, -1, &stmt_ana, nullptr) != SQLITE_OK ||
        sqlite3_prepare_v2(db_, kDeleteCuesSql,     -1, &stmt_del, nullptr) != SQLITE_OK ||
        sqlite3_prepare_v2(db_, kInsertCueSql,      -1, &stmt_cue, nullptr) != SQLITE_OK) {
        if (stmt_ana) sqlite3_finalize(stmt_ana);
        if (stmt_del) sqlite3_finalize(stmt_del);
        if (stmt_cue) sqlite3_finalize(stmt_cue);
        return false;
    }

    execute_sql_unlocked("BEGIN IMMEDIATE TRANSACTION;");

    std::vector<uint8_t> packed_beats;
    for (const auto& a : batch) {
        if (a.track_id == 0) continue;

        const size_t num_beats = std::min(a.beat_timestamps.size(), a.is_downbeat.size());
        const size_t ts_bytes  = num_beats * sizeof(double);
        const size_t db_bytes  = num_beats * sizeof(uint8_t);
        packed_beats.resize(ts_bytes + db_bytes);
        if (num_beats > 0) {
            std::memcpy(packed_beats.data(), a.beat_timestamps.data(), ts_bytes);
            std::memcpy(packed_beats.data() + ts_bytes, a.is_downbeat.data(), db_bytes);
        }

        sqlite3_reset(stmt_ana);
        sqlite3_clear_bindings(stmt_ana);
        sqlite3_bind_int64(stmt_ana, 1, static_cast<sqlite3_int64>(a.track_id));
        sqlite3_bind_int(stmt_ana,   2, a.status);
        sqlite3_bind_double(stmt_ana,3, static_cast<double>(a.nominal_bpm));
        sqlite3_bind_int(stmt_ana,   4, static_cast<int>(a.camelot_key % 24));
        sqlite3_bind_double(stmt_ana,5, static_cast<double>(std::clamp(a.global_energy, 0.0f, 1.0f)));
        sqlite3_bind_int(stmt_ana,   6, static_cast<int>(num_beats));
        if (!packed_beats.empty()) {
            sqlite3_bind_blob(stmt_ana, 7, packed_beats.data(),
                              static_cast<int>(packed_beats.size()), SQLITE_TRANSIENT);
        } else {
            sqlite3_bind_null(stmt_ana, 7);
        }
        sqlite3_step(stmt_ana);

        sqlite3_reset(stmt_del);
        sqlite3_bind_int64(stmt_del, 1, static_cast<sqlite3_int64>(a.track_id));
        sqlite3_step(stmt_del);

        const size_t max_cues = std::min<size_t>(16, a.cues.size());
        for (size_t i = 0; i < max_cues; ++i) {
            const CuePoint& c = a.cues[i];
            sqlite3_reset(stmt_cue);
            sqlite3_clear_bindings(stmt_cue);
            sqlite3_bind_int64(stmt_cue, 1,  static_cast<sqlite3_int64>(a.track_id));
            sqlite3_bind_int(stmt_cue,   2,  static_cast<int>(c.type));
            sqlite3_bind_int(stmt_cue,   3,  static_cast<int>(c.beat_index));
            sqlite3_bind_double(stmt_cue,4,  c.timestamp_sec);
            sqlite3_bind_int(stmt_cue,   5,  static_cast<int>(c.phrase_length_bars));
            sqlite3_bind_int(stmt_cue,   6,  static_cast<int>(c.camelot_key % 24));
            sqlite3_bind_double(stmt_cue,7,  static_cast<double>(c.rms_low));
            sqlite3_bind_double(stmt_cue,8,  static_cast<double>(c.rms_mid));
            sqlite3_bind_double(stmt_cue,9,  static_cast<double>(c.rms_high));
            sqlite3_bind_double(stmt_cue,10, static_cast<double>(std::clamp(c.vocal_activity, 0.0f, 1.0f)));
            sqlite3_bind_blob(stmt_cue,  11, c.mfcc_mean,
                              static_cast<int>(sizeof(c.mfcc_mean)), SQLITE_TRANSIENT);
            sqlite3_step(stmt_cue);
        }
    }

    bool ok = execute_sql_unlocked("COMMIT;");
    sqlite3_finalize(stmt_cue);
    sqlite3_finalize(stmt_del);
    sqlite3_finalize(stmt_ana);
    return ok;
}

bool DatabaseManager::mark_mir_analysis_failed(uint64_t track_id) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!db_ || track_id == 0) return false;

    static constexpr const char* kSql = R"SQL(
        INSERT INTO autodj_analysis(track_id, status) VALUES (?1, 2)
        ON CONFLICT(track_id) DO UPDATE SET status = 2;
    )SQL";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, kSql, -1, &stmt, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_int64(stmt, 1, static_cast<sqlite3_int64>(track_id));
    bool ok = (sqlite3_step(stmt) == SQLITE_DONE);
    sqlite3_finalize(stmt);
    return ok;
}

bool DatabaseManager::reset_all_mir_status() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!db_) return false;
    return execute_sql_unlocked("UPDATE autodj_analysis SET status = 0;");
}

bool DatabaseManager::load_mir_analysis(uint64_t track_id, MirTrackAnalysis& out_analysis) {
    std::lock_guard<std::mutex> lock(mutex_);
    out_analysis = MirTrackAnalysis{};
    if (!db_ || track_id == 0) return false;

    static constexpr const char* kSelectAnaSql = R"SQL(
        SELECT status, nominal_bpm, camelot_key, global_energy, num_beats, beats_blob
        FROM autodj_analysis
        WHERE track_id = ?1;
    )SQL";

    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, kSelectAnaSql, -1, &stmt, nullptr) != SQLITE_OK) {
        return false;
    }
    sqlite3_bind_int64(stmt, 1, static_cast<sqlite3_int64>(track_id));
    if (sqlite3_step(stmt) != SQLITE_ROW) {
        sqlite3_finalize(stmt);
        return false;
    }

    out_analysis.track_id      = track_id;
    out_analysis.status        = sqlite3_column_int(stmt, 0);
    out_analysis.nominal_bpm   = static_cast<float>(sqlite3_column_double(stmt, 1));
    out_analysis.camelot_key   = static_cast<uint8_t>(std::clamp(sqlite3_column_int(stmt, 2), 0, 23));
    out_analysis.global_energy = static_cast<float>(sqlite3_column_double(stmt, 3));
    int num_beats              = std::max(0, sqlite3_column_int(stmt, 4));
    const void* blob_ptr       = sqlite3_column_blob(stmt, 5);
    int blob_bytes             = sqlite3_column_bytes(stmt, 5);

    const int expected_bytes = num_beats * static_cast<int>(sizeof(double) + sizeof(uint8_t));
    if (num_beats > 0 && blob_ptr && blob_bytes >= expected_bytes) {
        out_analysis.beat_timestamps.resize(static_cast<size_t>(num_beats));
        out_analysis.is_downbeat.resize(static_cast<size_t>(num_beats));
        const auto* raw = static_cast<const uint8_t*>(blob_ptr);
        const size_t ts_bytes = static_cast<size_t>(num_beats) * sizeof(double);
        std::memcpy(out_analysis.beat_timestamps.data(), raw, ts_bytes);
        std::memcpy(out_analysis.is_downbeat.data(), raw + ts_bytes, static_cast<size_t>(num_beats));
    }
    sqlite3_finalize(stmt);

    static constexpr const char* kSelectCuesSql = R"SQL(
        SELECT section_type, beat_index, timestamp_sec, phrase_bars, camelot_key,
               rms_low, rms_mid, rms_high, vocal_prob, mfcc_blob
        FROM autodj_cues
        WHERE track_id = ?1
        ORDER BY timestamp_sec ASC, cue_id ASC;
    )SQL";

    sqlite3_stmt* cstmt = nullptr;
    if (sqlite3_prepare_v2(db_, kSelectCuesSql, -1, &cstmt, nullptr) == SQLITE_OK) {
        sqlite3_bind_int64(cstmt, 1, static_cast<sqlite3_int64>(track_id));
        float vocal_sum = 0.0f;
        while (sqlite3_step(cstmt) == SQLITE_ROW) {
            CuePoint c{};
            c.type               = static_cast<SectionType>(std::clamp(sqlite3_column_int(cstmt, 0), 0, 3));
            c.beat_index         = static_cast<uint32_t>(std::max(0, sqlite3_column_int(cstmt, 1)));
            c.timestamp_sec      = sqlite3_column_double(cstmt, 2);
            c.phrase_length_bars = static_cast<uint8_t>(std::clamp(sqlite3_column_int(cstmt, 3), 1, 64));
            c.camelot_key        = static_cast<uint8_t>(std::clamp(sqlite3_column_int(cstmt, 4), 0, 23));
            c.rms_low            = static_cast<float>(sqlite3_column_double(cstmt, 5));
            c.rms_mid            = static_cast<float>(sqlite3_column_double(cstmt, 6));
            c.rms_high           = static_cast<float>(sqlite3_column_double(cstmt, 7));
            c.vocal_activity     = static_cast<float>(std::clamp(sqlite3_column_double(cstmt, 8), 0.0, 1.0));
            const void* mfcc_ptr = sqlite3_column_blob(cstmt, 9);
            int mfcc_bytes       = sqlite3_column_bytes(cstmt, 9);
            if (mfcc_ptr && mfcc_bytes >= static_cast<int>(sizeof(c.mfcc_mean))) {
                std::memcpy(c.mfcc_mean, mfcc_ptr, sizeof(c.mfcc_mean));
            }
            vocal_sum += c.vocal_activity;
            out_analysis.cues.push_back(c);
        }
        sqlite3_finalize(cstmt);
        if (!out_analysis.cues.empty()) {
            out_analysis.vocal_activity = vocal_sum / static_cast<float>(out_analysis.cues.size());
        }
    }

    return true;
}

std::vector<MirTrackAnalysis> DatabaseManager::load_all_mir_analyses() {
    std::vector<uint64_t> track_ids;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!db_) return {};
        sqlite3_stmt* stmt = nullptr;
        if (sqlite3_prepare_v2(db_, "SELECT track_id FROM autodj_analysis WHERE status = 1 ORDER BY track_id ASC;",
                               -1, &stmt, nullptr) == SQLITE_OK) {
            while (sqlite3_step(stmt) == SQLITE_ROW) {
                track_ids.push_back(static_cast<uint64_t>(sqlite3_column_int64(stmt, 0)));
            }
            sqlite3_finalize(stmt);
        }
    }

    std::vector<MirTrackAnalysis> out;
    out.reserve(track_ids.size());
    for (uint64_t tid : track_ids) {
        MirTrackAnalysis a;
        if (load_mir_analysis(tid, a)) {
            out.push_back(std::move(a));
        }
    }
    return out;
}

// =============================================================================
// Play History
// =============================================================================
bool DatabaseManager::record_play_history(uint64_t track_id, bool autodj_session) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!db_ || track_id == 0) return false;

    int64_t now = current_unix_time();

    static constexpr const char* kUpdateTrackSql =
        "UPDATE tracks SET play_count = play_count + 1, last_played_at = ?1 WHERE track_id = ?2;";
    sqlite3_stmt* s1 = nullptr;
    if (sqlite3_prepare_v2(db_, kUpdateTrackSql, -1, &s1, nullptr) == SQLITE_OK) {
        sqlite3_bind_int64(s1, 1, now);
        sqlite3_bind_int64(s1, 2, static_cast<sqlite3_int64>(track_id));
        sqlite3_step(s1);
        sqlite3_finalize(s1);
    }

    static constexpr const char* kInsertHistSql =
        "INSERT INTO play_history(track_id, played_at, autodj_session) VALUES (?1, ?2, ?3);";
    sqlite3_stmt* s2 = nullptr;
    if (sqlite3_prepare_v2(db_, kInsertHistSql, -1, &s2, nullptr) != SQLITE_OK) return false;

    sqlite3_bind_int64(s2, 1, static_cast<sqlite3_int64>(track_id));
    sqlite3_bind_int64(s2, 2, now);
    sqlite3_bind_int(s2, 3, autodj_session ? 1 : 0);
    bool ok = (sqlite3_step(s2) == SQLITE_DONE);
    sqlite3_finalize(s2);
    return ok;
}

std::vector<DbHistoryRecord> DatabaseManager::load_play_history(int limit) {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<DbHistoryRecord> out;
    if (!db_) return out;

    static constexpr const char* kSql = R"SQL(
        SELECT
            h.history_id, h.track_id, t.filepath, t.title, t.artist, t.album, t.duration_sec,
            h.played_at, h.autodj_session
        FROM play_history h
        INNER JOIN tracks t ON t.track_id = h.track_id
        ORDER BY h.played_at DESC, h.history_id DESC
        LIMIT ?1;
    )SQL";

    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, kSql, -1, &stmt, nullptr) != SQLITE_OK) return out;
    sqlite3_bind_int(stmt, 1, std::max(1, limit));

    while (sqlite3_step(stmt) == SQLITE_ROW) {
        DbHistoryRecord r;
        r.history_id     = sqlite3_column_int64(stmt, 0);
        r.track_id       = static_cast<uint64_t>(sqlite3_column_int64(stmt, 1));
        r.filepath       = safe_column_text(stmt, 2);
        r.title          = safe_column_text(stmt, 3);
        r.artist         = safe_column_text(stmt, 4);
        r.album          = safe_column_text(stmt, 5);
        r.duration_sec   = sqlite3_column_double(stmt, 6);
        r.played_at      = sqlite3_column_int64(stmt, 7);
        r.autodj_session = (sqlite3_column_int(stmt, 8) != 0);
        out.push_back(std::move(r));
    }
    sqlite3_finalize(stmt);
    return out;
}

bool DatabaseManager::clear_play_history() {
    std::lock_guard<std::mutex> lock(mutex_);
    return execute_sql_unlocked("DELETE FROM play_history;");
}

// =============================================================================
// SQLite Internal Playlists
// =============================================================================
int64_t DatabaseManager::create_playlist(const std::string& name) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!db_ || name.empty()) return -1;

    int64_t now = current_unix_time();
    static constexpr const char* kSql =
        "INSERT OR IGNORE INTO playlists(name, created_at, updated_at) VALUES (?1, ?2, ?2);";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, kSql, -1, &stmt, nullptr) != SQLITE_OK) return -1;

    sqlite3_bind_text(stmt, 1, name.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(stmt, 2, now);
    sqlite3_step(stmt);
    sqlite3_finalize(stmt);

    // Fetch playlist_id by name
    int64_t pid = -1;
    if (sqlite3_prepare_v2(db_, "SELECT playlist_id FROM playlists WHERE name = ?1;", -1, &stmt, nullptr) == SQLITE_OK) {
        sqlite3_bind_text(stmt, 1, name.c_str(), -1, SQLITE_TRANSIENT);
        if (sqlite3_step(stmt) == SQLITE_ROW) {
            pid = sqlite3_column_int64(stmt, 0);
        }
        sqlite3_finalize(stmt);
    }
    return pid;
}

bool DatabaseManager::rename_playlist(int64_t playlist_id, const std::string& new_name) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!db_ || new_name.empty()) return false;

    static constexpr const char* kSql =
        "UPDATE playlists SET name = ?1, updated_at = ?2 WHERE playlist_id = ?3;";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, kSql, -1, &stmt, nullptr) != SQLITE_OK) return false;

    sqlite3_bind_text(stmt, 1, new_name.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(stmt, 2, current_unix_time());
    sqlite3_bind_int64(stmt, 3, playlist_id);
    bool ok = (sqlite3_step(stmt) == SQLITE_DONE);
    sqlite3_finalize(stmt);
    return ok;
}

bool DatabaseManager::delete_playlist(int64_t playlist_id) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!db_) return false;

    static constexpr const char* kSql = "DELETE FROM playlists WHERE playlist_id = ?1;";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, kSql, -1, &stmt, nullptr) != SQLITE_OK) return false;

    sqlite3_bind_int64(stmt, 1, playlist_id);
    bool ok = (sqlite3_step(stmt) == SQLITE_DONE);
    sqlite3_finalize(stmt);
    return ok;
}

std::vector<DbPlaylistRecord> DatabaseManager::list_playlists() {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<DbPlaylistRecord> out;
    if (!db_) return out;

    static constexpr const char* kSql = R"SQL(
        SELECT
            p.playlist_id, p.name, COUNT(pi.item_id) AS track_count,
            p.created_at, p.updated_at
        FROM playlists p
        LEFT JOIN playlist_items pi ON pi.playlist_id = p.playlist_id
        GROUP BY p.playlist_id
        ORDER BY LOWER(p.name) ASC;
    )SQL";

    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, kSql, -1, &stmt, nullptr) != SQLITE_OK) return out;

    while (sqlite3_step(stmt) == SQLITE_ROW) {
        DbPlaylistRecord r;
        r.playlist_id = sqlite3_column_int64(stmt, 0);
        r.name        = safe_column_text(stmt, 1);
        r.track_count = sqlite3_column_int(stmt, 2);
        r.created_at  = sqlite3_column_int64(stmt, 3);
        r.updated_at  = sqlite3_column_int64(stmt, 4);
        out.push_back(std::move(r));
    }
    sqlite3_finalize(stmt);
    return out;
}

bool DatabaseManager::save_playlist_tracks(int64_t playlist_id, const std::vector<uint64_t>& track_ids) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!db_ || playlist_id <= 0) return false;

    sqlite3_stmt* del_stmt = nullptr;
    if (sqlite3_prepare_v2(db_, "DELETE FROM playlist_items WHERE playlist_id = ?1;", -1, &del_stmt, nullptr) != SQLITE_OK) {
        return false;
    }

    sqlite3_stmt* ins_stmt = nullptr;
    if (sqlite3_prepare_v2(db_, "INSERT INTO playlist_items(playlist_id, position, track_id) VALUES (?1, ?2, ?3);",
                           -1, &ins_stmt, nullptr) != SQLITE_OK) {
        sqlite3_finalize(del_stmt);
        return false;
    }

    execute_sql_unlocked("BEGIN IMMEDIATE TRANSACTION;");

    sqlite3_bind_int64(del_stmt, 1, playlist_id);
    sqlite3_step(del_stmt);
    sqlite3_finalize(del_stmt);

    for (size_t i = 0; i < track_ids.size(); ++i) {
        sqlite3_reset(ins_stmt);
        sqlite3_bind_int64(ins_stmt, 1, playlist_id);
        sqlite3_bind_int(ins_stmt, 2, static_cast<int>(i));
        sqlite3_bind_int64(ins_stmt, 3, static_cast<sqlite3_int64>(track_ids[i]));
        sqlite3_step(ins_stmt);
    }
    sqlite3_finalize(ins_stmt);

    sqlite3_stmt* upd_stmt = nullptr;
    if (sqlite3_prepare_v2(db_, "UPDATE playlists SET updated_at = ?1 WHERE playlist_id = ?2;", -1, &upd_stmt, nullptr) == SQLITE_OK) {
        sqlite3_bind_int64(upd_stmt, 1, current_unix_time());
        sqlite3_bind_int64(upd_stmt, 2, playlist_id);
        sqlite3_step(upd_stmt);
        sqlite3_finalize(upd_stmt);
    }

    return execute_sql_unlocked("COMMIT;");
}

std::vector<uint64_t> DatabaseManager::load_playlist_tracks(int64_t playlist_id) {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<uint64_t> out;
    if (!db_ || playlist_id <= 0) return out;

    static constexpr const char* kSql =
        "SELECT track_id FROM playlist_items WHERE playlist_id = ?1 ORDER BY position ASC;";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, kSql, -1, &stmt, nullptr) != SQLITE_OK) return out;

    sqlite3_bind_int64(stmt, 1, playlist_id);
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        out.push_back(static_cast<uint64_t>(sqlite3_column_int64(stmt, 0)));
    }
    sqlite3_finalize(stmt);
    return out;
}

// =============================================================================
// External .m3u / .m3u8 Import & Export
// =============================================================================
bool DatabaseManager::export_m3u8(const std::string& m3u_path, const std::vector<DbTrackRecord>& tracks) {
    std::ofstream ofs(m3u_path, std::ios::out | std::ios::trunc);
    if (!ofs.is_open()) return false;

    ofs << "#EXTM3U\n";
    for (const auto& t : tracks) {
        int sec = static_cast<int>(std::round(t.duration_sec));
        ofs << "#EXTINF:" << sec << "," << t.artist << " - " << t.title << "\n";
        ofs << t.filepath << "\n";
    }
    return ofs.good();
}

std::vector<std::string> DatabaseManager::import_m3u8(const std::string& m3u_path) {
    std::vector<std::string> paths;
    std::ifstream ifs(m3u_path);
    if (!ifs.is_open()) return paths;

    std::error_code ec;
    std::filesystem::path base_dir = std::filesystem::path(m3u_path).parent_path();

    std::string line;
    while (std::getline(ifs, line)) {
        // Trim CR/LF and whitespace
        while (!line.empty() && (line.back() == '\r' || line.back() == '\n' || line.back() == ' ' || line.back() == '\t')) {
            line.pop_back();
        }
        size_t start = 0;
        while (start < line.size() && (line[start] == ' ' || line[start] == '\t')) {
            start++;
        }
        if (start >= line.size() || line[start] == '#') {
            continue;
        }
        std::string raw_path = line.substr(start);
        // Strip file:// URI prefix if present
        if (raw_path.rfind("file://", 0) == 0) {
            raw_path = raw_path.substr(7);
        }

        std::filesystem::path p(raw_path);
        if (p.is_relative()) {
            p = base_dir / p;
        }
        std::filesystem::path canon = std::filesystem::weakly_canonical(p, ec);
        paths.push_back(ec ? p.string() : canon.string());
    }
    return paths;
}

// =============================================================================
// Persistent Player Session State
// =============================================================================
bool DatabaseManager::save_session_state(const DbSessionState& state) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!db_) return false;

    static constexpr const char* kUpsertSessionSql = R"SQL(
        INSERT OR REPLACE INTO player_session (
            session_id,
            volume_pct, pan_balance, elapsed_sec,
            active_queue_pos, selected_queue_pos,
            repeat_mode, shuffle_enabled, clock_show_remaining,
            mini_vis_mode, vis_smoothing,
            theme_id, workspace_tab, top_deck_tab, library_nav, playlist_collapsed,
            eq_enabled, eq_auto, eq_preset_idx, preamp_db, eq_bands_blob,
            sort_column_idx, sort_ascending, browser_current_dir,
            audio_backend_idx, buffer_latency_ms, gapless_playback, replaygain_enabled,
            close_to_tray, ui_scale_mode, table_column_mask
        ) VALUES (
            1,
            ?1, ?2, ?3,
            ?4, ?5,
            ?6, ?7, ?8,
            ?9, ?10,
            ?11, ?12, ?13, ?14, ?15,
            ?16, ?17, ?18, ?19, ?20,
            ?21, ?22, ?23,
            ?24, ?25, ?26, ?27, ?28, ?29, ?30
        );
    )SQL";

    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, kUpsertSessionSql, -1, &stmt, nullptr) != SQLITE_OK) {
        return false;
    }

    execute_sql_unlocked("BEGIN IMMEDIATE TRANSACTION;");

    sqlite3_bind_double(stmt, 1,  static_cast<double>(state.volume_pct));
    sqlite3_bind_double(stmt, 2,  static_cast<double>(state.pan_balance));
    sqlite3_bind_double(stmt, 3,  state.elapsed_sec);
    sqlite3_bind_int(stmt,    4,  state.active_queue_pos);
    sqlite3_bind_int(stmt,    5,  state.selected_queue_pos);
    sqlite3_bind_int(stmt,    6,  state.repeat_mode);
    sqlite3_bind_int(stmt,    7,  state.shuffle_enabled ? 1 : 0);
    sqlite3_bind_int(stmt,    8,  state.clock_show_remaining ? 1 : 0);
    sqlite3_bind_int(stmt,    9,  state.mini_vis_mode);
    sqlite3_bind_double(stmt, 10, static_cast<double>(state.vis_smoothing));
    sqlite3_bind_int(stmt,    11, state.theme_id);
    sqlite3_bind_int(stmt,    12, state.workspace_tab);
    sqlite3_bind_int(stmt,    13, state.top_deck_tab);
    sqlite3_bind_int(stmt,    14, state.library_nav);
    sqlite3_bind_int(stmt,    15, state.playlist_collapsed ? 1 : 0);
    sqlite3_bind_int(stmt,    16, state.eq_enabled ? 1 : 0);
    sqlite3_bind_int(stmt,    17, state.eq_auto ? 1 : 0);
    sqlite3_bind_int(stmt,    18, state.eq_preset_idx);
    sqlite3_bind_double(stmt, 19, static_cast<double>(state.preamp_db));
    sqlite3_bind_blob(stmt,   20, state.eq_bands_db, static_cast<int>(sizeof(state.eq_bands_db)), SQLITE_TRANSIENT);
    sqlite3_bind_int(stmt,    21, state.sort_column_idx);
    sqlite3_bind_int(stmt,    22, state.sort_ascending ? 1 : 0);
    sqlite3_bind_text(stmt,   23, state.browser_current_dir.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(stmt,    24, state.audio_backend_idx);
    sqlite3_bind_int(stmt,    25, state.buffer_latency_ms);
    sqlite3_bind_int(stmt,    26, state.gapless_playback ? 1 : 0);
    sqlite3_bind_int(stmt,    27, state.replaygain_enabled ? 1 : 0);
    sqlite3_bind_int(stmt,    28, state.close_to_tray ? 1 : 0);
    sqlite3_bind_int(stmt,    29, state.ui_scale_mode);
    sqlite3_bind_int64(stmt,  30, static_cast<sqlite3_int64>(state.table_column_mask));

    bool ok = (sqlite3_step(stmt) == SQLITE_DONE);
    sqlite3_finalize(stmt);

    execute_sql_unlocked("DELETE FROM session_queue;");
    if (!state.queue_track_ids.empty()) {
        sqlite3_stmt* q_stmt = nullptr;
        if (sqlite3_prepare_v2(db_, "INSERT INTO session_queue(position, track_id) VALUES (?1, ?2);",
                               -1, &q_stmt, nullptr) == SQLITE_OK) {
            for (size_t i = 0; i < state.queue_track_ids.size(); ++i) {
                sqlite3_reset(q_stmt);
                sqlite3_bind_int(q_stmt, 1, static_cast<int>(i));
                sqlite3_bind_int64(q_stmt, 2, static_cast<sqlite3_int64>(state.queue_track_ids[i]));
                sqlite3_step(q_stmt);
            }
            sqlite3_finalize(q_stmt);
        }
    }

    return execute_sql_unlocked("COMMIT;") && ok;
}

bool DatabaseManager::load_session_state(DbSessionState& out_state) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!db_) return false;

    static constexpr const char* kSelectSessionSql = R"SQL(
        SELECT
            volume_pct, pan_balance, elapsed_sec,
            active_queue_pos, selected_queue_pos,
            repeat_mode, shuffle_enabled, clock_show_remaining,
            mini_vis_mode, vis_smoothing,
            theme_id, workspace_tab, top_deck_tab, library_nav, playlist_collapsed,
            eq_enabled, eq_auto, eq_preset_idx, preamp_db, eq_bands_blob,
            sort_column_idx, sort_ascending, browser_current_dir,
            audio_backend_idx, buffer_latency_ms, gapless_playback, replaygain_enabled,
            COALESCE(close_to_tray, 0),
            COALESCE(ui_scale_mode, 0),
            COALESCE(table_column_mask, 0)
        FROM player_session
        WHERE session_id = 1;
    )SQL";

    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, kSelectSessionSql, -1, &stmt, nullptr) != SQLITE_OK) {
        return false;
    }

    if (sqlite3_step(stmt) != SQLITE_ROW) {
        sqlite3_finalize(stmt);
        return false;
    }

    out_state.volume_pct           = static_cast<float>(sqlite3_column_double(stmt, 0));
    out_state.pan_balance          = static_cast<float>(sqlite3_column_double(stmt, 1));
    out_state.elapsed_sec          = sqlite3_column_double(stmt, 2);
    out_state.active_queue_pos     = sqlite3_column_int(stmt, 3);
    out_state.selected_queue_pos   = sqlite3_column_int(stmt, 4);
    out_state.repeat_mode          = sqlite3_column_int(stmt, 5);
    out_state.shuffle_enabled      = (sqlite3_column_int(stmt, 6) != 0);
    out_state.clock_show_remaining = (sqlite3_column_int(stmt, 7) != 0);
    out_state.mini_vis_mode        = sqlite3_column_int(stmt, 8);
    out_state.vis_smoothing        = static_cast<float>(sqlite3_column_double(stmt, 9));
    out_state.theme_id             = sqlite3_column_int(stmt, 10);
    out_state.workspace_tab        = sqlite3_column_int(stmt, 11);
    out_state.top_deck_tab         = sqlite3_column_int(stmt, 12);
    out_state.library_nav          = sqlite3_column_int(stmt, 13);
    out_state.playlist_collapsed   = (sqlite3_column_int(stmt, 14) != 0);
    out_state.eq_enabled           = (sqlite3_column_int(stmt, 15) != 0);
    out_state.eq_auto              = (sqlite3_column_int(stmt, 16) != 0);
    out_state.eq_preset_idx        = sqlite3_column_int(stmt, 17);
    out_state.preamp_db            = static_cast<float>(sqlite3_column_double(stmt, 18));

    const void* blob_ptr = sqlite3_column_blob(stmt, 19);
    int blob_bytes       = sqlite3_column_bytes(stmt, 19);
    if (blob_ptr && blob_bytes == static_cast<int>(sizeof(out_state.eq_bands_db))) {
        std::memcpy(out_state.eq_bands_db, blob_ptr, sizeof(out_state.eq_bands_db));
    }

    out_state.sort_column_idx      = sqlite3_column_int(stmt, 20);
    out_state.sort_ascending       = (sqlite3_column_int(stmt, 21) != 0);
    out_state.browser_current_dir  = safe_column_text(stmt, 22);
    out_state.audio_backend_idx    = sqlite3_column_int(stmt, 23);
    out_state.buffer_latency_ms    = sqlite3_column_int(stmt, 24);
    out_state.gapless_playback     = (sqlite3_column_int(stmt, 25) != 0);
    out_state.replaygain_enabled   = (sqlite3_column_int(stmt, 26) != 0);
    out_state.close_to_tray        = (sqlite3_column_int(stmt, 27) != 0);
    out_state.ui_scale_mode        = sqlite3_column_int(stmt, 28);
    out_state.table_column_mask    = static_cast<uint32_t>(sqlite3_column_int64(stmt, 29));

    sqlite3_finalize(stmt);

    out_state.queue_track_ids.clear();
    sqlite3_stmt* q_stmt = nullptr;
    if (sqlite3_prepare_v2(db_, "SELECT track_id FROM session_queue ORDER BY position ASC;",
                           -1, &q_stmt, nullptr) == SQLITE_OK) {
        while (sqlite3_step(q_stmt) == SQLITE_ROW) {
            out_state.queue_track_ids.push_back(static_cast<uint64_t>(sqlite3_column_int64(q_stmt, 0)));
        }
        sqlite3_finalize(q_stmt);
    }

    return true;
}

// =============================================================================
// Hashing Utilities
// =============================================================================
uint64_t DatabaseManager::compute_track_id(const std::string& canonical_path, int64_t mtime) {
    XXH64_state_t* state = XXH64_createState();
    XXH64_reset(state, 0x58434D5553494301ULL);
    XXH64_update(state, canonical_path.data(), canonical_path.size());
    XXH64_update(state, &mtime, sizeof(mtime));
    uint64_t hash = XXH64_digest(state);
    XXH64_freeState(state);
    return hash;
}

uint32_t DatabaseManager::compute_string_hash32(const std::string& normalized_str) {
    return XXH32(normalized_str.data(), normalized_str.size(), 0x58434D01U);
}

std::string DatabaseManager::normalize_for_hash(const std::string& str) {
    std::string out;
    out.reserve(str.size());
    for (unsigned char ch : str) {
        if (ch == ' ' || ch == '\t' || ch == '_' || ch == '-') continue;
        out.push_back(static_cast<char>(std::tolower(ch)));
    }
    return out;
}

} // namespace xcm
