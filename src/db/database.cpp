#include "db/database.hpp"
#include "platform/platform_fs.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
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

void hydrate_track_row_from_stmt(sqlite3_stmt* stmt, DbTrackRecord& r) {
    r.track_id        = static_cast<uint64_t>(sqlite3_column_int64(stmt, 0));
    r.filepath        = safe_column_text(stmt, 1);
    r.mtime           = sqlite3_column_int64(stmt, 2);
    r.file_size       = static_cast<uint64_t>(sqlite3_column_int64(stmt, 3));
    r.title           = safe_column_text(stmt, 4);
    r.artist          = safe_column_text(stmt, 5);
    r.artist_hash     = static_cast<uint32_t>(sqlite3_column_int64(stmt, 6));
    r.album           = safe_column_text(stmt, 7);
    r.album_hash      = static_cast<uint32_t>(sqlite3_column_int64(stmt, 8));
    r.album_artist    = safe_column_text(stmt, 9);
    r.genre           = safe_column_text(stmt, 10);
    r.composer        = safe_column_text(stmt, 11);
    r.publisher       = safe_column_text(stmt, 12);
    r.comment         = safe_column_text(stmt, 13);
    r.codec_type      = safe_column_text(stmt, 14);
    r.year            = sqlite3_column_int(stmt, 15);
    r.track_num       = sqlite3_column_int(stmt, 16);
    r.disc_num        = std::max(1, sqlite3_column_int(stmt, 17));
    r.duration_sec    = sqlite3_column_double(stmt, 18);
    r.bitrate_kbps    = sqlite3_column_int(stmt, 19);
    r.sample_rate     = sqlite3_column_int(stmt, 20);
    r.channels        = sqlite3_column_int(stmt, 21);
    r.rating          = sqlite3_column_int(stmt, 22);
    r.play_count      = sqlite3_column_int(stmt, 23);
    r.last_played_at  = sqlite3_column_int64(stmt, 24);

    if (sqlite3_column_type(stmt, 25) != SQLITE_NULL) {
        r.has_album_gain = true;
        r.album_gain_db  = static_cast<float>(sqlite3_column_double(stmt, 25));
    } else {
        r.has_album_gain = false;
        r.album_gain_db  = 0.0f;
    }
    if (sqlite3_column_type(stmt, 26) != SQLITE_NULL) {
        r.has_track_gain = true;
        r.track_gain_db  = static_cast<float>(sqlite3_column_double(stmt, 26));
    } else {
        r.has_track_gain = false;
        r.track_gain_db  = 0.0f;
    }

    r.tag_bpm         = static_cast<float>(sqlite3_column_double(stmt, 27));
    r.date_added      = sqlite3_column_int64(stmt, 28);
    r.last_updated_at = sqlite3_column_int64(stmt, 29);

    r.mir_status      = sqlite3_column_int(stmt, 30);
    r.mir_bpm         = static_cast<float>(sqlite3_column_double(stmt, 31));
    r.camelot_key     = static_cast<uint8_t>(std::clamp(sqlite3_column_int(stmt, 32), 0, 23));
    r.global_energy   = static_cast<float>(sqlite3_column_double(stmt, 33));
    r.num_beats       = static_cast<uint32_t>(std::max(0, sqlite3_column_int(stmt, 34)));
    if (sqlite3_column_type(stmt, 35) != SQLITE_NULL) {
        r.vocal_activity = static_cast<float>(std::clamp(sqlite3_column_double(stmt, 35), 0.0, 1.0));
    } else {
        r.vocal_activity = 0.25f;
    }

    // Apply DB metadata overrides (columns 36..51) so DB edits take global priority
    const uint32_t mask = static_cast<uint32_t>(sqlite3_column_int64(stmt, 36));
    r.override_mask = mask;
    if (mask != 0u) {
        if (mask & OVR_TITLE)        r.title        = safe_column_text(stmt, 37);
        if (mask & OVR_ARTIST) {
            r.artist      = safe_column_text(stmt, 38);
            r.artist_hash = DatabaseManager::compute_string_hash32(DatabaseManager::normalize_for_hash(r.artist));
        }
        if (mask & OVR_ALBUM) {
            r.album      = safe_column_text(stmt, 39);
            r.album_hash = DatabaseManager::compute_string_hash32(DatabaseManager::normalize_for_hash(r.album));
        }
        if (mask & OVR_ALBUM_ARTIST) r.album_artist = safe_column_text(stmt, 40);
        if (mask & OVR_GENRE)        r.genre        = safe_column_text(stmt, 41);
        if (mask & OVR_COMPOSER)     r.composer     = safe_column_text(stmt, 42);
        if (mask & OVR_PUBLISHER)    r.publisher    = safe_column_text(stmt, 43);
        if (mask & OVR_COMMENT)      r.comment      = safe_column_text(stmt, 44);
        if (mask & OVR_YEAR)         r.year         = sqlite3_column_int(stmt, 45);
        if (mask & OVR_TRACK_NUM)    r.track_num    = sqlite3_column_int(stmt, 46);
        if (mask & OVR_DISC_NUM)     r.disc_num     = std::max(1, sqlite3_column_int(stmt, 47));
        if (mask & OVR_TAG_BPM)      r.tag_bpm      = static_cast<float>(sqlite3_column_double(stmt, 48));
        if (mask & OVR_CAMELOT_KEY)  r.camelot_key  = static_cast<uint8_t>(std::clamp(sqlite3_column_int(stmt, 49), 0, 23));
        if (mask & OVR_ALBUM_GAIN) {
            if (sqlite3_column_type(stmt, 50) != SQLITE_NULL) {
                r.has_album_gain = true;
                r.album_gain_db  = static_cast<float>(sqlite3_column_double(stmt, 50));
            } else {
                r.has_album_gain = false;
                r.album_gain_db  = 0.0f;
            }
        }
        if (mask & OVR_TRACK_GAIN) {
            if (sqlite3_column_type(stmt, 51) != SQLITE_NULL) {
                r.has_track_gain = true;
                r.track_gain_db  = static_cast<float>(sqlite3_column_double(stmt, 51));
            } else {
                r.has_track_gain = false;
                r.track_gain_db  = 0.0f;
            }
        }
    }

    r.mir_version     = sqlite3_column_int(stmt, 52);
    r.arousal         = static_cast<float>(std::clamp(sqlite3_column_double(stmt, 53), 0.0, 1.0));
    r.valence         = static_cast<float>(std::clamp(sqlite3_column_double(stmt, 54), 0.0, 1.0));

    // Authoritative BPM precedence: populated tag_bpm (file tag or DB override) overrides MIR nominal_bpm
    if (r.tag_bpm > 0.0f) {
        r.nominal_bpm = r.tag_bpm;
    } else if (r.mir_bpm > 0.0f) {
        r.nominal_bpm = r.mir_bpm;
    } else {
        r.nominal_bpm = 120.0f;
    }
}

static constexpr const char* kSelectTrackFullColumnsSql = R"SQL(
    SELECT
        t.track_id, t.filepath, t.mtime, t.file_size,
        t.title, t.artist, t.artist_hash, t.album, t.album_hash,
        COALESCE(t.album_artist, ''), t.genre,
        COALESCE(t.composer, ''), COALESCE(t.publisher, ''), COALESCE(t.comment, ''),
        COALESCE(t.codec_type, ''),
        t.year, t.track_num, COALESCE(t.disc_num, 1), t.duration_sec,
        t.bitrate_kbps, t.sample_rate, t.channels,
        t.rating, t.play_count, t.last_played_at,
        t.album_gain_db, t.track_gain_db,
        COALESCE(t.tag_bpm, 0.0), COALESCE(t.date_added, 0), COALESCE(t.last_updated_at, 0),
        COALESCE(a.status, 0),
        COALESCE(a.nominal_bpm, 0.0),
        COALESCE(a.camelot_key, 7),
        COALESCE(a.global_energy, 0.72),
        COALESCE(a.num_beats, 0),
        (SELECT AVG(c.vocal_prob) FROM autodj_cues c WHERE c.track_id = t.track_id),
        COALESCE(o.override_mask, 0),
        COALESCE(o.title, ''), COALESCE(o.artist, ''), COALESCE(o.album, ''),
        COALESCE(o.album_artist, ''), COALESCE(o.genre, ''),
        COALESCE(o.composer, ''), COALESCE(o.publisher, ''), COALESCE(o.comment, ''),
        COALESCE(o.year, 0), COALESCE(o.track_num, 0), COALESCE(o.disc_num, 1),
        COALESCE(o.tag_bpm, 0.0), COALESCE(o.camelot_key, 7),
        o.album_gain_db, o.track_gain_db,
        COALESCE(a.mir_version, 0),
        COALESCE(a.arousal, 0.5),
        COALESCE(a.valence, 0.5)
    FROM tracks t
    LEFT JOIN autodj_analysis a ON a.track_id = t.track_id
    LEFT JOIN track_metadata_overrides o ON o.track_id = t.track_id
)SQL";

} // namespace

// =============================================================================
// DbTableLayout Serialization (Order, Widths, Visibility, Sort)
// =============================================================================
std::string DbTableLayout::serialize() const {
    std::ostringstream oss;
    oss << "v1|mask=" << visibility_mask
        << "|sort=" << sort_col_id
        << "|asc=" << (sort_ascending ? 1 : 0)
        << "|ord=";
    for (size_t i = 0; i < column_order.size(); ++i) {
        if (i > 0) oss << ',';
        oss << column_order[i];
    }
    oss << "|w=";
    for (size_t i = 0; i < column_widths.size(); ++i) {
        if (i > 0) oss << ',';
        char buf[32];
        std::snprintf(buf, sizeof(buf), "%.2f", column_widths[i]);
        oss << buf;
    }
    return oss.str();
}

bool DbTableLayout::deserialize(const std::string& text, DbTableLayout& out_layout) {
    if (text.rfind("v1|", 0) != 0) {
        return false;
    }
    DbTableLayout parsed;
    size_t pos = 3;
    while (pos < text.size()) {
        size_t next = text.find('|', pos);
        std::string token = (next == std::string::npos) ? text.substr(pos) : text.substr(pos, next - pos);
        pos = (next == std::string::npos) ? text.size() : (next + 1);

        size_t eq = token.find('=');
        if (eq == std::string::npos) continue;
        std::string key = token.substr(0, eq);
        std::string val = token.substr(eq + 1);

        if (key == "mask") {
            parsed.visibility_mask = std::strtoull(val.c_str(), nullptr, 10);
        } else if (key == "sort") {
            parsed.sort_col_id = std::atoi(val.c_str());
        } else if (key == "asc") {
            parsed.sort_ascending = (std::atoi(val.c_str()) != 0);
        } else if (key == "ord" && !val.empty()) {
            std::istringstream iss(val);
            std::string item;
            while (std::getline(iss, item, ',')) {
                if (!item.empty()) {
                    parsed.column_order.push_back(static_cast<int16_t>(std::atoi(item.c_str())));
                }
            }
        } else if (key == "w" && !val.empty()) {
            std::istringstream iss(val);
            std::string item;
            while (std::getline(iss, item, ',')) {
                if (!item.empty()) {
                    parsed.column_widths.push_back(std::strtof(item.c_str(), nullptr));
                }
            }
        }
    }
    out_layout = std::move(parsed);
    return true;
}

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
        !execute_sql_unlocked("PRAGMA foreign_keys = ON;") ||
        !execute_sql_unlocked("PRAGMA cache_size = -4096;") ||
        !execute_sql_unlocked("PRAGMA temp_store = MEMORY;")) {
        return false;
    }

    return initialize_schema();
}

void DatabaseManager::release_cache_memory() noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    if (db_) {
        sqlite3_db_release_memory(db_);
    }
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
            folder_id    INTEGER PRIMARY KEY AUTOINCREMENT,
            path         TEXT NOT NULL UNIQUE,
            added_at     INTEGER NOT NULL,
            last_scan    INTEGER DEFAULT 0,
            share_on_lan INTEGER NOT NULL DEFAULT 0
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
            album_artist    TEXT NOT NULL DEFAULT '',
            genre           TEXT NOT NULL DEFAULT '',
            composer        TEXT NOT NULL DEFAULT '',
            publisher       TEXT NOT NULL DEFAULT '',
            comment         TEXT NOT NULL DEFAULT '',
            codec_type      TEXT NOT NULL DEFAULT '',
            year            INTEGER NOT NULL DEFAULT 0,
            track_num       INTEGER NOT NULL DEFAULT 0,
            disc_num        INTEGER NOT NULL DEFAULT 1,
            duration_sec    REAL NOT NULL DEFAULT 0.0,
            bitrate_kbps    INTEGER NOT NULL DEFAULT 0,
            sample_rate     INTEGER NOT NULL DEFAULT 0,
            channels        INTEGER NOT NULL DEFAULT 2,
            rating          INTEGER NOT NULL DEFAULT 0,
            play_count      INTEGER NOT NULL DEFAULT 0,
            last_played_at  INTEGER NOT NULL DEFAULT 0,
            album_gain_db   REAL,
            track_gain_db   REAL,
            tag_bpm         REAL NOT NULL DEFAULT 0.0,
            date_added      INTEGER NOT NULL DEFAULT 0,
            last_updated_at INTEGER NOT NULL DEFAULT 0
        );

        CREATE INDEX IF NOT EXISTS idx_tracks_artist ON tracks(artist);
        CREATE INDEX IF NOT EXISTS idx_tracks_album  ON tracks(album);
        CREATE INDEX IF NOT EXISTS idx_tracks_title  ON tracks(title);

        CREATE TABLE IF NOT EXISTS track_metadata_overrides (
            track_id        INTEGER PRIMARY KEY REFERENCES tracks(track_id) ON DELETE CASCADE,
            override_mask   INTEGER NOT NULL DEFAULT 0,
            title           TEXT NOT NULL DEFAULT '',
            artist          TEXT NOT NULL DEFAULT '',
            album           TEXT NOT NULL DEFAULT '',
            album_artist    TEXT NOT NULL DEFAULT '',
            genre           TEXT NOT NULL DEFAULT '',
            composer        TEXT NOT NULL DEFAULT '',
            publisher       TEXT NOT NULL DEFAULT '',
            comment         TEXT NOT NULL DEFAULT '',
            year            INTEGER NOT NULL DEFAULT 0,
            track_num       INTEGER NOT NULL DEFAULT 0,
            disc_num        INTEGER NOT NULL DEFAULT 1,
            tag_bpm         REAL NOT NULL DEFAULT 0.0,
            camelot_key     INTEGER NOT NULL DEFAULT 0,
            album_gain_db   REAL,
            track_gain_db   REAL,
            updated_at      INTEGER NOT NULL DEFAULT 0
        );

        CREATE TABLE IF NOT EXISTS autodj_analysis (
            track_id        INTEGER PRIMARY KEY REFERENCES tracks(track_id) ON DELETE CASCADE,
            status          INTEGER NOT NULL DEFAULT 0,
            nominal_bpm     REAL NOT NULL DEFAULT 0.0,
            camelot_key     INTEGER NOT NULL DEFAULT 0,
            global_energy   REAL NOT NULL DEFAULT 0.0,
            num_beats       INTEGER NOT NULL DEFAULT 0,
            beats_blob      BLOB,
            mir_version     INTEGER NOT NULL DEFAULT 0,
            waveform_blob   BLOB,
            arousal         REAL NOT NULL DEFAULT 0.5,
            valence         REAL NOT NULL DEFAULT 0.5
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
            mfcc_blob       BLOB NOT NULL,
            side_mid_ratio  REAL NOT NULL DEFAULT 0.0,
            onset_density   REAL NOT NULL DEFAULT 0.0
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
            sort_column_idx      INTEGER NOT NULL DEFAULT -1,
            sort_ascending       INTEGER NOT NULL DEFAULT 1,
            browser_current_dir  TEXT NOT NULL DEFAULT '',
            audio_backend_idx    INTEGER NOT NULL DEFAULT 0,
            buffer_latency_ms    INTEGER NOT NULL DEFAULT 12,
            gapless_playback     INTEGER NOT NULL DEFAULT 1,
            replaygain_enabled   INTEGER NOT NULL DEFAULT 1,
            close_to_tray        INTEGER NOT NULL DEFAULT 0,
            ui_scale_mode        INTEGER NOT NULL DEFAULT 0,
            table_column_mask    INTEGER NOT NULL DEFAULT 0,
            tracks_table_layout    TEXT NOT NULL DEFAULT '',
            artists_table_layout   TEXT NOT NULL DEFAULT '',
            albums_table_layout    TEXT NOT NULL DEFAULT '',
            autodj_source_idx      INTEGER NOT NULL DEFAULT 0,
            music_square_valence   REAL NOT NULL DEFAULT 0.5,
            music_square_arousal   REAL NOT NULL DEFAULT 0.5,
            music_square_sharpness REAL NOT NULL DEFAULT 0.35,
            full_vis_mode          INTEGER NOT NULL DEFAULT 0,
            aero_tint_preset       INTEGER NOT NULL DEFAULT 0,
            aero_glass_opacity     REAL NOT NULL DEFAULT 0.62,
            music_square_enabled   INTEGER NOT NULL DEFAULT 0,
            standard_crossfade_sec REAL NOT NULL DEFAULT 0.0,
            active_theme_key       TEXT NOT NULL DEFAULT '',
            autodj_allow_fx_transitions INTEGER NOT NULL DEFAULT 1
        );

        CREATE TABLE IF NOT EXISTS session_queue (
            position INTEGER PRIMARY KEY,
            track_id INTEGER NOT NULL DEFAULT 0,
            filepath TEXT NOT NULL DEFAULT ''
        );

        CREATE TABLE IF NOT EXISTS lan_node_config (
            id               INTEGER PRIMARY KEY CHECK (id = 1),
            lan_enabled      INTEGER NOT NULL DEFAULT 0,
            node_uuid        TEXT NOT NULL DEFAULT '',
            display_name     TEXT NOT NULL DEFAULT '',
            https_port       INTEGER NOT NULL DEFAULT 42871,
            discovery_port   INTEGER NOT NULL DEFAULT 42870,
            cert_pem         TEXT NOT NULL DEFAULT '',
            privkey_pem      TEXT NOT NULL DEFAULT '',
            cert_fingerprint TEXT NOT NULL DEFAULT '',
            catalog_revision INTEGER NOT NULL DEFAULT 1
        );

        CREATE TABLE IF NOT EXISTS network_peers (
            peer_uuid        TEXT PRIMARY KEY,
            display_name     TEXT NOT NULL DEFAULT '',
            last_host        TEXT NOT NULL DEFAULT '',
            https_port       INTEGER NOT NULL DEFAULT 42871,
            cert_fingerprint TEXT NOT NULL,
            auth_token_hex   TEXT NOT NULL,
            paired_at        INTEGER NOT NULL DEFAULT 0,
            last_seen_at     INTEGER NOT NULL DEFAULT 0,
            last_synced_rev  INTEGER NOT NULL DEFAULT 0,
            remote_track_cnt INTEGER NOT NULL DEFAULT 0,
            muted            INTEGER NOT NULL DEFAULT 0
        );
    )SQL";

    if (!execute_sql_unlocked(kSchemaSql)) {
        return false;
    }

    // Migrate existing databases to add newer columns seamlessly
    sqlite3_exec(db_, "ALTER TABLE tracks ADD COLUMN disc_num INTEGER NOT NULL DEFAULT 1;",
                 nullptr, nullptr, nullptr);
    sqlite3_exec(db_, "ALTER TABLE tracks ADD COLUMN album_artist TEXT NOT NULL DEFAULT '';",
                 nullptr, nullptr, nullptr);
    sqlite3_exec(db_, "ALTER TABLE tracks ADD COLUMN composer TEXT NOT NULL DEFAULT '';",
                 nullptr, nullptr, nullptr);
    sqlite3_exec(db_, "ALTER TABLE tracks ADD COLUMN publisher TEXT NOT NULL DEFAULT '';",
                 nullptr, nullptr, nullptr);
    sqlite3_exec(db_, "ALTER TABLE tracks ADD COLUMN comment TEXT NOT NULL DEFAULT '';",
                 nullptr, nullptr, nullptr);
    sqlite3_exec(db_, "ALTER TABLE tracks ADD COLUMN codec_type TEXT NOT NULL DEFAULT '';",
                 nullptr, nullptr, nullptr);
    sqlite3_exec(db_, "ALTER TABLE tracks ADD COLUMN album_gain_db REAL;",
                 nullptr, nullptr, nullptr);
    sqlite3_exec(db_, "ALTER TABLE tracks ADD COLUMN track_gain_db REAL;",
                 nullptr, nullptr, nullptr);
    sqlite3_exec(db_, "ALTER TABLE tracks ADD COLUMN tag_bpm REAL NOT NULL DEFAULT 0.0;",
                 nullptr, nullptr, nullptr);
    sqlite3_exec(db_, "ALTER TABLE tracks ADD COLUMN date_added INTEGER NOT NULL DEFAULT 0;",
                 nullptr, nullptr, nullptr);
    sqlite3_exec(db_, "ALTER TABLE tracks ADD COLUMN last_updated_at INTEGER NOT NULL DEFAULT 0;",
                 nullptr, nullptr, nullptr);
    sqlite3_exec(db_, "UPDATE tracks SET date_added = CASE WHEN mtime > 0 THEN mtime ELSE CAST(strftime('%s','now') AS INTEGER) END WHERE date_added = 0;",
                 nullptr, nullptr, nullptr);
    sqlite3_exec(db_, "UPDATE tracks SET last_updated_at = date_added WHERE last_updated_at = 0;",
                 nullptr, nullptr, nullptr);

    sqlite3_exec(db_, "ALTER TABLE player_session ADD COLUMN close_to_tray INTEGER NOT NULL DEFAULT 0;",
                 nullptr, nullptr, nullptr);
    sqlite3_exec(db_, "ALTER TABLE player_session ADD COLUMN ui_scale_mode INTEGER NOT NULL DEFAULT 0;",
                 nullptr, nullptr, nullptr);
    sqlite3_exec(db_, "ALTER TABLE player_session ADD COLUMN table_column_mask INTEGER NOT NULL DEFAULT 0;",
                 nullptr, nullptr, nullptr);
    sqlite3_exec(db_, "ALTER TABLE player_session ADD COLUMN tracks_table_layout TEXT NOT NULL DEFAULT '';",
                 nullptr, nullptr, nullptr);
    sqlite3_exec(db_, "ALTER TABLE player_session ADD COLUMN artists_table_layout TEXT NOT NULL DEFAULT '';",
                 nullptr, nullptr, nullptr);
    sqlite3_exec(db_, "ALTER TABLE player_session ADD COLUMN albums_table_layout TEXT NOT NULL DEFAULT '';",
                 nullptr, nullptr, nullptr);
    sqlite3_exec(db_, "ALTER TABLE session_queue ADD COLUMN filepath TEXT NOT NULL DEFAULT '';",
                 nullptr, nullptr, nullptr);
    sqlite3_exec(db_, "ALTER TABLE autodj_analysis ADD COLUMN mir_version INTEGER NOT NULL DEFAULT 1;",
                 nullptr, nullptr, nullptr);
    sqlite3_exec(db_, "ALTER TABLE autodj_analysis ADD COLUMN waveform_blob BLOB;",
                 nullptr, nullptr, nullptr);
    sqlite3_exec(db_, "ALTER TABLE autodj_analysis ADD COLUMN arousal REAL NOT NULL DEFAULT 0.5;",
                 nullptr, nullptr, nullptr);
    sqlite3_exec(db_, "ALTER TABLE autodj_analysis ADD COLUMN valence REAL NOT NULL DEFAULT 0.5;",
                 nullptr, nullptr, nullptr);
    sqlite3_exec(db_, "ALTER TABLE player_session ADD COLUMN autodj_source_idx INTEGER NOT NULL DEFAULT 0;",
                 nullptr, nullptr, nullptr);
    sqlite3_exec(db_, "ALTER TABLE player_session ADD COLUMN music_square_valence REAL NOT NULL DEFAULT 0.5;",
                 nullptr, nullptr, nullptr);
    sqlite3_exec(db_, "ALTER TABLE player_session ADD COLUMN music_square_arousal REAL NOT NULL DEFAULT 0.5;",
                 nullptr, nullptr, nullptr);
    sqlite3_exec(db_, "ALTER TABLE player_session ADD COLUMN music_square_sharpness REAL NOT NULL DEFAULT 0.35;",
                 nullptr, nullptr, nullptr);
    sqlite3_exec(db_, "ALTER TABLE player_session ADD COLUMN full_vis_mode INTEGER NOT NULL DEFAULT 0;",
                 nullptr, nullptr, nullptr);
    sqlite3_exec(db_, "ALTER TABLE player_session ADD COLUMN aero_tint_preset INTEGER NOT NULL DEFAULT 0;",
                 nullptr, nullptr, nullptr);
    sqlite3_exec(db_, "ALTER TABLE player_session ADD COLUMN aero_glass_opacity REAL NOT NULL DEFAULT 0.62;",
                 nullptr, nullptr, nullptr);
    sqlite3_exec(db_, "ALTER TABLE player_session ADD COLUMN music_square_enabled INTEGER NOT NULL DEFAULT 0;",
                 nullptr, nullptr, nullptr);
    sqlite3_exec(db_, "ALTER TABLE player_session ADD COLUMN standard_crossfade_sec REAL NOT NULL DEFAULT 0.0;",
                 nullptr, nullptr, nullptr);
    sqlite3_exec(db_, "ALTER TABLE player_session ADD COLUMN active_theme_key TEXT NOT NULL DEFAULT '';",
                 nullptr, nullptr, nullptr);
    sqlite3_exec(db_, "ALTER TABLE autodj_cues ADD COLUMN side_mid_ratio REAL NOT NULL DEFAULT 0.0;",
                 nullptr, nullptr, nullptr);
    sqlite3_exec(db_, "ALTER TABLE autodj_cues ADD COLUMN onset_density REAL NOT NULL DEFAULT 0.0;",
                 nullptr, nullptr, nullptr);
    sqlite3_exec(db_, "ALTER TABLE player_session ADD COLUMN autodj_allow_fx_transitions INTEGER NOT NULL DEFAULT 1;",
                 nullptr, nullptr, nullptr);
    sqlite3_exec(db_, "ALTER TABLE library_folders ADD COLUMN share_on_lan INTEGER NOT NULL DEFAULT 0;",
                 nullptr, nullptr, nullptr);
    sqlite3_exec(db_, "INSERT OR IGNORE INTO lan_node_config(id, lan_enabled, https_port, discovery_port, catalog_revision) VALUES (1, 0, 42871, 42870, 1);",
                 nullptr, nullptr, nullptr);
    // Note (Phase 9 / Phase 16): Never force automatic MIR re-analysis on mir_version bumps;
    // v4 tracks remain playable with T1-T4 + T6-T8 while [Analyze MIR] upgrades selected pools to v5.
    return true;
}

int64_t DatabaseManager::bump_lan_catalog_revision_unlocked() {
    if (!db_) return 1;
    sqlite3_exec(db_,
                 "INSERT INTO lan_node_config(id, catalog_revision) VALUES (1, 2) "
                 "ON CONFLICT(id) DO UPDATE SET catalog_revision = catalog_revision + 1;",
                 nullptr, nullptr, nullptr);
    sqlite3_stmt* stmt = nullptr;
    int64_t rev = 1;
    if (sqlite3_prepare_v2(db_, "SELECT catalog_revision FROM lan_node_config WHERE id = 1;",
                           -1, &stmt, nullptr) == SQLITE_OK) {
        if (sqlite3_step(stmt) == SQLITE_ROW) {
            rev = sqlite3_column_int64(stmt, 0);
        }
        sqlite3_finalize(stmt);
    }
    return rev;
}

// =============================================================================
// Watched Library Folders
// =============================================================================
bool DatabaseManager::add_library_folder(const std::string& path) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!db_ || path.empty()) return false;

    static constexpr const char* kSql =
        "INSERT OR IGNORE INTO library_folders(path, added_at, last_scan, share_on_lan) VALUES (?1, ?2, 0, 0);";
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
    if (ok) {
        bump_lan_catalog_revision_unlocked();
    }
    return ok;
}

std::vector<DbFolderRecord> DatabaseManager::list_library_folders() {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<DbFolderRecord> out;
    if (!db_) return out;

    static constexpr const char* kSql =
        "SELECT folder_id, path, added_at, last_scan, COALESCE(share_on_lan, 0) FROM library_folders ORDER BY folder_id ASC;";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, kSql, -1, &stmt, nullptr) != SQLITE_OK) return out;

    while (sqlite3_step(stmt) == SQLITE_ROW) {
        DbFolderRecord rec;
        rec.folder_id    = sqlite3_column_int64(stmt, 0);
        rec.path         = safe_column_text(stmt, 1);
        rec.added_at     = sqlite3_column_int64(stmt, 2);
        rec.last_scan    = sqlite3_column_int64(stmt, 3);
        rec.share_on_lan = (sqlite3_column_int(stmt, 4) != 0);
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

bool DatabaseManager::set_library_folder_share_on_lan(const std::string& path, bool share_on_lan) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!db_ || path.empty()) return false;

    static constexpr const char* kSql =
        "UPDATE library_folders SET share_on_lan = ?1 WHERE path = ?2;";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, kSql, -1, &stmt, nullptr) != SQLITE_OK) return false;

    sqlite3_bind_int(stmt, 1, share_on_lan ? 1 : 0);
    sqlite3_bind_text(stmt, 2, path.c_str(), -1, SQLITE_TRANSIENT);
    bool ok = (sqlite3_step(stmt) == SQLITE_DONE) && (sqlite3_changes(db_) > 0);
    sqlite3_finalize(stmt);
    if (ok) {
        bump_lan_catalog_revision_unlocked();
    }
    return ok;
}

size_t DatabaseManager::count_shared_local_tracks() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!db_) return 0;

    std::vector<std::string> shared_dirs;
    {
        sqlite3_stmt* f_stmt = nullptr;
        if (sqlite3_prepare_v2(db_, "SELECT path FROM library_folders WHERE COALESCE(share_on_lan, 0) != 0;",
                               -1, &f_stmt, nullptr) == SQLITE_OK) {
            while (sqlite3_step(f_stmt) == SQLITE_ROW) {
                std::string p = safe_column_text(f_stmt, 0);
                if (!p.empty()) shared_dirs.push_back(std::move(p));
            }
            sqlite3_finalize(f_stmt);
        }
    }
    if (shared_dirs.empty()) return 0;

    size_t count = 0;
    sqlite3_stmt* t_stmt = nullptr;
    if (sqlite3_prepare_v2(db_, "SELECT filepath FROM tracks;", -1, &t_stmt, nullptr) == SQLITE_OK) {
        while (sqlite3_step(t_stmt) == SQLITE_ROW) {
            std::string fp = safe_column_text(t_stmt, 0);
            for (const auto& dir : shared_dirs) {
                if (path_is_within_directory(fp, dir)) {
                    ++count;
                    break;
                }
            }
        }
        sqlite3_finalize(t_stmt);
    }
    return count;
}

bool DatabaseManager::is_filepath_shared_on_lan(const std::string& filepath) {
    if (filepath.empty()) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    if (!db_) return false;

    sqlite3_stmt* f_stmt = nullptr;
    if (sqlite3_prepare_v2(db_, "SELECT path FROM library_folders WHERE COALESCE(share_on_lan, 0) != 0;",
                           -1, &f_stmt, nullptr) != SQLITE_OK) {
        return false;
    }
    bool shared = false;
    while (sqlite3_step(f_stmt) == SQLITE_ROW) {
        std::string dir = safe_column_text(f_stmt, 0);
        if (!dir.empty() && path_is_within_directory(filepath, dir)) {
            shared = true;
            break;
        }
    }
    sqlite3_finalize(f_stmt);
    return shared;
}

// =============================================================================
// Tracks CRUD
// =============================================================================
bool DatabaseManager::upsert_track_unlocked(const DbTrackRecord& rec,
                                            sqlite3_stmt* stmt_track,
                                            sqlite3_stmt* stmt_mir) {
    sqlite3_reset(stmt_track);
    sqlite3_clear_bindings(stmt_track);

    const int64_t now = current_unix_time();
    const int64_t added_ts   = (rec.date_added > 0) ? rec.date_added : now;
    const int64_t updated_ts = (rec.last_updated_at > 0) ? rec.last_updated_at : now;

    sqlite3_bind_int64(stmt_track, 1,  static_cast<sqlite3_int64>(rec.track_id));
    sqlite3_bind_text(stmt_track,  2,  rec.filepath.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(stmt_track, 3,  rec.mtime);
    sqlite3_bind_int64(stmt_track, 4,  static_cast<sqlite3_int64>(rec.file_size));
    sqlite3_bind_text(stmt_track,  5,  rec.title.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt_track,  6,  rec.artist.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(stmt_track, 7,  static_cast<sqlite3_int64>(rec.artist_hash));
    sqlite3_bind_text(stmt_track,  8,  rec.album.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(stmt_track, 9,  static_cast<sqlite3_int64>(rec.album_hash));
    sqlite3_bind_text(stmt_track,  10, rec.album_artist.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt_track,  11, rec.genre.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt_track,  12, rec.composer.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt_track,  13, rec.publisher.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt_track,  14, rec.comment.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt_track,  15, rec.codec_type.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(stmt_track,   16, rec.year);
    sqlite3_bind_int(stmt_track,   17, rec.track_num);
    sqlite3_bind_int(stmt_track,   18, std::max(1, rec.disc_num));
    sqlite3_bind_double(stmt_track,19, rec.duration_sec);
    sqlite3_bind_int(stmt_track,   20, rec.bitrate_kbps);
    sqlite3_bind_int(stmt_track,   21, rec.sample_rate);
    sqlite3_bind_int(stmt_track,   22, rec.channels);
    sqlite3_bind_int(stmt_track,   23, rec.rating);
    if (rec.has_album_gain) {
        sqlite3_bind_double(stmt_track, 24, static_cast<double>(rec.album_gain_db));
    } else {
        sqlite3_bind_null(stmt_track, 24);
    }
    if (rec.has_track_gain) {
        sqlite3_bind_double(stmt_track, 25, static_cast<double>(rec.track_gain_db));
    } else {
        sqlite3_bind_null(stmt_track, 25);
    }
    sqlite3_bind_double(stmt_track, 26, static_cast<double>(std::max(0.0f, rec.tag_bpm)));
    sqlite3_bind_int64(stmt_track,  27, added_ts);
    sqlite3_bind_int64(stmt_track,  28, updated_ts);

    if (sqlite3_step(stmt_track) != SQLITE_DONE) {
        return false;
    }

    if (stmt_mir) {
        sqlite3_reset(stmt_mir);
        sqlite3_clear_bindings(stmt_mir);
        sqlite3_bind_text(stmt_mir,   1, rec.filepath.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int(stmt_mir,    2, rec.mir_status);
        sqlite3_bind_double(stmt_mir, 3, static_cast<double>(rec.nominal_bpm));
        sqlite3_bind_int(stmt_mir,    4, static_cast<int>(rec.camelot_key));
        sqlite3_bind_double(stmt_mir, 5, static_cast<double>(rec.global_energy));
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
            title, artist, artist_hash, album, album_hash,
            album_artist, genre, composer, publisher, comment, codec_type,
            year, track_num, disc_num, duration_sec, bitrate_kbps, sample_rate, channels, rating,
            album_gain_db, track_gain_db, tag_bpm, date_added, last_updated_at
        ) VALUES (
            ?1, ?2, ?3, ?4,
            ?5, ?6, ?7, ?8, ?9,
            ?10, ?11, ?12, ?13, ?14, ?15,
            ?16, ?17, ?18, ?19, ?20, ?21, ?22, ?23,
            ?24, ?25, ?26, ?27, ?28
        )
        ON CONFLICT(filepath) DO UPDATE SET
            mtime           = excluded.mtime,
            file_size       = excluded.file_size,
            title           = excluded.title,
            artist          = excluded.artist,
            artist_hash     = excluded.artist_hash,
            album           = excluded.album,
            album_hash      = excluded.album_hash,
            album_artist    = excluded.album_artist,
            genre           = excluded.genre,
            composer        = excluded.composer,
            publisher       = excluded.publisher,
            comment         = excluded.comment,
            codec_type      = excluded.codec_type,
            year            = excluded.year,
            track_num       = excluded.track_num,
            disc_num        = excluded.disc_num,
            duration_sec    = excluded.duration_sec,
            bitrate_kbps    = excluded.bitrate_kbps,
            sample_rate     = excluded.sample_rate,
            channels        = excluded.channels,
            album_gain_db   = excluded.album_gain_db,
            track_gain_db   = excluded.track_gain_db,
            tag_bpm         = excluded.tag_bpm,
            date_added      = CASE WHEN tracks.date_added > 0 THEN tracks.date_added ELSE excluded.date_added END,
            last_updated_at = excluded.last_updated_at;
    )SQL";

    static constexpr const char* kUpsertMirSql = R"SQL(
        INSERT OR IGNORE INTO autodj_analysis (
            track_id, status, nominal_bpm, camelot_key, global_energy, num_beats, mir_version
        ) SELECT track_id, ?2, ?3, ?4, ?5, 0, 0 FROM tracks WHERE filepath = ?1;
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
    bump_lan_catalog_revision_unlocked();
    bool ok = execute_sql_unlocked("COMMIT;");

    if (stmt_mir) sqlite3_finalize(stmt_mir);
    sqlite3_finalize(stmt_track);
    return ok;
}

std::vector<DbTrackRecord> DatabaseManager::load_all_tracks() {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<DbTrackRecord> out;
    if (!db_) return out;

    std::string sql = std::string(kSelectTrackFullColumnsSql) +
        " ORDER BY LOWER(CASE WHEN (COALESCE(o.override_mask, 0) & 2) != 0 THEN o.artist ELSE t.artist END) ASC,"
        " LOWER(CASE WHEN (COALESCE(o.override_mask, 0) & 4) != 0 THEN o.album ELSE t.album END) ASC,"
        " CASE WHEN (COALESCE(o.override_mask, 0) & 1024) != 0 THEN o.disc_num ELSE COALESCE(t.disc_num, 1) END ASC,"
        " CASE WHEN (COALESCE(o.override_mask, 0) & 512) != 0 THEN o.track_num ELSE t.track_num END ASC,"
        " LOWER(CASE WHEN (COALESCE(o.override_mask, 0) & 1) != 0 THEN o.title ELSE t.title END) ASC;";

    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, sql.c_str(), -1, &stmt, nullptr) != SQLITE_OK) {
        return out;
    }

    while (sqlite3_step(stmt) == SQLITE_ROW) {
        DbTrackRecord r;
        hydrate_track_row_from_stmt(stmt, r);
        out.push_back(std::move(r));
    }

    sqlite3_finalize(stmt);
    return out;
}

bool DatabaseManager::load_track_by_id(uint64_t track_id, DbTrackRecord& out_rec) {
    std::lock_guard<std::mutex> lock(mutex_);
    out_rec = DbTrackRecord{};
    if (!db_ || track_id == 0) return false;

    std::string sql = std::string(kSelectTrackFullColumnsSql) + " WHERE t.track_id = ?1;";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, sql.c_str(), -1, &stmt, nullptr) != SQLITE_OK) {
        return false;
    }
    sqlite3_bind_int64(stmt, 1, static_cast<sqlite3_int64>(track_id));
    bool found = false;
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        hydrate_track_row_from_stmt(stmt, out_rec);
        found = true;
    }
    sqlite3_finalize(stmt);
    return found;
}

bool DatabaseManager::has_track(uint64_t track_id) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!db_ || track_id == 0) return false;
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, "SELECT 1 FROM tracks WHERE track_id = ?1 LIMIT 1;", -1, &stmt, nullptr) != SQLITE_OK) {
        return false;
    }
    sqlite3_bind_int64(stmt, 1, static_cast<sqlite3_int64>(track_id));
    bool exists = (sqlite3_step(stmt) == SQLITE_ROW);
    sqlite3_finalize(stmt);
    return exists;
}

bool DatabaseManager::has_track_by_filepath(const std::string& filepath, uint64_t* out_track_id) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!db_ || filepath.empty()) return false;
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, "SELECT track_id FROM tracks WHERE filepath = ?1 LIMIT 1;", -1, &stmt, nullptr) != SQLITE_OK) {
        return false;
    }
    sqlite3_bind_text(stmt, 1, filepath.c_str(), -1, SQLITE_TRANSIENT);
    bool exists = false;
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        exists = true;
        if (out_track_id) {
            *out_track_id = static_cast<uint64_t>(sqlite3_column_int64(stmt, 0));
        }
    }
    sqlite3_finalize(stmt);
    return exists;
}

bool DatabaseManager::update_track_rating(uint64_t track_id, int rating) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!db_) return false;

    static constexpr const char* kSql =
        "UPDATE tracks SET rating = ?1, last_updated_at = ?2 WHERE track_id = ?3;";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, kSql, -1, &stmt, nullptr) != SQLITE_OK) return false;

    sqlite3_bind_int(stmt, 1, std::clamp(rating, 0, 5));
    sqlite3_bind_int64(stmt, 2, current_unix_time());
    sqlite3_bind_int64(stmt, 3, static_cast<sqlite3_int64>(track_id));
    bool ok = (sqlite3_step(stmt) == SQLITE_DONE);
    sqlite3_finalize(stmt);
    return ok;
}

// =============================================================================
// DB Metadata Override Layer & File-Write Sync (Phase 7)
// =============================================================================
bool DatabaseManager::load_track_metadata_override(uint64_t track_id, DbTrackMetadataOverride& out_ovr) {
    std::lock_guard<std::mutex> lock(mutex_);
    out_ovr = DbTrackMetadataOverride{};
    if (!db_ || track_id == 0) return false;

    static constexpr const char* kSql = R"SQL(
        SELECT
            override_mask, title, artist, album, album_artist, genre,
            composer, publisher, comment, year, track_num, disc_num,
            tag_bpm, camelot_key, album_gain_db, track_gain_db, updated_at
        FROM track_metadata_overrides
        WHERE track_id = ?1;
    )SQL";

    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, kSql, -1, &stmt, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_int64(stmt, 1, static_cast<sqlite3_int64>(track_id));

    bool found = false;
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        out_ovr.track_id      = track_id;
        out_ovr.override_mask = static_cast<uint32_t>(sqlite3_column_int64(stmt, 0));
        out_ovr.title         = safe_column_text(stmt, 1);
        out_ovr.artist        = safe_column_text(stmt, 2);
        out_ovr.album         = safe_column_text(stmt, 3);
        out_ovr.album_artist  = safe_column_text(stmt, 4);
        out_ovr.genre         = safe_column_text(stmt, 5);
        out_ovr.composer      = safe_column_text(stmt, 6);
        out_ovr.publisher     = safe_column_text(stmt, 7);
        out_ovr.comment       = safe_column_text(stmt, 8);
        out_ovr.year          = sqlite3_column_int(stmt, 9);
        out_ovr.track_num     = sqlite3_column_int(stmt, 10);
        out_ovr.disc_num      = std::max(1, sqlite3_column_int(stmt, 11));
        out_ovr.tag_bpm       = static_cast<float>(sqlite3_column_double(stmt, 12));
        out_ovr.camelot_key   = static_cast<uint8_t>(std::clamp(sqlite3_column_int(stmt, 13), 0, 23));
        if (sqlite3_column_type(stmt, 14) != SQLITE_NULL) {
            out_ovr.has_album_gain = true;
            out_ovr.album_gain_db  = static_cast<float>(sqlite3_column_double(stmt, 14));
        }
        if (sqlite3_column_type(stmt, 15) != SQLITE_NULL) {
            out_ovr.has_track_gain = true;
            out_ovr.track_gain_db  = static_cast<float>(sqlite3_column_double(stmt, 15));
        }
        out_ovr.updated_at = sqlite3_column_int64(stmt, 16);
        found = true;
    }
    sqlite3_finalize(stmt);
    return found;
}

bool DatabaseManager::save_track_metadata_override(const DbTrackMetadataOverride& ovr) {
    if (ovr.track_id == 0 || ovr.override_mask == 0u) return false;

    // Load any existing override row so partial/batch updates merge cleanly
    DbTrackMetadataOverride merged;
    bool had_existing = load_track_metadata_override(ovr.track_id, merged);
    if (!had_existing) {
        merged = DbTrackMetadataOverride{};
        merged.track_id = ovr.track_id;
    }

    const uint32_t m = ovr.override_mask;
    merged.override_mask |= m;
    if (m & OVR_TITLE)        merged.title        = ovr.title;
    if (m & OVR_ARTIST)       merged.artist       = ovr.artist;
    if (m & OVR_ALBUM)        merged.album        = ovr.album;
    if (m & OVR_ALBUM_ARTIST) merged.album_artist = ovr.album_artist;
    if (m & OVR_GENRE)        merged.genre        = ovr.genre;
    if (m & OVR_COMPOSER)     merged.composer     = ovr.composer;
    if (m & OVR_PUBLISHER)    merged.publisher    = ovr.publisher;
    if (m & OVR_COMMENT)      merged.comment      = ovr.comment;
    if (m & OVR_YEAR)         merged.year         = ovr.year;
    if (m & OVR_TRACK_NUM)    merged.track_num    = ovr.track_num;
    if (m & OVR_DISC_NUM)     merged.disc_num     = std::max(1, ovr.disc_num);
    if (m & OVR_TAG_BPM)      merged.tag_bpm      = std::max(0.0f, ovr.tag_bpm);
    if (m & OVR_CAMELOT_KEY)  merged.camelot_key  = static_cast<uint8_t>(ovr.camelot_key % 24);
    if (m & OVR_ALBUM_GAIN) {
        merged.has_album_gain = ovr.has_album_gain;
        merged.album_gain_db  = ovr.album_gain_db;
    }
    if (m & OVR_TRACK_GAIN) {
        merged.has_track_gain = ovr.has_track_gain;
        merged.track_gain_db  = ovr.track_gain_db;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    if (!db_) return false;

    const int64_t now = current_unix_time();
    static constexpr const char* kUpsertOvrSql = R"SQL(
        INSERT INTO track_metadata_overrides (
            track_id, override_mask, title, artist, album, album_artist, genre,
            composer, publisher, comment, year, track_num, disc_num,
            tag_bpm, camelot_key, album_gain_db, track_gain_db, updated_at
        ) VALUES (
            ?1, ?2, ?3, ?4, ?5, ?6, ?7,
            ?8, ?9, ?10, ?11, ?12, ?13,
            ?14, ?15, ?16, ?17, ?18
        )
        ON CONFLICT(track_id) DO UPDATE SET
            override_mask = excluded.override_mask,
            title         = excluded.title,
            artist        = excluded.artist,
            album         = excluded.album,
            album_artist  = excluded.album_artist,
            genre         = excluded.genre,
            composer      = excluded.composer,
            publisher     = excluded.publisher,
            comment       = excluded.comment,
            year          = excluded.year,
            track_num     = excluded.track_num,
            disc_num      = excluded.disc_num,
            tag_bpm       = excluded.tag_bpm,
            camelot_key   = excluded.camelot_key,
            album_gain_db = excluded.album_gain_db,
            track_gain_db = excluded.track_gain_db,
            updated_at    = excluded.updated_at;
    )SQL";

    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, kUpsertOvrSql, -1, &stmt, nullptr) != SQLITE_OK) return false;

    sqlite3_bind_int64(stmt, 1,  static_cast<sqlite3_int64>(merged.track_id));
    sqlite3_bind_int64(stmt, 2,  static_cast<sqlite3_int64>(merged.override_mask));
    sqlite3_bind_text(stmt,  3,  merged.title.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt,  4,  merged.artist.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt,  5,  merged.album.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt,  6,  merged.album_artist.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt,  7,  merged.genre.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt,  8,  merged.composer.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt,  9,  merged.publisher.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt,  10, merged.comment.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(stmt,   11, merged.year);
    sqlite3_bind_int(stmt,   12, merged.track_num);
    sqlite3_bind_int(stmt,   13, std::max(1, merged.disc_num));
    sqlite3_bind_double(stmt,14, static_cast<double>(merged.tag_bpm));
    sqlite3_bind_int(stmt,   15, static_cast<int>(merged.camelot_key));
    if (merged.has_album_gain) {
        sqlite3_bind_double(stmt, 16, static_cast<double>(merged.album_gain_db));
    } else {
        sqlite3_bind_null(stmt, 16);
    }
    if (merged.has_track_gain) {
        sqlite3_bind_double(stmt, 17, static_cast<double>(merged.track_gain_db));
    } else {
        sqlite3_bind_null(stmt, 17);
    }
    sqlite3_bind_int64(stmt, 18, now);

    bool ok = (sqlite3_step(stmt) == SQLITE_DONE);
    sqlite3_finalize(stmt);

    if (ok) {
        sqlite3_stmt* u_stmt = nullptr;
        if (sqlite3_prepare_v2(db_, "UPDATE tracks SET last_updated_at = ?1 WHERE track_id = ?2;", -1, &u_stmt, nullptr) == SQLITE_OK) {
            sqlite3_bind_int64(u_stmt, 1, now);
            sqlite3_bind_int64(u_stmt, 2, static_cast<sqlite3_int64>(merged.track_id));
            sqlite3_step(u_stmt);
            sqlite3_finalize(u_stmt);
        }
    }
    return ok;
}

bool DatabaseManager::clear_track_metadata_override(uint64_t track_id, uint32_t clear_mask) {
    if (track_id == 0 || clear_mask == 0u) return false;

    DbTrackMetadataOverride existing;
    bool found = load_track_metadata_override(track_id, existing);
    if (!found) return true;

    const uint32_t remaining = existing.override_mask & (~clear_mask);

    std::lock_guard<std::mutex> lock(mutex_);
    if (!db_) return false;

    if (remaining == 0u) {
        sqlite3_stmt* stmt = nullptr;
        if (sqlite3_prepare_v2(db_, "DELETE FROM track_metadata_overrides WHERE track_id = ?1;", -1, &stmt, nullptr) != SQLITE_OK) {
            return false;
        }
        sqlite3_bind_int64(stmt, 1, static_cast<sqlite3_int64>(track_id));
        bool ok = (sqlite3_step(stmt) == SQLITE_DONE);
        sqlite3_finalize(stmt);
        return ok;
    } else {
        sqlite3_stmt* stmt = nullptr;
        if (sqlite3_prepare_v2(db_, "UPDATE track_metadata_overrides SET override_mask = ?1, updated_at = ?2 WHERE track_id = ?3;",
                               -1, &stmt, nullptr) != SQLITE_OK) {
            return false;
        }
        sqlite3_bind_int64(stmt, 1, static_cast<sqlite3_int64>(remaining));
        sqlite3_bind_int64(stmt, 2, current_unix_time());
        sqlite3_bind_int64(stmt, 3, static_cast<sqlite3_int64>(track_id));
        bool ok = (sqlite3_step(stmt) == SQLITE_DONE);
        sqlite3_finalize(stmt);
        return ok;
    }
}

bool DatabaseManager::update_track_after_file_write(const DbTrackRecord& updated_rec, uint32_t clear_override_mask) {
    if (updated_rec.filepath.empty() && updated_rec.track_id == 0) return false;

    // Resolve persisted track_id (by track_id or filepath)
    uint64_t persisted_tid = updated_rec.track_id;
    if (persisted_tid == 0 || !has_track(persisted_tid)) {
        if (!has_track_by_filepath(updated_rec.filepath, &persisted_tid)) {
            return false;
        }
    }

    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!db_) return false;

        const int64_t now = current_unix_time();
        static constexpr const char* kUpdateSql = R"SQL(
            UPDATE tracks SET
                mtime           = ?1,
                file_size       = ?2,
                title           = ?3,
                artist          = ?4,
                artist_hash     = ?5,
                album           = ?6,
                album_hash      = ?7,
                album_artist    = ?8,
                genre           = ?9,
                composer        = ?10,
                publisher       = ?11,
                comment         = ?12,
                codec_type      = ?13,
                year            = ?14,
                track_num       = ?15,
                disc_num        = ?16,
                duration_sec    = ?17,
                bitrate_kbps    = ?18,
                sample_rate     = ?19,
                channels        = ?20,
                album_gain_db   = ?21,
                track_gain_db   = ?22,
                tag_bpm         = ?23,
                last_updated_at = ?24
            WHERE track_id = ?25;
        )SQL";

        sqlite3_stmt* stmt = nullptr;
        if (sqlite3_prepare_v2(db_, kUpdateSql, -1, &stmt, nullptr) != SQLITE_OK) return false;

        sqlite3_bind_int64(stmt,  1,  updated_rec.mtime);
        sqlite3_bind_int64(stmt,  2,  static_cast<sqlite3_int64>(updated_rec.file_size));
        sqlite3_bind_text(stmt,   3,  updated_rec.title.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt,   4,  updated_rec.artist.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(stmt,  5,  static_cast<sqlite3_int64>(updated_rec.artist_hash));
        sqlite3_bind_text(stmt,   6,  updated_rec.album.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(stmt,  7,  static_cast<sqlite3_int64>(updated_rec.album_hash));
        sqlite3_bind_text(stmt,   8,  updated_rec.album_artist.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt,   9,  updated_rec.genre.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt,   10, updated_rec.composer.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt,   11, updated_rec.publisher.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt,   12, updated_rec.comment.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt,   13, updated_rec.codec_type.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int(stmt,    14, updated_rec.year);
        sqlite3_bind_int(stmt,    15, updated_rec.track_num);
        sqlite3_bind_int(stmt,    16, std::max(1, updated_rec.disc_num));
        sqlite3_bind_double(stmt, 17, updated_rec.duration_sec);
        sqlite3_bind_int(stmt,    18, updated_rec.bitrate_kbps);
        sqlite3_bind_int(stmt,    19, updated_rec.sample_rate);
        sqlite3_bind_int(stmt,    20, updated_rec.channels);
        if (updated_rec.has_album_gain) {
            sqlite3_bind_double(stmt, 21, static_cast<double>(updated_rec.album_gain_db));
        } else {
            sqlite3_bind_null(stmt, 21);
        }
        if (updated_rec.has_track_gain) {
            sqlite3_bind_double(stmt, 22, static_cast<double>(updated_rec.track_gain_db));
        } else {
            sqlite3_bind_null(stmt, 22);
        }
        sqlite3_bind_double(stmt, 23, static_cast<double>(std::max(0.0f, updated_rec.tag_bpm)));
        sqlite3_bind_int64(stmt,  24, now);
        sqlite3_bind_int64(stmt,  25, static_cast<sqlite3_int64>(persisted_tid));

        bool ok = (sqlite3_step(stmt) == SQLITE_DONE);
        sqlite3_finalize(stmt);
        if (!ok) return false;

        if ((clear_override_mask & OVR_CAMELOT_KEY) != 0u) {
            sqlite3_stmt* k_stmt = nullptr;
            if (sqlite3_prepare_v2(db_, "UPDATE autodj_analysis SET camelot_key = ?1 WHERE track_id = ?2;",
                                   -1, &k_stmt, nullptr) == SQLITE_OK) {
                sqlite3_bind_int(k_stmt, 1, static_cast<int>(updated_rec.camelot_key % 24));
                sqlite3_bind_int64(k_stmt, 2, static_cast<sqlite3_int64>(persisted_tid));
                sqlite3_step(k_stmt);
                sqlite3_finalize(k_stmt);
            }
        }
    }

    if (clear_override_mask != 0u) {
        clear_track_metadata_override(persisted_tid, clear_override_mask);
    }
    return true;
}

bool DatabaseManager::delete_track(uint64_t track_id) {
    if (track_id == 0) return false;
    return delete_tracks({track_id}) > 0;
}

int DatabaseManager::delete_tracks(const std::vector<uint64_t>& track_ids) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!db_ || track_ids.empty()) return 0;

    sqlite3_stmt* del_stmt = nullptr;
    if (sqlite3_prepare_v2(db_, "DELETE FROM tracks WHERE track_id = ?1;", -1, &del_stmt, nullptr) != SQLITE_OK) {
        return 0;
    }

    execute_sql_unlocked("BEGIN IMMEDIATE TRANSACTION;");
    int deleted = 0;
    for (uint64_t tid : track_ids) {
        if (tid == 0) continue;
        sqlite3_reset(del_stmt);
        sqlite3_bind_int64(del_stmt, 1, static_cast<sqlite3_int64>(tid));
        if (sqlite3_step(del_stmt) == SQLITE_DONE) {
            deleted += sqlite3_changes(db_);
        }
    }
    execute_sql_unlocked("COMMIT;");
    sqlite3_finalize(del_stmt);
    return deleted;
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
            if (fp.empty() || !std::filesystem::exists(fs_from_utf8(fp), ec)) {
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

    const std::string ver_str = std::to_string(kCurrentMirVersion);
    std::string sql = std::string(kSelectTrackFullColumnsSql) +
        (include_failed
            ? (" WHERE COALESCE(a.status, 0) != 1 OR COALESCE(a.mir_version, 0) < " + ver_str + " ORDER BY t.track_id ASC;")
            : (" WHERE COALESCE(a.status, 0) = 0 OR (COALESCE(a.status, 0) = 1 AND COALESCE(a.mir_version, 0) < " + ver_str + ") ORDER BY t.track_id ASC;"));

    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, sql.c_str(), -1, &stmt, nullptr) != SQLITE_OK) {
        return out;
    }

    while (sqlite3_step(stmt) == SQLITE_ROW) {
        DbTrackRecord r;
        hydrate_track_row_from_stmt(stmt, r);
        out.push_back(std::move(r));
    }
    sqlite3_finalize(stmt);
    return out;
}

std::vector<DbTrackRecord> DatabaseManager::load_mir_tracks_by_ids(const std::vector<uint64_t>& track_ids,
                                                                   bool only_stale_or_pending) {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<DbTrackRecord> out;
    if (!db_ || track_ids.empty()) return out;

    std::string sql = std::string(kSelectTrackFullColumnsSql) + " WHERE t.track_id = ?1;";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, sql.c_str(), -1, &stmt, nullptr) != SQLITE_OK) {
        return out;
    }

    out.reserve(track_ids.size());
    for (uint64_t tid : track_ids) {
        if (tid == 0) continue;
        sqlite3_reset(stmt);
        sqlite3_bind_int64(stmt, 1, static_cast<sqlite3_int64>(tid));
        if (sqlite3_step(stmt) == SQLITE_ROW) {
            DbTrackRecord r;
            hydrate_track_row_from_stmt(stmt, r);
            if (!only_stale_or_pending || r.mir_status != 1 || r.mir_version < kCurrentMirVersion) {
                out.push_back(std::move(r));
            }
        }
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
            track_id, status, nominal_bpm, camelot_key, global_energy, num_beats, beats_blob,
            mir_version, waveform_blob, arousal, valence
        ) VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11)
        ON CONFLICT(track_id) DO UPDATE SET
            status        = excluded.status,
            nominal_bpm   = excluded.nominal_bpm,
            camelot_key   = excluded.camelot_key,
            global_energy = excluded.global_energy,
            num_beats     = excluded.num_beats,
            beats_blob    = excluded.beats_blob,
            mir_version   = excluded.mir_version,
            waveform_blob = excluded.waveform_blob,
            arousal       = excluded.arousal,
            valence       = excluded.valence;
    )SQL";

    static constexpr const char* kDeleteCuesSql =
        "DELETE FROM autodj_cues WHERE track_id = ?1;";

    static constexpr const char* kInsertCueSql = R"SQL(
        INSERT INTO autodj_cues (
            track_id, section_type, beat_index, timestamp_sec, phrase_bars,
            camelot_key, rms_low, rms_mid, rms_high, vocal_prob, mfcc_blob,
            side_mid_ratio, onset_density
        ) VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11, ?12, ?13);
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
        const int save_ver = (a.mir_version > 0) ? a.mir_version : kCurrentMirVersion;
        sqlite3_bind_int(stmt_ana, 8, save_ver);
        if (!a.waveform_rgb.empty()) {
            sqlite3_bind_blob(stmt_ana, 9, a.waveform_rgb.data(),
                              static_cast<int>(a.waveform_rgb.size()), SQLITE_TRANSIENT);
        } else {
            sqlite3_bind_null(stmt_ana, 9);
        }
        sqlite3_bind_double(stmt_ana, 10, static_cast<double>(std::clamp(a.arousal, 0.0f, 1.0f)));
        sqlite3_bind_double(stmt_ana, 11, static_cast<double>(std::clamp(a.valence, 0.0f, 1.0f)));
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
            sqlite3_bind_double(stmt_cue,12, static_cast<double>(std::clamp(c.side_mid_ratio, 0.0f, 4.0f)));
            sqlite3_bind_double(stmt_cue,13, static_cast<double>(std::clamp(c.onset_density, 0.0f, 1.0f)));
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
        SELECT status, nominal_bpm, camelot_key, global_energy, num_beats, beats_blob,
               COALESCE(mir_version, 0), waveform_blob, COALESCE(arousal, 0.5), COALESCE(valence, 0.5)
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

    out_analysis.mir_version = sqlite3_column_int(stmt, 6);
    const void* wf_ptr       = sqlite3_column_blob(stmt, 7);
    int wf_bytes             = sqlite3_column_bytes(stmt, 7);
    if (wf_ptr && wf_bytes > 0) {
        out_analysis.waveform_rgb.resize(static_cast<size_t>(wf_bytes));
        std::memcpy(out_analysis.waveform_rgb.data(), wf_ptr, static_cast<size_t>(wf_bytes));
    }
    out_analysis.arousal = static_cast<float>(std::clamp(sqlite3_column_double(stmt, 8), 0.0, 1.0));
    out_analysis.valence = static_cast<float>(std::clamp(sqlite3_column_double(stmt, 9), 0.0, 1.0));
    sqlite3_finalize(stmt);

    static constexpr const char* kSelectCuesSql = R"SQL(
        SELECT section_type, beat_index, timestamp_sec, phrase_bars, camelot_key,
               rms_low, rms_mid, rms_high, vocal_prob, mfcc_blob,
               COALESCE(side_mid_ratio, 0.0), COALESCE(onset_density, 0.0)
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
            c.side_mid_ratio     = static_cast<float>(std::clamp(sqlite3_column_double(cstmt, 10), 0.0, 4.0));
            c.onset_density      = static_cast<float>(std::clamp(sqlite3_column_double(cstmt, 11), 0.0, 1.0));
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
            h.history_id, h.track_id, t.filepath,
            CASE WHEN (COALESCE(o.override_mask, 0) & 1) != 0 THEN o.title ELSE t.title END,
            CASE WHEN (COALESCE(o.override_mask, 0) & 2) != 0 THEN o.artist ELSE t.artist END,
            CASE WHEN (COALESCE(o.override_mask, 0) & 4) != 0 THEN o.album ELSE t.album END,
            t.duration_sec,
            h.played_at, h.autodj_session
        FROM play_history h
        INNER JOIN tracks t ON t.track_id = h.track_id
        LEFT JOIN track_metadata_overrides o ON o.track_id = t.track_id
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
    std::ofstream ofs(fs_from_utf8(m3u_path), std::ios::out | std::ios::trunc);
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
    const std::filesystem::path m3u_fp = fs_from_utf8(m3u_path);
    std::ifstream ifs(m3u_fp);
    if (!ifs.is_open()) return paths;

    std::error_code ec;
    std::filesystem::path base_dir = m3u_fp.parent_path();

    std::string line;
    while (std::getline(ifs, line)) {
        // Strip UTF-8 BOM on first line if present
        if (line.size() >= 3 &&
            static_cast<unsigned char>(line[0]) == 0xEF &&
            static_cast<unsigned char>(line[1]) == 0xBB &&
            static_cast<unsigned char>(line[2]) == 0xBF) {
            line.erase(0, 3);
        }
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
        // Strip file:// URI prefix if present (handling file:///C:/... on Windows)
        if (raw_path.rfind("file://", 0) == 0) {
            raw_path = raw_path.substr(7);
#ifdef _WIN32
            if (raw_path.size() >= 3 && raw_path[0] == '/' &&
                std::isalpha(static_cast<unsigned char>(raw_path[1])) && raw_path[2] == ':') {
                raw_path.erase(0, 1);
            }
#endif
        }

        std::filesystem::path p = fs_from_utf8(raw_path);
        if (p.is_relative()) {
            p = base_dir / p;
        }
        std::filesystem::path canon = std::filesystem::weakly_canonical(p, ec);
        paths.push_back(fs_to_utf8(ec ? p : canon));
    }
    return paths;
}

// =============================================================================
// Persistent Player Session State
// =============================================================================
bool DatabaseManager::save_session_state(const DbSessionState& state,
                                         bool write_session_row,
                                         bool write_queue) {
    if (!write_session_row && !write_queue) {
        return true;
    }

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
            close_to_tray, ui_scale_mode, table_column_mask,
            tracks_table_layout, artists_table_layout, albums_table_layout,
            autodj_source_idx, music_square_valence, music_square_arousal, music_square_sharpness,
            full_vis_mode, aero_tint_preset, aero_glass_opacity,
            music_square_enabled, standard_crossfade_sec, active_theme_key,
            autodj_allow_fx_transitions
        ) VALUES (
            1,
            ?1, ?2, ?3,
            ?4, ?5,
            ?6, ?7, ?8,
            ?9, ?10,
            ?11, ?12, ?13, ?14, ?15,
            ?16, ?17, ?18, ?19, ?20,
            ?21, ?22, ?23,
            ?24, ?25, ?26, ?27, ?28, ?29, ?30,
            ?31, ?32, ?33,
            ?34, ?35, ?36, ?37,
            ?38, ?39, ?40,
            ?41, ?42, ?43,
            ?44
        );
    )SQL";

    sqlite3_stmt* stmt = nullptr;
    if (write_session_row) {
        if (sqlite3_prepare_v2(db_, kUpsertSessionSql, -1, &stmt, nullptr) != SQLITE_OK) {
            return false;
        }
    }

    execute_sql_unlocked("BEGIN IMMEDIATE TRANSACTION;");

    bool ok = true;
    if (write_session_row && stmt) {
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
        sqlite3_bind_text(stmt,   31, state.tracks_table_layout.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt,   32, state.artists_table_layout.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt,   33, state.albums_table_layout.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int(stmt,    34, state.autodj_source_idx);
        sqlite3_bind_double(stmt, 35, static_cast<double>(state.music_square_valence));
        sqlite3_bind_double(stmt, 36, static_cast<double>(state.music_square_arousal));
        sqlite3_bind_double(stmt, 37, static_cast<double>(state.music_square_sharpness));
        sqlite3_bind_int(stmt,    38, state.full_vis_mode);
        sqlite3_bind_int(stmt,    39, state.aero_tint_preset);
        sqlite3_bind_double(stmt, 40, static_cast<double>(state.aero_glass_opacity));
        sqlite3_bind_int(stmt,    41, state.music_square_enabled ? 1 : 0);
        sqlite3_bind_double(stmt, 42, static_cast<double>(state.standard_crossfade_sec));
        sqlite3_bind_text(stmt,   43, state.active_theme_key.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int(stmt,    44, state.autodj_allow_fx_transitions ? 1 : 0);

        ok = (sqlite3_step(stmt) == SQLITE_DONE);
        sqlite3_finalize(stmt);
    }

    if (write_queue) {
        execute_sql_unlocked("DELETE FROM session_queue;");
        if (!state.queue_items.empty()) {
            sqlite3_stmt* q_stmt = nullptr;
            if (sqlite3_prepare_v2(db_, "INSERT INTO session_queue(position, track_id, filepath) VALUES (?1, ?2, ?3);",
                                   -1, &q_stmt, nullptr) == SQLITE_OK) {
                int pos = 0;
                for (const auto& item : state.queue_items) {
                    if (item.track_id == 0 && item.filepath.empty()) continue;
                    sqlite3_reset(q_stmt);
                    sqlite3_bind_int(q_stmt, 1, pos++);
                    if (item.track_id != 0) {
                        sqlite3_bind_int64(q_stmt, 2, static_cast<sqlite3_int64>(item.track_id));
                        sqlite3_bind_text(q_stmt, 3, "", -1, SQLITE_STATIC);
                    } else {
                        // Untracked queue item: persist by filepath only
                        sqlite3_bind_int64(q_stmt, 2, 0);
                        sqlite3_bind_text(q_stmt, 3, item.filepath.c_str(), -1, SQLITE_TRANSIENT);
                    }
                    sqlite3_step(q_stmt);
                }
                sqlite3_finalize(q_stmt);
            }
        } else if (!state.queue_track_ids.empty()) {
            sqlite3_stmt* q_stmt = nullptr;
            if (sqlite3_prepare_v2(db_, "INSERT INTO session_queue(position, track_id, filepath) VALUES (?1, ?2, '');",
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
    }

    const bool committed = execute_sql_unlocked("COMMIT;") && ok;
    if (committed) {
        if (write_session_row) session_row_writes_++;
        if (write_queue)       session_queue_writes_++;
    }
    return committed;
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
            COALESCE(table_column_mask, 0),
            COALESCE(tracks_table_layout, ''),
            COALESCE(artists_table_layout, ''),
            COALESCE(albums_table_layout, ''),
            COALESCE(autodj_source_idx, 0),
            COALESCE(music_square_valence, 0.5),
            COALESCE(music_square_arousal, 0.5),
            COALESCE(music_square_sharpness, 0.35),
            COALESCE(full_vis_mode, 0),
            COALESCE(aero_tint_preset, 0),
            COALESCE(aero_glass_opacity, 0.62),
            COALESCE(music_square_enabled, 0),
            COALESCE(standard_crossfade_sec, 0.0),
            COALESCE(active_theme_key, ''),
            COALESCE(autodj_allow_fx_transitions, 1)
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
    out_state.table_column_mask    = static_cast<uint64_t>(sqlite3_column_int64(stmt, 29));
    out_state.tracks_table_layout    = safe_column_text(stmt, 30);
    out_state.artists_table_layout   = safe_column_text(stmt, 31);
    out_state.albums_table_layout    = safe_column_text(stmt, 32);
    out_state.autodj_source_idx      = sqlite3_column_int(stmt, 33);
    out_state.music_square_valence   = static_cast<float>(sqlite3_column_double(stmt, 34));
    out_state.music_square_arousal   = static_cast<float>(sqlite3_column_double(stmt, 35));
    out_state.music_square_sharpness = static_cast<float>(sqlite3_column_double(stmt, 36));
    out_state.full_vis_mode          = sqlite3_column_int(stmt, 37);
    out_state.aero_tint_preset       = sqlite3_column_int(stmt, 38);
    out_state.aero_glass_opacity     = static_cast<float>(sqlite3_column_double(stmt, 39));
    out_state.music_square_enabled   = (sqlite3_column_int(stmt, 40) != 0);
    out_state.standard_crossfade_sec = static_cast<float>(sqlite3_column_double(stmt, 41));
    out_state.active_theme_key       = safe_column_text(stmt, 42);
    out_state.autodj_allow_fx_transitions = (sqlite3_column_int(stmt, 43) != 0);

    sqlite3_finalize(stmt);

    out_state.queue_track_ids.clear();
    out_state.queue_items.clear();
    sqlite3_stmt* q_stmt = nullptr;
    if (sqlite3_prepare_v2(db_, "SELECT track_id, COALESCE(filepath, '') FROM session_queue ORDER BY position ASC;",
                           -1, &q_stmt, nullptr) == SQLITE_OK) {
        while (sqlite3_step(q_stmt) == SQLITE_ROW) {
            DbSessionQueueItem item;
            item.track_id = static_cast<uint64_t>(sqlite3_column_int64(q_stmt, 0));
            item.filepath = safe_column_text(q_stmt, 1);
            if (item.track_id != 0) {
                out_state.queue_track_ids.push_back(item.track_id);
            }
            if (item.track_id != 0 || !item.filepath.empty()) {
                out_state.queue_items.push_back(std::move(item));
            }
        }
        sqlite3_finalize(q_stmt);
    }

    return true;
}

// =============================================================================
// LAN Mesh Node Configuration & Paired Peers (Track N1)
// =============================================================================
bool DatabaseManager::load_lan_node_config(DbLanNodeConfig& out_cfg) {
    std::lock_guard<std::mutex> lock(mutex_);
    out_cfg = DbLanNodeConfig{};
    if (!db_) return false;

    static constexpr const char* kSql = R"SQL(
        SELECT lan_enabled, node_uuid, display_name, https_port, discovery_port,
               cert_pem, privkey_pem, cert_fingerprint, catalog_revision
        FROM lan_node_config WHERE id = 1;
    )SQL";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, kSql, -1, &stmt, nullptr) != SQLITE_OK) return false;

    bool found = false;
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        found                    = true;
        out_cfg.lan_enabled      = (sqlite3_column_int(stmt, 0) != 0);
        out_cfg.node_uuid        = safe_column_text(stmt, 1);
        out_cfg.display_name     = safe_column_text(stmt, 2);
        out_cfg.https_port       = static_cast<uint16_t>(std::clamp(sqlite3_column_int(stmt, 3), 0, 65535));
        out_cfg.discovery_port   = static_cast<uint16_t>(std::clamp(sqlite3_column_int(stmt, 4), 0, 65535));
        out_cfg.cert_pem         = safe_column_text(stmt, 5);
        out_cfg.privkey_pem      = safe_column_text(stmt, 6);
        out_cfg.cert_fingerprint = safe_column_text(stmt, 7);
        out_cfg.catalog_revision = std::max<int64_t>(1, sqlite3_column_int64(stmt, 8));
    }
    sqlite3_finalize(stmt);
    return found;
}

bool DatabaseManager::save_lan_node_config(const DbLanNodeConfig& cfg) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!db_) return false;

    static constexpr const char* kSql = R"SQL(
        INSERT INTO lan_node_config (
            id, lan_enabled, node_uuid, display_name, https_port, discovery_port,
            cert_pem, privkey_pem, cert_fingerprint, catalog_revision
        ) VALUES (
            1, ?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9
        )
        ON CONFLICT(id) DO UPDATE SET
            lan_enabled      = excluded.lan_enabled,
            node_uuid        = excluded.node_uuid,
            display_name     = excluded.display_name,
            https_port       = excluded.https_port,
            discovery_port   = excluded.discovery_port,
            cert_pem         = excluded.cert_pem,
            privkey_pem      = excluded.privkey_pem,
            cert_fingerprint = excluded.cert_fingerprint,
            catalog_revision = CASE WHEN excluded.catalog_revision > lan_node_config.catalog_revision
                                    THEN excluded.catalog_revision
                                    ELSE lan_node_config.catalog_revision END;
    )SQL";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, kSql, -1, &stmt, nullptr) != SQLITE_OK) return false;

    sqlite3_bind_int(stmt, 1, cfg.lan_enabled ? 1 : 0);
    sqlite3_bind_text(stmt, 2, cfg.node_uuid.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 3, cfg.display_name.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(stmt, 4, static_cast<int>(cfg.https_port));
    sqlite3_bind_int(stmt, 5, static_cast<int>(cfg.discovery_port));
    sqlite3_bind_text(stmt, 6, cfg.cert_pem.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 7, cfg.privkey_pem.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 8, cfg.cert_fingerprint.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(stmt, 9, std::max<int64_t>(1, cfg.catalog_revision));

    bool ok = (sqlite3_step(stmt) == SQLITE_DONE);
    sqlite3_finalize(stmt);
    return ok;
}

int64_t DatabaseManager::bump_lan_catalog_revision() {
    std::lock_guard<std::mutex> lock(mutex_);
    return bump_lan_catalog_revision_unlocked();
}

bool DatabaseManager::upsert_network_peer(const DbNetworkPeer& peer) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!db_ || peer.peer_uuid.empty() || peer.cert_fingerprint.empty() || peer.auth_token_hex.empty()) {
        return false;
    }

    static constexpr const char* kSql = R"SQL(
        INSERT INTO network_peers (
            peer_uuid, display_name, last_host, https_port, cert_fingerprint, auth_token_hex,
            paired_at, last_seen_at, last_synced_rev, remote_track_cnt, muted
        ) VALUES (
            ?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11
        )
        ON CONFLICT(peer_uuid) DO UPDATE SET
            display_name     = excluded.display_name,
            last_host        = CASE WHEN excluded.last_host != '' THEN excluded.last_host ELSE network_peers.last_host END,
            https_port       = CASE WHEN excluded.https_port > 0 THEN excluded.https_port ELSE network_peers.https_port END,
            cert_fingerprint = excluded.cert_fingerprint,
            auth_token_hex   = excluded.auth_token_hex,
            paired_at        = CASE WHEN network_peers.paired_at > 0 THEN network_peers.paired_at ELSE excluded.paired_at END,
            last_seen_at     = CASE WHEN excluded.last_seen_at > 0 THEN excluded.last_seen_at ELSE network_peers.last_seen_at END,
            last_synced_rev  = CASE WHEN excluded.last_synced_rev > 0 THEN excluded.last_synced_rev ELSE network_peers.last_synced_rev END,
            remote_track_cnt = CASE WHEN excluded.remote_track_cnt >= 0 THEN excluded.remote_track_cnt ELSE network_peers.remote_track_cnt END,
            muted            = excluded.muted;
    )SQL";

    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, kSql, -1, &stmt, nullptr) != SQLITE_OK) return false;

    const int64_t now = current_unix_time();
    sqlite3_bind_text(stmt, 1, peer.peer_uuid.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 2, peer.display_name.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 3, peer.last_host.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(stmt, 4, static_cast<int>(peer.https_port));
    sqlite3_bind_text(stmt, 5, peer.cert_fingerprint.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 6, peer.auth_token_hex.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(stmt, 7, peer.paired_at > 0 ? peer.paired_at : now);
    sqlite3_bind_int64(stmt, 8, peer.last_seen_at);
    sqlite3_bind_int64(stmt, 9, peer.last_synced_rev);
    sqlite3_bind_int(stmt, 10, peer.remote_track_cnt);
    sqlite3_bind_int(stmt, 11, peer.muted ? 1 : 0);

    bool ok = (sqlite3_step(stmt) == SQLITE_DONE);
    sqlite3_finalize(stmt);
    return ok;
}

std::vector<DbNetworkPeer> DatabaseManager::list_network_peers() {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<DbNetworkPeer> out;
    if (!db_) return out;

    static constexpr const char* kSql = R"SQL(
        SELECT peer_uuid, display_name, last_host, https_port, cert_fingerprint, auth_token_hex,
               paired_at, last_seen_at, last_synced_rev, remote_track_cnt, muted
        FROM network_peers
        ORDER BY LOWER(display_name) ASC, peer_uuid ASC;
    )SQL";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, kSql, -1, &stmt, nullptr) != SQLITE_OK) return out;

    while (sqlite3_step(stmt) == SQLITE_ROW) {
        DbNetworkPeer p;
        p.peer_uuid        = safe_column_text(stmt, 0);
        p.display_name     = safe_column_text(stmt, 1);
        p.last_host        = safe_column_text(stmt, 2);
        p.https_port       = static_cast<uint16_t>(std::clamp(sqlite3_column_int(stmt, 3), 0, 65535));
        p.cert_fingerprint = safe_column_text(stmt, 4);
        p.auth_token_hex   = safe_column_text(stmt, 5);
        p.paired_at        = sqlite3_column_int64(stmt, 6);
        p.last_seen_at     = sqlite3_column_int64(stmt, 7);
        p.last_synced_rev  = sqlite3_column_int64(stmt, 8);
        p.remote_track_cnt = sqlite3_column_int(stmt, 9);
        p.muted            = (sqlite3_column_int(stmt, 10) != 0);
        out.push_back(std::move(p));
    }
    sqlite3_finalize(stmt);
    return out;
}

bool DatabaseManager::get_network_peer(const std::string& peer_uuid, DbNetworkPeer& out_peer) {
    std::lock_guard<std::mutex> lock(mutex_);
    out_peer = DbNetworkPeer{};
    if (!db_ || peer_uuid.empty()) return false;

    static constexpr const char* kSql = R"SQL(
        SELECT peer_uuid, display_name, last_host, https_port, cert_fingerprint, auth_token_hex,
               paired_at, last_seen_at, last_synced_rev, remote_track_cnt, muted
        FROM network_peers WHERE peer_uuid = ?1;
    )SQL";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, kSql, -1, &stmt, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_text(stmt, 1, peer_uuid.c_str(), -1, SQLITE_TRANSIENT);

    bool found = false;
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        found                     = true;
        out_peer.peer_uuid        = safe_column_text(stmt, 0);
        out_peer.display_name     = safe_column_text(stmt, 1);
        out_peer.last_host        = safe_column_text(stmt, 2);
        out_peer.https_port       = static_cast<uint16_t>(std::clamp(sqlite3_column_int(stmt, 3), 0, 65535));
        out_peer.cert_fingerprint = safe_column_text(stmt, 4);
        out_peer.auth_token_hex   = safe_column_text(stmt, 5);
        out_peer.paired_at        = sqlite3_column_int64(stmt, 6);
        out_peer.last_seen_at     = sqlite3_column_int64(stmt, 7);
        out_peer.last_synced_rev  = sqlite3_column_int64(stmt, 8);
        out_peer.remote_track_cnt = sqlite3_column_int(stmt, 9);
        out_peer.muted            = (sqlite3_column_int(stmt, 10) != 0);
    }
    sqlite3_finalize(stmt);
    return found;
}

bool DatabaseManager::update_network_peer_seen(const std::string& peer_uuid,
                                               const std::string& display_name,
                                               const std::string& last_host,
                                               uint16_t https_port,
                                               int64_t seen_at,
                                               int remote_track_cnt) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!db_ || peer_uuid.empty()) return false;

    static constexpr const char* kSql = R"SQL(
        UPDATE network_peers
        SET display_name     = CASE WHEN ?2 != '' THEN ?2 ELSE display_name END,
            last_host        = CASE WHEN ?3 != '' THEN ?3 ELSE last_host END,
            https_port       = CASE WHEN ?4 > 0  THEN ?4 ELSE https_port END,
            last_seen_at     = ?5,
            remote_track_cnt = CASE WHEN ?6 >= 0 THEN ?6 ELSE remote_track_cnt END
        WHERE peer_uuid = ?1;
    )SQL";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, kSql, -1, &stmt, nullptr) != SQLITE_OK) return false;

    sqlite3_bind_text(stmt, 1, peer_uuid.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 2, display_name.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 3, last_host.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(stmt, 4, static_cast<int>(https_port));
    sqlite3_bind_int64(stmt, 5, seen_at);
    sqlite3_bind_int(stmt, 6, remote_track_cnt);

    bool ok = (sqlite3_step(stmt) == SQLITE_DONE) && (sqlite3_changes(db_) > 0);
    sqlite3_finalize(stmt);
    return ok;
}

bool DatabaseManager::set_network_peer_muted(const std::string& peer_uuid, bool muted) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!db_ || peer_uuid.empty()) return false;

    static constexpr const char* kSql = "UPDATE network_peers SET muted = ?2 WHERE peer_uuid = ?1;";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, kSql, -1, &stmt, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_text(stmt, 1, peer_uuid.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(stmt, 2, muted ? 1 : 0);
    bool ok = (sqlite3_step(stmt) == SQLITE_DONE) && (sqlite3_changes(db_) > 0);
    sqlite3_finalize(stmt);
    return ok;
}

bool DatabaseManager::remove_network_peer(const std::string& peer_uuid) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!db_ || peer_uuid.empty()) return false;

    static constexpr const char* kSql = "DELETE FROM network_peers WHERE peer_uuid = ?1;";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, kSql, -1, &stmt, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_text(stmt, 1, peer_uuid.c_str(), -1, SQLITE_TRANSIENT);
    bool ok = (sqlite3_step(stmt) == SQLITE_DONE);
    sqlite3_finalize(stmt);
    return ok;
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
