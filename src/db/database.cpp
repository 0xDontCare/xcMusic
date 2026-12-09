#include "db/database.hpp"
#include "db/library_scanner.hpp"
#include "platform/platform_fs.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <unordered_set>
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
    r.audio_hash      = static_cast<uint64_t>(sqlite3_column_int64(stmt, 55));
    {
        const int raw_tk = sqlite3_column_int(stmt, 56);
        r.tag_camelot_key = (raw_tk >= 0 && raw_tk < 24) ? raw_tk : -1;
    }
    r.tag_mood        = safe_column_text(stmt, 57);
    if (mask & OVR_CAMELOT_KEY) {
        r.tag_camelot_key = static_cast<int>(r.camelot_key);
    } else if (r.tag_camelot_key >= 0 && r.tag_camelot_key < 24) {
        r.camelot_key = static_cast<uint8_t>(r.tag_camelot_key);
    }
    r.recording_key   = DatabaseManager::compute_recording_key(
        r.artist, r.album, r.disc_num, r.track_num, r.title);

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
        COALESCE(a.valence, 0.5),
        COALESCE(t.audio_hash, 0),
        COALESCE(t.tag_camelot_key, -1),
        COALESCE(t.tag_mood, '')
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
    shared_track_count_valid_  = false;
    cached_shared_track_count_ = 0;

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
    shared_track_count_valid_  = false;
    cached_shared_track_count_ = 0;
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
            tag_camelot_key INTEGER NOT NULL DEFAULT -1,
            tag_mood        TEXT NOT NULL DEFAULT '',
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
            catalog_revision INTEGER NOT NULL DEFAULT 1,
            firewall_ack_sig TEXT NOT NULL DEFAULT ''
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

        CREATE TABLE IF NOT EXISTS lan_deleted_tracks (
            track_id    INTEGER PRIMARY KEY,
            deleted_rev INTEGER NOT NULL
        );

        CREATE INDEX IF NOT EXISTS idx_lan_deleted_rev ON lan_deleted_tracks(deleted_rev);

        CREATE TABLE IF NOT EXISTS radio_config (
            id                  INTEGER PRIMARY KEY CHECK (id = 1),
            radio_enabled       INTEGER NOT NULL DEFAULT 0,
            station_name        TEXT NOT NULL DEFAULT '',
            bind_address        TEXT NOT NULL DEFAULT '0.0.0.0',
            port                INTEGER NOT NULL DEFAULT 42880,
            bitrate_kbps        INTEGER NOT NULL DEFAULT 128,
            public_stream       INTEGER NOT NULL DEFAULT 1,
            tls_mode            INTEGER NOT NULL DEFAULT 0,
            custom_cert_path    TEXT NOT NULL DEFAULT '',
            custom_key_path     TEXT NOT NULL DEFAULT '',
            public_url          TEXT NOT NULL DEFAULT '',
            cert_pem            TEXT NOT NULL DEFAULT '',
            privkey_pem         TEXT NOT NULL DEFAULT '',
            cert_fingerprint    TEXT NOT NULL DEFAULT '',
            mute_local_speakers INTEGER NOT NULL DEFAULT 0,
            firewall_ack_sig    TEXT NOT NULL DEFAULT ''
        );

        CREATE TABLE IF NOT EXISTS radio_users (
            user_id       INTEGER PRIMARY KEY AUTOINCREMENT,
            username      TEXT NOT NULL UNIQUE COLLATE NOCASE,
            can_control   INTEGER NOT NULL DEFAULT 1,
            can_download  INTEGER NOT NULL DEFAULT 0,
            revoked       INTEGER NOT NULL DEFAULT 0,
            created_at    INTEGER NOT NULL DEFAULT 0,
            last_seen_at  INTEGER NOT NULL DEFAULT 0
        );

        CREATE TABLE IF NOT EXISTS radio_pairing_tokens (
            token_id    INTEGER PRIMARY KEY AUTOINCREMENT,
            user_id     INTEGER NOT NULL REFERENCES radio_users(user_id) ON DELETE CASCADE,
            code_hash   TEXT NOT NULL UNIQUE,
            created_at  INTEGER NOT NULL,
            expires_at  INTEGER NOT NULL,
            used_at     INTEGER NOT NULL DEFAULT 0
        );

        CREATE INDEX IF NOT EXISTS idx_radio_pairing_user ON radio_pairing_tokens(user_id);

        CREATE TABLE IF NOT EXISTS radio_sessions (
            session_id   INTEGER PRIMARY KEY AUTOINCREMENT,
            user_id      INTEGER NOT NULL REFERENCES radio_users(user_id) ON DELETE CASCADE,
            device_name  TEXT NOT NULL DEFAULT '',
            token_hash   TEXT NOT NULL UNIQUE,
            created_at   INTEGER NOT NULL,
            last_used_at INTEGER NOT NULL DEFAULT 0,
            revoked      INTEGER NOT NULL DEFAULT 0
        );

        CREATE INDEX IF NOT EXISTS idx_radio_sessions_user ON radio_sessions(user_id);

        CREATE TABLE IF NOT EXISTS remote_tracks (
            peer_uuid          TEXT NOT NULL REFERENCES network_peers(peer_uuid) ON DELETE CASCADE,
            remote_track_id    INTEGER NOT NULL,
            synthetic_track_id INTEGER NOT NULL UNIQUE,
            relative_path      TEXT NOT NULL DEFAULT '',
            filename           TEXT NOT NULL DEFAULT '',
            mtime              INTEGER NOT NULL DEFAULT 0,
            file_size          INTEGER NOT NULL DEFAULT 0,
            title              TEXT NOT NULL DEFAULT '',
            artist             TEXT NOT NULL DEFAULT '',
            artist_hash        INTEGER NOT NULL DEFAULT 0,
            album              TEXT NOT NULL DEFAULT '',
            album_hash         INTEGER NOT NULL DEFAULT 0,
            album_artist       TEXT NOT NULL DEFAULT '',
            genre              TEXT NOT NULL DEFAULT '',
            composer           TEXT NOT NULL DEFAULT '',
            publisher          TEXT NOT NULL DEFAULT '',
            comment            TEXT NOT NULL DEFAULT '',
            codec_type         TEXT NOT NULL DEFAULT '',
            year               INTEGER NOT NULL DEFAULT 0,
            track_num          INTEGER NOT NULL DEFAULT 0,
            disc_num           INTEGER NOT NULL DEFAULT 1,
            duration_sec       REAL NOT NULL DEFAULT 0.0,
            bitrate_kbps       INTEGER NOT NULL DEFAULT 0,
            sample_rate        INTEGER NOT NULL DEFAULT 44100,
            channels           INTEGER NOT NULL DEFAULT 2,
            has_album_gain     INTEGER NOT NULL DEFAULT 0,
            album_gain_db      REAL,
            has_track_gain     INTEGER NOT NULL DEFAULT 0,
            track_gain_db      REAL,
            tag_bpm            REAL NOT NULL DEFAULT 0.0,
            date_added         INTEGER NOT NULL DEFAULT 0,
            last_updated_at    INTEGER NOT NULL DEFAULT 0,
            audio_hash         INTEGER NOT NULL DEFAULT 0,
            recording_key      INTEGER NOT NULL DEFAULT 0,
            has_artwork        INTEGER NOT NULL DEFAULT 0,
            PRIMARY KEY (peer_uuid, remote_track_id)
        );

        CREATE INDEX IF NOT EXISTS idx_remote_tracks_peer   ON remote_tracks(peer_uuid);
        CREATE INDEX IF NOT EXISTS idx_remote_tracks_reckey ON remote_tracks(recording_key);
        CREATE INDEX IF NOT EXISTS idx_remote_tracks_ahash  ON remote_tracks(audio_hash);

        CREATE TABLE IF NOT EXISTS remote_autodj_analysis (
            peer_uuid      TEXT NOT NULL,
            remote_track_id INTEGER NOT NULL,
            status         INTEGER NOT NULL DEFAULT 0,
            nominal_bpm    REAL NOT NULL DEFAULT 0.0,
            camelot_key    INTEGER NOT NULL DEFAULT 7,
            global_energy  REAL NOT NULL DEFAULT 0.7,
            num_beats      INTEGER NOT NULL DEFAULT 0,
            beats_blob     BLOB,
            mir_version    INTEGER NOT NULL DEFAULT 0,
            waveform_blob  BLOB,
            arousal        REAL NOT NULL DEFAULT 0.5,
            valence        REAL NOT NULL DEFAULT 0.5,
            PRIMARY KEY (peer_uuid, remote_track_id),
            FOREIGN KEY (peer_uuid, remote_track_id)
                REFERENCES remote_tracks(peer_uuid, remote_track_id) ON DELETE CASCADE
        );

        CREATE TABLE IF NOT EXISTS remote_autodj_cues (
            peer_uuid      TEXT NOT NULL,
            remote_track_id INTEGER NOT NULL,
            cue_index      INTEGER NOT NULL,
            section_type   INTEGER NOT NULL,
            beat_index     INTEGER NOT NULL,
            timestamp_sec  REAL NOT NULL,
            phrase_bars    INTEGER NOT NULL,
            camelot_key    INTEGER NOT NULL,
            rms_low        REAL NOT NULL,
            rms_mid        REAL NOT NULL,
            rms_high       REAL NOT NULL,
            vocal_prob     REAL NOT NULL,
            mfcc_blob      BLOB NOT NULL,
            side_mid_ratio REAL NOT NULL DEFAULT 0.0,
            onset_density  REAL NOT NULL DEFAULT 0.0,
            PRIMARY KEY (peer_uuid, remote_track_id, cue_index),
            FOREIGN KEY (peer_uuid, remote_track_id)
                REFERENCES remote_tracks(peer_uuid, remote_track_id) ON DELETE CASCADE
        );

        CREATE TABLE IF NOT EXISTS remote_user_stats (
            recording_key  INTEGER PRIMARY KEY,
            rating         INTEGER NOT NULL DEFAULT 0,
            play_count     INTEGER NOT NULL DEFAULT 0,
            last_played_at INTEGER NOT NULL DEFAULT 0
        );

        CREATE TABLE IF NOT EXISTS remote_play_history (
            history_id      INTEGER PRIMARY KEY AUTOINCREMENT,
            synthetic_id    INTEGER NOT NULL DEFAULT 0,
            stream_uri      TEXT NOT NULL DEFAULT '',
            title           TEXT NOT NULL DEFAULT '',
            artist          TEXT NOT NULL DEFAULT '',
            album           TEXT NOT NULL DEFAULT '',
            duration_sec    REAL NOT NULL DEFAULT 0.0,
            played_at       INTEGER NOT NULL,
            autodj_session  INTEGER NOT NULL DEFAULT 0
        );

        CREATE INDEX IF NOT EXISTS idx_remote_play_history_time ON remote_play_history(played_at DESC);

        CREATE TABLE IF NOT EXISTS playlist_remote_items (
            item_id            INTEGER PRIMARY KEY AUTOINCREMENT,
            playlist_id        INTEGER NOT NULL REFERENCES playlists(playlist_id) ON DELETE CASCADE,
            position           INTEGER NOT NULL,
            synthetic_track_id INTEGER NOT NULL
        );

        CREATE INDEX IF NOT EXISTS idx_playlist_remote_items_pl ON playlist_remote_items(playlist_id, position);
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
    sqlite3_exec(db_, "ALTER TABLE tracks ADD COLUMN tag_camelot_key INTEGER NOT NULL DEFAULT -1;",
                 nullptr, nullptr, nullptr);
    sqlite3_exec(db_, "ALTER TABLE tracks ADD COLUMN tag_mood TEXT NOT NULL DEFAULT '';",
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
    sqlite3_exec(db_, "ALTER TABLE lan_node_config ADD COLUMN firewall_ack_sig TEXT NOT NULL DEFAULT '';",
                 nullptr, nullptr, nullptr);
    sqlite3_exec(db_, "ALTER TABLE radio_config ADD COLUMN firewall_ack_sig TEXT NOT NULL DEFAULT '';",
                 nullptr, nullptr, nullptr);
    sqlite3_exec(db_, "ALTER TABLE tracks ADD COLUMN audio_hash INTEGER NOT NULL DEFAULT 0;",
                 nullptr, nullptr, nullptr);
    sqlite3_exec(db_, "ALTER TABLE tracks ADD COLUMN recording_key INTEGER NOT NULL DEFAULT 0;",
                 nullptr, nullptr, nullptr);
    sqlite3_exec(db_, "ALTER TABLE tracks ADD COLUMN lan_updated_rev INTEGER NOT NULL DEFAULT 1;",
                 nullptr, nullptr, nullptr);
    sqlite3_exec(db_, "INSERT OR IGNORE INTO lan_node_config(id, lan_enabled, https_port, discovery_port, catalog_revision) VALUES (1, 0, 42871, 42870, 1);",
                 nullptr, nullptr, nullptr);
    sqlite3_exec(db_, "INSERT OR IGNORE INTO radio_config(id, radio_enabled, bind_address, port, bitrate_kbps, public_stream, tls_mode, mute_local_speakers) VALUES (1, 0, '0.0.0.0', 42880, 128, 1, 0, 0);",
                 nullptr, nullptr, nullptr);
    // Note (Phase 9 / Phase 16): Never force automatic MIR re-analysis on mir_version bumps;
    // v4 tracks remain playable with T1-T4 + T6-T8 while [Analyze MIR] upgrades selected pools to v5.
    return true;
}

int64_t DatabaseManager::bump_lan_catalog_revision_unlocked() {
    shared_track_count_valid_ = false;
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
    if (ok) shared_track_count_valid_ = false;
    return ok;
}

bool DatabaseManager::remove_library_folder(const std::string& path) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!db_ || path.empty()) return false;

    // Collect track_ids in this folder before deleting the folder row so paired peers prune them
    std::vector<uint64_t> folder_tids;
    {
        sqlite3_stmt* ts = nullptr;
        if (sqlite3_prepare_v2(db_, "SELECT track_id, filepath FROM tracks;", -1, &ts, nullptr) == SQLITE_OK) {
            while (sqlite3_step(ts) == SQLITE_ROW) {
                uint64_t tid = static_cast<uint64_t>(sqlite3_column_int64(ts, 0));
                std::string fp = safe_column_text(ts, 1);
                if (path_is_within_directory(fp, path)) {
                    folder_tids.push_back(tid);
                }
            }
            sqlite3_finalize(ts);
        }
    }

    static constexpr const char* kSql = "DELETE FROM library_folders WHERE path = ?1;";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, kSql, -1, &stmt, nullptr) != SQLITE_OK) return false;

    sqlite3_bind_text(stmt, 1, path.c_str(), -1, SQLITE_TRANSIENT);
    bool ok = (sqlite3_step(stmt) == SQLITE_DONE);
    sqlite3_finalize(stmt);
    if (ok) {
        const int64_t rev = bump_lan_catalog_revision_unlocked();
        sqlite3_stmt* del_log = nullptr;
        if (!folder_tids.empty() &&
            sqlite3_prepare_v2(db_,
                               "INSERT INTO lan_deleted_tracks(track_id, deleted_rev) VALUES (?1, ?2) "
                               "ON CONFLICT(track_id) DO UPDATE SET deleted_rev = excluded.deleted_rev;",
                               -1, &del_log, nullptr) == SQLITE_OK) {
            for (uint64_t tid : folder_tids) {
                sqlite3_reset(del_log);
                sqlite3_bind_int64(del_log, 1, static_cast<sqlite3_int64>(tid));
                sqlite3_bind_int64(del_log, 2, rev);
                sqlite3_step(del_log);
            }
            sqlite3_finalize(del_log);
        }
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
        const int64_t rev = bump_lan_catalog_revision_unlocked();
        std::vector<uint64_t> folder_tids;
        sqlite3_stmt* ts = nullptr;
        if (sqlite3_prepare_v2(db_, "SELECT track_id, filepath FROM tracks;", -1, &ts, nullptr) == SQLITE_OK) {
            while (sqlite3_step(ts) == SQLITE_ROW) {
                uint64_t tid = static_cast<uint64_t>(sqlite3_column_int64(ts, 0));
                std::string fp = safe_column_text(ts, 1);
                if (path_is_within_directory(fp, path)) {
                    folder_tids.push_back(tid);
                }
            }
            sqlite3_finalize(ts);
        }
        if (!folder_tids.empty()) {
            if (share_on_lan) {
                sqlite3_stmt* u_stmt = nullptr;
                sqlite3_stmt* d_stmt = nullptr;
                sqlite3_prepare_v2(db_, "UPDATE tracks SET lan_updated_rev = ?2 WHERE track_id = ?1;", -1, &u_stmt, nullptr);
                sqlite3_prepare_v2(db_, "DELETE FROM lan_deleted_tracks WHERE track_id = ?1;", -1, &d_stmt, nullptr);
                for (uint64_t tid : folder_tids) {
                    if (u_stmt) {
                        sqlite3_reset(u_stmt);
                        sqlite3_bind_int64(u_stmt, 1, static_cast<sqlite3_int64>(tid));
                        sqlite3_bind_int64(u_stmt, 2, rev);
                        sqlite3_step(u_stmt);
                    }
                    if (d_stmt) {
                        sqlite3_reset(d_stmt);
                        sqlite3_bind_int64(d_stmt, 1, static_cast<sqlite3_int64>(tid));
                        sqlite3_step(d_stmt);
                    }
                }
                if (u_stmt) sqlite3_finalize(u_stmt);
                if (d_stmt) sqlite3_finalize(d_stmt);
            } else {
                sqlite3_stmt* t_stmt = nullptr;
                if (sqlite3_prepare_v2(db_,
                                       "INSERT INTO lan_deleted_tracks(track_id, deleted_rev) VALUES (?1, ?2) "
                                       "ON CONFLICT(track_id) DO UPDATE SET deleted_rev = excluded.deleted_rev;",
                                       -1, &t_stmt, nullptr) == SQLITE_OK) {
                    for (uint64_t tid : folder_tids) {
                        sqlite3_reset(t_stmt);
                        sqlite3_bind_int64(t_stmt, 1, static_cast<sqlite3_int64>(tid));
                        sqlite3_bind_int64(t_stmt, 2, rev);
                        sqlite3_step(t_stmt);
                    }
                    sqlite3_finalize(t_stmt);
                }
            }
        }
    }
    return ok;
}

size_t DatabaseManager::count_shared_local_tracks() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!db_) return 0;
    if (shared_track_count_valid_) {
        return cached_shared_track_count_;
    }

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
    if (shared_dirs.empty()) {
        cached_shared_track_count_ = 0;
        shared_track_count_valid_  = true;
        return 0;
    }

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
    cached_shared_track_count_ = count;
    shared_track_count_valid_  = true;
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
    const uint64_t rec_key = (rec.recording_key != 0)
                                 ? rec.recording_key
                                 : compute_recording_key(rec.artist, rec.album, rec.disc_num, rec.track_num, rec.title);
    sqlite3_bind_int64(stmt_track,  29, static_cast<sqlite3_int64>(rec.audio_hash));
    sqlite3_bind_int64(stmt_track,  30, static_cast<sqlite3_int64>(rec_key));
    const int tk = (rec.tag_camelot_key >= 0 && rec.tag_camelot_key < 24) ? rec.tag_camelot_key : -1;
    sqlite3_bind_int(stmt_track,    31, tk);
    sqlite3_bind_text(stmt_track,   32, rec.tag_mood.c_str(), -1, SQLITE_TRANSIENT);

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
            album_gain_db, track_gain_db, tag_bpm, date_added, last_updated_at,
            audio_hash, recording_key, tag_camelot_key, tag_mood
        ) VALUES (
            ?1, ?2, ?3, ?4,
            ?5, ?6, ?7, ?8, ?9,
            ?10, ?11, ?12, ?13, ?14, ?15,
            ?16, ?17, ?18, ?19, ?20, ?21, ?22, ?23,
            ?24, ?25, ?26, ?27, ?28,
            ?29, ?30, ?31, ?32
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
            last_updated_at = excluded.last_updated_at,
            audio_hash      = CASE WHEN excluded.audio_hash != 0 THEN excluded.audio_hash ELSE tracks.audio_hash END,
            recording_key   = excluded.recording_key,
            tag_camelot_key = excluded.tag_camelot_key,
            tag_mood        = excluded.tag_mood;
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
    const int64_t new_rev = bump_lan_catalog_revision_unlocked();
    sqlite3_stmt* stmt_rev = nullptr;
    sqlite3_stmt* stmt_clr = nullptr;
    sqlite3_prepare_v2(db_, "UPDATE tracks SET lan_updated_rev = ?2 WHERE filepath = ?1;", -1, &stmt_rev, nullptr);
    sqlite3_prepare_v2(db_, "DELETE FROM lan_deleted_tracks WHERE track_id = (SELECT track_id FROM tracks WHERE filepath = ?1);",
                       -1, &stmt_clr, nullptr);
    for (const auto& rec : records) {
        if (upsert_track_unlocked(rec, stmt_track, stmt_mir)) {
            if (stmt_rev) {
                sqlite3_reset(stmt_rev);
                sqlite3_bind_text(stmt_rev, 1, rec.filepath.c_str(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_int64(stmt_rev, 2, new_rev);
                sqlite3_step(stmt_rev);
            }
            if (stmt_clr) {
                sqlite3_reset(stmt_clr);
                sqlite3_bind_text(stmt_clr, 1, rec.filepath.c_str(), -1, SQLITE_TRANSIENT);
                sqlite3_step(stmt_clr);
            }
        }
    }
    if (stmt_rev) sqlite3_finalize(stmt_rev);
    if (stmt_clr) sqlite3_finalize(stmt_clr);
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
        const int64_t rev = bump_lan_catalog_revision_unlocked();
        sqlite3_stmt* u_stmt = nullptr;
        if (sqlite3_prepare_v2(db_, "UPDATE tracks SET last_updated_at = ?1, lan_updated_rev = ?3 WHERE track_id = ?2;",
                               -1, &u_stmt, nullptr) == SQLITE_OK) {
            sqlite3_bind_int64(u_stmt, 1, now);
            sqlite3_bind_int64(u_stmt, 2, static_cast<sqlite3_int64>(merged.track_id));
            sqlite3_bind_int64(u_stmt, 3, rev);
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

    bool ok = false;
    if (remaining == 0u) {
        sqlite3_stmt* stmt = nullptr;
        if (sqlite3_prepare_v2(db_, "DELETE FROM track_metadata_overrides WHERE track_id = ?1;", -1, &stmt, nullptr) != SQLITE_OK) {
            return false;
        }
        sqlite3_bind_int64(stmt, 1, static_cast<sqlite3_int64>(track_id));
        ok = (sqlite3_step(stmt) == SQLITE_DONE);
        sqlite3_finalize(stmt);
    } else {
        sqlite3_stmt* stmt = nullptr;
        if (sqlite3_prepare_v2(db_, "UPDATE track_metadata_overrides SET override_mask = ?1, updated_at = ?2 WHERE track_id = ?3;",
                               -1, &stmt, nullptr) != SQLITE_OK) {
            return false;
        }
        sqlite3_bind_int64(stmt, 1, static_cast<sqlite3_int64>(remaining));
        sqlite3_bind_int64(stmt, 2, current_unix_time());
        sqlite3_bind_int64(stmt, 3, static_cast<sqlite3_int64>(track_id));
        ok = (sqlite3_step(stmt) == SQLITE_DONE);
        sqlite3_finalize(stmt);
    }

    if (ok) {
        const int64_t rev = bump_lan_catalog_revision_unlocked();
        sqlite3_stmt* u_stmt = nullptr;
        if (sqlite3_prepare_v2(db_, "UPDATE tracks SET last_updated_at = ?1, lan_updated_rev = ?3 WHERE track_id = ?2;",
                               -1, &u_stmt, nullptr) == SQLITE_OK) {
            sqlite3_bind_int64(u_stmt, 1, current_unix_time());
            sqlite3_bind_int64(u_stmt, 2, static_cast<sqlite3_int64>(track_id));
            sqlite3_bind_int64(u_stmt, 3, rev);
            sqlite3_step(u_stmt);
            sqlite3_finalize(u_stmt);
        }
    }
    return ok;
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
                last_updated_at = ?24,
                tag_camelot_key = ?26,
                tag_mood        = ?27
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
        const int tk = (updated_rec.tag_camelot_key >= 0 && updated_rec.tag_camelot_key < 24)
                           ? updated_rec.tag_camelot_key
                           : -1;
        sqlite3_bind_int(stmt,    26, tk);
        sqlite3_bind_text(stmt,   27, updated_rec.tag_mood.c_str(), -1, SQLITE_TRANSIENT);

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
        const int64_t rev = bump_lan_catalog_revision_unlocked();
        const uint64_t rkey = compute_recording_key(
            updated_rec.artist, updated_rec.album, updated_rec.disc_num, updated_rec.track_num, updated_rec.title);
        sqlite3_stmt* r_stmt = nullptr;
        if (sqlite3_prepare_v2(db_, "UPDATE tracks SET lan_updated_rev = ?2, recording_key = ?3 WHERE track_id = ?1;",
                               -1, &r_stmt, nullptr) == SQLITE_OK) {
            sqlite3_bind_int64(r_stmt, 1, static_cast<sqlite3_int64>(persisted_tid));
            sqlite3_bind_int64(r_stmt, 2, rev);
            sqlite3_bind_int64(r_stmt, 3, static_cast<sqlite3_int64>(rkey));
            sqlite3_step(r_stmt);
            sqlite3_finalize(r_stmt);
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
    const int64_t rev = bump_lan_catalog_revision_unlocked();
    sqlite3_stmt* log_stmt = nullptr;
    sqlite3_prepare_v2(db_,
                       "INSERT INTO lan_deleted_tracks(track_id, deleted_rev) VALUES (?1, ?2) "
                       "ON CONFLICT(track_id) DO UPDATE SET deleted_rev = excluded.deleted_rev;",
                       -1, &log_stmt, nullptr);
    int deleted = 0;
    for (uint64_t tid : track_ids) {
        if (tid == 0) continue;
        sqlite3_reset(del_stmt);
        sqlite3_bind_int64(del_stmt, 1, static_cast<sqlite3_int64>(tid));
        if (sqlite3_step(del_stmt) == SQLITE_DONE) {
            int ch = sqlite3_changes(db_);
            deleted += ch;
            if (ch > 0 && log_stmt) {
                sqlite3_reset(log_stmt);
                sqlite3_bind_int64(log_stmt, 1, static_cast<sqlite3_int64>(tid));
                sqlite3_bind_int64(log_stmt, 2, rev);
                sqlite3_step(log_stmt);
            }
        }
    }
    if (log_stmt) sqlite3_finalize(log_stmt);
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
    const int64_t rev = bump_lan_catalog_revision_unlocked();
    sqlite3_stmt* log_stmt = nullptr;
    sqlite3_prepare_v2(db_,
                       "INSERT INTO lan_deleted_tracks(track_id, deleted_rev) VALUES (?1, ?2) "
                       "ON CONFLICT(track_id) DO UPDATE SET deleted_rev = excluded.deleted_rev;",
                       -1, &log_stmt, nullptr);
    int pruned = 0;
    for (uint64_t tid : missing_ids) {
        sqlite3_reset(del_stmt);
        sqlite3_bind_int64(del_stmt, 1, static_cast<sqlite3_int64>(tid));
        if (sqlite3_step(del_stmt) == SQLITE_DONE) {
            pruned++;
            if (log_stmt) {
                sqlite3_reset(log_stmt);
                sqlite3_bind_int64(log_stmt, 1, static_cast<sqlite3_int64>(tid));
                sqlite3_bind_int64(log_stmt, 2, rev);
                sqlite3_step(log_stmt);
            }
        }
    }
    if (log_stmt) sqlite3_finalize(log_stmt);
    execute_sql_unlocked("COMMIT;");
    sqlite3_finalize(del_stmt);
    return pruned;
}

bool DatabaseManager::clear_all_tracks() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!db_) return false;
    execute_sql_unlocked("BEGIN IMMEDIATE TRANSACTION;");
    const int64_t rev = bump_lan_catalog_revision_unlocked();
    sqlite3_stmt* log_stmt = nullptr;
    if (sqlite3_prepare_v2(db_,
                           "INSERT INTO lan_deleted_tracks(track_id, deleted_rev) "
                           "SELECT track_id, ?1 FROM tracks "
                           "ON CONFLICT(track_id) DO UPDATE SET deleted_rev = excluded.deleted_rev;",
                           -1, &log_stmt, nullptr) == SQLITE_OK) {
        sqlite3_bind_int64(log_stmt, 1, rev);
        sqlite3_step(log_stmt);
        sqlite3_finalize(log_stmt);
    }
    execute_sql_unlocked("DELETE FROM tracks;");
    return execute_sql_unlocked("COMMIT;");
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
    const int64_t rev = bump_lan_catalog_revision_unlocked();
    sqlite3_stmt* stmt_rev = nullptr;
    sqlite3_prepare_v2(db_, "UPDATE tracks SET lan_updated_rev = ?2 WHERE track_id = ?1;",
                       -1, &stmt_rev, nullptr);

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

        if (stmt_rev) {
            sqlite3_reset(stmt_rev);
            sqlite3_bind_int64(stmt_rev, 1, static_cast<sqlite3_int64>(a.track_id));
            sqlite3_bind_int64(stmt_rev, 2, rev);
            sqlite3_step(stmt_rev);
        }
    }

    if (stmt_rev) sqlite3_finalize(stmt_rev);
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
    bool is_remote = false;
    std::string rem_peer_uuid;
    uint64_t rem_track_id = 0;

    if (sqlite3_prepare_v2(db_, kSelectAnaSql, -1, &stmt, nullptr) == SQLITE_OK) {
        sqlite3_bind_int64(stmt, 1, static_cast<sqlite3_int64>(track_id));
        if (sqlite3_step(stmt) != SQLITE_ROW) {
            sqlite3_finalize(stmt);
            stmt = nullptr;
        }
    } else if (stmt) {
        sqlite3_finalize(stmt);
        stmt = nullptr;
    }

    if (!stmt) {
        // Fallback: check owner-analyzed remote MIR descriptors by synthetic_track_id
        static constexpr const char* kSelectRemAnaSql = R"SQL(
            SELECT ra.status, ra.nominal_bpm, ra.camelot_key, ra.global_energy, ra.num_beats, ra.beats_blob,
                   COALESCE(ra.mir_version, 0), ra.waveform_blob, COALESCE(ra.arousal, 0.5), COALESCE(ra.valence, 0.5),
                   rt.peer_uuid, rt.remote_track_id
            FROM remote_tracks rt
            INNER JOIN remote_autodj_analysis ra
                    ON ra.peer_uuid = rt.peer_uuid AND ra.remote_track_id = rt.remote_track_id
            WHERE rt.synthetic_track_id = ?1;
        )SQL";
        if (sqlite3_prepare_v2(db_, kSelectRemAnaSql, -1, &stmt, nullptr) != SQLITE_OK) {
            return false;
        }
        sqlite3_bind_int64(stmt, 1, static_cast<sqlite3_int64>(track_id));
        if (sqlite3_step(stmt) != SQLITE_ROW) {
            sqlite3_finalize(stmt);
            return false;
        }
        is_remote     = true;
        rem_peer_uuid = safe_column_text(stmt, 10);
        rem_track_id  = static_cast<uint64_t>(sqlite3_column_int64(stmt, 11));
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

    static constexpr const char* kSelectLocalCuesSql = R"SQL(
        SELECT section_type, beat_index, timestamp_sec, phrase_bars, camelot_key,
               rms_low, rms_mid, rms_high, vocal_prob, mfcc_blob,
               COALESCE(side_mid_ratio, 0.0), COALESCE(onset_density, 0.0)
        FROM autodj_cues
        WHERE track_id = ?1
        ORDER BY timestamp_sec ASC, cue_id ASC;
    )SQL";

    static constexpr const char* kSelectRemoteCuesSql = R"SQL(
        SELECT section_type, beat_index, timestamp_sec, phrase_bars, camelot_key,
               rms_low, rms_mid, rms_high, vocal_prob, mfcc_blob,
               COALESCE(side_mid_ratio, 0.0), COALESCE(onset_density, 0.0)
        FROM remote_autodj_cues
        WHERE peer_uuid = ?1 AND remote_track_id = ?2
        ORDER BY timestamp_sec ASC, cue_index ASC;
    )SQL";

    sqlite3_stmt* cstmt = nullptr;
    const char* cue_sql = is_remote ? kSelectRemoteCuesSql : kSelectLocalCuesSql;
    if (sqlite3_prepare_v2(db_, cue_sql, -1, &cstmt, nullptr) == SQLITE_OK) {
        if (is_remote) {
            sqlite3_bind_text(cstmt, 1, rem_peer_uuid.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_int64(cstmt, 2, static_cast<sqlite3_int64>(rem_track_id));
        } else {
            sqlite3_bind_int64(cstmt, 1, static_cast<sqlite3_int64>(track_id));
        }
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

        static constexpr const char* kRemSql = R"SQL(
            SELECT rt.synthetic_track_id
            FROM remote_tracks rt
            INNER JOIN remote_autodj_analysis ra
                    ON ra.peer_uuid = rt.peer_uuid AND ra.remote_track_id = rt.remote_track_id
            INNER JOIN network_peers np ON np.peer_uuid = rt.peer_uuid
            WHERE ra.status = 1 AND np.muted = 0
            ORDER BY rt.synthetic_track_id ASC;
        )SQL";
        if (sqlite3_prepare_v2(db_, kRemSql, -1, &stmt, nullptr) == SQLITE_OK) {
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

    static constexpr const char* kInsertHistSql = R"SQL(
        INSERT INTO play_history(history_id, track_id, played_at, autodj_session)
        VALUES (
            COALESCE((SELECT MAX(m) FROM (SELECT MAX(history_id) AS m FROM play_history
                                          UNION ALL
                                          SELECT MAX(history_id) AS m FROM remote_play_history)), 0) + 1,
            ?1, ?2, ?3
        );
    )SQL";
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
        SELECT history_id, track_id, filepath, title, artist, album, duration_sec, played_at, autodj_session
        FROM (
            SELECT
                h.history_id AS history_id,
                h.track_id AS track_id,
                t.filepath AS filepath,
                CASE WHEN (COALESCE(o.override_mask, 0) & 1) != 0 THEN o.title ELSE t.title END AS title,
                CASE WHEN (COALESCE(o.override_mask, 0) & 2) != 0 THEN o.artist ELSE t.artist END AS artist,
                CASE WHEN (COALESCE(o.override_mask, 0) & 4) != 0 THEN o.album ELSE t.album END AS album,
                t.duration_sec AS duration_sec,
                h.played_at AS played_at,
                h.autodj_session AS autodj_session
            FROM play_history h
            INNER JOIN tracks t ON t.track_id = h.track_id
            LEFT JOIN track_metadata_overrides o ON o.track_id = t.track_id
            UNION ALL
            SELECT
                -rh.history_id AS history_id,
                rh.synthetic_id AS track_id,
                rh.stream_uri AS filepath,
                rh.title AS title,
                rh.artist AS artist,
                rh.album AS album,
                rh.duration_sec AS duration_sec,
                rh.played_at AS played_at,
                rh.autodj_session AS autodj_session
            FROM remote_play_history rh
        )
        ORDER BY played_at DESC, ABS(history_id) DESC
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
    if (!db_) return false;
    bool ok1 = execute_sql_unlocked("DELETE FROM play_history;");
    bool ok2 = execute_sql_unlocked("DELETE FROM remote_play_history;");
    return ok1 && ok2;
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
            p.playlist_id, p.name,
            (SELECT COUNT(*) FROM playlist_items pi WHERE pi.playlist_id = p.playlist_id) +
            (SELECT COUNT(*) FROM playlist_remote_items pri WHERE pri.playlist_id = p.playlist_id) AS track_count,
            p.created_at, p.updated_at
        FROM playlists p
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
    sqlite3_stmt* del_rem_stmt = nullptr;
    sqlite3_stmt* chk_local_stmt = nullptr;
    sqlite3_stmt* ins_stmt = nullptr;
    sqlite3_stmt* ins_rem_stmt = nullptr;

    if (sqlite3_prepare_v2(db_, "DELETE FROM playlist_items WHERE playlist_id = ?1;", -1, &del_stmt, nullptr) != SQLITE_OK ||
        sqlite3_prepare_v2(db_, "DELETE FROM playlist_remote_items WHERE playlist_id = ?1;", -1, &del_rem_stmt, nullptr) != SQLITE_OK ||
        sqlite3_prepare_v2(db_, "SELECT 1 FROM tracks WHERE track_id = ?1;", -1, &chk_local_stmt, nullptr) != SQLITE_OK ||
        sqlite3_prepare_v2(db_, "INSERT INTO playlist_items(playlist_id, position, track_id) VALUES (?1, ?2, ?3);",
                           -1, &ins_stmt, nullptr) != SQLITE_OK ||
        sqlite3_prepare_v2(db_, "INSERT INTO playlist_remote_items(playlist_id, position, synthetic_track_id) VALUES (?1, ?2, ?3);",
                           -1, &ins_rem_stmt, nullptr) != SQLITE_OK) {
        if (del_stmt) sqlite3_finalize(del_stmt);
        if (del_rem_stmt) sqlite3_finalize(del_rem_stmt);
        if (chk_local_stmt) sqlite3_finalize(chk_local_stmt);
        if (ins_stmt) sqlite3_finalize(ins_stmt);
        if (ins_rem_stmt) sqlite3_finalize(ins_rem_stmt);
        return false;
    }

    execute_sql_unlocked("BEGIN IMMEDIATE TRANSACTION;");

    sqlite3_bind_int64(del_stmt, 1, playlist_id);
    sqlite3_step(del_stmt);
    sqlite3_finalize(del_stmt);

    sqlite3_bind_int64(del_rem_stmt, 1, playlist_id);
    sqlite3_step(del_rem_stmt);
    sqlite3_finalize(del_rem_stmt);

    for (size_t i = 0; i < track_ids.size(); ++i) {
        const uint64_t tid = track_ids[i];
        if (tid == 0) continue;

        sqlite3_reset(chk_local_stmt);
        sqlite3_bind_int64(chk_local_stmt, 1, static_cast<sqlite3_int64>(tid));
        const bool is_local = (sqlite3_step(chk_local_stmt) == SQLITE_ROW);

        if (is_local) {
            sqlite3_reset(ins_stmt);
            sqlite3_bind_int64(ins_stmt, 1, playlist_id);
            sqlite3_bind_int(ins_stmt, 2, static_cast<int>(i));
            sqlite3_bind_int64(ins_stmt, 3, static_cast<sqlite3_int64>(tid));
            sqlite3_step(ins_stmt);
        } else {
            sqlite3_reset(ins_rem_stmt);
            sqlite3_bind_int64(ins_rem_stmt, 1, playlist_id);
            sqlite3_bind_int(ins_rem_stmt, 2, static_cast<int>(i));
            sqlite3_bind_int64(ins_rem_stmt, 3, static_cast<sqlite3_int64>(tid));
            sqlite3_step(ins_rem_stmt);
        }
    }
    sqlite3_finalize(chk_local_stmt);
    sqlite3_finalize(ins_stmt);
    sqlite3_finalize(ins_rem_stmt);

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

    static constexpr const char* kSql = R"SQL(
        SELECT track_id FROM (
            SELECT track_id, position FROM playlist_items WHERE playlist_id = ?1
            UNION ALL
            SELECT synthetic_track_id AS track_id, position FROM playlist_remote_items WHERE playlist_id = ?1
        ) ORDER BY position ASC;
    )SQL";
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
               cert_pem, privkey_pem, cert_fingerprint, catalog_revision, firewall_ack_sig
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
        out_cfg.firewall_ack_sig = safe_column_text(stmt, 9);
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
            cert_pem, privkey_pem, cert_fingerprint, catalog_revision, firewall_ack_sig
        ) VALUES (
            1, ?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10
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
                                    ELSE lan_node_config.catalog_revision END,
            firewall_ack_sig = excluded.firewall_ack_sig;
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
    sqlite3_bind_text(stmt, 10, cfg.firewall_ack_sig.c_str(), -1, SQLITE_TRANSIENT);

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
// LAN Catalog Delta Export, Remote Cache & Isolated Personal Stats (N1.2)
// =============================================================================
namespace {

int file_seek64(FILE* fp, int64_t offset, int origin) {
#ifdef _WIN32
    return _fseeki64(fp, offset, origin);
#else
    return fseeko(fp, static_cast<off_t>(offset), origin);
#endif
}

int64_t file_tell64(FILE* fp) {
#ifdef _WIN32
    return _ftelli64(fp);
#else
    return static_cast<int64_t>(ftello(fp));
#endif
}

std::string make_relative_share_path(const std::string& filepath, const std::string& folder_root) {
    std::error_code ec;
    const std::filesystem::path fp = fs_from_utf8(filepath);
    const std::filesystem::path root = fs_from_utf8(folder_root);
    std::filesystem::path rel = std::filesystem::relative(fp, root, ec);
    std::string out = ec ? fs_to_utf8(fp.filename()) : fs_to_utf8(rel);
    for (char& c : out) {
        if (c == '\\') c = '/';
    }
    return out;
}

} // namespace

bool DatabaseManager::export_shared_catalog_changes(int64_t since_rev,
                                                    uint64_t after_track_id,
                                                    size_t limit,
                                                    DbLanCatalogPage& out_page) {
    out_page = DbLanCatalogPage{};
    limit = std::clamp<size_t>(limit, 1, 500);

    std::vector<std::string> shared_folders;
    std::vector<DbTrackRecord> raw_candidates;
    std::vector<std::pair<uint64_t, std::string>> all_local_paths;
    std::vector<uint64_t> raw_deleted_ids;

    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!db_) return false;

        sqlite3_stmt* rev_stmt = nullptr;
        if (sqlite3_prepare_v2(db_, "SELECT catalog_revision FROM lan_node_config WHERE id = 1;",
                               -1, &rev_stmt, nullptr) == SQLITE_OK) {
            if (sqlite3_step(rev_stmt) == SQLITE_ROW) {
                out_page.server_revision = std::max<int64_t>(1, sqlite3_column_int64(rev_stmt, 0));
            }
            sqlite3_finalize(rev_stmt);
        }

        sqlite3_stmt* f_stmt = nullptr;
        if (sqlite3_prepare_v2(db_, "SELECT path FROM library_folders WHERE share_on_lan != 0;",
                               -1, &f_stmt, nullptr) == SQLITE_OK) {
            while (sqlite3_step(f_stmt) == SQLITE_ROW) {
                std::string p = safe_column_text(f_stmt, 0);
                if (!p.empty()) shared_folders.push_back(std::move(p));
            }
            sqlite3_finalize(f_stmt);
        }

        if (!shared_folders.empty()) {
            std::string sql = std::string(kSelectTrackFullColumnsSql) +
                              " WHERE COALESCE(t.lan_updated_rev, 1) > ?1;";
            sqlite3_stmt* t_stmt = nullptr;
            if (sqlite3_prepare_v2(db_, sql.c_str(), -1, &t_stmt, nullptr) == SQLITE_OK) {
                sqlite3_bind_int64(t_stmt, 1, since_rev);
                while (sqlite3_step(t_stmt) == SQLITE_ROW) {
                    DbTrackRecord rec;
                    hydrate_track_row_from_stmt(t_stmt, rec);
                    raw_candidates.push_back(std::move(rec));
                }
                sqlite3_finalize(t_stmt);
            }
        }

        if (since_rev > 0 && after_track_id == 0) {
            sqlite3_stmt* d_stmt = nullptr;
            if (sqlite3_prepare_v2(db_, "SELECT track_id FROM lan_deleted_tracks WHERE deleted_rev > ?1;",
                                   -1, &d_stmt, nullptr) == SQLITE_OK) {
                sqlite3_bind_int64(d_stmt, 1, since_rev);
                while (sqlite3_step(d_stmt) == SQLITE_ROW) {
                    const uint64_t tid = static_cast<uint64_t>(sqlite3_column_int64(d_stmt, 0));
                    if (tid != 0) raw_deleted_ids.push_back(tid);
                }
                sqlite3_finalize(d_stmt);
            }

            if (!raw_deleted_ids.empty() && !shared_folders.empty()) {
                sqlite3_stmt* a_stmt = nullptr;
                if (sqlite3_prepare_v2(db_, "SELECT track_id, filepath FROM tracks;",
                                       -1, &a_stmt, nullptr) == SQLITE_OK) {
                    while (sqlite3_step(a_stmt) == SQLITE_ROW) {
                        all_local_paths.emplace_back(
                            static_cast<uint64_t>(sqlite3_column_int64(a_stmt, 0)),
                            safe_column_text(a_stmt, 1));
                    }
                    sqlite3_finalize(a_stmt);
                }
            }
        }
    }

    // Filter tombstones so re-shared tracks are not spuriously reported as deleted
    if (!raw_deleted_ids.empty()) {
        std::unordered_set<uint64_t> active_shared_ids;
        for (const auto& kv : all_local_paths) {
            for (const auto& folder : shared_folders) {
                if (path_is_within_directory(kv.second, folder)) {
                    active_shared_ids.insert(kv.first);
                    break;
                }
            }
        }
        std::sort(raw_deleted_ids.begin(), raw_deleted_ids.end());
        raw_deleted_ids.erase(std::unique(raw_deleted_ids.begin(), raw_deleted_ids.end()),
                              raw_deleted_ids.end());
        for (uint64_t tid : raw_deleted_ids) {
            if (active_shared_ids.find(tid) == active_shared_ids.end()) {
                out_page.deleted_track_ids.push_back(tid);
            }
        }
    }

    if (shared_folders.empty()) {
        return true;
    }

    // Filter to tracks inside shared folders and sort by unsigned 64-bit track_id
    std::vector<DbLanSharedTrackExport> matched;
    matched.reserve(raw_candidates.size());
    for (auto& rec : raw_candidates) {
        if (rec.track_id == 0 || rec.filepath.empty()) continue;
        const std::string* matched_root = nullptr;
        for (const auto& folder : shared_folders) {
            if (path_is_within_directory(rec.filepath, folder)) {
                matched_root = &folder;
                break;
            }
        }
        if (!matched_root) continue;

        // Enforce strict personal-stats isolation on the wire
        rec.rating         = 0;
        rec.play_count     = 0;
        rec.last_played_at = 0;

        DbLanSharedTrackExport exp;
        exp.relative_path = make_relative_share_path(rec.filepath, *matched_root);
        exp.filename      = fs_to_utf8(fs_from_utf8(rec.filepath).filename());
        exp.track         = std::move(rec);
        matched.push_back(std::move(exp));
    }

    std::sort(matched.begin(), matched.end(),
              [](const DbLanSharedTrackExport& a, const DbLanSharedTrackExport& b) {
                  return a.track.track_id < b.track.track_id;
              });

    size_t start_idx = 0;
    if (after_track_id != 0) {
        while (start_idx < matched.size() && matched[start_idx].track.track_id <= after_track_id) {
            ++start_idx;
        }
    }

    const size_t remaining = (start_idx < matched.size()) ? (matched.size() - start_idx) : 0;
    const size_t take = std::min(limit, remaining);
    out_page.upserts.reserve(take);

    struct HashBackfill {
        uint64_t track_id;
        uint64_t audio_hash;
        uint64_t recording_key;
    };
    std::vector<HashBackfill> backfills;

    for (size_t i = 0; i < take; ++i) {
        DbLanSharedTrackExport exp = std::move(matched[start_idx + i]);

        bool need_backfill = false;
        if (exp.track.recording_key == 0) {
            exp.track.recording_key = compute_recording_key(
                exp.track.artist, exp.track.album, exp.track.disc_num, exp.track.track_num, exp.track.title);
            if (exp.track.recording_key != 0) need_backfill = true;
        }
        if (exp.track.audio_hash == 0) {
            exp.track.audio_hash = compute_audio_hash_file(
                exp.track.filepath, exp.track.codec_type, exp.track.duration_sec, exp.track.file_size);
            if (exp.track.audio_hash != 0) need_backfill = true;
        }
        if (need_backfill) {
            backfills.push_back({exp.track.track_id, exp.track.audio_hash, exp.track.recording_key});
        }

        exp.has_artwork = LibraryScanner::has_cover_art_fast(exp.track.filepath);
        if (exp.track.mir_status == 1) {
            MirTrackAnalysis mir;
            if (load_mir_analysis(exp.track.track_id, mir) && mir.status == 1) {
                mir.camelot_key = exp.track.camelot_key;
                exp.has_mir     = true;
                exp.mir         = std::move(mir);
            }
        }
        out_page.upserts.push_back(std::move(exp));
    }

    if (remaining > take && !out_page.upserts.empty()) {
        out_page.has_more      = true;
        out_page.next_after_id = out_page.upserts.back().track.track_id;
    }

    if (!backfills.empty()) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (db_) {
            sqlite3_stmt* u_stmt = nullptr;
            if (sqlite3_prepare_v2(db_,
                                   "UPDATE tracks SET audio_hash = CASE WHEN ?2 != 0 THEN ?2 ELSE audio_hash END, "
                                   "recording_key = CASE WHEN ?3 != 0 THEN ?3 ELSE recording_key END "
                                   "WHERE track_id = ?1;",
                                   -1, &u_stmt, nullptr) == SQLITE_OK) {
                execute_sql_unlocked("BEGIN IMMEDIATE TRANSACTION;");
                for (const auto& bf : backfills) {
                    sqlite3_reset(u_stmt);
                    sqlite3_bind_int64(u_stmt, 1, static_cast<sqlite3_int64>(bf.track_id));
                    sqlite3_bind_int64(u_stmt, 2, static_cast<sqlite3_int64>(bf.audio_hash));
                    sqlite3_bind_int64(u_stmt, 3, static_cast<sqlite3_int64>(bf.recording_key));
                    sqlite3_step(u_stmt);
                }
                execute_sql_unlocked("COMMIT;");
                sqlite3_finalize(u_stmt);
            }
        }
    }

    return true;
}

bool DatabaseManager::apply_remote_catalog_page(const std::string& peer_uuid,
                                                const std::vector<DbLanSharedTrackExport>& upserts,
                                                const std::vector<uint64_t>& deleted_remote_ids,
                                                int64_t new_synced_rev,
                                                bool update_synced_rev) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!db_ || peer_uuid.empty()) return false;

    // Ensure peer is still paired before inserting FK-dependent rows
    {
        sqlite3_stmt* chk = nullptr;
        if (sqlite3_prepare_v2(db_, "SELECT 1 FROM network_peers WHERE peer_uuid = ?1;",
                               -1, &chk, nullptr) != SQLITE_OK) {
            return false;
        }
        sqlite3_bind_text(chk, 1, peer_uuid.c_str(), -1, SQLITE_TRANSIENT);
        const bool exists = (sqlite3_step(chk) == SQLITE_ROW);
        sqlite3_finalize(chk);
        if (!exists) return false;
    }

    static constexpr const char* kUpsertRemoteTrackSql = R"SQL(
        INSERT INTO remote_tracks (
            peer_uuid, remote_track_id, synthetic_track_id, relative_path, filename,
            mtime, file_size, title, artist, artist_hash, album, album_hash, album_artist,
            genre, composer, publisher, comment, codec_type, year, track_num, disc_num,
            duration_sec, bitrate_kbps, sample_rate, channels,
            has_album_gain, album_gain_db, has_track_gain, track_gain_db, tag_bpm,
            date_added, last_updated_at, audio_hash, recording_key, has_artwork
        ) VALUES (
            ?1, ?2, ?3, ?4, ?5,
            ?6, ?7, ?8, ?9, ?10, ?11, ?12, ?13,
            ?14, ?15, ?16, ?17, ?18, ?19, ?20, ?21,
            ?22, ?23, ?24, ?25,
            ?26, ?27, ?28, ?29, ?30,
            ?31, ?32, ?33, ?34, ?35
        )
        ON CONFLICT(peer_uuid, remote_track_id) DO UPDATE SET
            synthetic_track_id = excluded.synthetic_track_id,
            relative_path      = excluded.relative_path,
            filename           = excluded.filename,
            mtime              = excluded.mtime,
            file_size          = excluded.file_size,
            title              = excluded.title,
            artist             = excluded.artist,
            artist_hash        = excluded.artist_hash,
            album              = excluded.album,
            album_hash         = excluded.album_hash,
            album_artist       = excluded.album_artist,
            genre              = excluded.genre,
            composer           = excluded.composer,
            publisher          = excluded.publisher,
            comment            = excluded.comment,
            codec_type         = excluded.codec_type,
            year               = excluded.year,
            track_num          = excluded.track_num,
            disc_num           = excluded.disc_num,
            duration_sec       = excluded.duration_sec,
            bitrate_kbps       = excluded.bitrate_kbps,
            sample_rate        = excluded.sample_rate,
            channels           = excluded.channels,
            has_album_gain     = excluded.has_album_gain,
            album_gain_db      = excluded.album_gain_db,
            has_track_gain     = excluded.has_track_gain,
            track_gain_db      = excluded.track_gain_db,
            tag_bpm            = excluded.tag_bpm,
            date_added         = excluded.date_added,
            last_updated_at    = excluded.last_updated_at,
            audio_hash         = excluded.audio_hash,
            recording_key      = excluded.recording_key,
            has_artwork        = excluded.has_artwork;
    )SQL";

    static constexpr const char* kUpsertRemAnaSql = R"SQL(
        INSERT INTO remote_autodj_analysis (
            peer_uuid, remote_track_id, status, nominal_bpm, camelot_key, global_energy,
            num_beats, beats_blob, mir_version, waveform_blob, arousal, valence
        ) VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11, ?12)
        ON CONFLICT(peer_uuid, remote_track_id) DO UPDATE SET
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

    static constexpr const char* kInsertRemCueSql = R"SQL(
        INSERT INTO remote_autodj_cues (
            peer_uuid, remote_track_id, cue_index, section_type, beat_index, timestamp_sec,
            phrase_bars, camelot_key, rms_low, rms_mid, rms_high, vocal_prob, mfcc_blob,
            side_mid_ratio, onset_density
        ) VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11, ?12, ?13, ?14, ?15);
    )SQL";

    sqlite3_stmt* del_track_stmt = nullptr;
    sqlite3_stmt* trk_stmt       = nullptr;
    sqlite3_stmt* ana_stmt       = nullptr;
    sqlite3_stmt* del_ana_stmt   = nullptr;
    sqlite3_stmt* del_cue_stmt   = nullptr;
    sqlite3_stmt* cue_stmt       = nullptr;

    if (sqlite3_prepare_v2(db_, "DELETE FROM remote_tracks WHERE peer_uuid = ?1 AND remote_track_id = ?2;",
                           -1, &del_track_stmt, nullptr) != SQLITE_OK ||
        sqlite3_prepare_v2(db_, kUpsertRemoteTrackSql, -1, &trk_stmt, nullptr) != SQLITE_OK ||
        sqlite3_prepare_v2(db_, kUpsertRemAnaSql, -1, &ana_stmt, nullptr) != SQLITE_OK ||
        sqlite3_prepare_v2(db_, "DELETE FROM remote_autodj_analysis WHERE peer_uuid = ?1 AND remote_track_id = ?2;",
                           -1, &del_ana_stmt, nullptr) != SQLITE_OK ||
        sqlite3_prepare_v2(db_, "DELETE FROM remote_autodj_cues WHERE peer_uuid = ?1 AND remote_track_id = ?2;",
                           -1, &del_cue_stmt, nullptr) != SQLITE_OK ||
        sqlite3_prepare_v2(db_, kInsertRemCueSql, -1, &cue_stmt, nullptr) != SQLITE_OK) {
        if (del_track_stmt) sqlite3_finalize(del_track_stmt);
        if (trk_stmt)       sqlite3_finalize(trk_stmt);
        if (ana_stmt)       sqlite3_finalize(ana_stmt);
        if (del_ana_stmt)   sqlite3_finalize(del_ana_stmt);
        if (del_cue_stmt)   sqlite3_finalize(del_cue_stmt);
        if (cue_stmt)       sqlite3_finalize(cue_stmt);
        return false;
    }

    execute_sql_unlocked("BEGIN IMMEDIATE TRANSACTION;");

    for (uint64_t del_id : deleted_remote_ids) {
        if (del_id == 0) continue;
        sqlite3_reset(del_track_stmt);
        sqlite3_bind_text(del_track_stmt, 1, peer_uuid.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(del_track_stmt, 2, static_cast<sqlite3_int64>(del_id));
        sqlite3_step(del_track_stmt);
    }

    std::vector<uint8_t> packed_beats;
    for (const auto& exp : upserts) {
        const DbTrackRecord& r = exp.track;
        if (r.track_id == 0) continue;

        const uint64_t syn_id = compute_remote_synthetic_track_id(peer_uuid, r.track_id);
        const uint32_t a_hash = (r.artist_hash != 0)
            ? r.artist_hash
            : compute_string_hash32(normalize_for_hash(r.artist));
        const uint32_t alb_hash = (r.album_hash != 0)
            ? r.album_hash
            : compute_string_hash32(normalize_for_hash(r.album));
        const uint64_t rkey = (r.recording_key != 0)
            ? r.recording_key
            : compute_recording_key(r.artist, r.album, r.disc_num, r.track_num, r.title);
        const std::string fname = !exp.filename.empty()
            ? exp.filename
            : fs_to_utf8(fs_from_utf8(exp.relative_path).filename());

        sqlite3_reset(trk_stmt);
        sqlite3_clear_bindings(trk_stmt);
        sqlite3_bind_text(trk_stmt,   1,  peer_uuid.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(trk_stmt,  2,  static_cast<sqlite3_int64>(r.track_id));
        sqlite3_bind_int64(trk_stmt,  3,  static_cast<sqlite3_int64>(syn_id));
        sqlite3_bind_text(trk_stmt,   4,  exp.relative_path.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(trk_stmt,   5,  fname.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(trk_stmt,  6,  r.mtime);
        sqlite3_bind_int64(trk_stmt,  7,  static_cast<sqlite3_int64>(r.file_size));
        sqlite3_bind_text(trk_stmt,   8,  r.title.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(trk_stmt,   9,  r.artist.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(trk_stmt,  10, static_cast<sqlite3_int64>(a_hash));
        sqlite3_bind_text(trk_stmt,   11, r.album.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(trk_stmt,  12, static_cast<sqlite3_int64>(alb_hash));
        sqlite3_bind_text(trk_stmt,   13, r.album_artist.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(trk_stmt,   14, r.genre.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(trk_stmt,   15, r.composer.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(trk_stmt,   16, r.publisher.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(trk_stmt,   17, r.comment.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(trk_stmt,   18, r.codec_type.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int(trk_stmt,    19, r.year);
        sqlite3_bind_int(trk_stmt,    20, r.track_num);
        sqlite3_bind_int(trk_stmt,    21, std::max(1, r.disc_num));
        sqlite3_bind_double(trk_stmt, 22, r.duration_sec);
        sqlite3_bind_int(trk_stmt,    23, r.bitrate_kbps);
        sqlite3_bind_int(trk_stmt,    24, r.sample_rate > 0 ? r.sample_rate : 44100);
        sqlite3_bind_int(trk_stmt,    25, r.channels > 0 ? r.channels : 2);
        sqlite3_bind_int(trk_stmt,    26, r.has_album_gain ? 1 : 0);
        if (r.has_album_gain) {
            sqlite3_bind_double(trk_stmt, 27, static_cast<double>(r.album_gain_db));
        } else {
            sqlite3_bind_null(trk_stmt, 27);
        }
        sqlite3_bind_int(trk_stmt,    28, r.has_track_gain ? 1 : 0);
        if (r.has_track_gain) {
            sqlite3_bind_double(trk_stmt, 29, static_cast<double>(r.track_gain_db));
        } else {
            sqlite3_bind_null(trk_stmt, 29);
        }
        sqlite3_bind_double(trk_stmt, 30, static_cast<double>(std::max(0.0f, r.tag_bpm)));
        sqlite3_bind_int64(trk_stmt,  31, r.date_added > 0 ? r.date_added : current_unix_time());
        sqlite3_bind_int64(trk_stmt,  32, r.last_updated_at > 0 ? r.last_updated_at : current_unix_time());
        sqlite3_bind_int64(trk_stmt,  33, static_cast<sqlite3_int64>(r.audio_hash));
        sqlite3_bind_int64(trk_stmt,  34, static_cast<sqlite3_int64>(rkey));
        sqlite3_bind_int(trk_stmt,    35, exp.has_artwork ? 1 : 0);
        sqlite3_step(trk_stmt);

        sqlite3_reset(del_cue_stmt);
        sqlite3_bind_text(del_cue_stmt, 1, peer_uuid.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(del_cue_stmt, 2, static_cast<sqlite3_int64>(r.track_id));
        sqlite3_step(del_cue_stmt);

        if (exp.has_mir && exp.mir.status == 1) {
            const MirTrackAnalysis& a = exp.mir;
            const size_t num_beats = std::min(a.beat_timestamps.size(), a.is_downbeat.size());
            const size_t ts_bytes  = num_beats * sizeof(double);
            const size_t db_bytes  = num_beats * sizeof(uint8_t);
            packed_beats.resize(ts_bytes + db_bytes);
            if (num_beats > 0) {
                std::memcpy(packed_beats.data(), a.beat_timestamps.data(), ts_bytes);
                std::memcpy(packed_beats.data() + ts_bytes, a.is_downbeat.data(), db_bytes);
            }

            sqlite3_reset(ana_stmt);
            sqlite3_clear_bindings(ana_stmt);
            sqlite3_bind_text(ana_stmt,   1,  peer_uuid.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_int64(ana_stmt,  2,  static_cast<sqlite3_int64>(r.track_id));
            sqlite3_bind_int(ana_stmt,    3,  1);
            sqlite3_bind_double(ana_stmt, 4,  static_cast<double>(a.nominal_bpm));
            sqlite3_bind_int(ana_stmt,    5,  static_cast<int>(a.camelot_key % 24));
            sqlite3_bind_double(ana_stmt, 6,  static_cast<double>(std::clamp(a.global_energy, 0.0f, 1.0f)));
            sqlite3_bind_int(ana_stmt,    7,  static_cast<int>(num_beats));
            if (!packed_beats.empty()) {
                sqlite3_bind_blob(ana_stmt, 8, packed_beats.data(),
                                  static_cast<int>(packed_beats.size()), SQLITE_TRANSIENT);
            } else {
                sqlite3_bind_null(ana_stmt, 8);
            }
            sqlite3_bind_int(ana_stmt,    9,  a.mir_version);
            if (!a.waveform_rgb.empty()) {
                sqlite3_bind_blob(ana_stmt, 10, a.waveform_rgb.data(),
                                  static_cast<int>(a.waveform_rgb.size()), SQLITE_TRANSIENT);
            } else {
                sqlite3_bind_null(ana_stmt, 10);
            }
            sqlite3_bind_double(ana_stmt, 11, static_cast<double>(std::clamp(a.arousal, 0.0f, 1.0f)));
            sqlite3_bind_double(ana_stmt, 12, static_cast<double>(std::clamp(a.valence, 0.0f, 1.0f)));
            sqlite3_step(ana_stmt);

            const size_t max_cues = std::min<size_t>(16, a.cues.size());
            for (size_t i = 0; i < max_cues; ++i) {
                const CuePoint& c = a.cues[i];
                sqlite3_reset(cue_stmt);
                sqlite3_clear_bindings(cue_stmt);
                sqlite3_bind_text(cue_stmt,   1,  peer_uuid.c_str(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_int64(cue_stmt,  2,  static_cast<sqlite3_int64>(r.track_id));
                sqlite3_bind_int(cue_stmt,    3,  static_cast<int>(i));
                sqlite3_bind_int(cue_stmt,    4,  static_cast<int>(c.type));
                sqlite3_bind_int(cue_stmt,    5,  static_cast<int>(c.beat_index));
                sqlite3_bind_double(cue_stmt, 6,  c.timestamp_sec);
                sqlite3_bind_int(cue_stmt,    7,  static_cast<int>(c.phrase_length_bars));
                sqlite3_bind_int(cue_stmt,    8,  static_cast<int>(c.camelot_key % 24));
                sqlite3_bind_double(cue_stmt, 9,  static_cast<double>(c.rms_low));
                sqlite3_bind_double(cue_stmt, 10, static_cast<double>(c.rms_mid));
                sqlite3_bind_double(cue_stmt, 11, static_cast<double>(c.rms_high));
                sqlite3_bind_double(cue_stmt, 12, static_cast<double>(std::clamp(c.vocal_activity, 0.0f, 1.0f)));
                sqlite3_bind_blob(cue_stmt,   13, c.mfcc_mean,
                                  static_cast<int>(sizeof(c.mfcc_mean)), SQLITE_TRANSIENT);
                sqlite3_bind_double(cue_stmt, 14, static_cast<double>(std::clamp(c.side_mid_ratio, 0.0f, 4.0f)));
                sqlite3_bind_double(cue_stmt, 15, static_cast<double>(std::clamp(c.onset_density, 0.0f, 1.0f)));
                sqlite3_step(cue_stmt);
            }
        } else {
            sqlite3_reset(del_ana_stmt);
            sqlite3_bind_text(del_ana_stmt, 1, peer_uuid.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_int64(del_ana_stmt, 2, static_cast<sqlite3_int64>(r.track_id));
            sqlite3_step(del_ana_stmt);
        }
    }

    int cached_cnt = 0;
    sqlite3_stmt* cnt_stmt = nullptr;
    if (sqlite3_prepare_v2(db_, "SELECT COUNT(*) FROM remote_tracks WHERE peer_uuid = ?1;",
                           -1, &cnt_stmt, nullptr) == SQLITE_OK) {
        sqlite3_bind_text(cnt_stmt, 1, peer_uuid.c_str(), -1, SQLITE_TRANSIENT);
        if (sqlite3_step(cnt_stmt) == SQLITE_ROW) {
            cached_cnt = sqlite3_column_int(cnt_stmt, 0);
        }
        sqlite3_finalize(cnt_stmt);
    }

    sqlite3_stmt* peer_stmt = nullptr;
    const char* peer_sql = update_synced_rev
        ? "UPDATE network_peers SET last_synced_rev = ?2, remote_track_cnt = ?3 WHERE peer_uuid = ?1;"
        : "UPDATE network_peers SET remote_track_cnt = ?2 WHERE peer_uuid = ?1;";
    if (sqlite3_prepare_v2(db_, peer_sql, -1, &peer_stmt, nullptr) == SQLITE_OK) {
        sqlite3_bind_text(peer_stmt, 1, peer_uuid.c_str(), -1, SQLITE_TRANSIENT);
        if (update_synced_rev) {
            sqlite3_bind_int64(peer_stmt, 2, new_synced_rev);
            sqlite3_bind_int(peer_stmt, 3, cached_cnt);
        } else {
            sqlite3_bind_int(peer_stmt, 2, cached_cnt);
        }
        sqlite3_step(peer_stmt);
        sqlite3_finalize(peer_stmt);
    }

    const bool ok = execute_sql_unlocked("COMMIT;");
    sqlite3_finalize(del_track_stmt);
    sqlite3_finalize(trk_stmt);
    sqlite3_finalize(ana_stmt);
    sqlite3_finalize(del_ana_stmt);
    sqlite3_finalize(del_cue_stmt);
    sqlite3_finalize(cue_stmt);
    return ok;
}

std::vector<DbRemoteTrackRecord> DatabaseManager::load_remote_tracks(const std::string& filter_peer_uuid) {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<DbRemoteTrackRecord> out;
    if (!db_) return out;

    static constexpr const char* kBaseSql = R"SQL(
        SELECT
            rt.peer_uuid, rt.remote_track_id, rt.synthetic_track_id, rt.relative_path, rt.filename,
            rt.mtime, rt.file_size, rt.title, rt.artist, rt.artist_hash, rt.album, rt.album_hash,
            rt.album_artist, rt.genre, rt.composer, rt.publisher, rt.comment, rt.codec_type,
            rt.year, rt.track_num, rt.disc_num, rt.duration_sec, rt.bitrate_kbps, rt.sample_rate,
            rt.channels, rt.has_album_gain, rt.album_gain_db, rt.has_track_gain, rt.track_gain_db,
            rt.tag_bpm, rt.date_added, rt.last_updated_at, rt.audio_hash, rt.recording_key,
            rt.has_artwork,
            COALESCE(rus.rating, 0), COALESCE(rus.play_count, 0), COALESCE(rus.last_played_at, 0),
            COALESCE(ra.status, 0), COALESCE(ra.mir_version, 0), COALESCE(ra.nominal_bpm, 0.0),
            COALESCE(ra.camelot_key, 7), COALESCE(ra.global_energy, 0.7),
            COALESCE((SELECT AVG(rc.vocal_prob) FROM remote_autodj_cues rc
                      WHERE rc.peer_uuid = rt.peer_uuid AND rc.remote_track_id = rt.remote_track_id), 0.25),
            COALESCE(ra.arousal, 0.5), COALESCE(ra.valence, 0.5), COALESCE(ra.num_beats, 0)
        FROM remote_tracks rt
        LEFT JOIN remote_autodj_analysis ra
               ON ra.peer_uuid = rt.peer_uuid AND ra.remote_track_id = rt.remote_track_id
        LEFT JOIN remote_user_stats rus
               ON rus.recording_key = COALESCE(NULLIF(rt.recording_key, 0), rt.synthetic_track_id)
    )SQL";

    std::string sql = std::string(kBaseSql) +
        (filter_peer_uuid.empty()
            ? " ORDER BY LOWER(rt.artist) ASC, rt.year ASC, LOWER(rt.album) ASC, rt.disc_num ASC, rt.track_num ASC;"
            : " WHERE rt.peer_uuid = ?1 ORDER BY LOWER(rt.artist) ASC, rt.year ASC, LOWER(rt.album) ASC, rt.disc_num ASC, rt.track_num ASC;");

    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, sql.c_str(), -1, &stmt, nullptr) != SQLITE_OK) return out;
    if (!filter_peer_uuid.empty()) {
        sqlite3_bind_text(stmt, 1, filter_peer_uuid.c_str(), -1, SQLITE_TRANSIENT);
    }

    while (sqlite3_step(stmt) == SQLITE_ROW) {
        DbRemoteTrackRecord r;
        r.peer_uuid          = safe_column_text(stmt, 0);
        r.remote_track_id    = static_cast<uint64_t>(sqlite3_column_int64(stmt, 1));
        r.synthetic_track_id = static_cast<uint64_t>(sqlite3_column_int64(stmt, 2));
        r.relative_path      = safe_column_text(stmt, 3);
        r.filename           = safe_column_text(stmt, 4);
        r.mtime              = sqlite3_column_int64(stmt, 5);
        r.file_size          = static_cast<uint64_t>(sqlite3_column_int64(stmt, 6));
        r.title              = safe_column_text(stmt, 7);
        r.artist             = safe_column_text(stmt, 8);
        r.artist_hash        = static_cast<uint32_t>(sqlite3_column_int64(stmt, 9));
        r.album              = safe_column_text(stmt, 10);
        r.album_hash         = static_cast<uint32_t>(sqlite3_column_int64(stmt, 11));
        r.album_artist       = safe_column_text(stmt, 12);
        r.genre              = safe_column_text(stmt, 13);
        r.composer           = safe_column_text(stmt, 14);
        r.publisher          = safe_column_text(stmt, 15);
        r.comment            = safe_column_text(stmt, 16);
        r.codec_type         = safe_column_text(stmt, 17);
        r.year               = sqlite3_column_int(stmt, 18);
        r.track_num          = sqlite3_column_int(stmt, 19);
        r.disc_num           = std::max(1, sqlite3_column_int(stmt, 20));
        r.duration_sec       = sqlite3_column_double(stmt, 21);
        r.bitrate_kbps       = sqlite3_column_int(stmt, 22);
        r.sample_rate        = sqlite3_column_int(stmt, 23);
        r.channels           = sqlite3_column_int(stmt, 24);
        r.has_album_gain     = (sqlite3_column_int(stmt, 25) != 0) && (sqlite3_column_type(stmt, 26) != SQLITE_NULL);
        r.album_gain_db      = r.has_album_gain ? static_cast<float>(sqlite3_column_double(stmt, 26)) : 0.0f;
        r.has_track_gain     = (sqlite3_column_int(stmt, 27) != 0) && (sqlite3_column_type(stmt, 28) != SQLITE_NULL);
        r.track_gain_db      = r.has_track_gain ? static_cast<float>(sqlite3_column_double(stmt, 28)) : 0.0f;
        r.tag_bpm            = static_cast<float>(sqlite3_column_double(stmt, 29));
        r.date_added         = sqlite3_column_int64(stmt, 30);
        r.last_updated_at    = sqlite3_column_int64(stmt, 31);
        r.audio_hash         = static_cast<uint64_t>(sqlite3_column_int64(stmt, 32));
        r.recording_key      = static_cast<uint64_t>(sqlite3_column_int64(stmt, 33));
        r.has_artwork        = (sqlite3_column_int(stmt, 34) != 0);
        r.local_rating       = std::clamp(sqlite3_column_int(stmt, 35), 0, 5);
        r.local_play_count   = std::max(0, sqlite3_column_int(stmt, 36));
        r.local_last_played  = sqlite3_column_int64(stmt, 37);
        r.mir_status         = sqlite3_column_int(stmt, 38);
        r.mir_version        = sqlite3_column_int(stmt, 39);
        r.mir_bpm            = static_cast<float>(sqlite3_column_double(stmt, 40));
        r.nominal_bpm        = (r.mir_bpm > 1.0f) ? r.mir_bpm : ((r.tag_bpm > 1.0f) ? r.tag_bpm : 120.0f);
        r.camelot_key        = static_cast<uint8_t>(std::clamp(sqlite3_column_int(stmt, 41), 0, 23));
        r.global_energy      = static_cast<float>(std::clamp(sqlite3_column_double(stmt, 42), 0.0, 1.0));
        r.vocal_activity     = static_cast<float>(std::clamp(sqlite3_column_double(stmt, 43), 0.0, 1.0));
        r.arousal            = static_cast<float>(std::clamp(sqlite3_column_double(stmt, 44), 0.0, 1.0));
        r.valence            = static_cast<float>(std::clamp(sqlite3_column_double(stmt, 45), 0.0, 1.0));
        r.num_beats          = static_cast<uint32_t>(std::max(0, sqlite3_column_int(stmt, 46)));
        out.push_back(std::move(r));
    }
    sqlite3_finalize(stmt);
    return out;
}

bool DatabaseManager::clear_remote_peer_catalog(const std::string& peer_uuid) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!db_ || peer_uuid.empty()) return false;

    sqlite3_stmt* del_stmt = nullptr;
    sqlite3_stmt* upd_stmt = nullptr;
    if (sqlite3_prepare_v2(db_, "DELETE FROM remote_tracks WHERE peer_uuid = ?1;", -1, &del_stmt, nullptr) != SQLITE_OK ||
        sqlite3_prepare_v2(db_, "UPDATE network_peers SET last_synced_rev = 0, remote_track_cnt = 0 WHERE peer_uuid = ?1;",
                           -1, &upd_stmt, nullptr) != SQLITE_OK) {
        if (del_stmt) sqlite3_finalize(del_stmt);
        if (upd_stmt) sqlite3_finalize(upd_stmt);
        return false;
    }

    execute_sql_unlocked("BEGIN IMMEDIATE TRANSACTION;");
    sqlite3_bind_text(del_stmt, 1, peer_uuid.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_step(del_stmt);
    sqlite3_finalize(del_stmt);

    sqlite3_bind_text(upd_stmt, 1, peer_uuid.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_step(upd_stmt);
    sqlite3_finalize(upd_stmt);
    return execute_sql_unlocked("COMMIT;");
}

size_t DatabaseManager::count_cached_remote_tracks(const std::string& peer_uuid) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!db_) return 0;

    const char* sql = peer_uuid.empty()
        ? "SELECT COUNT(*) FROM remote_tracks;"
        : "SELECT COUNT(*) FROM remote_tracks WHERE peer_uuid = ?1;";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, sql, -1, &stmt, nullptr) != SQLITE_OK) return 0;
    if (!peer_uuid.empty()) {
        sqlite3_bind_text(stmt, 1, peer_uuid.c_str(), -1, SQLITE_TRANSIENT);
    }
    size_t cnt = 0;
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        cnt = static_cast<size_t>(std::max<sqlite3_int64>(0, sqlite3_column_int64(stmt, 0)));
    }
    sqlite3_finalize(stmt);
    return cnt;
}

bool DatabaseManager::update_remote_user_rating(uint64_t recording_key, int rating) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!db_ || recording_key == 0) return false;

    static constexpr const char* kSql = R"SQL(
        INSERT INTO remote_user_stats(recording_key, rating, play_count, last_played_at)
        VALUES (?1, ?2, 0, 0)
        ON CONFLICT(recording_key) DO UPDATE SET rating = excluded.rating;
    )SQL";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, kSql, -1, &stmt, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_int64(stmt, 1, static_cast<sqlite3_int64>(recording_key));
    sqlite3_bind_int(stmt, 2, std::clamp(rating, 0, 5));
    const bool ok = (sqlite3_step(stmt) == SQLITE_DONE);
    sqlite3_finalize(stmt);
    return ok;
}

bool DatabaseManager::record_remote_play_history(const std::string& peer_uuid,
                                                 uint64_t remote_track_id,
                                                 uint64_t recording_key,
                                                 const std::string& stream_uri,
                                                 const std::string& title,
                                                 const std::string& artist,
                                                 const std::string& album,
                                                 double duration_sec,
                                                 bool autodj_session) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!db_ || peer_uuid.empty() || remote_track_id == 0) return false;

    const int64_t now      = current_unix_time();
    const uint64_t syn_id  = compute_remote_synthetic_track_id(peer_uuid, remote_track_id);
    const uint64_t stat_id = (recording_key != 0) ? recording_key : syn_id;

    static constexpr const char* kUpsertStatSql = R"SQL(
        INSERT INTO remote_user_stats(recording_key, rating, play_count, last_played_at)
        VALUES (?1, 0, 1, ?2)
        ON CONFLICT(recording_key) DO UPDATE SET
            play_count     = remote_user_stats.play_count + 1,
            last_played_at = excluded.last_played_at;
    )SQL";
    sqlite3_stmt* s1 = nullptr;
    if (sqlite3_prepare_v2(db_, kUpsertStatSql, -1, &s1, nullptr) == SQLITE_OK) {
        sqlite3_bind_int64(s1, 1, static_cast<sqlite3_int64>(stat_id));
        sqlite3_bind_int64(s1, 2, now);
        sqlite3_step(s1);
        sqlite3_finalize(s1);
    }

    static constexpr const char* kInsertHistSql = R"SQL(
        INSERT INTO remote_play_history (
            history_id, synthetic_id, stream_uri, title, artist, album, duration_sec, played_at, autodj_session
        ) VALUES (
            COALESCE((SELECT MAX(m) FROM (SELECT MAX(history_id) AS m FROM play_history
                                          UNION ALL
                                          SELECT MAX(history_id) AS m FROM remote_play_history)), 0) + 1,
            ?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8
        );
    )SQL";
    sqlite3_stmt* s2 = nullptr;
    if (sqlite3_prepare_v2(db_, kInsertHistSql, -1, &s2, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_int64(s2, 1, static_cast<sqlite3_int64>(syn_id));
    sqlite3_bind_text(s2,  2, stream_uri.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(s2,  3, title.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(s2,  4, artist.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(s2,  5, album.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_double(s2, 6, duration_sec);
    sqlite3_bind_int64(s2, 7, now);
    sqlite3_bind_int(s2,   8, autodj_session ? 1 : 0);
    const bool ok = (sqlite3_step(s2) == SQLITE_DONE);
    sqlite3_finalize(s2);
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
    return (hash != 0) ? hash : 1ULL;
}

uint64_t DatabaseManager::compute_remote_synthetic_track_id(const std::string& peer_uuid,
                                                            uint64_t remote_track_id) {
    static constexpr const char kPrefix[] = "xcm_remote|";
    XXH64_state_t* state = XXH64_createState();
    XXH64_reset(state, 0x58434D52454D4F54ULL);
    XXH64_update(state, kPrefix, sizeof(kPrefix) - 1);
    XXH64_update(state, peer_uuid.data(), peer_uuid.size());
    const char sep = '|';
    XXH64_update(state, &sep, 1);
    XXH64_update(state, &remote_track_id, sizeof(remote_track_id));
    const uint64_t hash = XXH64_digest(state);
    XXH64_freeState(state);
    return (hash != 0) ? hash : 1ULL;
}

uint64_t DatabaseManager::compute_recording_key(const std::string& artist,
                                                const std::string& album,
                                                int disc_num,
                                                int track_num,
                                                const std::string& title) {
    const std::string n_title = normalize_for_hash(title);
    if (n_title.empty()) return 0;
    const std::string n_artist = normalize_for_hash(artist);
    const std::string n_album  = normalize_for_hash(album);
    const int32_t d_num = static_cast<int32_t>(std::max(1, disc_num));
    const int32_t t_num = static_cast<int32_t>(std::max(0, track_num));

    XXH64_state_t* state = XXH64_createState();
    XXH64_reset(state, 0x58434D5245434B59ULL);
    const char sep = '|';
    XXH64_update(state, n_artist.data(), n_artist.size());
    XXH64_update(state, &sep, 1);
    XXH64_update(state, n_album.data(), n_album.size());
    XXH64_update(state, &sep, 1);
    XXH64_update(state, &d_num, sizeof(d_num));
    XXH64_update(state, &sep, 1);
    XXH64_update(state, &t_num, sizeof(t_num));
    XXH64_update(state, &sep, 1);
    XXH64_update(state, n_title.data(), n_title.size());
    const uint64_t hash = XXH64_digest(state);
    XXH64_freeState(state);
    return (hash != 0) ? hash : 1ULL;
}

uint64_t DatabaseManager::compute_audio_hash_file(const std::string& filepath,
                                                  const std::string& /*codec_type*/,
                                                  double /*duration_sec*/,
                                                  uint64_t /*file_size*/) {
    if (filepath.empty()) return 0;
    FILE* fp = fopen_utf8(filepath, "rb");
    if (!fp) return 0;

    if (file_seek64(fp, 0, SEEK_END) != 0) {
        std::fclose(fp);
        return 0;
    }
    const int64_t total_len = file_tell64(fp);
    if (total_len <= 0) {
        std::fclose(fp);
        return 0;
    }

    int64_t start = 0;
    int64_t end   = total_len;

    // 1. Skip leading ID3v2 header if present
    uint8_t hdr[16] = {};
    if (file_seek64(fp, 0, SEEK_SET) == 0 && std::fread(hdr, 1, 12, fp) == 12) {
        if (hdr[0] == 'I' && hdr[1] == 'D' && hdr[2] == '3' &&
            hdr[6] < 0x80 && hdr[7] < 0x80 && hdr[8] < 0x80 && hdr[9] < 0x80) {
            const int64_t tag_sz = (static_cast<int64_t>(hdr[6]) << 21) |
                                   (static_cast<int64_t>(hdr[7]) << 14) |
                                   (static_cast<int64_t>(hdr[8]) << 7)  |
                                    static_cast<int64_t>(hdr[9]);
            const int64_t footer_sz = ((hdr[5] & 0x10) != 0) ? 10 : 0;
            if (10 + tag_sz + footer_sz < end) {
                start = 10 + tag_sz + footer_sz;
            }
        }
    }

    // 2. Strip trailing ID3v1 / APEv2 tags if present
    if (end - start > 160) {
        uint8_t tail3[3] = {};
        if (file_seek64(fp, end - 128, SEEK_SET) == 0 && std::fread(tail3, 1, 3, fp) == 3) {
            if (tail3[0] == 'T' && tail3[1] == 'A' && tail3[2] == 'G') {
                end -= 128;
            }
        }
        uint8_t ape[32] = {};
        if (end - start > 64 && file_seek64(fp, end - 32, SEEK_SET) == 0 && std::fread(ape, 1, 32, fp) == 32) {
            if (std::memcmp(ape, "APETAGEX", 8) == 0) {
                const uint32_t ape_sz = static_cast<uint32_t>(ape[12]) |
                                        (static_cast<uint32_t>(ape[13]) << 8) |
                                        (static_cast<uint32_t>(ape[14]) << 16) |
                                        (static_cast<uint32_t>(ape[15]) << 24);
                const int64_t total_ape = static_cast<int64_t>(ape_sz) + (((ape[23] & 0x80u) != 0) ? 32 : 0);
                if (total_ape > 0 && end - total_ape > start) {
                    end -= total_ape;
                }
            }
        }
    }

    // 3. Container-specific metadata block skipping (FLAC, WAV RIFF, Ogg, MP4/M4A)
    uint8_t magic[12] = {};
    if (end - start >= 12 && file_seek64(fp, start, SEEK_SET) == 0 && std::fread(magic, 1, 12, fp) == 12) {
        if (std::memcmp(magic, "fLaC", 4) == 0) {
            int64_t pos = start + 4;
            for (int blk = 0; blk < 64 && pos + 4 <= end; ++blk) {
                uint8_t bh[4] = {};
                if (file_seek64(fp, pos, SEEK_SET) != 0 || std::fread(bh, 1, 4, fp) != 4) break;
                const bool is_last = (bh[0] & 0x80u) != 0;
                const int64_t blen = (static_cast<int64_t>(bh[1]) << 16) |
                                     (static_cast<int64_t>(bh[2]) << 8) |
                                      static_cast<int64_t>(bh[3]);
                pos += 4 + blen;
                if (is_last && pos < end) {
                    start = pos;
                    break;
                }
            }
        } else if (std::memcmp(magic, "RIFF", 4) == 0 && std::memcmp(magic + 8, "WAVE", 4) == 0) {
            int64_t pos = start + 12;
            for (int chk = 0; chk < 32 && pos + 8 <= end; ++chk) {
                uint8_t ch[8] = {};
                if (file_seek64(fp, pos, SEEK_SET) != 0 || std::fread(ch, 1, 8, fp) != 8) break;
                const int64_t clen = static_cast<int64_t>(
                    static_cast<uint32_t>(ch[4]) |
                    (static_cast<uint32_t>(ch[5]) << 8) |
                    (static_cast<uint32_t>(ch[6]) << 16) |
                    (static_cast<uint32_t>(ch[7]) << 24));
                if (std::memcmp(ch, "data", 4) == 0 && clen > 0) {
                    start = pos + 8;
                    end   = std::min(end, start + clen);
                    break;
                }
                pos += 8 + clen + (clen & 1);
            }
        } else if (std::memcmp(magic, "OggS", 4) == 0) {
            int64_t pos = start;
            for (int pg = 0; pg < 16 && pos + 27 <= end; ++pg) {
                uint8_t oh[27] = {};
                if (file_seek64(fp, pos, SEEK_SET) != 0 || std::fread(oh, 1, 27, fp) != 27) break;
                if (std::memcmp(oh, "OggS", 4) != 0) break;
                uint64_t granule = 0;
                for (int b = 0; b < 8; ++b) {
                    granule |= (static_cast<uint64_t>(oh[6 + b]) << (b * 8));
                }
                const uint8_t nsegs = oh[26];
                uint8_t segs[255] = {};
                if (nsegs > 0 && std::fread(segs, 1, nsegs, fp) != nsegs) break;
                int64_t body_sz = 0;
                for (uint8_t i = 0; i < nsegs; ++i) body_sz += segs[i];
                if (pg >= 2 && granule != 0 && granule != ~uint64_t{0}) {
                    start = pos;
                    break;
                }
                pos += 27 + nsegs + body_sz;
            }
        } else if (std::memcmp(magic + 4, "ftyp", 4) == 0) {
            int64_t pos = start;
            for (int atom = 0; atom < 32 && pos + 8 <= end; ++atom) {
                uint8_t ah[16] = {};
                if (file_seek64(fp, pos, SEEK_SET) != 0 || std::fread(ah, 1, 8, fp) != 8) break;
                int64_t asz = (static_cast<int64_t>(ah[0]) << 24) |
                              (static_cast<int64_t>(ah[1]) << 16) |
                              (static_cast<int64_t>(ah[2]) << 8)  |
                               static_cast<int64_t>(ah[3]);
                int64_t hdr_sz = 8;
                if (asz == 1) {
                    if (std::fread(ah + 8, 1, 8, fp) != 8) break;
                    asz = 0;
                    for (int b = 0; b < 8; ++b) asz = (asz << 8) | ah[8 + b];
                    hdr_sz = 16;
                } else if (asz == 0) {
                    asz = end - pos;
                }
                if (asz < hdr_sz) break;
                if (std::memcmp(ah + 4, "mdat", 4) == 0 && asz > hdr_sz) {
                    start = pos + hdr_sz;
                    end   = std::min(end, pos + asz);
                    break;
                }
                pos += asz;
            }
        }
    }

    const int64_t payload_len = end - start;
    if (payload_len <= 0) {
        std::fclose(fp);
        return 0;
    }

    XXH64_state_t* state = XXH64_createState();
    XXH64_reset(state, 0x58434D415544494FULL);
    XXH64_update(state, &payload_len, sizeof(payload_len));

    static constexpr int64_t kSampleWindow = 65536;
    std::vector<uint8_t> buf(static_cast<size_t>(kSampleWindow));

    auto hash_window = [&](int64_t offset, int64_t len) {
        if (len <= 0) return;
        if (file_seek64(fp, offset, SEEK_SET) != 0) return;
        const size_t got = std::fread(buf.data(), 1, static_cast<size_t>(len), fp);
        if (got > 0) {
            XXH64_update(state, buf.data(), got);
        }
    };

    if (payload_len <= kSampleWindow * 3) {
        int64_t rem = payload_len;
        int64_t cur = start;
        while (rem > 0) {
            const int64_t chunk = std::min(rem, kSampleWindow);
            hash_window(cur, chunk);
            cur += chunk;
            rem -= chunk;
        }
    } else {
        hash_window(start, kSampleWindow);
        hash_window(start + (payload_len - kSampleWindow) / 2, kSampleWindow);
        hash_window(end - kSampleWindow, kSampleWindow);
    }

    std::fclose(fp);
    const uint64_t hash = XXH64_digest(state);
    XXH64_freeState(state);
    return (hash != 0) ? hash : 1ULL;
}

std::string DatabaseManager::make_remote_stream_uri(const std::string& peer_uuid,
                                                    uint64_t remote_track_id,
                                                    const std::string& filename) {
    std::string safe_name;
    safe_name.reserve(filename.size());
    for (unsigned char ch : filename) {
        if (ch < 0x20 || ch == '/' || ch == '\\' || ch == '?' || ch == '#') {
            safe_name.push_back('_');
        } else {
            safe_name.push_back(static_cast<char>(ch));
        }
    }
    if (safe_name.empty()) safe_name = "stream.bin";
    return "xcm://peer/" + peer_uuid + "/" + std::to_string(remote_track_id) + "/" + safe_name;
}

bool DatabaseManager::parse_remote_stream_uri(const std::string& uri,
                                              std::string& out_peer_uuid,
                                              uint64_t& out_remote_track_id,
                                              std::string* out_filename) {
    out_peer_uuid.clear();
    out_remote_track_id = 0;
    if (out_filename) out_filename->clear();

    static constexpr const char kScheme[] = "xcm://peer/";
    static constexpr size_t kSchemeLen = sizeof(kScheme) - 1;
    if (uri.rfind(kScheme, 0) != 0) return false;

    const size_t slash1 = uri.find('/', kSchemeLen);
    if (slash1 == std::string::npos || slash1 == kSchemeLen) return false;

    const std::string peer = uri.substr(kSchemeLen, slash1 - kSchemeLen);
    const size_t id_start = slash1 + 1;
    const size_t slash2 = uri.find('/', id_start);
    const std::string id_str = (slash2 == std::string::npos)
        ? uri.substr(id_start)
        : uri.substr(id_start, slash2 - id_start);
    if (id_str.empty()) return false;

    char* endp = nullptr;
    const unsigned long long parsed_id = std::strtoull(id_str.c_str(), &endp, 10);
    if (!endp || *endp != '\0' || parsed_id == 0ULL) return false;

    out_peer_uuid       = peer;
    out_remote_track_id = static_cast<uint64_t>(parsed_id);
    if (out_filename && slash2 != std::string::npos && slash2 + 1 < uri.size()) {
        *out_filename = uri.substr(slash2 + 1);
    }
    return true;
}

// =============================================================================
// Live Radio Broadcast & Companion Auth (Track N2)
// =============================================================================
bool DatabaseManager::load_radio_config(DbRadioConfig& out_cfg) {
    std::lock_guard<std::mutex> lock(mutex_);
    out_cfg = DbRadioConfig{};
    if (!db_) return false;

    static constexpr const char* kSql = R"SQL(
        SELECT radio_enabled, station_name, bind_address, port, bitrate_kbps,
               public_stream, tls_mode, custom_cert_path, custom_key_path,
               public_url, cert_pem, privkey_pem, cert_fingerprint, mute_local_speakers,
               firewall_ack_sig
        FROM radio_config WHERE id = 1;
    )SQL";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, kSql, -1, &stmt, nullptr) != SQLITE_OK) return false;

    bool found = false;
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        found                       = true;
        out_cfg.radio_enabled       = (sqlite3_column_int(stmt, 0) != 0);
        out_cfg.station_name        = safe_column_text(stmt, 1);
        out_cfg.bind_address        = safe_column_text(stmt, 2);
        if (out_cfg.bind_address.empty()) out_cfg.bind_address = "0.0.0.0";
        out_cfg.port                = static_cast<uint16_t>(std::clamp(sqlite3_column_int(stmt, 3), 0, 65535));
        if (out_cfg.port == 0) out_cfg.port = 42880;
        out_cfg.bitrate_kbps        = std::clamp(sqlite3_column_int(stmt, 4), 96, 192);
        out_cfg.public_stream       = (sqlite3_column_int(stmt, 5) != 0);
        out_cfg.tls_mode            = std::clamp(sqlite3_column_int(stmt, 6), 0, 2);
        out_cfg.custom_cert_path    = safe_column_text(stmt, 7);
        out_cfg.custom_key_path     = safe_column_text(stmt, 8);
        out_cfg.public_url          = safe_column_text(stmt, 9);
        out_cfg.cert_pem            = safe_column_text(stmt, 10);
        out_cfg.privkey_pem         = safe_column_text(stmt, 11);
        out_cfg.cert_fingerprint    = safe_column_text(stmt, 12);
        out_cfg.mute_local_speakers = (sqlite3_column_int(stmt, 13) != 0);
        out_cfg.firewall_ack_sig    = safe_column_text(stmt, 14);
    }
    sqlite3_finalize(stmt);
    return found;
}

bool DatabaseManager::save_radio_config(const DbRadioConfig& cfg) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!db_) return false;

    static constexpr const char* kSql = R"SQL(
        INSERT INTO radio_config (
            id, radio_enabled, station_name, bind_address, port, bitrate_kbps,
            public_stream, tls_mode, custom_cert_path, custom_key_path,
            public_url, cert_pem, privkey_pem, cert_fingerprint, mute_local_speakers,
            firewall_ack_sig
        ) VALUES (
            1, ?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11, ?12, ?13, ?14, ?15
        )
        ON CONFLICT(id) DO UPDATE SET
            radio_enabled       = excluded.radio_enabled,
            station_name        = excluded.station_name,
            bind_address        = excluded.bind_address,
            port                = excluded.port,
            bitrate_kbps        = excluded.bitrate_kbps,
            public_stream       = excluded.public_stream,
            tls_mode            = excluded.tls_mode,
            custom_cert_path    = excluded.custom_cert_path,
            custom_key_path     = excluded.custom_key_path,
            public_url          = excluded.public_url,
            cert_pem            = excluded.cert_pem,
            privkey_pem         = excluded.privkey_pem,
            cert_fingerprint    = excluded.cert_fingerprint,
            mute_local_speakers = excluded.mute_local_speakers,
            firewall_ack_sig    = excluded.firewall_ack_sig;
    )SQL";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, kSql, -1, &stmt, nullptr) != SQLITE_OK) return false;

    const std::string bind_addr = cfg.bind_address.empty() ? "0.0.0.0" : cfg.bind_address;
    const int port_val          = (cfg.port == 0) ? 42880 : static_cast<int>(cfg.port);
    const int br_val            = std::clamp(cfg.bitrate_kbps, 96, 192);
    const int tls_val           = std::clamp(cfg.tls_mode, 0, 2);

    sqlite3_bind_int(stmt, 1, cfg.radio_enabled ? 1 : 0);
    sqlite3_bind_text(stmt, 2, cfg.station_name.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 3, bind_addr.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(stmt, 4, port_val);
    sqlite3_bind_int(stmt, 5, br_val);
    sqlite3_bind_int(stmt, 6, cfg.public_stream ? 1 : 0);
    sqlite3_bind_int(stmt, 7, tls_val);
    sqlite3_bind_text(stmt, 8, cfg.custom_cert_path.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 9, cfg.custom_key_path.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 10, cfg.public_url.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 11, cfg.cert_pem.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 12, cfg.privkey_pem.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 13, cfg.cert_fingerprint.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(stmt, 14, cfg.mute_local_speakers ? 1 : 0);
    sqlite3_bind_text(stmt, 15, cfg.firewall_ack_sig.c_str(), -1, SQLITE_TRANSIENT);

    bool ok = (sqlite3_step(stmt) == SQLITE_DONE);
    sqlite3_finalize(stmt);
    return ok;
}

bool DatabaseManager::create_radio_user(const std::string& username,
                                        bool can_control,
                                        bool can_download,
                                        int64_t& out_user_id) {
    std::lock_guard<std::mutex> lock(mutex_);
    out_user_id = 0;
    if (!db_ || username.empty()) return false;

    static constexpr const char* kSql = R"SQL(
        INSERT INTO radio_users (username, can_control, can_download, revoked, created_at, last_seen_at)
        VALUES (?1, ?2, ?3, 0, ?4, 0);
    )SQL";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, kSql, -1, &stmt, nullptr) != SQLITE_OK) return false;

    const int64_t now_ts = static_cast<int64_t>(std::time(nullptr));
    sqlite3_bind_text(stmt, 1, username.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(stmt, 2, can_control ? 1 : 0);
    sqlite3_bind_int(stmt, 3, can_download ? 1 : 0);
    sqlite3_bind_int64(stmt, 4, now_ts);

    bool ok = (sqlite3_step(stmt) == SQLITE_DONE);
    sqlite3_finalize(stmt);
    if (ok) {
        out_user_id = sqlite3_last_insert_rowid(db_);
    }
    return ok;
}

std::vector<DbRadioUser> DatabaseManager::list_radio_users() {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<DbRadioUser> out;
    if (!db_) return out;

    static constexpr const char* kSql = R"SQL(
        SELECT u.user_id, u.username, u.can_control, u.can_download, u.revoked,
               u.created_at, u.last_seen_at,
               (SELECT COUNT(*) FROM radio_sessions s
                WHERE s.user_id = u.user_id AND s.revoked = 0) AS active_cnt
        FROM radio_users u
        ORDER BY u.revoked ASC, u.username COLLATE NOCASE ASC;
    )SQL";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, kSql, -1, &stmt, nullptr) != SQLITE_OK) return out;

    while (sqlite3_step(stmt) == SQLITE_ROW) {
        DbRadioUser u;
        u.user_id         = sqlite3_column_int64(stmt, 0);
        u.username        = safe_column_text(stmt, 1);
        u.can_control     = (sqlite3_column_int(stmt, 2) != 0);
        u.can_download    = (sqlite3_column_int(stmt, 3) != 0);
        u.revoked         = (sqlite3_column_int(stmt, 4) != 0);
        u.created_at      = sqlite3_column_int64(stmt, 5);
        u.last_seen_at    = sqlite3_column_int64(stmt, 6);
        u.active_sessions = sqlite3_column_int(stmt, 7);
        out.push_back(std::move(u));
    }
    sqlite3_finalize(stmt);
    return out;
}

bool DatabaseManager::get_radio_user_by_id(int64_t user_id, DbRadioUser& out_user) {
    std::lock_guard<std::mutex> lock(mutex_);
    out_user = DbRadioUser{};
    if (!db_ || user_id <= 0) return false;

    static constexpr const char* kSql = R"SQL(
        SELECT u.user_id, u.username, u.can_control, u.can_download, u.revoked,
               u.created_at, u.last_seen_at,
               (SELECT COUNT(*) FROM radio_sessions s
                WHERE s.user_id = u.user_id AND s.revoked = 0) AS active_cnt
        FROM radio_users u WHERE u.user_id = ?1;
    )SQL";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, kSql, -1, &stmt, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_int64(stmt, 1, user_id);

    bool found = false;
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        found                    = true;
        out_user.user_id         = sqlite3_column_int64(stmt, 0);
        out_user.username        = safe_column_text(stmt, 1);
        out_user.can_control     = (sqlite3_column_int(stmt, 2) != 0);
        out_user.can_download    = (sqlite3_column_int(stmt, 3) != 0);
        out_user.revoked         = (sqlite3_column_int(stmt, 4) != 0);
        out_user.created_at      = sqlite3_column_int64(stmt, 5);
        out_user.last_seen_at    = sqlite3_column_int64(stmt, 6);
        out_user.active_sessions = sqlite3_column_int(stmt, 7);
    }
    sqlite3_finalize(stmt);
    return found;
}

bool DatabaseManager::get_radio_user_by_name(const std::string& username, DbRadioUser& out_user) {
    std::lock_guard<std::mutex> lock(mutex_);
    out_user = DbRadioUser{};
    if (!db_ || username.empty()) return false;

    static constexpr const char* kSql = R"SQL(
        SELECT u.user_id, u.username, u.can_control, u.can_download, u.revoked,
               u.created_at, u.last_seen_at,
               (SELECT COUNT(*) FROM radio_sessions s
                WHERE s.user_id = u.user_id AND s.revoked = 0) AS active_cnt
        FROM radio_users u WHERE u.username = ?1 COLLATE NOCASE;
    )SQL";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, kSql, -1, &stmt, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_text(stmt, 1, username.c_str(), -1, SQLITE_TRANSIENT);

    bool found = false;
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        found                    = true;
        out_user.user_id         = sqlite3_column_int64(stmt, 0);
        out_user.username        = safe_column_text(stmt, 1);
        out_user.can_control     = (sqlite3_column_int(stmt, 2) != 0);
        out_user.can_download    = (sqlite3_column_int(stmt, 3) != 0);
        out_user.revoked         = (sqlite3_column_int(stmt, 4) != 0);
        out_user.created_at      = sqlite3_column_int64(stmt, 5);
        out_user.last_seen_at    = sqlite3_column_int64(stmt, 6);
        out_user.active_sessions = sqlite3_column_int(stmt, 7);
    }
    sqlite3_finalize(stmt);
    return found;
}

bool DatabaseManager::update_radio_user_permissions(int64_t user_id, bool can_control, bool can_download) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!db_ || user_id <= 0) return false;

    static constexpr const char* kSql =
        "UPDATE radio_users SET can_control = ?2, can_download = ?3 WHERE user_id = ?1;";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, kSql, -1, &stmt, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_int64(stmt, 1, user_id);
    sqlite3_bind_int(stmt, 2, can_control ? 1 : 0);
    sqlite3_bind_int(stmt, 3, can_download ? 1 : 0);
    bool ok = (sqlite3_step(stmt) == SQLITE_DONE) && (sqlite3_changes(db_) > 0);
    sqlite3_finalize(stmt);
    return ok;
}

bool DatabaseManager::set_radio_user_revoked(int64_t user_id, bool revoked) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!db_ || user_id <= 0) return false;

    if (!execute_sql_unlocked("BEGIN IMMEDIATE;")) return false;
    bool ok = false;
    {
        sqlite3_stmt* stmt = nullptr;
        if (sqlite3_prepare_v2(db_, "UPDATE radio_users SET revoked = ?2 WHERE user_id = ?1;",
                               -1, &stmt, nullptr) == SQLITE_OK) {
            sqlite3_bind_int64(stmt, 1, user_id);
            sqlite3_bind_int(stmt, 2, revoked ? 1 : 0);
            ok = (sqlite3_step(stmt) == SQLITE_DONE) && (sqlite3_changes(db_) > 0);
            sqlite3_finalize(stmt);
        }
        if (ok && revoked) {
            sqlite3_stmt* s2 = nullptr;
            if (sqlite3_prepare_v2(db_, "UPDATE radio_sessions SET revoked = 1 WHERE user_id = ?1;",
                                   -1, &s2, nullptr) == SQLITE_OK) {
                sqlite3_bind_int64(s2, 1, user_id);
                sqlite3_step(s2);
                sqlite3_finalize(s2);
            }
            sqlite3_stmt* s3 = nullptr;
            if (sqlite3_prepare_v2(db_, "DELETE FROM radio_pairing_tokens WHERE user_id = ?1 AND used_at = 0;",
                                   -1, &s3, nullptr) == SQLITE_OK) {
                sqlite3_bind_int64(s3, 1, user_id);
                sqlite3_step(s3);
                sqlite3_finalize(s3);
            }
        }
    }
    if (ok) {
        execute_sql_unlocked("COMMIT;");
    } else {
        execute_sql_unlocked("ROLLBACK;");
    }
    return ok;
}

bool DatabaseManager::delete_radio_user(int64_t user_id) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!db_ || user_id <= 0) return false;

    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, "DELETE FROM radio_users WHERE user_id = ?1;",
                           -1, &stmt, nullptr) != SQLITE_OK) {
        return false;
    }
    sqlite3_bind_int64(stmt, 1, user_id);
    bool ok = (sqlite3_step(stmt) == SQLITE_DONE) && (sqlite3_changes(db_) > 0);
    sqlite3_finalize(stmt);
    return ok;
}

bool DatabaseManager::create_radio_pairing_token(int64_t user_id,
                                                 const std::string& code_hash,
                                                 int64_t expires_at) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!db_ || user_id <= 0 || code_hash.empty()) return false;

    const int64_t now_ts = static_cast<int64_t>(std::time(nullptr));
    static constexpr const char* kSql = R"SQL(
        INSERT INTO radio_pairing_tokens (user_id, code_hash, created_at, expires_at, used_at)
        VALUES (?1, ?2, ?3, ?4, 0);
    )SQL";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, kSql, -1, &stmt, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_int64(stmt, 1, user_id);
    sqlite3_bind_text(stmt, 2, code_hash.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(stmt, 3, now_ts);
    sqlite3_bind_int64(stmt, 4, expires_at);
    bool ok = (sqlite3_step(stmt) == SQLITE_DONE);
    sqlite3_finalize(stmt);
    return ok;
}

bool DatabaseManager::consume_radio_pairing_token(const std::string& code_hash,
                                                  int64_t now_unix,
                                                  const std::string& device_name,
                                                  const std::string& session_token_hash,
                                                  DbRadioUser& out_user,
                                                  int64_t& out_session_id) {
    std::lock_guard<std::mutex> lock(mutex_);
    out_user       = DbRadioUser{};
    out_session_id = 0;
    if (!db_ || code_hash.empty() || session_token_hash.empty()) return false;

    if (!execute_sql_unlocked("BEGIN IMMEDIATE;")) return false;

    bool ok = false;
    int64_t token_id = 0;
    {
        static constexpr const char* kFindSql = R"SQL(
            SELECT t.token_id, u.user_id, u.username, u.can_control, u.can_download,
                   u.revoked, u.created_at, u.last_seen_at
            FROM radio_pairing_tokens t
            INNER JOIN radio_users u ON u.user_id = t.user_id
            WHERE t.code_hash = ?1 AND t.used_at = 0 AND t.expires_at >= ?2 AND u.revoked = 0;
        )SQL";
        sqlite3_stmt* stmt = nullptr;
        if (sqlite3_prepare_v2(db_, kFindSql, -1, &stmt, nullptr) == SQLITE_OK) {
            sqlite3_bind_text(stmt, 1, code_hash.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_int64(stmt, 2, now_unix);
            if (sqlite3_step(stmt) == SQLITE_ROW) {
                token_id              = sqlite3_column_int64(stmt, 0);
                out_user.user_id      = sqlite3_column_int64(stmt, 1);
                out_user.username     = safe_column_text(stmt, 2);
                out_user.can_control  = (sqlite3_column_int(stmt, 3) != 0);
                out_user.can_download = (sqlite3_column_int(stmt, 4) != 0);
                out_user.revoked      = (sqlite3_column_int(stmt, 5) != 0);
                out_user.created_at   = sqlite3_column_int64(stmt, 6);
                out_user.last_seen_at = now_unix;
            }
            sqlite3_finalize(stmt);
        }
    }

    if (token_id > 0 && out_user.user_id > 0) {
        bool marked = false;
        sqlite3_stmt* s_upd = nullptr;
        if (sqlite3_prepare_v2(db_, "UPDATE radio_pairing_tokens SET used_at = ?2 WHERE token_id = ?1 AND used_at = 0;",
                               -1, &s_upd, nullptr) == SQLITE_OK) {
            sqlite3_bind_int64(s_upd, 1, token_id);
            sqlite3_bind_int64(s_upd, 2, now_unix);
            marked = (sqlite3_step(s_upd) == SQLITE_DONE) && (sqlite3_changes(db_) == 1);
            sqlite3_finalize(s_upd);
        }

        if (marked) {
            static constexpr const char* kInsSql = R"SQL(
                INSERT INTO radio_sessions (user_id, device_name, token_hash, created_at, last_used_at, revoked)
                VALUES (?1, ?2, ?3, ?4, ?4, 0);
            )SQL";
            sqlite3_stmt* s_ins = nullptr;
            if (sqlite3_prepare_v2(db_, kInsSql, -1, &s_ins, nullptr) == SQLITE_OK) {
                sqlite3_bind_int64(s_ins, 1, out_user.user_id);
                sqlite3_bind_text(s_ins, 2, device_name.c_str(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(s_ins, 3, session_token_hash.c_str(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_int64(s_ins, 4, now_unix);
                if (sqlite3_step(s_ins) == SQLITE_DONE) {
                    out_session_id = sqlite3_last_insert_rowid(db_);
                    ok = true;
                }
                sqlite3_finalize(s_ins);
            }
        }

        if (ok) {
            sqlite3_stmt* s_u = nullptr;
            if (sqlite3_prepare_v2(db_, "UPDATE radio_users SET last_seen_at = ?2 WHERE user_id = ?1;",
                                   -1, &s_u, nullptr) == SQLITE_OK) {
                sqlite3_bind_int64(s_u, 1, out_user.user_id);
                sqlite3_bind_int64(s_u, 2, now_unix);
                sqlite3_step(s_u);
                sqlite3_finalize(s_u);
            }
        }
    }

    if (ok) {
        execute_sql_unlocked("COMMIT;");
    } else {
        execute_sql_unlocked("ROLLBACK;");
        out_user       = DbRadioUser{};
        out_session_id = 0;
    }
    return ok;
}

bool DatabaseManager::validate_radio_session(const std::string& session_token_hash,
                                             int64_t now_unix,
                                             DbRadioUser& out_user,
                                             DbRadioSession& out_session) {
    std::lock_guard<std::mutex> lock(mutex_);
    out_user    = DbRadioUser{};
    out_session = DbRadioSession{};
    if (!db_ || session_token_hash.empty()) return false;

    static constexpr const char* kSql = R"SQL(
        SELECT s.session_id, s.user_id, s.device_name, s.created_at, s.last_used_at, s.revoked,
               u.username, u.can_control, u.can_download, u.revoked, u.created_at, u.last_seen_at
        FROM radio_sessions s
        INNER JOIN radio_users u ON u.user_id = s.user_id
        WHERE s.token_hash = ?1 AND s.revoked = 0 AND u.revoked = 0;
    )SQL";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, kSql, -1, &stmt, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_text(stmt, 1, session_token_hash.c_str(), -1, SQLITE_TRANSIENT);

    bool valid = false;
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        valid                    = true;
        out_session.session_id   = sqlite3_column_int64(stmt, 0);
        out_session.user_id      = sqlite3_column_int64(stmt, 1);
        out_session.device_name  = safe_column_text(stmt, 2);
        out_session.created_at   = sqlite3_column_int64(stmt, 3);
        out_session.last_used_at = sqlite3_column_int64(stmt, 4);
        out_session.revoked      = (sqlite3_column_int(stmt, 5) != 0);

        out_user.user_id         = out_session.user_id;
        out_user.username        = safe_column_text(stmt, 6);
        out_user.can_control     = (sqlite3_column_int(stmt, 7) != 0);
        out_user.can_download    = (sqlite3_column_int(stmt, 8) != 0);
        out_user.revoked         = (sqlite3_column_int(stmt, 9) != 0);
        out_user.created_at      = sqlite3_column_int64(stmt, 10);
        out_user.last_seen_at    = sqlite3_column_int64(stmt, 11);
        out_session.username     = out_user.username;
    }
    sqlite3_finalize(stmt);

    // Throttle last_used_at / last_seen_at DB writes to at most once every 60 seconds
    if (valid && (now_unix - out_session.last_used_at) >= 60) {
        sqlite3_stmt* u1 = nullptr;
        if (sqlite3_prepare_v2(db_, "UPDATE radio_sessions SET last_used_at = ?2 WHERE session_id = ?1;",
                               -1, &u1, nullptr) == SQLITE_OK) {
            sqlite3_bind_int64(u1, 1, out_session.session_id);
            sqlite3_bind_int64(u1, 2, now_unix);
            sqlite3_step(u1);
            sqlite3_finalize(u1);
        }
        sqlite3_stmt* u2 = nullptr;
        if (sqlite3_prepare_v2(db_, "UPDATE radio_users SET last_seen_at = ?2 WHERE user_id = ?1;",
                               -1, &u2, nullptr) == SQLITE_OK) {
            sqlite3_bind_int64(u2, 1, out_user.user_id);
            sqlite3_bind_int64(u2, 2, now_unix);
            sqlite3_step(u2);
            sqlite3_finalize(u2);
        }
        out_session.last_used_at = now_unix;
        out_user.last_seen_at    = now_unix;
    }
    return valid;
}

std::vector<DbRadioSession> DatabaseManager::list_radio_sessions(int64_t filter_user_id) {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<DbRadioSession> out;
    if (!db_) return out;

    const char* sql = (filter_user_id > 0)
        ? R"SQL(
            SELECT s.session_id, s.user_id, u.username, s.device_name,
                   s.created_at, s.last_used_at, s.revoked
            FROM radio_sessions s
            INNER JOIN radio_users u ON u.user_id = s.user_id
            WHERE s.user_id = ?1
            ORDER BY s.revoked ASC, s.last_used_at DESC;
          )SQL"
        : R"SQL(
            SELECT s.session_id, s.user_id, u.username, s.device_name,
                   s.created_at, s.last_used_at, s.revoked
            FROM radio_sessions s
            INNER JOIN radio_users u ON u.user_id = s.user_id
            ORDER BY s.revoked ASC, s.last_used_at DESC;
          )SQL";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, sql, -1, &stmt, nullptr) != SQLITE_OK) return out;
    if (filter_user_id > 0) {
        sqlite3_bind_int64(stmt, 1, filter_user_id);
    }
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        DbRadioSession s;
        s.session_id   = sqlite3_column_int64(stmt, 0);
        s.user_id      = sqlite3_column_int64(stmt, 1);
        s.username     = safe_column_text(stmt, 2);
        s.device_name  = safe_column_text(stmt, 3);
        s.created_at   = sqlite3_column_int64(stmt, 4);
        s.last_used_at = sqlite3_column_int64(stmt, 5);
        s.revoked      = (sqlite3_column_int(stmt, 6) != 0);
        out.push_back(std::move(s));
    }
    sqlite3_finalize(stmt);
    return out;
}

bool DatabaseManager::revoke_radio_session(int64_t session_id) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!db_ || session_id <= 0) return false;
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, "UPDATE radio_sessions SET revoked = 1 WHERE session_id = ?1;",
                           -1, &stmt, nullptr) != SQLITE_OK) {
        return false;
    }
    sqlite3_bind_int64(stmt, 1, session_id);
    bool ok = (sqlite3_step(stmt) == SQLITE_DONE) && (sqlite3_changes(db_) > 0);
    sqlite3_finalize(stmt);
    return ok;
}

bool DatabaseManager::revoke_radio_session_by_hash(const std::string& session_token_hash) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!db_ || session_token_hash.empty()) return false;
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, "UPDATE radio_sessions SET revoked = 1 WHERE token_hash = ?1;",
                           -1, &stmt, nullptr) != SQLITE_OK) {
        return false;
    }
    sqlite3_bind_text(stmt, 1, session_token_hash.c_str(), -1, SQLITE_TRANSIENT);
    bool ok = (sqlite3_step(stmt) == SQLITE_DONE) && (sqlite3_changes(db_) > 0);
    sqlite3_finalize(stmt);
    return ok;
}

void DatabaseManager::prune_expired_radio_pairing_tokens(int64_t now_unix) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!db_) return;
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, "DELETE FROM radio_pairing_tokens WHERE expires_at < ?1 OR used_at > 0;",
                           -1, &stmt, nullptr) == SQLITE_OK) {
        sqlite3_bind_int64(stmt, 1, now_unix);
        sqlite3_step(stmt);
        sqlite3_finalize(stmt);
    }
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
