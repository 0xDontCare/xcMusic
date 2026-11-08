#include "db/database.hpp"

#include <cstdio>
#include <xxhash.h>

namespace xcm {

DatabaseManager::~DatabaseManager() {
    close();
}

bool DatabaseManager::open(const std::string& db_path) {
    close();
    int rc = sqlite3_open(db_path.c_str(), &db_);
    if (rc != SQLITE_OK) {
        std::fprintf(stderr, "[DatabaseManager] Failed to open %s: %s\n",
                     db_path.c_str(), sqlite3_errmsg(db_));
        close();
        return false;
    }

    if (!execute_sql("PRAGMA journal_mode = WAL;") ||
        !execute_sql("PRAGMA synchronous = NORMAL;") ||
        !execute_sql("PRAGMA foreign_keys = ON;")) {
        return false;
    }

    return initialize_schema();
}

void DatabaseManager::close() {
    if (db_) {
        sqlite3_close(db_);
        db_ = nullptr;
    }
}

bool DatabaseManager::execute_sql(const char* sql) {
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
            beats_blob      BLOB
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

        CREATE TABLE IF NOT EXISTS play_history (
            history_id      INTEGER PRIMARY KEY AUTOINCREMENT,
            track_id        INTEGER NOT NULL REFERENCES tracks(track_id) ON DELETE CASCADE,
            played_at       INTEGER NOT NULL,
            autodj_session  INTEGER NOT NULL DEFAULT 0
        );
    )SQL";

    return execute_sql(kSchemaSql);
}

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

} // namespace xcm
