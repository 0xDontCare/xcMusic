#include "ui/ui_state.hpp"
#include "audio/audio_engine.hpp"
#include "ui/theme_loader.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <map>
#include <random>
#include <set>
#include <unordered_map>
#include <unordered_set>

namespace xcm {

namespace {

bool contains_case_insensitive(const std::string& haystack, const std::string& needle) {
    if (needle.empty()) return true;
    auto it = std::search(
        haystack.begin(), haystack.end(),
        needle.begin(), needle.end(),
        [](unsigned char ch1, unsigned char ch2) {
            return std::tolower(ch1) == std::tolower(ch2);
        }
    );
    return it != haystack.end();
}

int compare_case_insensitive(const std::string& a, const std::string& b) {
    const size_t min_len = std::min(a.size(), b.size());
    for (size_t i = 0; i < min_len; ++i) {
        int ca = std::tolower(static_cast<unsigned char>(a[i]));
        int cb = std::tolower(static_cast<unsigned char>(b[i]));
        if (ca != cb) return (ca < cb) ? -1 : 1;
    }
    if (a.size() != b.size()) {
        return (a.size() < b.size()) ? -1 : 1;
    }
    return a.compare(b);
}

bool equals_case_insensitive(const std::string& a, const std::string& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) !=
            std::tolower(static_cast<unsigned char>(b[i]))) {
            return false;
        }
    }
    return true;
}

std::string trim_str(const std::string& s) {
    size_t a = 0;
    while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    size_t b = s.size();
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

std::string lower_strip_key(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s) {
        if (c == ' ' || c == '_' || c == '-' || c == '\t') continue;
        out.push_back(static_cast<char>(std::tolower(c)));
    }
    return out;
}

std::string make_album_group_key(const std::string& album, int year) {
    return album + "\x1f" + std::to_string(year);
}

int compare_optional_float(bool ha, float a, bool hb, float b) {
    if (ha != hb) return ha ? -1 : 1;
    if (!ha) return 0;
    if (std::fabs(a - b) < 1e-4f) return 0;
    return (a < b) ? -1 : 1;
}

int compare_tracks_by_col(const UiTrack& a, const UiTrack& b, int col_id) {
    switch (col_id) {
        case COL_TRACK_NUM:
            return (a.track_num < b.track_num) ? -1 : (a.track_num > b.track_num ? 1 : 0);
        case COL_DISC_NUM:
            return (a.disc_num < b.disc_num) ? -1 : (a.disc_num > b.disc_num ? 1 : 0);
        case COL_TITLE:
            return compare_case_insensitive(a.title, b.title);
        case COL_ARTIST:
            return compare_case_insensitive(a.artist, b.artist);
        case COL_ALBUM:
            return compare_case_insensitive(a.album, b.album);
        case COL_GENRE:
            return compare_case_insensitive(a.genre, b.genre);
        case COL_YEAR:
            return (a.year < b.year) ? -1 : (a.year > b.year ? 1 : 0);
        case COL_RATING:
            return (a.rating < b.rating) ? -1 : (a.rating > b.rating ? 1 : 0);
        case COL_BPM:
            if (std::fabs(a.bpm - b.bpm) > 0.05f) {
                return (a.bpm < b.bpm) ? -1 : 1;
            }
            return 0;
        case COL_KEY:
            return (a.camelot_key < b.camelot_key) ? -1 : (a.camelot_key > b.camelot_key ? 1 : 0);
        case COL_BITRATE:
            return (a.bitrate_kbps < b.bitrate_kbps) ? -1 : (a.bitrate_kbps > b.bitrate_kbps ? 1 : 0);
        case COL_PLAY_COUNT:
            return (a.play_count < b.play_count) ? -1 : (a.play_count > b.play_count ? 1 : 0);
        case COL_LENGTH:
            return (a.duration_sec < b.duration_sec) ? -1 : (a.duration_sec > b.duration_sec ? 1 : 0);
        case COL_PLAYED_LAST:
            return (a.last_played_at < b.last_played_at) ? -1 : (a.last_played_at > b.last_played_at ? 1 : 0);
        case COL_FILENAME:
            return compare_case_insensitive(a.filename, b.filename);
        case COL_LAST_UPDATED:
            return (a.last_updated_at < b.last_updated_at) ? -1 : (a.last_updated_at > b.last_updated_at ? 1 : 0);
        case COL_FILE_TIME:
            return (a.mtime < b.mtime) ? -1 : (a.mtime > b.mtime ? 1 : 0);
        case COL_COMMENT:
            return compare_case_insensitive(a.comment, b.comment);
        case COL_FILE_SIZE:
            return (a.file_size_bytes < b.file_size_bytes) ? -1 : (a.file_size_bytes > b.file_size_bytes ? 1 : 0);
        case COL_TYPE:
            return compare_case_insensitive(a.codec_type, b.codec_type);
        case COL_ALBUM_ARTIST:
            return compare_case_insensitive(a.album_artist, b.album_artist);
        case COL_FILE_PATH:
            return compare_case_insensitive(a.filepath, b.filepath);
        case COL_ALBUM_GAIN:
            return compare_optional_float(a.has_album_gain, a.album_gain_db, b.has_album_gain, b.album_gain_db);
        case COL_TRACK_GAIN:
            return compare_optional_float(a.has_track_gain, a.track_gain_db, b.has_track_gain, b.track_gain_db);
        case COL_PUBLISHER:
            return compare_case_insensitive(a.publisher, b.publisher);
        case COL_COMPOSER:
            return compare_case_insensitive(a.composer, b.composer);
        case COL_EXTENSION:
            return compare_case_insensitive(a.extension, b.extension);
        case COL_DATE_ADDED:
            return (a.date_added < b.date_added) ? -1 : (a.date_added > b.date_added ? 1 : 0);
        default:
            return 0;
    }
}

void populate_derived_path_fields(UiTrack& t) {
    std::filesystem::path p(t.filepath);
    t.filename = p.filename().string();
    std::string ext = p.extension().string();
    for (char& c : ext) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    t.extension = std::move(ext);
}

std::string escape_query_quoted(const std::string& val) {
    std::string out;
    out.reserve(val.size() + 4);
    for (char c : val) {
        if (c == '\\' || c == '"') {
            out.push_back('\\');
        }
        out.push_back(c);
    }
    return out;
}

UiTrack make_placeholder_ephemeral_track(const std::string& filepath) {
    UiTrack t;
    t.track_id   = 0;
    t.in_library = false;
    t.filepath   = filepath;
    populate_derived_path_fields(t);
    std::filesystem::path p(filepath);
    t.title  = p.stem().string();
    if (t.title.empty()) t.title = t.filename.empty() ? filepath : t.filename;
    t.artist = "(Missing File)";
    t.album  = "";
    return t;
}

UiTrack db_record_to_ui_track(const DbTrackRecord& r, bool in_lib = true) {
    UiTrack t;
    t.track_id        = r.track_id;
    t.in_library      = in_lib;
    t.filepath        = r.filepath;
    populate_derived_path_fields(t);
    t.title           = r.title;
    t.artist          = r.artist;
    t.album           = r.album;
    t.album_artist    = r.album_artist;
    t.genre           = r.genre;
    t.composer        = r.composer;
    t.publisher       = r.publisher;
    t.comment         = r.comment;
    t.codec_type      = r.codec_type;
    t.year            = r.year;
    t.track_num       = r.track_num;
    t.disc_num        = std::max(1, r.disc_num);
    t.duration_sec    = r.duration_sec;
    t.bitrate_kbps    = r.bitrate_kbps;
    t.sample_rate_hz  = r.sample_rate;
    t.channels        = r.channels;
    t.file_size_bytes = r.file_size;
    t.mtime           = r.mtime;
    t.date_added      = r.date_added;
    t.last_updated_at = r.last_updated_at;
    t.rating          = r.rating;
    t.play_count      = r.play_count;
    t.last_played_at  = r.last_played_at;
    t.has_album_gain  = r.has_album_gain;
    t.album_gain_db   = r.album_gain_db;
    t.has_track_gain  = r.has_track_gain;
    t.track_gain_db   = r.track_gain_db;
    t.tag_bpm         = r.tag_bpm;
    t.mir_bpm         = r.mir_bpm;
    t.bpm             = (r.tag_bpm > 0.0f) ? r.tag_bpm : r.nominal_bpm;
    t.camelot_key     = r.camelot_key;
    t.global_energy   = r.global_energy;
    t.vocal_activity  = r.vocal_activity;
    t.arousal         = r.arousal;
    t.valence         = r.valence;
    t.mir_status      = r.mir_status;
    t.mir_version     = r.mir_version;
    t.num_beats       = r.num_beats;
    t.override_mask   = r.override_mask;
    return t;
}

DbTrackRecord ui_track_to_db_record(const UiTrack& t, int64_t mtime = 0) {
    DbTrackRecord r;
    r.track_id        = t.track_id;
    r.filepath        = t.filepath;
    r.mtime           = (mtime != 0) ? mtime : t.mtime;
    r.file_size       = t.file_size_bytes;
    r.title           = t.title;
    r.artist          = t.artist;
    r.artist_hash     = DatabaseManager::compute_string_hash32(DatabaseManager::normalize_for_hash(t.artist));
    r.album           = t.album;
    r.album_hash      = DatabaseManager::compute_string_hash32(DatabaseManager::normalize_for_hash(t.album));
    r.album_artist    = t.album_artist;
    r.genre           = t.genre;
    r.composer        = t.composer;
    r.publisher       = t.publisher;
    r.comment         = t.comment;
    r.codec_type      = t.codec_type;
    r.year            = t.year;
    r.track_num       = t.track_num;
    r.disc_num        = std::max(1, t.disc_num);
    r.duration_sec    = t.duration_sec;
    r.bitrate_kbps    = t.bitrate_kbps;
    r.sample_rate     = t.sample_rate_hz;
    r.channels        = t.channels;
    r.rating          = t.rating;
    r.play_count      = t.play_count;
    r.last_played_at  = t.last_played_at;
    r.has_album_gain  = t.has_album_gain;
    r.album_gain_db   = t.album_gain_db;
    r.has_track_gain  = t.has_track_gain;
    r.track_gain_db   = t.track_gain_db;
    r.tag_bpm         = t.tag_bpm;
    r.date_added      = t.date_added;
    r.last_updated_at = t.last_updated_at;
    r.override_mask   = t.override_mask;
    r.mir_status      = t.mir_status;
    r.mir_version     = t.mir_version;
    r.mir_bpm         = t.mir_bpm;
    r.nominal_bpm     = t.bpm;
    r.camelot_key     = t.camelot_key;
    r.global_energy   = t.global_energy;
    r.vocal_activity  = t.vocal_activity;
    r.arousal         = t.arousal;
    r.valence         = t.valence;
    r.num_beats       = t.num_beats;
    return r;
}

bool parse_optional_float_field(const char* buf, bool& out_has_value, float& out_value) {
    std::string s = trim_str(buf ? buf : "");
    if (s.empty()) {
        out_has_value = false;
        out_value     = 0.0f;
        return true;
    }
    char* end_ptr = nullptr;
    float v = std::strtof(s.c_str(), &end_ptr);
    if (end_ptr == s.c_str() || !std::isfinite(v)) {
        return false;
    }
    out_has_value = true;
    out_value     = v;
    return true;
}

} // namespace

void UiState::init_defaults(xcm_eq10_t* eq_ptr, AudioEngine* engine_ptr, DatabaseManager* db_ptr) {
    scanner.stop();
    mir_indexer.stop();
    autodj_planner.reset_session();

    master_eq    = eq_ptr;
    audio_engine = engine_ptr;
    db_manager   = db_ptr;
    if (audio_engine && !master_eq) {
        master_eq = &audio_engine->master_eq();
    }

    const char* home_env = std::getenv("HOME");
    std::string default_music_dir = home_env ? (std::string(home_env) + "/Music") : ".";
    std::error_code ec;
    if (!std::filesystem::exists(default_music_dir, ec)) {
        default_music_dir = std::filesystem::current_path(ec).string();
    }
    std::snprintf(new_folder_input, sizeof(new_folder_input), "%s", default_music_dir.c_str());

    all_tracks.clear();
    queue_track_indices.clear();
    selected_queue_mask.clear();
    reset_shuffle_history();
    active_queue_pos = 0;
    selected_queue_pos = 0;
    last_clicked_queue_pos = 0;
    has_cached_active_track = false;
    cached_active_track = UiTrack{};
    elapsed_sec = 0.0;
    marquee_scroll_sec = 0.0;
    seek_bar_dragging = false;
    seek_preview_sec = 0.0f;
    playback_status = PlaybackStatus::Stopped;
    selected_playlist_row = 0;
    selected_history_row = 0;
    change_path_modal = ChangePathModalState{};
    table_column_mask = kDefaultTrackTableColMask;
    tracks_table_layout = DbTableLayout{};
    tracks_table_layout.visibility_mask = kDefaultTrackTableColMask;
    artists_table_layout = DbTableLayout{};
    artists_table_layout.visibility_mask = kDefaultArtistTableColMask;
    albums_table_layout = DbTableLayout{};
    albums_table_layout.visibility_mask = kDefaultAlbumTableColMask;
    tracks_layout_apply_pending = false;
    artists_layout_apply_pending = false;
    albums_layout_apply_pending = false;
    artist_sort_col = ART_COL_ARTIST;
    artist_sort_ascending = true;
    album_sort_col = ALB_COL_ALBUM;
    album_sort_ascending = true;
    metadata_editor = MetadataEditorState{};
    autodj_enabled = false;
    autodj_transition_active = false;
    autodj_transition_progress = 0.0f;
    autodj_prefetch_triggered = false;
    autodj_deck_a_track = -1;
    autodj_deck_b_track = -1;
    autodj_loaded_deck_b_id = 0;
    ThemeRegistry::instance().ensure_loaded();
    theme_id         = ThemeId::ClassicDark;
    active_theme_key = "classic_dark";
    show_theme_help_modal = false;
    autodj_pool_status = AutoDjPoolStatus{};
    music_square_bias = MusicSquareBias{};
    music_square_replan_pending = false;
    music_square_replan_timer   = 0.0;
    preloaded_next_queue_pos    = -1;
    preloaded_next_filepath.clear();
    pending_shuffle_next_pos    = -1;
    standard_crossfade_sec      = 0.0f;
    autodj_planner.set_music_square_bias(music_square_bias);

    vu_rms_left = vu_rms_right = 0.0f;
    vu_peak_left = vu_peak_right = 0.0f;
    vu_peak_hold_left = vu_peak_hold_right = 0.0f;
    vu_peak_hold_timer_l = vu_peak_hold_timer_r = 0.0;
    vu_phase_corr = 0.0f;
    vis_beat_pulse = 0.0f;
    prev_autodj_beat_bar = 255;
    spectrogram_history.assign(static_cast<size_t>(kSpectrogramCols * 64), 0.02f);
    spectrogram_write_col = 0;
    spectrogram_accum_sec = 0.0;
    spectrogram_dirty     = true;

    if (db_manager) {
        auto folder_recs = db_manager->list_library_folders();
        watched_folders.clear();
        for (const auto& f : folder_recs) {
            watched_folders.push_back(f.path);
        }

        // If no watched folders exist yet and ~/Music exists, register it automatically
        if (watched_folders.empty() && std::filesystem::is_directory(default_music_dir, ec)) {
            db_manager->add_library_folder(default_music_dir);
            watched_folders.push_back(default_music_dir);
        }

        reload_from_database();

        // If library is empty on initial launch and we have watched folders, start background metadata scan.
        // MIR analysis is never forced automatically on startup; users trigger [Analyze MIR] per Mix Pool.
        if (all_tracks.empty() && !watched_folders.empty()) {
            trigger_library_rescan();
        }
    } else {
        rebuild_library_filters();
    }

    refresh_portable_devices();
    refresh_browser_dir(default_music_dir);

    if (db_manager) {
        load_session_from_db();
    }
    if (audio_engine) {
        audio_engine->set_gapless_enabled(gapless_playback);
        audio_engine->set_standard_crossfade_sec(standard_crossfade_sec);
    }
    sync_active_replaygain();
}

bool UiState::is_path_in_watched_folders(const std::string& filepath) const {
    if (filepath.empty() || watched_folders.empty()) return false;
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::path canon_file = fs::weakly_canonical(filepath, ec);
    std::string f_str = ec ? filepath : canon_file.string();

    for (const auto& folder : watched_folders) {
        fs::path canon_dir = fs::weakly_canonical(folder, ec);
        std::string d_str = ec ? folder : canon_dir.string();
        if (d_str.empty()) continue;
        if (d_str.back() != '/') d_str.push_back('/');
        if (f_str.rfind(d_str, 0) == 0) {
            return true;
        }
    }
    return false;
}

void UiState::reload_from_database() {
    if (!db_manager) {
        rebuild_library_filters();
        return;
    }

    // Preserve currently queued tracks (both tracked by track_id and untracked by filepath) & selection
    struct SavedQueueEntry {
        uint64_t    track_id = 0;
        std::string filepath;
        bool        in_library = true;
        bool        was_selected = false;
        UiTrack     ephemeral_copy{};
    };

    const bool had_active_playing =
        (playback_status == PlaybackStatus::Playing || playback_status == PlaybackStatus::Paused);
    const bool had_cached_before = has_cached_active_track;
    UiTrack active_snapshot{};
    bool has_active_snapshot = false;
    if (had_active_playing && !had_cached_before) {
        if (const UiTrack* cur = current_track()) {
            active_snapshot     = *cur;
            has_active_snapshot = true;
        }
    }

    int prev_active_pos = active_queue_pos;
    int prev_sel_pos    = selected_queue_pos;
    std::vector<SavedQueueEntry> prev_queue;
    prev_queue.reserve(queue_track_indices.size());
    for (size_t qi = 0; qi < queue_track_indices.size(); ++qi) {
        int idx = queue_track_indices[qi];
        if (idx >= 0 && idx < static_cast<int>(all_tracks.size())) {
            SavedQueueEntry e;
            e.track_id     = all_tracks[idx].track_id;
            e.filepath     = all_tracks[idx].filepath;
            e.in_library   = all_tracks[idx].in_library;
            e.was_selected = (qi < selected_queue_mask.size() && selected_queue_mask[qi] != 0);
            if (!e.in_library) e.ephemeral_copy = all_tracks[idx];
            prev_queue.push_back(std::move(e));
        }
    }

    // Reload watched folders
    watched_folders.clear();
    for (const auto& f : db_manager->list_library_folders()) {
        watched_folders.push_back(f.path);
    }

    // Reload tracked library tracks
    auto db_tracks = db_manager->load_all_tracks();
    all_tracks.clear();
    all_tracks.reserve(db_tracks.size());
    std::unordered_map<uint64_t, int> id_to_idx;
    std::unordered_map<std::string, int> path_to_idx;
    id_to_idx.reserve(db_tracks.size());
    path_to_idx.reserve(db_tracks.size());

    for (const auto& r : db_tracks) {
        int idx = static_cast<int>(all_tracks.size());
        id_to_idx[r.track_id] = idx;
        path_to_idx[r.filepath] = idx;
        all_tracks.push_back(db_record_to_ui_track(r, true));
    }

    // Rebuild queue indices mapped to new all_tracks vector (preserving untracked ephemeral items & selection)
    queue_track_indices.clear();
    selected_queue_mask.clear();
    int restored_active_pos = -1;
    int restored_sel_pos    = -1;
    for (size_t qi = 0; qi < prev_queue.size(); ++qi) {
        const auto& e = prev_queue[qi];
        int mapped_idx = -1;
        if (e.track_id != 0) {
            auto it = id_to_idx.find(e.track_id);
            if (it != id_to_idx.end()) mapped_idx = it->second;
        }
        if (mapped_idx < 0 && !e.filepath.empty()) {
            auto pit = path_to_idx.find(e.filepath);
            if (pit != path_to_idx.end()) mapped_idx = pit->second;
        }
        if (mapped_idx < 0 && !e.in_library) {
            mapped_idx = static_cast<int>(all_tracks.size());
            path_to_idx[e.filepath] = mapped_idx;
            all_tracks.push_back(e.ephemeral_copy);
        }
        if (mapped_idx >= 0) {
            int new_qpos = static_cast<int>(queue_track_indices.size());
            if (static_cast<int>(qi) == prev_active_pos) {
                restored_active_pos = new_qpos;
            }
            if (static_cast<int>(qi) == prev_sel_pos) {
                restored_sel_pos = new_qpos;
            }
            queue_track_indices.push_back(mapped_idx);
            selected_queue_mask.push_back(e.was_selected ? 1 : 0);
        }
    }

    if (had_cached_before) {
        // Refresh cached track metadata if it still exists in DB/all_tracks, but remain cached until EOF or new play
        if (cached_active_track.track_id != 0) {
            auto it = id_to_idx.find(cached_active_track.track_id);
            if (it != id_to_idx.end()) {
                cached_active_track = all_tracks[it->second];
            } else {
                cached_active_track.in_library = false;
                cached_active_track.track_id   = 0;
            }
        }
        active_queue_pos = -1;
    } else if (restored_active_pos >= 0) {
        active_queue_pos = restored_active_pos;
    } else if (has_active_snapshot) {
        // Active playing/paused track disappeared from queue/DB: keep it cached until EOF
        cached_active_track = std::move(active_snapshot);
        if (cached_active_track.track_id != 0 && id_to_idx.find(cached_active_track.track_id) == id_to_idx.end()) {
            cached_active_track.in_library = false;
            cached_active_track.track_id   = 0;
        }
        has_cached_active_track = true;
        active_queue_pos        = -1;
    } else {
        active_queue_pos = 0;
    }

    if (queue_track_indices.empty()) {
        selected_queue_pos     = 0;
        last_clicked_queue_pos = 0;
    } else {
        selected_queue_pos     = (restored_sel_pos >= 0)
                                     ? restored_sel_pos
                                     : std::clamp(selected_queue_pos, 0, static_cast<int>(queue_track_indices.size()) - 1);
        last_clicked_queue_pos = std::clamp(last_clicked_queue_pos, 0, static_cast<int>(queue_track_indices.size()) - 1);
    }
    reset_shuffle_history();

    // Reload playlists & history
    playlists = db_manager->list_playlists();
    if (selected_playlist_idx >= static_cast<int>(playlists.size())) {
        selected_playlist_idx = 0;
    }
    refresh_selected_playlist_tracks();
    history_records = db_manager->load_play_history(200);

    rebuild_library_filters();
    rebuild_autodj_planner_pool();
    compute_autodj_next_plan(false);
    sync_active_replaygain();

    size_t lib_cnt = 0;
    size_t mir_done = 0;
    for (const auto& t : all_tracks) {
        if (!t.in_library) continue;
        lib_cnt++;
        if (t.is_mir_fresh()) mir_done++;
    }

    char msg[192];
    if (scanner.files_rejected() > 0) {
        std::snprintf(msg, sizeof(msg), "SQLite WAL Library: %zu tracks (%zu MIR analyzed, %zu skipped), %zu playlists",
                      lib_cnt, mir_done, scanner.files_rejected(), playlists.size());
    } else {
        std::snprintf(msg, sizeof(msg), "SQLite WAL Library: %zu tracks (%zu MIR analyzed), %zu playlists",
                      lib_cnt, mir_done, playlists.size());
    }
    library_status_msg = msg;
}

void UiState::add_watched_folder(const std::string& folder_path, bool trigger_scan) {
    if (folder_path.empty()) return;
    std::error_code ec;
    std::filesystem::path p = std::filesystem::weakly_canonical(folder_path, ec);
    std::string canon = ec ? folder_path : p.string();

    if (!std::filesystem::is_directory(canon, ec)) {
        library_status_msg = "Folder does not exist: " + canon;
        return;
    }

    if (db_manager) {
        db_manager->add_library_folder(canon);
    }
    if (std::find(watched_folders.begin(), watched_folders.end(), canon) == watched_folders.end()) {
        watched_folders.push_back(canon);
    }
    if (trigger_scan) {
        trigger_library_rescan();
    }
}

void UiState::remove_watched_folder(const std::string& folder_path) {
    if (db_manager) {
        db_manager->remove_library_folder(folder_path);
    }
    watched_folders.erase(
        std::remove(watched_folders.begin(), watched_folders.end(), folder_path),
        watched_folders.end()
    );
}

void UiState::trigger_library_rescan() {
    if (!db_manager || watched_folders.empty() || scanner.is_scanning()) {
        return;
    }
    library_status_msg = "Scanning watched folders...";
    scanner.start_async_scan(*db_manager, watched_folders);
}

void UiState::trigger_mir_indexing(bool reanalyze_all) {
    if (!db_manager || mir_indexer.is_indexing()) {
        return;
    }
    library_status_msg = "Running AutoDJ MIR analysis...";
    mir_indexer.start_async_indexing(*db_manager, reanalyze_all);
}

void UiState::trigger_mir_indexing_for_pool(bool force_reanalyze) {
    if (!db_manager || mir_indexer.is_indexing()) {
        return;
    }
    rebuild_autodj_planner_pool();
    const std::vector<uint64_t>& target_ids =
        force_reanalyze ? autodj_pool_status.pool_tracked_ids
                        : autodj_pool_status.stale_or_pending_ids;

    if (target_ids.empty()) {
        if (autodj_pool_status.tracked_count == 0) {
            library_status_msg = "No tracked library tracks in the selected Mix Pool to analyze.";
        } else {
            library_status_msg = "Selected Mix Pool already has up-to-date MIR analysis.";
        }
        return;
    }

    char msg[160];
    std::snprintf(msg, sizeof(msg), "Analyzing MIR features for %zu track(s) in selected Mix Pool...",
                  target_ids.size());
    library_status_msg = msg;
    mir_indexer.start_async_indexing_subset(*db_manager, target_ids, force_reanalyze);
}

void UiState::rebuild_autodj_planner_pool() {
    autodj_pool_status = AutoDjPoolStatus{};
    std::unordered_set<uint64_t> seen_ids;

    auto collect_track_index = [&](int idx) {
        if (idx < 0 || idx >= static_cast<int>(all_tracks.size())) return;
        const UiTrack& t = all_tracks[idx];
        autodj_pool_status.total_items++;
        if (!t.in_library || t.track_id == 0) {
            autodj_pool_status.untracked_count++;
            return;
        }
        if (!seen_ids.insert(t.track_id).second) {
            return;
        }
        autodj_pool_status.pool_tracked_ids.push_back(t.track_id);
        if (t.mir_status == 1 && t.mir_version >= kCurrentMirVersion) {
            autodj_pool_status.analyzed_fresh_count++;
        } else if (t.mir_status == 2 && t.mir_version >= kCurrentMirVersion) {
            autodj_pool_status.failed_count++;
        } else {
            autodj_pool_status.pending_or_stale_cnt++;
            autodj_pool_status.stale_or_pending_ids.push_back(t.track_id);
        }
    };

    if (autodj_source_idx == 0) {
        // Current Queue: strictly bounded to queue entries (never falls back to Entire Library)
        for (int idx : queue_track_indices) {
            collect_track_index(idx);
        }
    } else if (autodj_source_idx == 2) {
        // Active Filter View: strictly bounded to current filtered tracks (never falls back to Entire Library)
        for (int idx : filtered_track_indices) {
            collect_track_index(idx);
        }
    } else {
        // Entire Library (tracked library entries only)
        for (int idx = 0; idx < static_cast<int>(all_tracks.size()); ++idx) {
            if (!all_tracks[idx].in_library || all_tracks[idx].track_id == 0) continue;
            collect_track_index(idx);
        }
    }

    autodj_pool_status.tracked_count = autodj_pool_status.pool_tracked_ids.size();

    if (db_manager) {
        if (autodj_source_idx == 0 || autodj_source_idx == 2) {
            // Always pass filter vector (even if empty or size 1) so planner strictly honors the subset
            autodj_planner.rebuild_graph_from_db(*db_manager, &autodj_pool_status.pool_tracked_ids);
        } else {
            autodj_planner.rebuild_graph_from_db(*db_manager, nullptr);
        }
    } else {
        autodj_planner.set_track_pool({});
    }

    autodj_pool_status.ready_graph_nodes = autodj_planner.nodes().size();

    const char* pool_label = (autodj_source_idx == 0)
                                 ? "Current Queue"
                                 : ((autodj_source_idx == 2) ? "Active Filter View" : "Entire Library");

    if (autodj_pool_status.tracked_count < 2) {
        autodj_pool_status.ready = false;
        if (autodj_pool_status.untracked_count > 0) {
            autodj_pool_status.block_reason =
                std::string(pool_label) + " needs at least 2 tracked library tracks (untracked files excluded).";
        } else {
            autodj_pool_status.block_reason =
                std::string(pool_label) + " needs at least 2 tracked library tracks for AutoDJ.";
        }
    } else if (autodj_pool_status.pending_or_stale_cnt > 0) {
        autodj_pool_status.ready = false;
        char buf[192];
        std::snprintf(buf, sizeof(buf),
                      "%zu of %zu tracked track(s) in %s need MIR analysis — click [Analyze MIR].",
                      autodj_pool_status.pending_or_stale_cnt,
                      autodj_pool_status.tracked_count,
                      pool_label);
        autodj_pool_status.block_reason = buf;
    } else if (autodj_pool_status.ready_graph_nodes < 2) {
        autodj_pool_status.ready = false;
        autodj_pool_status.block_reason =
            std::string(pool_label) + " needs at least 2 validly analyzed tracks with MIR cues.";
    } else {
        autodj_pool_status.ready = true;
        autodj_pool_status.block_reason.clear();
    }

    // Automatically disengage AutoDJ if the active Mix Pool became unready (e.g. queue/filter shrank)
    if (autodj_enabled && !autodj_pool_status.ready) {
        autodj_enabled             = false;
        autodj_transition_active   = false;
        autodj_transition_progress = 0.0f;
        autodj_prefetch_triggered  = false;
        if (audio_engine) {
            audio_engine->set_autodj_enabled(false);
        }
        sync_active_replaygain();
        library_status_msg = "AutoDJ disabled: " + autodj_pool_status.block_reason;
    }

    if (!autodj_pool_status.ready || !autodj_planner.last_plan().valid) {
        autodj_deck_b_track     = -1;
        autodj_loaded_deck_b_id = 0;
    }

    if (autodj_pool_status.ready && !autodj_planner.last_plan().valid &&
        !autodj_transition_active && !autodj_telemetry.transition_active) {
        compute_autodj_next_plan(false, !autodj_enabled);
    }
}

bool UiState::set_autodj_enabled(bool enable) {
    rebuild_autodj_planner_pool();
    if (enable) {
        if (!autodj_pool_status.ready) {
            autodj_enabled = false;
            if (audio_engine) {
                audio_engine->set_autodj_enabled(false);
            }
            library_status_msg = "Cannot enable AutoDJ: " + autodj_pool_status.block_reason;
            return false;
        }
        autodj_enabled            = true;
        autodj_prefetch_triggered = false;
        autodj_loaded_deck_b_id   = 0;
        invalidate_standard_next_preload();
        if (audio_engine) {
            audio_engine->set_autodj_enabled(true);
        }
        compute_autodj_next_plan(false, false);
        sync_active_replaygain();
        char buf[160];
        std::snprintf(buf, sizeof(buf), "AutoDJ enabled (%zu analyzed tracks in active Mix Pool).",
                      autodj_pool_status.ready_graph_nodes);
        library_status_msg = buf;
        return true;
    }

    autodj_enabled             = false;
    autodj_transition_active   = false;
    autodj_transition_progress = 0.0f;
    autodj_prefetch_triggered  = false;
    autodj_loaded_deck_b_id    = 0;
    if (audio_engine) {
        audio_engine->set_autodj_enabled(false);
    }
    sync_active_replaygain();
    library_status_msg = "AutoDJ disabled.";
    return true;
}

bool UiState::toggle_autodj_enabled() {
    return set_autodj_enabled(!autodj_enabled);
}

void UiState::set_autodj_source(int source_idx) {
    const int clamped = std::clamp(source_idx, 0, 2);
    if (autodj_source_idx == clamped) return;
    autodj_source_idx = clamped;
    rebuild_autodj_planner_pool();
    if (autodj_pool_status.ready && !autodj_transition_active && !autodj_telemetry.transition_active) {
        compute_autodj_next_plan(false, !autodj_enabled);
    }
}

void UiState::set_music_square_bias(bool enabled,
                                    float valence,
                                    float arousal,
                                    float sharpness,
                                    bool immediate_replan) {
    music_square_bias.enabled        = enabled;
    music_square_bias.target_valence = std::clamp(valence,   0.0f, 1.0f);
    music_square_bias.target_arousal = std::clamp(arousal,   0.0f, 1.0f);
    music_square_bias.sharpness      = std::clamp(sharpness, 0.0f, 1.0f);
    autodj_planner.set_music_square_bias(music_square_bias);

    if (!autodj_pool_status.ready || autodj_transition_active || autodj_telemetry.transition_active) {
        music_square_replan_pending = false;
        music_square_replan_timer   = 0.0;
        return;
    }

    if (immediate_replan) {
        music_square_replan_pending = false;
        music_square_replan_timer   = 0.0;
        compute_autodj_next_plan(false, true);
    } else {
        // Defer expensive Beam Search recomputation until dragging pauses/releases (Phase 11)
        music_square_replan_pending = true;
        music_square_replan_timer   = 0.18;
    }
}

void UiState::compute_autodj_next_plan(bool commit_step, bool deterministic_preview) {
    if (all_tracks.empty()) {
        autodj_deck_b_track = -1;
        return;
    }

    if (!autodj_pool_status.ready || autodj_planner.nodes().size() < 2) {
        autodj_deck_b_track = -1;
        return;
    }

    // Prefer currently playing/active queue track if it is in the active Mix Pool
    uint64_t deck_a_tid = 0;
    const UiTrack* cur = current_track();
    if (cur && cur->in_library && cur->track_id != 0 && autodj_planner.find_node(cur->track_id) != nullptr) {
        deck_a_tid = cur->track_id;
        int idx = find_track_index_by_id_or_path(cur->track_id, cur->filepath);
        if (idx >= 0) {
            autodj_deck_a_track = idx;
        }
    } else if (autodj_deck_a_track >= 0 && autodj_deck_a_track < static_cast<int>(all_tracks.size()) &&
               all_tracks[autodj_deck_a_track].in_library &&
               all_tracks[autodj_deck_a_track].track_id != 0 &&
               autodj_planner.find_node(all_tracks[autodj_deck_a_track].track_id) != nullptr) {
        deck_a_tid = all_tracks[autodj_deck_a_track].track_id;
    } else {
        deck_a_tid = autodj_planner.nodes().front().track_id;
        int idx = find_track_index_by_id_or_path(deck_a_tid, autodj_planner.nodes().front().filepath);
        if (idx >= 0) {
            autodj_deck_a_track = idx;
        }
    }

    TransitionPlanResult plan = autodj_planner.plan_next_transition(deck_a_tid, commit_step, deterministic_preview);
    if (!plan.valid) {
        autodj_deck_b_track = -1;
        return;
    }

    autodj_active_template = plan.command.template_id;
    autodj_deck_b_track    = -1;

    for (int i = 0; i < static_cast<int>(all_tracks.size()); ++i) {
        if (all_tracks[i].in_library && all_tracks[i].track_id == plan.command.incoming_track_id) {
            autodj_deck_b_track = i;
            break;
        }
    }

    const bool deck_a_is_current_audio = (cur && cur->in_library && cur->track_id == deck_a_tid);
    if (autodj_enabled && audio_engine &&
        autodj_deck_b_track >= 0 && autodj_deck_b_track < static_cast<int>(all_tracks.size())) {
        const PlannerTrackNode* pn_a = autodj_planner.find_node(deck_a_tid);
        if (pn_a && deck_a_is_current_audio) {
            audio_engine->set_deck_a_beat_grid(pn_a->nominal_bpm, pn_a->beat_timestamps, pn_a->is_downbeat);
        }

        const UiTrack& next_b = all_tracks[autodj_deck_b_track];
        if (autodj_loaded_deck_b_id != next_b.track_id || !autodj_prefetch_triggered) {
            audio_engine->load_deck_b(next_b.filepath, next_b.bpm, next_b.camelot_key, next_b.duration_sec);
            audio_engine->set_deck_b_replaygain_db(next_b.effective_replaygain_db(false));

            const PlannerTrackNode* pn_b = autodj_planner.find_node(next_b.track_id);
            if (pn_b) {
                audio_engine->set_deck_b_beat_grid(pn_b->nominal_bpm, pn_b->beat_timestamps, pn_b->is_downbeat);
            }
            autodj_loaded_deck_b_id = next_b.track_id;
        }

        if (deck_a_is_current_audio) {
            audio_engine->schedule_autodj_transition(plan.command, false);
            autodj_prefetch_triggered = true;
        }
    }
}

void UiState::prune_library_missing_files() {
    if (!db_manager) return;
    int removed = db_manager->prune_missing_tracks();
    reload_from_database();
    char buf[128];
    std::snprintf(buf, sizeof(buf), "Pruned %d missing track(s) from database.", removed);
    library_status_msg = buf;
}

void UiState::clear_library_database() {
    if (!db_manager) return;
    transport_stop();
    queue_track_indices.clear();
    selected_queue_mask.clear();
    active_queue_pos = 0;
    selected_queue_pos = 0;
    last_clicked_queue_pos = 0;
    reset_shuffle_history();
    db_manager->clear_all_tracks();
    reload_from_database();
    library_status_msg = "Cleared all tracks from SQLite database.";
}

int UiState::remove_tracks_from_library(const std::vector<int>& track_indices) {
    if (!db_manager || track_indices.empty()) return 0;

    std::vector<uint64_t> tids;
    tids.reserve(track_indices.size());
    std::unordered_set<uint64_t> seen;
    for (int tidx : track_indices) {
        if (tidx < 0 || tidx >= static_cast<int>(all_tracks.size())) continue;
        const UiTrack& t = all_tracks[tidx];
        if (t.in_library && t.track_id != 0 && seen.insert(t.track_id).second) {
            tids.push_back(t.track_id);
        }
    }
    if (tids.empty()) return 0;

    int deleted = db_manager->delete_tracks(tids);
    reload_from_database();

    char buf[128];
    std::snprintf(buf, sizeof(buf), "Removed %d track(s) from library database (files kept on disk).", deleted);
    library_status_msg = buf;
    return deleted;
}

void UiState::set_track_rating(int track_idx, int rating) {
    if (track_idx < 0 || track_idx >= static_cast<int>(all_tracks.size())) return;
    // Strictly respect tracked-DB rules: untracked files cannot store DB ratings
    if (!all_tracks[track_idx].in_library || all_tracks[track_idx].track_id == 0) return;

    int clamped = std::clamp(rating, 0, 5);
    all_tracks[track_idx].rating = clamped;
    if (has_cached_active_track &&
        cached_active_track.in_library &&
        cached_active_track.track_id == all_tracks[track_idx].track_id) {
        cached_active_track.rating = clamped;
    }
    if (db_manager) {
        db_manager->update_track_rating(all_tracks[track_idx].track_id, clamped);
    }
}

void UiState::set_current_track_rating(int rating) {
    const UiTrack* cur = current_track();
    if (!cur || !cur->in_library || cur->track_id == 0) return;
    int clamped = std::clamp(rating, 0, 5);
    if (has_cached_active_track) {
        cached_active_track.rating = clamped;
        for (auto& t : all_tracks) {
            if (t.in_library && t.track_id == cached_active_track.track_id) {
                t.rating = clamped;
            }
        }
        if (db_manager) {
            db_manager->update_track_rating(cached_active_track.track_id, clamped);
        }
        return;
    }
    if (!queue_track_indices.empty() &&
        active_queue_pos >= 0 &&
        active_queue_pos < static_cast<int>(queue_track_indices.size())) {
        set_track_rating(queue_track_indices[active_queue_pos], clamped);
    }
}

void UiState::add_tracks_to_playlist(int playlist_idx, const std::vector<int>& track_indices) {
    if (!db_manager || playlist_idx < 0 || playlist_idx >= static_cast<int>(playlists.size())) return;
    auto tids = db_manager->load_playlist_tracks(playlists[playlist_idx].playlist_id);
    size_t added = 0;
    for (int tidx : track_indices) {
        if (tidx >= 0 && tidx < static_cast<int>(all_tracks.size()) &&
            all_tracks[tidx].in_library && all_tracks[tidx].track_id != 0) {
            tids.push_back(all_tracks[tidx].track_id);
            added++;
        }
    }
    if (added == 0) return;
    db_manager->save_playlist_tracks(playlists[playlist_idx].playlist_id, tids);
    playlists = db_manager->list_playlists();
    refresh_selected_playlist_tracks();
    library_status_msg = "Added " + std::to_string(added) + " track(s) to playlist '" +
                         playlists[std::min(playlist_idx, static_cast<int>(playlists.size()) - 1)].name + "'.";
}

void UiState::search_library_artist(const std::string& artist) {
    if (artist.empty()) return;
    std::string q = "?artist=\"" + escape_query_quoted(artist) + "\"";
    std::snprintf(search_query, sizeof(search_query), "%s", q.c_str());
    reset_library_filter_selections();
    rebuild_library_filters();
    workspace_tab = WorkspaceTab::MediaLibrary;
    library_nav   = LibraryNavNode::LocalMedia;
}

void UiState::search_library_album(const std::string& album) {
    if (album.empty()) return;
    std::string q = "?album=\"" + escape_query_quoted(album) + "\"";
    std::snprintf(search_query, sizeof(search_query), "%s", q.c_str());
    reset_library_filter_selections();
    rebuild_library_filters();
    workspace_tab = WorkspaceTab::MediaLibrary;
    library_nav   = LibraryNavNode::LocalMedia;
}

int UiState::find_track_index_by_id_or_path(uint64_t track_id, const std::string& filepath) const {
    if (track_id != 0) {
        for (int i = 0; i < static_cast<int>(all_tracks.size()); ++i) {
            if (all_tracks[i].in_library && all_tracks[i].track_id == track_id) {
                return i;
            }
        }
    }
    if (!filepath.empty()) {
        for (int i = 0; i < static_cast<int>(all_tracks.size()); ++i) {
            if (all_tracks[i].filepath == filepath) {
                return i;
            }
        }
    }
    return -1;
}

// =============================================================================
// Tabbed Metadata Editor Controller (Single & Batch Multi-Track, Phase 7)
// =============================================================================
void UiState::open_metadata_editor_single(int track_idx) {
    if (track_idx < 0 || track_idx >= static_cast<int>(all_tracks.size())) return;
    open_metadata_editor({track_idx});
}

void UiState::open_metadata_editor(const std::vector<int>& track_indices) {
    replaygain_scanner.stop();
    std::vector<int> valid;
    valid.reserve(track_indices.size());
    std::set<int> seen;
    for (int idx : track_indices) {
        if (idx >= 0 && idx < static_cast<int>(all_tracks.size()) && seen.insert(idx).second) {
            valid.push_back(idx);
        }
    }
    if (valid.empty()) return;

    MetadataEditorState ed{};
    ed.target_track_indices = std::move(valid);
    ed.open_requested       = true;
    ed.is_open              = true;
    ed.all_targets_tracked  = (db_manager != nullptr);
    ed.any_missing_bpm_with_mir = false;

    for (int idx : ed.target_track_indices) {
        const UiTrack& t = all_tracks[idx];
        if (!t.in_library || t.track_id == 0) {
            ed.all_targets_tracked = false;
        }
        if (t.tag_bpm <= 0.0f && t.mir_status == 1 && t.mir_bpm > 0.0f) {
            ed.any_missing_bpm_with_mir = true;
        }
    }

    const UiTrack& first = all_tracks[ed.target_track_indices.front()];

    auto fill_str_field = [&](char* dst, size_t dst_sz, uint32_t bit, auto getter) {
        std::string v0 = getter(first);
        bool all_same = true;
        for (size_t i = 1; i < ed.target_track_indices.size(); ++i) {
            if (getter(all_tracks[ed.target_track_indices[i]]) != v0) {
                all_same = false;
                break;
            }
        }
        if (all_same) {
            std::snprintf(dst, dst_sz, "%s", v0.c_str());
        } else {
            dst[0] = '\0';
            ed.multi_value_mask |= bit;
        }
    };

    fill_str_field(ed.title,        sizeof(ed.title),        OVR_TITLE,        [](const UiTrack& t) { return t.title; });
    fill_str_field(ed.artist,       sizeof(ed.artist),       OVR_ARTIST,       [](const UiTrack& t) { return t.artist; });
    fill_str_field(ed.album,        sizeof(ed.album),        OVR_ALBUM,        [](const UiTrack& t) { return t.album; });
    fill_str_field(ed.album_artist, sizeof(ed.album_artist), OVR_ALBUM_ARTIST, [](const UiTrack& t) { return t.album_artist; });
    fill_str_field(ed.genre,        sizeof(ed.genre),        OVR_GENRE,        [](const UiTrack& t) { return t.genre; });
    fill_str_field(ed.composer,     sizeof(ed.composer),     OVR_COMPOSER,     [](const UiTrack& t) { return t.composer; });
    fill_str_field(ed.publisher,    sizeof(ed.publisher),    OVR_PUBLISHER,    [](const UiTrack& t) { return t.publisher; });
    fill_str_field(ed.comment,      sizeof(ed.comment),      OVR_COMMENT,      [](const UiTrack& t) { return t.comment; });

    fill_str_field(ed.year_str, sizeof(ed.year_str), OVR_YEAR, [](const UiTrack& t) {
        return (t.year > 0) ? std::to_string(t.year) : std::string();
    });
    fill_str_field(ed.track_num_str, sizeof(ed.track_num_str), OVR_TRACK_NUM, [](const UiTrack& t) {
        return (t.track_num > 0) ? std::to_string(t.track_num) : std::string();
    });
    fill_str_field(ed.disc_num_str, sizeof(ed.disc_num_str), OVR_DISC_NUM, [](const UiTrack& t) {
        return (t.disc_num > 0) ? std::to_string(t.disc_num) : std::string("1");
    });
    fill_str_field(ed.bpm_str, sizeof(ed.bpm_str), OVR_TAG_BPM, [](const UiTrack& t) {
        if (t.tag_bpm <= 0.0f) return std::string();
        char b[32];
        if (std::fabs(t.tag_bpm - std::round(t.tag_bpm)) < 0.05f) {
            std::snprintf(b, sizeof(b), "%.0f", std::round(t.tag_bpm));
        } else {
            std::snprintf(b, sizeof(b), "%.1f", t.tag_bpm);
        }
        return std::string(b);
    });
    fill_str_field(ed.key_str, sizeof(ed.key_str), OVR_CAMELOT_KEY, [](const UiTrack& t) {
        return std::string(UiState::camelot_key_name(t.camelot_key));
    });
    fill_str_field(ed.track_gain_str, sizeof(ed.track_gain_str), OVR_TRACK_GAIN, [](const UiTrack& t) {
        if (!t.has_track_gain) return std::string();
        char b[32];
        std::snprintf(b, sizeof(b), "%+.2f", t.track_gain_db);
        return std::string(b);
    });
    fill_str_field(ed.album_gain_str, sizeof(ed.album_gain_str), OVR_ALBUM_GAIN, [](const UiTrack& t) {
        if (!t.has_album_gain) return std::string();
        char b[32];
        std::snprintf(b, sizeof(b), "%+.2f", t.album_gain_db);
        return std::string(b);
    });

    ed.rating = first.rating;
    for (size_t i = 1; i < ed.target_track_indices.size(); ++i) {
        if (all_tracks[ed.target_track_indices[i]].rating != ed.rating) {
            ed.rating_multi_value = true;
            break;
        }
    }

    if (ed.target_track_indices.size() == 1) {
        LibraryScanner::extract_cover_art_rgba(
            first.filepath, ed.art_width, ed.art_height, ed.art_rgba, nullptr);
        ed.art_dirty = true;
    }

    metadata_editor = std::move(ed);
}

void UiState::metadata_editor_copy_mir_bpm() {
    auto& ed = metadata_editor;
    if (ed.target_track_indices.empty()) return;

    if (ed.target_track_indices.size() == 1) {
        const UiTrack& t = all_tracks[ed.target_track_indices[0]];
        if (t.mir_status == 1 && t.mir_bpm > 0.0f) {
            if (std::fabs(t.mir_bpm - std::round(t.mir_bpm)) < 0.05f) {
                std::snprintf(ed.bpm_str, sizeof(ed.bpm_str), "%.0f", std::round(t.mir_bpm));
            } else {
                std::snprintf(ed.bpm_str, sizeof(ed.bpm_str), "%.1f", t.mir_bpm);
            }
            ed.dirty_field_mask |= OVR_TAG_BPM;
            ed.multi_value_mask &= ~OVR_TAG_BPM;
            ed.status_msg = "Copied MIR nominal_bpm (" + std::string(ed.bpm_str) + " BPM) into BPM Tag field. Click Save to persist.";
            ed.error_msg.clear();
        } else {
            ed.error_msg = "MIR nominal_bpm is not available yet for this track (run AutoDJ MIR analysis first).";
        }
    } else {
        size_t eligible = 0;
        for (int idx : ed.target_track_indices) {
            if (idx >= 0 && idx < static_cast<int>(all_tracks.size())) {
                const UiTrack& t = all_tracks[idx];
                if (t.tag_bpm <= 0.0f && t.mir_status == 1 && t.mir_bpm > 0.0f) {
                    eligible++;
                }
            }
        }
        if (eligible > 0) {
            ed.copy_mir_bpm_batch_pending = true;
            ed.dirty_field_mask |= OVR_TAG_BPM;
            ed.status_msg = "Queued copying MIR nominal_bpm to BPM Tag for " + std::to_string(eligible) +
                            " track(s) lacking a BPM tag. Click Save to apply.";
            ed.error_msg.clear();
        } else {
            ed.error_msg = "No selected tracks without a BPM tag have completed MIR analysis.";
        }
    }
}

void UiState::metadata_editor_calculate_replaygain(ReplayGainScanMode mode) {
    auto& ed = metadata_editor;
    if (ed.target_track_indices.empty()) {
        ed.error_msg = "No target track(s) selected.";
        return;
    }

    ed.error_msg.clear();
    std::vector<ReplayGainScanItem> scan_items;

    if (mode == ReplayGainScanMode::TrackOnly) {
        scan_items.reserve(ed.target_track_indices.size());
        for (int idx : ed.target_track_indices) {
            if (idx >= 0 && idx < static_cast<int>(all_tracks.size()) && !all_tracks[idx].filepath.empty()) {
                ReplayGainScanItem item{};
                item.filepath       = all_tracks[idx].filepath;
                item.track_idx      = idx;
                item.album_group_id = 0;
                item.is_target      = true;
                scan_items.push_back(std::move(item));
            }
        }
        if (scan_items.empty()) {
            ed.error_msg = "No valid audio file paths available to analyze for ReplayGain.";
            return;
        }
        ed.status_msg = "Analyzing EBU R128 Track Loudness for " + std::to_string(scan_items.size()) + " track(s)...";
        replaygain_scanner.start_async_scan(scan_items, mode);
        return;
    }

    // AlbumOnly / TrackAndAlbum:
    // Group every selected track strictly with tracks belonging to its OWN album (never pooling
    // distinct albums or untagged tracks into one combined mega-album). For library tracks with a
    // real album tag, automatically include all sibling tracks of that album from the library so
    // Album Loudness always reflects the complete album even when only a subset of its tracks is selected.
    auto same_album_as = [](const UiTrack& a, const UiTrack& b) -> bool {
        const std::string alb_a = DatabaseManager::normalize_for_hash(a.album);
        const std::string alb_b = DatabaseManager::normalize_for_hash(b.album);
        if (alb_a.empty() || alb_a == "unknownalbum" || alb_a != alb_b) {
            return false;
        }
        const std::string aa_a  = DatabaseManager::normalize_for_hash(a.album_artist);
        const std::string aa_b  = DatabaseManager::normalize_for_hash(b.album_artist);
        const std::string own_a = aa_a.empty() ? DatabaseManager::normalize_for_hash(a.artist) : aa_a;
        const std::string own_b = aa_b.empty() ? DatabaseManager::normalize_for_hash(b.artist) : aa_b;
        if (!own_a.empty() && !own_b.empty() && own_a == own_b) {
            return true;
        }
        // Fallback for Various Artists compilations missing ALBUMARTIST: same album tag inside the same directory
        if (aa_a.empty() && aa_b.empty() && !a.filepath.empty() && !b.filepath.empty()) {
            const auto dir_a = std::filesystem::path(a.filepath).parent_path();
            const auto dir_b = std::filesystem::path(b.filepath).parent_path();
            if (!dir_a.empty() && dir_a == dir_b) {
                return true;
            }
        }
        return false;
    };

    std::vector<int> group_rep_idx;
    std::unordered_map<int, size_t> track_idx_to_item_pos;

    for (int tidx : ed.target_track_indices) {
        if (tidx < 0 || tidx >= static_cast<int>(all_tracks.size())) continue;
        const UiTrack& t = all_tracks[tidx];
        if (t.filepath.empty()) continue;

        auto existing_it = track_idx_to_item_pos.find(tidx);
        if (existing_it != track_idx_to_item_pos.end()) {
            scan_items[existing_it->second].is_target = true;
            continue;
        }

        // Check if this track belongs to an already-created album group
        int gid = -1;
        for (int g = 0; g < static_cast<int>(group_rep_idx.size()); ++g) {
            const UiTrack& rep = all_tracks[group_rep_idx[g]];
            if (rep.in_library == t.in_library && same_album_as(rep, t)) {
                gid = g;
                break;
            }
        }

        const bool new_group = (gid < 0);
        if (new_group) {
            gid = static_cast<int>(group_rep_idx.size());
            group_rep_idx.push_back(tidx);
        }

        ReplayGainScanItem target_item{};
        target_item.filepath       = t.filepath;
        target_item.track_idx      = tidx;
        target_item.album_group_id = gid;
        target_item.is_target      = true;
        track_idx_to_item_pos[tidx] = scan_items.size();
        scan_items.push_back(std::move(target_item));

        // When starting a new library album group with a real album tag, pull in all sibling tracks
        // belonging to that exact album so the pooled EBU R128 Album Loudness is complete & exact.
        const std::string norm_alb = DatabaseManager::normalize_for_hash(t.album);
        if (new_group && t.in_library && !norm_alb.empty() && norm_alb != "unknownalbum") {
            for (int cand_idx = 0; cand_idx < static_cast<int>(all_tracks.size()); ++cand_idx) {
                if (cand_idx == tidx) continue;
                if (track_idx_to_item_pos.find(cand_idx) != track_idx_to_item_pos.end()) continue;
                const UiTrack& cand = all_tracks[cand_idx];
                if (!cand.in_library || cand.filepath.empty()) continue;
                if (!same_album_as(t, cand)) continue;

                ReplayGainScanItem sib{};
                sib.filepath       = cand.filepath;
                sib.track_idx      = cand_idx;
                sib.album_group_id = gid;
                sib.is_target      = false; // Promoted to true if cand_idx is also selected in target_track_indices
                track_idx_to_item_pos[cand_idx] = scan_items.size();
                scan_items.push_back(std::move(sib));
            }
        }
    }

    if (scan_items.empty()) {
        ed.error_msg = "No valid audio file paths available to analyze for ReplayGain.";
        return;
    }

    if (group_rep_idx.size() <= 1) {
        ed.status_msg = "Analyzing EBU R128 Album Loudness across " +
                        std::to_string(scan_items.size()) + " track(s)...";
    } else {
        ed.status_msg = "Analyzing EBU R128 Album Loudness independently across " +
                        std::to_string(group_rep_idx.size()) + " albums (" +
                        std::to_string(scan_items.size()) + " tracks)...";
    }
    replaygain_scanner.start_async_scan(scan_items, mode);
}

void UiState::metadata_editor_cancel_replaygain() {
    if (replaygain_scanner.is_scanning()) {
        replaygain_scanner.stop();
        metadata_editor.status_msg = "ReplayGain scan cancelled.";
    }
}

void UiState::poll_replaygain_scanner() {
    ReplayGainBatchResult res{};
    if (!replaygain_scanner.consume_completed(res)) {
        return;
    }

    auto& ed = metadata_editor;
    if (res.cancelled) {
        ed.status_msg = "ReplayGain scan cancelled.";
        return;
    }
    if (res.succeeded_count == 0) {
        std::string err = "ReplayGain scan failed to decode any target audio file.";
        for (const auto& t : res.tracks) {
            if (!t.error_msg.empty()) {
                err = "ReplayGain scan failed: " + t.error_msg;
                break;
            }
        }
        ed.error_msg = err;
        return;
    }

    ed.error_msg.clear();
    const bool is_batch = (ed.target_track_indices.size() > 1);

    if (res.mode == ReplayGainScanMode::TrackOnly || res.mode == ReplayGainScanMode::TrackAndAlbum) {
        ed.calculated_track_gains.clear();
        ed.calculated_track_peaks.clear();

        if (!is_batch && !res.tracks.empty() && res.tracks[0].success) {
            const auto& r = res.tracks[0];
            std::snprintf(ed.track_gain_str, sizeof(ed.track_gain_str), "%+.2f", r.track_gain_db);
            ed.calculated_track_gains[r.track_idx] = r.track_gain_db;
            ed.calculated_track_peaks[r.track_idx] = r.true_peak;
            ed.batch_track_gains_pending           = false;
            ed.dirty_field_mask                   |= OVR_TRACK_GAIN;
            ed.multi_value_mask                   &= ~OVR_TRACK_GAIN;

            char summary[192];
            if (r.valid_loudness) {
                std::snprintf(summary, sizeof(summary),
                              "EBU R128 Track: %.2f LUFS -> %+.2f dB  |  True Peak: %.4f (%+.2f dBTP)",
                              r.integrated_lufs, r.track_gain_db, r.true_peak, r.true_peak_dbtp);
            } else {
                std::snprintf(summary, sizeof(summary),
                              "EBU R128 Track: Silence (< -70 LKFS) -> +0.00 dB  |  True Peak: %.4f",
                              r.true_peak);
            }
            ed.rg_summary_msg = summary;
            ed.status_msg     = "Calculated ReplayGain 2.0 Track Gain. Click Save to persist.";
        } else {
            float min_g = 1e9f, max_g = -1e9f, max_pk = 0.0f;
            size_t ok_n = 0;
            for (const auto& r : res.tracks) {
                if (!r.success || r.track_idx < 0) continue;
                ed.calculated_track_gains[r.track_idx] = r.track_gain_db;
                ed.calculated_track_peaks[r.track_idx] = r.true_peak;
                min_g  = std::min(min_g, r.track_gain_db);
                max_g  = std::max(max_g, r.track_gain_db);
                max_pk = std::max(max_pk, r.true_peak);
                ok_n++;
            }
            if (ok_n > 0) {
                ed.track_gain_str[0]         = '\0';
                ed.batch_track_gains_pending = true;
                ed.dirty_field_mask         |= OVR_TRACK_GAIN;
                ed.multi_value_mask         &= ~OVR_TRACK_GAIN;

                char summary[192];
                std::snprintf(summary, sizeof(summary),
                              "EBU R128 Track (%zu tracks): %+.2f .. %+.2f dB  |  Max True Peak: %.4f (%+.2f dBTP)",
                              ok_n, min_g, max_g, max_pk, ReplayGainScanner::linear_peak_to_dbtp(max_pk));
                ed.rg_summary_msg = summary;
                ed.status_msg     = "Calculated per-track ReplayGain 2.0 for " + std::to_string(ok_n) +
                                    " track(s). Click Save to persist.";
            }
        }
    }

    if (res.mode == ReplayGainScanMode::AlbumOnly || res.mode == ReplayGainScanMode::TrackAndAlbum) {
        ed.calculated_album_gains.clear();
        ed.calculated_album_peaks.clear();

        std::unordered_map<int, const ReplayGainAlbumResult*> group_to_alb;
        for (const auto& alb : res.albums) {
            group_to_alb[alb.album_group_id] = &alb;
        }
        if (group_to_alb.empty()) {
            group_to_alb[res.album.album_group_id] = &res.album;
        }

        std::set<int> target_groups_done;
        size_t updated_targets = 0;
        for (const auto& r : res.tracks) {
            if (!r.is_target || !r.success || r.track_idx < 0) continue;
            auto it_a = group_to_alb.find(r.album_group_id);
            if (it_a == group_to_alb.end() || !it_a->second) continue;
            const ReplayGainAlbumResult& alb = *it_a->second;
            ed.calculated_album_gains[r.track_idx] = alb.album_gain_db;
            ed.calculated_album_peaks[r.track_idx] = alb.album_peak;
            target_groups_done.insert(r.album_group_id);
            updated_targets++;
        }

        if (target_groups_done.size() <= 1) {
            const ReplayGainAlbumResult& alb =
                (!target_groups_done.empty() && group_to_alb.count(*target_groups_done.begin()))
                    ? *group_to_alb[*target_groups_done.begin()]
                    : res.album;
            std::snprintf(ed.album_gain_str, sizeof(ed.album_gain_str), "%+.2f", alb.album_gain_db);
            ed.batch_album_gains_pending = false;
            ed.has_calculated_album_peak = (alb.album_peak > 0.0f);
            ed.calculated_album_peak     = alb.album_peak;
            ed.dirty_field_mask         |= OVR_ALBUM_GAIN;
            ed.multi_value_mask         &= ~OVR_ALBUM_GAIN;

            char summary[192];
            if (alb.valid) {
                std::snprintf(summary, sizeof(summary),
                              "EBU R128 Album (%zu track%s): %.2f LUFS -> %+.2f dB  |  Album Peak: %.4f (%+.2f dBTP)",
                              alb.track_count, (alb.track_count == 1 ? "" : "s"),
                              alb.integrated_lufs, alb.album_gain_db,
                              alb.album_peak, alb.album_peak_dbtp);
            } else {
                std::snprintf(summary, sizeof(summary),
                              "EBU R128 Album (%zu tracks): Silence (< -70 LKFS) -> +0.00 dB",
                              alb.track_count);
            }
            ed.rg_summary_msg = summary;
            ed.status_msg     = "Calculated pooled EBU R128 Album Gain across " +
                                std::to_string(alb.track_count) + " track(s). Click Save to persist.";
        } else {
            // Multiple distinct albums (or untagged singles): each album retains its own exact Album Gain
            float  min_g = 1e9f, max_g = -1e9f, max_pk = 0.0f;
            size_t total_album_tracks = 0;
            for (int gid : target_groups_done) {
                auto it_a = group_to_alb.find(gid);
                if (it_a == group_to_alb.end() || !it_a->second) continue;
                const ReplayGainAlbumResult& alb = *it_a->second;
                min_g  = std::min(min_g, alb.album_gain_db);
                max_g  = std::max(max_g, alb.album_gain_db);
                max_pk = std::max(max_pk, alb.album_peak);
                total_album_tracks += alb.track_count;
            }
            ed.album_gain_str[0]         = '\0';
            ed.batch_album_gains_pending = true;
            ed.has_calculated_album_peak = false;
            ed.calculated_album_peak     = 0.0f;
            ed.dirty_field_mask         |= OVR_ALBUM_GAIN;
            ed.multi_value_mask         &= ~OVR_ALBUM_GAIN;

            char summary[192];
            std::snprintf(summary, sizeof(summary),
                          "EBU R128 Albums (%zu albums, %zu tracks): %+.2f .. %+.2f dB  |  Max Peak: %.4f (%+.2f dBTP)",
                          target_groups_done.size(), total_album_tracks, min_g, max_g,
                          max_pk, ReplayGainScanner::linear_peak_to_dbtp(max_pk));
            ed.rg_summary_msg = summary;
            ed.status_msg     = "Calculated per-album ReplayGain 2.0 across " +
                                std::to_string(target_groups_done.size()) + " albums for " +
                                std::to_string(updated_targets) + " selected track(s). Click Save to persist.";
        }
    }
}

bool UiState::metadata_editor_apply_save(MetadataSaveMode mode) {
    auto& ed = metadata_editor;
    ed.error_msg.clear();
    ed.status_msg.clear();

    if (ed.target_track_indices.empty()) {
        ed.error_msg = "No target track(s) selected.";
        return false;
    }

    if ((mode == MetadataSaveMode::DatabaseOnly || mode == MetadataSaveMode::Both) &&
        (!ed.all_targets_tracked || !db_manager)) {
        ed.error_msg = "Save to Database / Save Both is available exclusively for tracked library files.";
        return false;
    }

    const bool is_batch = (ed.target_track_indices.size() > 1);
    uint32_t active_mask = ed.dirty_field_mask;
    if (!is_batch && active_mask == 0u && !ed.rating_dirty &&
        !ed.copy_mir_bpm_batch_pending && !ed.batch_track_gains_pending && !ed.batch_album_gains_pending) {
        if (mode != MetadataSaveMode::DatabaseOnly) {
            const UiTrack& only_t = all_tracks[ed.target_track_indices[0]];
            if (only_t.override_mask != 0u) {
                // Allow flushing existing DB overrides permanently to disk on Write to File / Save Both
                active_mask = only_t.override_mask;
            }
        }
    }
    if (active_mask == 0u && !ed.rating_dirty &&
        !ed.copy_mir_bpm_batch_pending && !ed.batch_track_gains_pending && !ed.batch_album_gains_pending) {
        ed.status_msg = "No fields were modified.";
        return true;
    }

    // Parse and validate numeric / DJ / ReplayGain fields when active
    int parsed_year = 0;
    if (active_mask & OVR_YEAR) {
        std::string ys = trim_str(ed.year_str);
        parsed_year = ys.empty() ? 0 : std::clamp(std::atoi(ys.c_str()), 0, 9999);
    }
    int parsed_track = 0;
    if (active_mask & OVR_TRACK_NUM) {
        std::string ts = trim_str(ed.track_num_str);
        parsed_track = ts.empty() ? 0 : std::clamp(std::atoi(ts.c_str()), 0, 9999);
    }
    int parsed_disc = 1;
    if (active_mask & OVR_DISC_NUM) {
        std::string ds = trim_str(ed.disc_num_str);
        parsed_disc = ds.empty() ? 1 : std::clamp(std::atoi(ds.c_str()), 1, 99);
    }

    bool has_bpm_val = false;
    float parsed_bpm = 0.0f;
    if ((active_mask & OVR_TAG_BPM) && !ed.copy_mir_bpm_batch_pending) {
        if (!parse_optional_float_field(ed.bpm_str, has_bpm_val, parsed_bpm)) {
            ed.error_msg = "Invalid BPM value (enter a number like 124.0 or leave blank to clear).";
            return false;
        }
        if (has_bpm_val && (parsed_bpm < 30.0f || parsed_bpm > 300.0f)) {
            ed.error_msg = "BPM must be between 30 and 300 (or leave blank to clear).";
            return false;
        }
    }

    int parsed_key = -1;
    std::string trimmed_key = trim_str(ed.key_str);
    if (active_mask & OVR_CAMELOT_KEY) {
        if (!trimmed_key.empty()) {
            parsed_key = LibraryScanner::parse_camelot_key_tag(trimmed_key);
            if (parsed_key < 0) {
                ed.error_msg = "Invalid Key (use Camelot e.g. 8A/11B or musical key e.g. Am/C/F#m, or blank to clear).";
                return false;
            }
        }
    }

    bool has_trk_gain = false;
    float parsed_trk_gain = 0.0f;
    if ((active_mask & OVR_TRACK_GAIN) && !ed.batch_track_gains_pending) {
        if (!parse_optional_float_field(ed.track_gain_str, has_trk_gain, parsed_trk_gain)) {
            ed.error_msg = "Invalid Track Gain (dB) value (e.g. -6.42 or leave blank to clear).";
            return false;
        }
        if (has_trk_gain) parsed_trk_gain = std::clamp(parsed_trk_gain, -30.0f, 30.0f);
    }

    bool has_alb_gain = false;
    float parsed_alb_gain = 0.0f;
    if ((active_mask & OVR_ALBUM_GAIN) && !ed.batch_album_gains_pending) {
        if (!parse_optional_float_field(ed.album_gain_str, has_alb_gain, parsed_alb_gain)) {
            ed.error_msg = "Invalid Album Gain (dB) value (e.g. -5.80 or leave blank to clear).";
            return false;
        }
        if (has_alb_gain) parsed_alb_gain = std::clamp(parsed_alb_gain, -30.0f, 30.0f);
    }

    size_t saved_count = 0;
    std::string first_err;
    bool active_track_updated = false;
    const UiTrack* prev_cur = current_track();
    std::string active_filepath = prev_cur ? prev_cur->filepath : "";

    for (int tidx : ed.target_track_indices) {
        if (tidx < 0 || tidx >= static_cast<int>(all_tracks.size())) continue;
        UiTrack& t = all_tracks[tidx];

        uint32_t per_track_mask = active_mask;
        float track_bpm_to_write = has_bpm_val ? parsed_bpm : 0.0f;
        if (ed.copy_mir_bpm_batch_pending) {
            if (t.tag_bpm <= 0.0f && t.mir_status == 1 && t.mir_bpm > 0.0f) {
                per_track_mask |= OVR_TAG_BPM;
                track_bpm_to_write = t.mir_bpm;
            } else {
                per_track_mask &= ~OVR_TAG_BPM;
            }
        }

        bool  per_has_trk_gain = has_trk_gain;
        float per_trk_gain_db  = parsed_trk_gain;
        bool  per_has_trk_peak = false;
        float per_trk_peak     = 0.0f;
        if (ed.batch_track_gains_pending) {
            auto it_g = ed.calculated_track_gains.find(tidx);
            if (it_g != ed.calculated_track_gains.end()) {
                per_track_mask  |= OVR_TRACK_GAIN;
                per_has_trk_gain = true;
                per_trk_gain_db  = std::clamp(it_g->second, -30.0f, 30.0f);
            } else {
                per_track_mask &= ~OVR_TRACK_GAIN;
            }
        }
        if ((per_track_mask & OVR_TRACK_GAIN) && per_has_trk_gain) {
            auto it_p = ed.calculated_track_peaks.find(tidx);
            if (it_p != ed.calculated_track_peaks.end() && it_p->second > 0.0f) {
                per_has_trk_peak = true;
                per_trk_peak     = it_p->second;
            }
        }

        bool  per_has_alb_gain = has_alb_gain;
        float per_alb_gain_db  = parsed_alb_gain;
        bool  per_has_alb_peak = (has_alb_gain && ed.has_calculated_album_peak);
        float per_alb_peak     = ed.calculated_album_peak;
        if (ed.batch_album_gains_pending) {
            auto it_ag = ed.calculated_album_gains.find(tidx);
            if (it_ag != ed.calculated_album_gains.end()) {
                per_track_mask  |= OVR_ALBUM_GAIN;
                per_has_alb_gain = true;
                per_alb_gain_db  = std::clamp(it_ag->second, -30.0f, 30.0f);
            } else {
                per_track_mask &= ~OVR_ALBUM_GAIN;
            }
        }
        if ((per_track_mask & OVR_ALBUM_GAIN) && per_has_alb_gain) {
            auto it_ap = ed.calculated_album_peaks.find(tidx);
            if (it_ap != ed.calculated_album_peaks.end() && it_ap->second > 0.0f) {
                per_has_alb_peak = true;
                per_alb_peak     = it_ap->second;
            }
        }

        if (mode == MetadataSaveMode::DatabaseOnly) {
            if (per_track_mask != 0u) {
                DbTrackMetadataOverride ovr{};
                ovr.track_id       = t.track_id;
                ovr.override_mask  = per_track_mask;
                ovr.title          = ed.title;
                ovr.artist         = ed.artist;
                ovr.album          = ed.album;
                ovr.album_artist   = ed.album_artist;
                ovr.genre          = ed.genre;
                ovr.composer       = ed.composer;
                ovr.publisher      = ed.publisher;
                ovr.comment        = ed.comment;
                ovr.year           = parsed_year;
                ovr.track_num      = parsed_track;
                ovr.disc_num       = parsed_disc;
                ovr.tag_bpm        = track_bpm_to_write;
                ovr.camelot_key    = (parsed_key >= 0) ? static_cast<uint8_t>(parsed_key) : t.camelot_key;
                ovr.has_album_gain = per_has_alb_gain;
                ovr.album_gain_db  = per_alb_gain_db;
                ovr.has_track_gain = per_has_trk_gain;
                ovr.track_gain_db  = per_trk_gain_db;
                if (!db_manager->save_track_metadata_override(ovr)) {
                    if (first_err.empty()) first_err = "Failed to save database override for: " + t.filename;
                    continue;
                }
            }
            if (ed.rating_dirty || (!is_batch && ed.rating != t.rating)) {
                db_manager->update_track_rating(t.track_id, ed.rating);
            }

            DbTrackRecord refreshed;
            if (db_manager->load_track_by_id(t.track_id, refreshed)) {
                t = db_record_to_ui_track(refreshed, true);
            }
            if (has_cached_active_track &&
                ((t.in_library && t.track_id != 0 && cached_active_track.track_id == t.track_id) ||
                 cached_active_track.filepath == t.filepath)) {
                cached_active_track = t;
            }
            if (t.filepath == active_filepath) active_track_updated = true;
            saved_count++;
        } else {
            // FileOnly or Both: write permanently via TagLib::FileRef::save()
            TrackTagUpdate upd{};
            upd.field_mask     = per_track_mask;
            upd.title          = ed.title;
            upd.artist         = ed.artist;
            upd.album          = ed.album;
            upd.album_artist   = ed.album_artist;
            upd.genre          = ed.genre;
            upd.composer       = ed.composer;
            upd.publisher      = ed.publisher;
            upd.comment        = ed.comment;
            upd.year           = parsed_year;
            upd.track_num      = parsed_track;
            upd.disc_num       = parsed_disc;
            upd.tag_bpm        = track_bpm_to_write;
            upd.has_key_str    = (parsed_key >= 0);
            upd.key_str        = (parsed_key >= 0) ? UiState::camelot_key_name(static_cast<uint8_t>(parsed_key)) : "";
            upd.has_album_gain = per_has_alb_gain;
            upd.album_gain_db  = per_alb_gain_db;
            upd.has_album_peak = per_has_alb_peak;
            upd.album_peak     = per_alb_peak;
            upd.has_track_gain = per_has_trk_gain;
            upd.track_gain_db  = per_trk_gain_db;
            upd.has_track_peak = per_has_trk_peak;
            upd.track_peak     = per_trk_peak;

            // Safely suspend AudioEngine file handle if this file is currently open on Deck A/B
            double saved_pos = 0.0;
            bool was_playing = false;
            bool suspended = audio_engine
                                 ? audio_engine->suspend_file_if_open(t.filepath, saved_pos, was_playing)
                                 : false;

            std::string write_err;
            bool write_ok = true;
            if (per_track_mask != 0u) {
                write_ok = LibraryScanner::write_tags_to_file(t.filepath, upd, &write_err);
            }

            if (!write_ok) {
                if (suspended && audio_engine) {
                    const bool prefer_album = (!shuffle_enabled && !autodj_enabled);
                    audio_engine->resume_file_after_write(
                        t.filepath, saved_pos, was_playing, t.bpm, t.camelot_key,
                        t.duration_sec, t.effective_replaygain_db(prefer_album));
                }
                if (first_err.empty()) first_err = write_err;
                continue;
            }

            // Re-scan updated file for authoritative mtime, file_size, stream properties & written tags
            DbTrackRecord rescanned;
            std::string scan_err;
            if (LibraryScanner::scan_single_file(t.filepath, rescanned, &scan_err)) {
                rescanned.track_id = t.track_id;
                if (t.in_library && db_manager && t.track_id != 0) {
                    db_manager->update_track_after_file_write(rescanned, per_track_mask);
                    if (mode == MetadataSaveMode::Both && (ed.rating_dirty || (!is_batch && ed.rating != t.rating))) {
                        db_manager->update_track_rating(t.track_id, ed.rating);
                    }
                    DbTrackRecord refreshed;
                    if (db_manager->load_track_by_id(t.track_id, refreshed)) {
                        t = db_record_to_ui_track(refreshed, true);
                    }
                } else {
                    // Untracked / external queue item: update in-memory record only (never insert into DB)
                    rescanned.track_id = 0;
                    t = db_record_to_ui_track(rescanned, false);
                }
            }

            if (suspended && audio_engine) {
                const bool prefer_album = (!shuffle_enabled && !autodj_enabled);
                audio_engine->resume_file_after_write(
                    t.filepath, saved_pos, was_playing, t.bpm, t.camelot_key,
                    t.duration_sec, t.effective_replaygain_db(prefer_album));
                if (const PlannerTrackNode* pn = autodj_planner.find_node(t.track_id)) {
                    audio_engine->set_deck_a_beat_grid(t.bpm, pn->beat_timestamps, pn->is_downbeat);
                }
            }
            if (has_cached_active_track &&
                ((t.in_library && t.track_id != 0 && cached_active_track.track_id == t.track_id) ||
                 cached_active_track.filepath == t.filepath)) {
                cached_active_track = t;
            }
            if (t.filepath == active_filepath) active_track_updated = true;
            saved_count++;
        }
    }

    if (db_manager) {
        history_records = db_manager->load_play_history(200);
    }
    rebuild_library_filters();
    rebuild_autodj_planner_pool();
    sync_active_replaygain();

    if (active_track_updated) {
        if (const UiTrack* cur = current_track()) {
            LibraryScanner::extract_cover_art_rgba(
                cur->filepath, cover_art_width, cover_art_height, cover_art_rgba, &cover_art_uri);
            cover_art_dirty = true;
            if (audio_engine) {
                const PlannerTrackNode* pn = autodj_planner.find_node(cur->track_id);
                if (pn) {
                    audio_engine->set_deck_a_beat_grid(pn->nominal_bpm, pn->beat_timestamps, pn->is_downbeat);
                }
            }
        }
    }

    // Re-sync editor dirty flags, MIR BPM eligibility & ReplayGain batch buffers
    ed.dirty_field_mask           = 0;
    ed.rating_dirty               = false;
    ed.copy_mir_bpm_batch_pending = false;
    ed.batch_track_gains_pending  = false;
    ed.calculated_track_gains.clear();
    ed.calculated_track_peaks.clear();
    ed.batch_album_gains_pending  = false;
    ed.calculated_album_gains.clear();
    ed.calculated_album_peaks.clear();
    ed.has_calculated_album_peak  = false;
    ed.calculated_album_peak      = 0.0f;
    ed.any_missing_bpm_with_mir   = false;
    for (int idx : ed.target_track_indices) {
        if (idx >= 0 && idx < static_cast<int>(all_tracks.size())) {
            const UiTrack& t = all_tracks[idx];
            if (t.tag_bpm <= 0.0f && t.mir_status == 1 && t.mir_bpm > 0.0f) {
                ed.any_missing_bpm_with_mir = true;
            }
        }
    }

    if (!first_err.empty()) {
        ed.error_msg = first_err;
        if (saved_count > 0) {
            ed.status_msg = "Updated " + std::to_string(saved_count) + " track(s) before error.";
        }
        return false;
    }

    const char* mode_lbl = (mode == MetadataSaveMode::DatabaseOnly) ? "Database (override)"
                         : (mode == MetadataSaveMode::FileOnly)     ? "Audio File(s)"
                                                                    : "File(s) & Database";
    ed.status_msg = "Saved metadata to " + std::string(mode_lbl) + " for " +
                    std::to_string(saved_count) + " track(s).";
    library_status_msg = ed.status_msg;
    return true;
}

bool UiState::metadata_editor_clear_db_overrides() {
    auto& ed = metadata_editor;
    if (!db_manager || !ed.all_targets_tracked || ed.target_track_indices.empty()) {
        return false;
    }
    for (int tidx : ed.target_track_indices) {
        if (tidx < 0 || tidx >= static_cast<int>(all_tracks.size())) continue;
        UiTrack& t = all_tracks[tidx];
        if (t.in_library && t.track_id != 0) {
            db_manager->clear_track_metadata_override(t.track_id, 0xFFFFFFFFu);
            DbTrackRecord refreshed;
            if (db_manager->load_track_by_id(t.track_id, refreshed)) {
                t = db_record_to_ui_track(refreshed, true);
                if (has_cached_active_track && cached_active_track.track_id == t.track_id) {
                    cached_active_track = t;
                }
            }
        }
    }
    rebuild_library_filters();
    rebuild_autodj_planner_pool();
    sync_active_replaygain();
    std::vector<int> targets = ed.target_track_indices;
    open_metadata_editor(targets);
    metadata_editor.open_requested = false; // Already open
    metadata_editor.status_msg = "Cleared DB metadata overrides; reverted to on-disk file tags.";
    return true;
}

void UiState::create_new_playlist(const std::string& name, bool from_current_queue) {
    if (!db_manager || name.empty()) return;
    int64_t pid = db_manager->create_playlist(name);
    if (pid > 0 && from_current_queue) {
        std::vector<uint64_t> tids;
        tids.reserve(queue_track_indices.size());
        for (int idx : queue_track_indices) {
            if (idx >= 0 && idx < static_cast<int>(all_tracks.size()) &&
                all_tracks[idx].in_library && all_tracks[idx].track_id != 0) {
                tids.push_back(all_tracks[idx].track_id);
            }
        }
        db_manager->save_playlist_tracks(pid, tids);
    }
    playlists = db_manager->list_playlists();
    for (int i = 0; i < static_cast<int>(playlists.size()); ++i) {
        if (playlists[i].playlist_id == pid) {
            selected_playlist_idx = i;
            break;
        }
    }
    refresh_selected_playlist_tracks();
    library_status_msg = "Saved playlist: " + name;
}

void UiState::rename_selected_playlist(const std::string& new_name) {
    if (!db_manager || new_name.empty() || playlists.empty()) return;
    int idx = std::clamp(selected_playlist_idx, 0, static_cast<int>(playlists.size()) - 1);
    db_manager->rename_playlist(playlists[idx].playlist_id, new_name);
    playlists = db_manager->list_playlists();
    refresh_selected_playlist_tracks();
}

void UiState::delete_selected_playlist() {
    if (!db_manager || playlists.empty()) return;
    int idx = std::clamp(selected_playlist_idx, 0, static_cast<int>(playlists.size()) - 1);
    db_manager->delete_playlist(playlists[idx].playlist_id);
    playlists = db_manager->list_playlists();
    if (selected_playlist_idx >= static_cast<int>(playlists.size())) {
        selected_playlist_idx = std::max(0, static_cast<int>(playlists.size()) - 1);
    }
    refresh_selected_playlist_tracks();
}

void UiState::refresh_selected_playlist_tracks() {
    selected_playlist_track_indices.clear();
    if (!db_manager || playlists.empty()) return;
    int idx = std::clamp(selected_playlist_idx, 0, static_cast<int>(playlists.size()) - 1);
    auto tids = db_manager->load_playlist_tracks(playlists[idx].playlist_id);

    std::unordered_map<uint64_t, int> id_map;
    id_map.reserve(all_tracks.size());
    for (int i = 0; i < static_cast<int>(all_tracks.size()); ++i) {
        id_map[all_tracks[i].track_id] = i;
    }
    for (uint64_t tid : tids) {
        auto it = id_map.find(tid);
        if (it != id_map.end()) {
            selected_playlist_track_indices.push_back(it->second);
        }
    }
}

void UiState::load_selected_playlist_to_queue(bool auto_play) {
    refresh_selected_playlist_tracks();
    if (selected_playlist_track_indices.empty()) return;
    queue_track_indices = selected_playlist_track_indices;
    active_queue_pos = 0;
    selected_queue_pos = 0;
    last_clicked_queue_pos = 0;
    selected_queue_mask.assign(queue_track_indices.size(), 0);
    if (!selected_queue_mask.empty()) selected_queue_mask[0] = 1;
    has_cached_active_track = false;
    reset_shuffle_history();
    rebuild_autodj_planner_pool();
    load_active_queue_track(auto_play);
}

void UiState::save_current_queue_to_selected_playlist() {
    if (!db_manager || playlists.empty()) return;
    int idx = std::clamp(selected_playlist_idx, 0, static_cast<int>(playlists.size()) - 1);
    std::vector<uint64_t> tids;
    tids.reserve(queue_track_indices.size());
    for (int tidx : queue_track_indices) {
        if (tidx >= 0 && tidx < static_cast<int>(all_tracks.size()) &&
            all_tracks[tidx].in_library && all_tracks[tidx].track_id != 0) {
            tids.push_back(all_tracks[tidx].track_id);
        }
    }
    db_manager->save_playlist_tracks(playlists[idx].playlist_id, tids);
    playlists = db_manager->list_playlists();
    refresh_selected_playlist_tracks();
    library_status_msg = "Updated playlist '" + playlists[idx].name + "' from queue.";
}

bool UiState::export_queue_to_m3u8(const std::string& m3u_path) {
    if (m3u_path.empty()) return false;
    std::vector<DbTrackRecord> recs;
    recs.reserve(queue_track_indices.size());
    for (int idx : queue_track_indices) {
        if (idx >= 0 && idx < static_cast<int>(all_tracks.size())) {
            recs.push_back(ui_track_to_db_record(all_tracks[idx]));
        }
    }
    bool ok = DatabaseManager::export_m3u8(m3u_path, recs);
    library_status_msg = ok ? ("Exported queue to " + m3u_path) : ("Failed to export " + m3u_path);
    return ok;
}

bool UiState::import_m3u8_to_queue(const std::string& m3u_path, bool auto_play) {
    auto filepaths = DatabaseManager::import_m3u8(m3u_path);
    if (filepaths.empty()) {
        library_status_msg = "No valid tracks found in " + m3u_path;
        return false;
    }

    std::unordered_map<std::string, int> path_map;
    path_map.reserve(all_tracks.size());
    for (int i = 0; i < static_cast<int>(all_tracks.size()); ++i) {
        path_map[all_tracks[i].filepath] = i;
    }

    std::vector<DbTrackRecord> newly_scanned_tracked;
    std::vector<int> new_queue;
    for (const auto& fp : filepaths) {
        auto it = path_map.find(fp);
        if (it != path_map.end()) {
            new_queue.push_back(it->second);
        } else {
            DbTrackRecord rec;
            if (LibraryScanner::scan_single_file(fp, rec)) {
                auto it2 = path_map.find(rec.filepath);
                if (it2 != path_map.end()) {
                    new_queue.push_back(it2->second);
                    continue;
                }
                const bool tracked = is_path_in_watched_folders(rec.filepath);
                if (tracked) {
                    newly_scanned_tracked.push_back(rec);
                } else {
                    rec.track_id = 0;
                }
                int new_idx = static_cast<int>(all_tracks.size());
                all_tracks.push_back(db_record_to_ui_track(rec, tracked));
                path_map[rec.filepath] = new_idx;
                new_queue.push_back(new_idx);
            }
        }
    }

    if (db_manager && !newly_scanned_tracked.empty()) {
        db_manager->upsert_tracks_batch(newly_scanned_tracked);
    }

    if (!new_queue.empty()) {
        queue_track_indices = std::move(new_queue);
        active_queue_pos = 0;
        selected_queue_pos = 0;
        last_clicked_queue_pos = 0;
        selected_queue_mask.assign(queue_track_indices.size(), 0);
        selected_queue_mask[0] = 1;
        has_cached_active_track = false;
        reset_shuffle_history();
        rebuild_library_filters();
        rebuild_autodj_planner_pool();
        load_active_queue_track(auto_play);
        library_status_msg = "Imported " + std::to_string(queue_track_indices.size()) + " tracks from " + m3u_path;
        return true;
    }
    return false;
}

void UiState::refresh_portable_devices() {
    portable_mounts.clear();
    namespace fs = std::filesystem;
    std::error_code ec;

    std::vector<std::string> roots = {"/run/media", "/media", "/mnt"};
    const char* user_env = std::getenv("USER");
    if (user_env && user_env[0] != '\0') {
        roots.insert(roots.begin(), std::string("/run/media/") + user_env);
    }

    for (const auto& r : roots) {
        if (!fs::exists(r, ec) || !fs::is_directory(r, ec)) continue;
        for (const auto& entry : fs::directory_iterator(r, fs::directory_options::skip_permission_denied, ec)) {
            if (entry.is_directory(ec)) {
                std::string p = entry.path().string();
                if (std::find(portable_mounts.begin(), portable_mounts.end(), p) == portable_mounts.end()) {
                    portable_mounts.push_back(p);
                }
            }
        }
    }
}

void UiState::reset_shuffle_history() {
    shuffle_history.clear();
    shuffle_history_cursor   = -1;
    pending_shuffle_next_pos = -1;
    invalidate_standard_next_preload();
}

void UiState::invalidate_standard_next_preload() {
    preloaded_next_queue_pos = -1;
    preloaded_next_filepath.clear();
    if (audio_engine && !audio_engine->is_standard_crossfade_active()) {
        audio_engine->clear_next_queue_track();
    }
}

int UiState::peek_next_queue_pos() {
    if (autodj_enabled || has_cached_active_track || queue_track_indices.empty()) {
        return -1;
    }
    const int q_size = static_cast<int>(queue_track_indices.size());
    if (repeat_mode == RepeatMode::One) {
        return std::clamp(active_queue_pos, 0, q_size - 1);
    }

    if (shuffle_enabled && q_size > 1) {
        if (shuffle_history.empty()) {
            record_shuffle_visit(active_queue_pos);
        }
        // Replay forward through shuffle_history if user stepped backward with Prev
        if (shuffle_history_cursor >= 0 &&
            shuffle_history_cursor + 1 < static_cast<int>(shuffle_history.size())) {
            int next_pos = shuffle_history[shuffle_history_cursor + 1];
            if (next_pos >= 0 && next_pos < q_size) {
                return next_pos;
            }
        }
        // Reuse already pre-chosen next shuffle position so Gapless/Crossfade and Next stay aligned
        if (pending_shuffle_next_pos >= 0 &&
            pending_shuffle_next_pos < q_size &&
            pending_shuffle_next_pos != active_queue_pos) {
            return pending_shuffle_next_pos;
        }

        std::vector<int> candidates;
        candidates.reserve(static_cast<size_t>(q_size));
        std::set<int> recent;
        const int lookback = std::min(static_cast<int>(shuffle_history.size()), q_size - 1);
        for (int i = static_cast<int>(shuffle_history.size()) - lookback;
             i < static_cast<int>(shuffle_history.size()); ++i) {
            recent.insert(shuffle_history[i]);
        }
        for (int pos = 0; pos < q_size; ++pos) {
            if (pos != active_queue_pos && recent.count(pos) == 0) {
                candidates.push_back(pos);
            }
        }
        if (candidates.empty()) {
            for (int pos = 0; pos < q_size; ++pos) {
                if (pos != active_queue_pos) candidates.push_back(pos);
            }
        }
        if (candidates.empty()) return -1;

        shuffle_prng_state = shuffle_prng_state * 1664525U + 1013904223U;
        const int pick_idx = static_cast<int>(shuffle_prng_state % candidates.size());
        pending_shuffle_next_pos = candidates[pick_idx];
        return pending_shuffle_next_pos;
    }

    if (active_queue_pos + 1 < q_size) {
        return active_queue_pos + 1;
    }
    if (repeat_mode == RepeatMode::All) {
        return 0;
    }
    return -1;
}

void UiState::sync_standard_next_track_preload() {
    if (!audio_engine) return;
    audio_engine->set_gapless_enabled(gapless_playback);
    audio_engine->set_standard_crossfade_sec(standard_crossfade_sec);

    if (autodj_enabled || playback_status != PlaybackStatus::Playing) {
        return;
    }

    // Standard continuity requires either Gapless Playback OR Standard Queue Crossfade > 0
    const bool continuity_active = gapless_playback || (standard_crossfade_sec > 0.05f);
    if (!continuity_active) {
        if (preloaded_next_queue_pos != -1 || !preloaded_next_filepath.empty()) {
            invalidate_standard_next_preload();
        }
        return;
    }

    if (audio_engine->is_standard_crossfade_active()) {
        return;
    }

    const double dur = audio_engine->track_duration_sec();
    const double rem = dur - elapsed_sec;
    const double preload_window = std::max(15.0, static_cast<double>(standard_crossfade_sec) + 6.0);
    if (dur <= 0.0 || rem > preload_window) {
        return;
    }

    int target_qpos = -1;
    const UiTrack* target_track = nullptr;

    if (has_cached_active_track) {
        if (repeat_mode == RepeatMode::One && !cached_active_track.filepath.empty()) {
            target_qpos  = -2;
            target_track = &cached_active_track;
        }
    } else {
        target_qpos = peek_next_queue_pos();
        if (target_qpos >= 0 && target_qpos < static_cast<int>(queue_track_indices.size())) {
            int tidx = queue_track_indices[target_qpos];
            if (tidx >= 0 && tidx < static_cast<int>(all_tracks.size())) {
                target_track = &all_tracks[tidx];
            }
        }
    }

    if (!target_track || target_track->filepath.empty()) {
        if (preloaded_next_queue_pos != -1 || !preloaded_next_filepath.empty()) {
            invalidate_standard_next_preload();
        }
        return;
    }

    if (preloaded_next_queue_pos == target_qpos &&
        preloaded_next_filepath == target_track->filepath) {
        return;
    }

    const bool prefer_album = !shuffle_enabled;
    const float next_rg_db  = target_track->effective_replaygain_db(prefer_album);
    if (audio_engine->preload_next_queue_track(target_track->filepath, next_rg_db)) {
        preloaded_next_queue_pos = target_qpos;
        preloaded_next_filepath  = target_track->filepath;
    }
}

void UiState::record_shuffle_visit(int queue_pos) {
    if (queue_pos < 0 || queue_pos >= static_cast<int>(queue_track_indices.size())) {
        return;
    }
    if (!shuffle_history.empty() &&
        shuffle_history_cursor >= 0 &&
        shuffle_history_cursor < static_cast<int>(shuffle_history.size()) &&
        shuffle_history[shuffle_history_cursor] == queue_pos) {
        return;
    }
    // Truncate forward history if user manually picked a track after stepping back
    if (shuffle_history_cursor >= 0 &&
        shuffle_history_cursor + 1 < static_cast<int>(shuffle_history.size())) {
        shuffle_history.erase(shuffle_history.begin() + shuffle_history_cursor + 1, shuffle_history.end());
    }
    shuffle_history.push_back(queue_pos);
    shuffle_history_cursor = static_cast<int>(shuffle_history.size()) - 1;
}

void UiState::load_active_queue_track(bool auto_play) {
    // Switching to an active queue track replaces any previously cached removed track
    has_cached_active_track = false;
    if (!queue_track_indices.empty()) {
        active_queue_pos = std::clamp(active_queue_pos, 0, static_cast<int>(queue_track_indices.size()) - 1);
    }

    const UiTrack* cur = current_track();
    if (!cur) {
        playback_status = PlaybackStatus::Stopped;
        elapsed_sec = 0.0;
        marquee_scroll_sec = 0.0;
        cover_art_rgba.clear();
        cover_art_width = 0;
        cover_art_height = 0;
        cover_art_uri.clear();
        cover_art_dirty = true;
        if (audio_engine) audio_engine->stop();
        return;
    }

    elapsed_sec = 0.0;
    marquee_scroll_sec = 0.0;
    seek_bar_dragging = false;
    seek_preview_sec = 0.0f;
    autodj_prefetch_triggered = false;
    autodj_loaded_deck_b_id   = 0;
    preloaded_next_queue_pos  = -1;
    preloaded_next_filepath.clear();
    pending_shuffle_next_pos  = -1;

    if (!queue_track_indices.empty()) {
        int qpos = std::clamp(active_queue_pos, 0, static_cast<int>(queue_track_indices.size()) - 1);
        int tidx = std::clamp(queue_track_indices[qpos], 0, std::max(0, static_cast<int>(all_tracks.size()) - 1));
        if (all_tracks[tidx].in_library) {
            autodj_deck_a_track = tidx;
        }
    }

    if (audio_engine) {
        const bool prefer_album = (!shuffle_enabled && !autodj_enabled);
        audio_engine->set_gapless_enabled(gapless_playback);
        audio_engine->set_standard_crossfade_sec(standard_crossfade_sec);
        audio_engine->set_replaygain_enabled(replaygain_enabled);
        audio_engine->set_deck_a_replaygain_db(cur->effective_replaygain_db(prefer_album));

        if (!audio_engine->load_track(cur->filepath, cur->bpm, cur->camelot_key, cur->duration_sec, auto_play)) {
            playback_status = PlaybackStatus::Stopped;
            playback_error_msg = audio_engine->last_error();
            if (playback_error_msg.empty()) {
                playback_error_msg = "Track is incompatible or could not be decoded: " + cur->filepath;
            }
            library_status_msg = playback_error_msg;
            show_playback_error_modal = true;
            return;
        }

        if (cur->in_library && cur->track_id != 0) {
            const PlannerTrackNode* pn_a = autodj_planner.find_node(cur->track_id);
            if (pn_a) {
                audio_engine->set_deck_a_beat_grid(pn_a->nominal_bpm, pn_a->beat_timestamps, pn_a->is_downbeat);
            }
        }

        AudioStreamInfo sinfo = audio_engine->active_stream_info();
        UiTrack* mut_cur = current_track_mut();
        if (mut_cur) {
            mut_cur->sample_rate_hz = sinfo.sample_rate_hz;
            mut_cur->channels       = sinfo.channels;
            mut_cur->bitrate_kbps   = sinfo.bitrate_kbps;
            if (sinfo.duration_sec > 0.1) {
                mut_cur->duration_sec = sinfo.duration_sec;
            }
        }

        if (cur->in_library && cur->track_id != 0 && autodj_pool_status.ready) {
            compute_autodj_next_plan(false, !autodj_enabled);
        }
    } else if (cur->in_library && cur->track_id != 0 && autodj_pool_status.ready) {
        compute_autodj_next_plan(false, !autodj_enabled);
    }

    playback_status = auto_play ? PlaybackStatus::Playing : PlaybackStatus::Paused;
    record_shuffle_visit(active_queue_pos);

    // Extract embedded or folder cover art via TagLib + stb_image & resolve MPRIS2 artUrl
    LibraryScanner::extract_cover_art_rgba(
        cur->filepath, cover_art_width, cover_art_height, cover_art_rgba, &cover_art_uri);
    cover_art_dirty = true;

    // Record play in SQLite play_history (tracked library files only)
    if (auto_play && db_manager && cur->in_library && cur->track_id != 0) {
        db_manager->record_play_history(cur->track_id, autodj_enabled);
        if (UiTrack* mut_cur = current_track_mut()) {
            mut_cur->play_count++;
            mut_cur->last_played_at = static_cast<int64_t>(std::time(nullptr));
        }
        history_records = db_manager->load_play_history(200);
    }
}

void UiState::transport_play() {
    if (has_cached_active_track && playback_status != PlaybackStatus::Stopped) {
        playback_status = PlaybackStatus::Playing;
        if (audio_engine) {
            audio_engine->set_playing(true);
        }
        return;
    }
    if (queue_track_indices.empty()) {
        // If queue is empty but library has tracks, enqueue selected or first track
        if (!filtered_track_indices.empty()) {
            int row = std::clamp(selected_library_row, 0, static_cast<int>(filtered_track_indices.size()) - 1);
            queue_track_indices.push_back(filtered_track_indices[row]);
            selected_queue_mask.assign(1, 1);
            active_queue_pos = 0;
            selected_queue_pos = 0;
            last_clicked_queue_pos = 0;
            reset_shuffle_history();
            rebuild_autodj_planner_pool();
            load_active_queue_track(true);
        }
        return;
    }
    if (playback_status == PlaybackStatus::Stopped) {
        load_active_queue_track(true);
        return;
    }
    playback_status = PlaybackStatus::Playing;
    if (audio_engine) {
        audio_engine->set_playing(true);
    }
}

void UiState::transport_pause_toggle() {
    if (playback_status == PlaybackStatus::Paused) {
        playback_status = PlaybackStatus::Playing;
        if (audio_engine) audio_engine->set_playing(true);
    } else if (playback_status == PlaybackStatus::Playing) {
        playback_status = PlaybackStatus::Paused;
        if (audio_engine) audio_engine->set_playing(false);
    }
}

void UiState::transport_play_pause_toggle() {
    if (playback_status == PlaybackStatus::Playing) {
        playback_status = PlaybackStatus::Paused;
        if (audio_engine) audio_engine->set_playing(false);
    } else if (playback_status == PlaybackStatus::Paused) {
        playback_status = PlaybackStatus::Playing;
        if (audio_engine) audio_engine->set_playing(true);
    } else {
        transport_play();
    }
}

void UiState::transport_stop() {
    playback_status = PlaybackStatus::Stopped;
    has_cached_active_track = false;
    if (!queue_track_indices.empty() && active_queue_pos < 0) {
        active_queue_pos = 0;
    }
    elapsed_sec = 0.0;
    marquee_scroll_sec = 0.0;
    seek_bar_dragging = false;
    seek_preview_sec = 0.0f;
    preloaded_next_queue_pos = -1;
    preloaded_next_filepath.clear();
    pending_shuffle_next_pos = -1;
    if (audio_engine) {
        audio_engine->stop();
    }
}

void UiState::transport_prev() {
    if (elapsed_sec > 4.0 && (has_cached_active_track || !queue_track_indices.empty())) {
        transport_seek(0.0);
        return;
    }
    if (queue_track_indices.empty()) {
        if (has_cached_active_track) {
            transport_seek(0.0);
        }
        return;
    }
    if (has_cached_active_track) {
        const bool was_playing = (playback_status == PlaybackStatus::Playing);
        has_cached_active_track = false;
        active_queue_pos = 0;
        select_queue_pos(active_queue_pos, false, false);
        load_active_queue_track(was_playing);
        return;
    }

    // If Shuffle is enabled and we have visited previous tracks in shuffle_history, step back through them
    if (shuffle_enabled && shuffle_history_cursor > 0 &&
        shuffle_history_cursor < static_cast<int>(shuffle_history.size())) {
        shuffle_history_cursor--;
        int prev_pos = shuffle_history[shuffle_history_cursor];
        if (prev_pos >= 0 && prev_pos < static_cast<int>(queue_track_indices.size())) {
            active_queue_pos   = prev_pos;
            select_queue_pos(active_queue_pos, false, false);
            load_active_queue_track(playback_status == PlaybackStatus::Playing);
            return;
        }
    }

    if (active_queue_pos > 0) {
        active_queue_pos--;
    } else if (repeat_mode == RepeatMode::All) {
        active_queue_pos = static_cast<int>(queue_track_indices.size()) - 1;
    }
    select_queue_pos(active_queue_pos, false, false);
    load_active_queue_track(playback_status == PlaybackStatus::Playing);
}

void UiState::transport_next() {
    // Phase 11 AutoDJ Out-Cue Skip: instead of hard-cutting, seek Deck A cleanly to its
    // scheduled out_cue and engage the planned T1-T4 transition into Deck B immediately.
    if (autodj_enabled && autodj_pool_status.ready && audio_engine &&
        !has_cached_active_track && playback_status != PlaybackStatus::Stopped) {
        if (!autodj_telemetry.transition_active &&
            (!autodj_planner.last_plan().valid || autodj_loaded_deck_b_id == 0 || !autodj_prefetch_triggered)) {
            compute_autodj_next_plan(false, false);
        }
        if (audio_engine->skip_to_autodj_out_cue()) {
            playback_status            = PlaybackStatus::Playing;
            elapsed_sec                = audio_engine->playback_pos_sec();
            autodj_telemetry           = audio_engine->autodj_telemetry();
            autodj_transition_active   = autodj_telemetry.transition_active;
            autodj_transition_progress = autodj_telemetry.transition_progress;
            autodj_active_template     = autodj_telemetry.active_template;
            return;
        }
    }

    if (queue_track_indices.empty()) {
        if (has_cached_active_track) {
            transport_stop();
        }
        return;
    }
    if (has_cached_active_track) {
        const bool was_playing = (playback_status == PlaybackStatus::Playing);
        has_cached_active_track = false;
        active_queue_pos = 0;
        select_queue_pos(active_queue_pos, false, false);
        load_active_queue_track(was_playing);
        return;
    }

    if (shuffle_enabled && queue_track_indices.size() > 1) {
        // Ensure current track is in shuffle_history
        if (shuffle_history.empty()) {
            record_shuffle_visit(active_queue_pos);
        }

        // 1. If we previously stepped backward with Prev, replay forward through shuffle_history
        if (shuffle_history_cursor >= 0 &&
            shuffle_history_cursor + 1 < static_cast<int>(shuffle_history.size())) {
            shuffle_history_cursor++;
            pending_shuffle_next_pos = -1;
            int next_pos = shuffle_history[shuffle_history_cursor];
            if (next_pos >= 0 && next_pos < static_cast<int>(queue_track_indices.size())) {
                active_queue_pos = next_pos;
                select_queue_pos(active_queue_pos, false, false);
                load_active_queue_track(playback_status == PlaybackStatus::Playing);
                return;
            }
        }

        // 2. Consume pre-selected next shuffle pos if available (keeps Gapless/Crossfade & Next aligned)
        const int q_size = static_cast<int>(queue_track_indices.size());
        if (pending_shuffle_next_pos >= 0 &&
            pending_shuffle_next_pos < q_size &&
            pending_shuffle_next_pos != active_queue_pos) {
            active_queue_pos = pending_shuffle_next_pos;
            pending_shuffle_next_pos = -1;
            record_shuffle_visit(active_queue_pos);
        } else {
            // Otherwise pick an unvisited track from the current cycle (or any track != active_queue_pos)
            std::vector<int> candidates;
            candidates.reserve(q_size);

            // Look at the last (q_size - 1) entries in shuffle_history to avoid repeating tracks prematurely
            std::set<int> recent;
            int lookback = std::min(static_cast<int>(shuffle_history.size()), q_size - 1);
            for (int i = static_cast<int>(shuffle_history.size()) - lookback;
                 i < static_cast<int>(shuffle_history.size()); ++i) {
                recent.insert(shuffle_history[i]);
            }

            for (int pos = 0; pos < q_size; ++pos) {
                if (pos != active_queue_pos && recent.count(pos) == 0) {
                    candidates.push_back(pos);
                }
            }
            if (candidates.empty()) {
                for (int pos = 0; pos < q_size; ++pos) {
                    if (pos != active_queue_pos) candidates.push_back(pos);
                }
            }

            shuffle_prng_state = shuffle_prng_state * 1664525U + 1013904223U;
            int pick_idx = static_cast<int>(shuffle_prng_state % candidates.size());
            active_queue_pos = candidates[pick_idx];
            pending_shuffle_next_pos = -1;
            record_shuffle_visit(active_queue_pos);
        }
    } else if (active_queue_pos + 1 < static_cast<int>(queue_track_indices.size())) {
        active_queue_pos++;
    } else if (repeat_mode == RepeatMode::All) {
        active_queue_pos = 0;
    } else {
        transport_stop();
        return;
    }

    select_queue_pos(active_queue_pos, false, false);
    load_active_queue_track(playback_status == PlaybackStatus::Playing);
}

void UiState::transport_seek(double sec) {
    const UiTrack* cur = current_track();
    double max_dur = cur ? cur->duration_sec : 240.0;
    elapsed_sec = std::clamp(sec, 0.0, std::max(1.0, max_dur));
    if (audio_engine) {
        audio_engine->seek(elapsed_sec);
    }
    if (mpris_service) {
        xcm_mpris_emit_seeked(mpris_service, static_cast<int64_t>(elapsed_sec * 1e6));
    }
}

void UiState::sync_active_replaygain() {
    if (!audio_engine) return;
    audio_engine->set_replaygain_enabled(replaygain_enabled);
    const UiTrack* cur = current_track();
    if (cur) {
        const bool prefer_album = (!shuffle_enabled && !autodj_enabled);
        audio_engine->set_deck_a_replaygain_db(cur->effective_replaygain_db(prefer_album));
    } else {
        audio_engine->set_deck_a_replaygain_db(0.0f);
    }
}

int UiState::enqueue_external_file(const std::string& filepath, bool play_now) {
    DbTrackRecord rec;
    std::string err_msg;
    if (!LibraryScanner::scan_single_file(filepath, rec, &err_msg)) {
        if (play_now) {
            playback_error_msg = err_msg.empty()
                                     ? ("Cannot play incompatible or corrupted file: " + filepath)
                                     : err_msg;
            library_status_msg        = playback_error_msg;
            show_playback_error_modal = true;
        }
        return -1;
    }

    // Check if track already exists in all_tracks (tracked or untracked)
    int found_idx = -1;
    for (int i = 0; i < static_cast<int>(all_tracks.size()); ++i) {
        if (all_tracks[i].filepath == rec.filepath ||
            (all_tracks[i].in_library && all_tracks[i].track_id != 0 && all_tracks[i].track_id == rec.track_id)) {
            found_idx = i;
            break;
        }
    }

    bool library_changed = false;
    if (found_idx >= 0) {
        // Refresh tracked track from DB if tracked (preserves DB overrides!)
        if (all_tracks[found_idx].in_library && db_manager && all_tracks[found_idx].track_id != 0) {
            DbTrackRecord db_rec;
            if (db_manager->load_track_by_id(all_tracks[found_idx].track_id, db_rec)) {
                all_tracks[found_idx] = db_record_to_ui_track(db_rec, true);
            }
        } else if (!all_tracks[found_idx].in_library) {
            rec.track_id = 0;
            all_tracks[found_idx] = db_record_to_ui_track(rec, false);
        }
    } else {
        // Determine whether this file belongs to a watched library folder
        const bool tracked = is_path_in_watched_folders(rec.filepath);
        if (tracked && db_manager) {
            db_manager->upsert_track(rec);
            uint64_t persisted_tid = rec.track_id;
            db_manager->has_track_by_filepath(rec.filepath, &persisted_tid);
            DbTrackRecord db_rec;
            if (db_manager->load_track_by_id(persisted_tid, db_rec)) {
                rec = std::move(db_rec);
            }
            found_idx = static_cast<int>(all_tracks.size());
            all_tracks.push_back(db_record_to_ui_track(rec, true));
            library_changed = true;
        } else {
            // External / untracked file: never insert into xcmusic.db tracks!
            rec.track_id = 0;
            found_idx = static_cast<int>(all_tracks.size());
            all_tracks.push_back(db_record_to_ui_track(rec, false));
        }
    }

    queue_track_indices.push_back(found_idx);
    sync_queue_selection_size();
    const int new_qpos = static_cast<int>(queue_track_indices.size()) - 1;

    if (library_changed) {
        rebuild_library_filters();
    }
    rebuild_autodj_planner_pool();

    if (play_now) {
        active_queue_pos = new_qpos;
        select_queue_pos(new_qpos, false, false);
        load_active_queue_track(true);
    }
    return found_idx;
}

void UiState::play_external_file(const std::string& filepath) {
    enqueue_external_file(filepath, true);
}

size_t UiState::add_files_to_queue(const std::vector<std::string>& filepaths) {
    size_t added = 0;
    size_t skipped = 0;
    for (const auto& fp : filepaths) {
        if (fp.empty()) continue;
        if (enqueue_external_file(fp, false) >= 0) {
            added++;
        } else {
            skipped++;
        }
    }
    if (added > 0) {
        char buf[160];
        if (skipped > 0) {
            std::snprintf(buf, sizeof(buf), "Added %zu file(s) to queue (%zu unsupported/skipped).", added, skipped);
        } else {
            std::snprintf(buf, sizeof(buf), "Added %zu file(s) to queue.", added);
        }
        library_status_msg = buf;
    } else if (skipped > 0) {
        library_status_msg = "No supported audio files were added to queue.";
    }
    return added;
}

size_t UiState::add_directory_to_queue(const std::string& dir_path) {
    if (dir_path.empty()) return 0;
    namespace fs = std::filesystem;
    std::error_code ec;
    if (!fs::exists(dir_path, ec) || !fs::is_directory(dir_path, ec)) {
        library_status_msg = "Directory does not exist: " + dir_path;
        return 0;
    }

    std::vector<std::string> candidate_files;
    for (const auto& entry : fs::recursive_directory_iterator(
             dir_path, fs::directory_options::skip_permission_denied, ec)) {
        if (ec) {
            ec.clear();
            continue;
        }
        if (!entry.is_regular_file(ec)) continue;
        std::string p = entry.path().string();
        if (LibraryScanner::is_supported_audio_file(p)) {
            candidate_files.push_back(std::move(p));
        }
    }
    std::sort(candidate_files.begin(), candidate_files.end(),
              [](const std::string& a, const std::string& b) {
                  return compare_case_insensitive(a, b) < 0;
              });

    size_t added = add_files_to_queue(candidate_files);
    if (added > 0) {
        char buf[192];
        std::snprintf(buf, sizeof(buf), "Added %zu track(s) from directory to queue.", added);
        library_status_msg = buf;
    }
    return added;
}

// =============================================================================
// Active Queue Multi-Selection, Cached Playback & Queue Operations (Phase 8)
// =============================================================================
void UiState::sync_queue_selection_size() {
    if (selected_queue_mask.size() != queue_track_indices.size()) {
        selected_queue_mask.resize(queue_track_indices.size(), 0);
    }
    if (queue_track_indices.empty()) {
        selected_queue_pos     = 0;
        last_clicked_queue_pos = 0;
    } else {
        int max_pos = static_cast<int>(queue_track_indices.size()) - 1;
        selected_queue_pos     = std::clamp(selected_queue_pos, 0, max_pos);
        last_clicked_queue_pos = std::clamp(last_clicked_queue_pos, 0, max_pos);
    }
}

bool UiState::is_queue_pos_selected(int qpos) const {
    if (qpos < 0 || qpos >= static_cast<int>(queue_track_indices.size())) return false;
    if (qpos < static_cast<int>(selected_queue_mask.size())) {
        return selected_queue_mask[qpos] != 0;
    }
    return selected_queue_pos == qpos;
}

void UiState::select_queue_pos(int qpos, bool ctrl_held, bool shift_held) {
    const int n = static_cast<int>(queue_track_indices.size());
    if (qpos < 0 || qpos >= n) return;
    if (static_cast<int>(selected_queue_mask.size()) != n) {
        selected_queue_mask.assign(static_cast<size_t>(n), 0);
    }

    if (shift_held) {
        int anchor = std::clamp(last_clicked_queue_pos, 0, n - 1);
        if (!ctrl_held) {
            std::fill(selected_queue_mask.begin(), selected_queue_mask.end(), 0);
        }
        int lo = std::min(anchor, qpos);
        int hi = std::max(anchor, qpos);
        for (int p = lo; p <= hi; ++p) {
            selected_queue_mask[p] = 1;
        }
        selected_queue_pos = qpos;
    } else if (ctrl_held) {
        selected_queue_mask[qpos] = (selected_queue_mask[qpos] == 0) ? 1 : 0;
        last_clicked_queue_pos    = qpos;
        selected_queue_pos        = qpos;
    } else {
        std::fill(selected_queue_mask.begin(), selected_queue_mask.end(), 0);
        selected_queue_mask[qpos] = 1;
        last_clicked_queue_pos    = qpos;
        selected_queue_pos        = qpos;
    }
}

void UiState::queue_select_all() {
    selected_queue_mask.assign(queue_track_indices.size(), 1);
    if (!queue_track_indices.empty()) {
        selected_queue_pos = std::clamp(selected_queue_pos, 0, static_cast<int>(queue_track_indices.size()) - 1);
    }
}

void UiState::queue_select_none() {
    selected_queue_mask.assign(queue_track_indices.size(), 0);
}

void UiState::queue_invert_selection() {
    sync_queue_selection_size();
    for (uint8_t& v : selected_queue_mask) {
        v = (v == 0) ? 1 : 0;
    }
    for (int i = 0; i < static_cast<int>(selected_queue_mask.size()); ++i) {
        if (selected_queue_mask[i] != 0) {
            selected_queue_pos = i;
            break;
        }
    }
}

std::vector<int> UiState::get_selected_queue_positions() const {
    std::vector<int> out;
    const int n = static_cast<int>(queue_track_indices.size());
    if (static_cast<int>(selected_queue_mask.size()) == n) {
        for (int i = 0; i < n; ++i) {
            if (selected_queue_mask[i] != 0) {
                out.push_back(i);
            }
        }
    }
    return out;
}

std::vector<int> UiState::get_selected_queue_track_indices() const {
    std::vector<int> out;
    auto positions = get_selected_queue_positions();
    out.reserve(positions.size());
    for (int qpos : positions) {
        if (qpos >= 0 && qpos < static_cast<int>(queue_track_indices.size())) {
            int tidx = queue_track_indices[qpos];
            if (tidx >= 0 && tidx < static_cast<int>(all_tracks.size())) {
                out.push_back(tidx);
            }
        }
    }
    return out;
}

void UiState::cache_active_track_if_playing() {
    if (has_cached_active_track) return;
    if (playback_status == PlaybackStatus::Playing || playback_status == PlaybackStatus::Paused) {
        if (const UiTrack* cur = current_track()) {
            cached_active_track     = *cur;
            has_cached_active_track = true;
            active_queue_pos        = -1;
        }
    }
}

void UiState::queue_clear() {
    cache_active_track_if_playing();
    queue_track_indices.clear();
    selected_queue_mask.clear();
    active_queue_pos       = has_cached_active_track ? -1 : 0;
    selected_queue_pos     = 0;
    last_clicked_queue_pos = 0;
    reset_shuffle_history();
    rebuild_autodj_planner_pool();
}

int UiState::queue_remove_positions(const std::vector<int>& positions_to_remove) {
    const int n = static_cast<int>(queue_track_indices.size());
    if (n == 0 || positions_to_remove.empty()) return 0;
    sync_queue_selection_size();

    std::vector<uint8_t> remove_flag(static_cast<size_t>(n), 0);
    int to_remove_cnt = 0;
    int first_removed = n;
    for (int p : positions_to_remove) {
        if (p >= 0 && p < n && remove_flag[p] == 0) {
            remove_flag[p] = 1;
            to_remove_cnt++;
            if (p < first_removed) first_removed = p;
        }
    }
    if (to_remove_cnt == 0) return 0;

    // If currently playing/paused track is being removed, keep it cached so playback finishes cleanly to EOF
    if (!has_cached_active_track &&
        active_queue_pos >= 0 && active_queue_pos < n &&
        remove_flag[active_queue_pos] != 0) {
        cache_active_track_if_playing();
    }

    std::vector<int>     new_queue;
    std::vector<uint8_t> new_mask;
    new_queue.reserve(static_cast<size_t>(n - to_remove_cnt));
    new_mask.reserve(static_cast<size_t>(n - to_remove_cnt));

    int new_active_pos = has_cached_active_track ? -1 : -1;
    int new_sel_pos    = -1;
    int new_anchor_pos = -1;

    for (int i = 0; i < n; ++i) {
        if (remove_flag[i] != 0) continue;
        int new_idx = static_cast<int>(new_queue.size());
        if (!has_cached_active_track && i == active_queue_pos) {
            new_active_pos = new_idx;
        }
        if (i == selected_queue_pos) {
            new_sel_pos = new_idx;
        }
        if (i == last_clicked_queue_pos) {
            new_anchor_pos = new_idx;
        }
        new_queue.push_back(queue_track_indices[i]);
        new_mask.push_back(selected_queue_mask[i]);
    }

    queue_track_indices = std::move(new_queue);
    selected_queue_mask = std::move(new_mask);

    const int new_n = static_cast<int>(queue_track_indices.size());
    if (has_cached_active_track) {
        active_queue_pos = -1;
    } else if (new_active_pos >= 0) {
        active_queue_pos = new_active_pos;
    } else if (new_n > 0) {
        active_queue_pos = std::clamp(first_removed, 0, new_n - 1);
    } else {
        active_queue_pos = 0;
    }

    if (new_n == 0) {
        selected_queue_pos     = 0;
        last_clicked_queue_pos = 0;
    } else {
        selected_queue_pos     = (new_sel_pos >= 0) ? new_sel_pos : std::clamp(first_removed, 0, new_n - 1);
        last_clicked_queue_pos = (new_anchor_pos >= 0) ? new_anchor_pos : selected_queue_pos;
    }

    reset_shuffle_history();
    rebuild_autodj_planner_pool();
    return to_remove_cnt;
}

int UiState::queue_remove_selected() {
    auto sel = get_selected_queue_positions();
    if (sel.empty()) return 0;
    int removed = queue_remove_positions(sel);
    if (removed > 0) {
        char buf[96];
        std::snprintf(buf, sizeof(buf), "Removed %d item(s) from queue.", removed);
        library_status_msg = buf;
    }
    return removed;
}

int UiState::queue_crop_selection() {
    const int n = static_cast<int>(queue_track_indices.size());
    if (n == 0) return 0;
    sync_queue_selection_size();

    bool any_selected = false;
    for (uint8_t v : selected_queue_mask) {
        if (v != 0) { any_selected = true; break; }
    }
    if (!any_selected) return 0;

    std::vector<int> to_remove;
    to_remove.reserve(static_cast<size_t>(n));
    for (int i = 0; i < n; ++i) {
        if (selected_queue_mask[i] == 0) {
            to_remove.push_back(i);
        }
    }
    int removed = queue_remove_positions(to_remove);
    if (removed > 0) {
        char buf[96];
        std::snprintf(buf, sizeof(buf), "Cropped queue to %zu selected item(s).", queue_track_indices.size());
        library_status_msg = buf;
    }
    return removed;
}

int UiState::queue_remove_missing_items() {
    std::vector<int> missing_pos;
    std::error_code ec;
    for (int i = 0; i < static_cast<int>(queue_track_indices.size()); ++i) {
        int tidx = queue_track_indices[i];
        if (tidx < 0 || tidx >= static_cast<int>(all_tracks.size())) {
            missing_pos.push_back(i);
            continue;
        }
        const std::string& fp = all_tracks[tidx].filepath;
        if (fp.empty() || !std::filesystem::exists(fp, ec)) {
            missing_pos.push_back(i);
        }
    }
    int removed = queue_remove_positions(missing_pos);
    char buf[96];
    std::snprintf(buf, sizeof(buf), "Removed %d missing item(s) from queue.", removed);
    library_status_msg = buf;
    return removed;
}

int UiState::queue_remove_duplicates() {
    const int n = static_cast<int>(queue_track_indices.size());
    if (n <= 1) return 0;
    sync_queue_selection_size();

    // Map unique key (filepath) -> first surviving queue position
    std::unordered_map<std::string, int> first_seen_old_pos;
    first_seen_old_pos.reserve(static_cast<size_t>(n));
    std::vector<int> dup_positions;

    for (int i = 0; i < n; ++i) {
        int tidx = queue_track_indices[i];
        std::string key;
        if (tidx >= 0 && tidx < static_cast<int>(all_tracks.size())) {
            key = all_tracks[tidx].filepath;
        } else {
            key = "__invalid_" + std::to_string(tidx);
        }
        auto it = first_seen_old_pos.find(key);
        if (it == first_seen_old_pos.end()) {
            first_seen_old_pos.emplace(std::move(key), i);
        } else {
            // If the active playing item is a duplicate, keep it attached to the surviving first occurrence!
            if (!has_cached_active_track && i == active_queue_pos) {
                active_queue_pos = it->second;
            }
            if (selected_queue_mask[i] != 0) {
                selected_queue_mask[it->second] = 1;
            }
            dup_positions.push_back(i);
        }
    }

    int removed = queue_remove_positions(dup_positions);
    char buf[96];
    std::snprintf(buf, sizeof(buf), "Removed %d duplicate entry(ies) from queue.", removed);
    library_status_msg = buf;
    return removed;
}

void UiState::queue_sort(QueueSortMode mode) {
    const int n = static_cast<int>(queue_track_indices.size());
    if (n <= 1) return;
    sync_queue_selection_size();

    struct QItem {
        int     old_pos  = 0;
        int     tidx     = 0;
        uint8_t selected = 0;
    };
    std::vector<QItem> items;
    items.reserve(static_cast<size_t>(n));
    for (int i = 0; i < n; ++i) {
        items.push_back(QItem{i, queue_track_indices[i], selected_queue_mask[i]});
    }

    switch (mode) {
        case QueueSortMode::ByTitle:
            std::stable_sort(items.begin(), items.end(), [&](const QItem& a, const QItem& b) {
                const UiTrack& ta = all_tracks[a.tidx];
                const UiTrack& tb = all_tracks[b.tidx];
                int c = compare_case_insensitive(ta.title, tb.title);
                if (c != 0) return c < 0;
                c = compare_case_insensitive(ta.artist, tb.artist);
                if (c != 0) return c < 0;
                return compare_case_insensitive(ta.filepath, tb.filepath) < 0;
            });
            break;
        case QueueSortMode::ByFilename:
            std::stable_sort(items.begin(), items.end(), [&](const QItem& a, const QItem& b) {
                const UiTrack& ta = all_tracks[a.tidx];
                const UiTrack& tb = all_tracks[b.tidx];
                int c = compare_case_insensitive(ta.filename, tb.filename);
                if (c != 0) return c < 0;
                return compare_case_insensitive(ta.filepath, tb.filepath) < 0;
            });
            break;
        case QueueSortMode::ByPathAndFilename:
            std::stable_sort(items.begin(), items.end(), [&](const QItem& a, const QItem& b) {
                const UiTrack& ta = all_tracks[a.tidx];
                const UiTrack& tb = all_tracks[b.tidx];
                return compare_case_insensitive(ta.filepath, tb.filepath) < 0;
            });
            break;
        case QueueSortMode::Reverse:
            std::reverse(items.begin(), items.end());
            break;
        case QueueSortMode::Randomize: {
            std::random_device rd;
            uint32_t seed = rd() ^ shuffle_prng_state ^ static_cast<uint32_t>(std::time(nullptr));
            shuffle_prng_state = shuffle_prng_state * 1664525U + 1013904223U;
            std::mt19937 rng(seed);
            std::shuffle(items.begin(), items.end(), rng);
            break;
        }
    }

    int prev_active = active_queue_pos;
    int prev_sel    = selected_queue_pos;
    int prev_anchor = last_clicked_queue_pos;

    for (int i = 0; i < n; ++i) {
        queue_track_indices[i] = items[i].tidx;
        selected_queue_mask[i] = items[i].selected;
        if (!has_cached_active_track && items[i].old_pos == prev_active) {
            active_queue_pos = i;
        }
        if (items[i].old_pos == prev_sel) {
            selected_queue_pos = i;
        }
        if (items[i].old_pos == prev_anchor) {
            last_clicked_queue_pos = i;
        }
    }

    reset_shuffle_history();
    rebuild_autodj_planner_pool();
}

void UiState::queue_play_tracks(const std::vector<int>& track_indices) {
    if (track_indices.empty()) return;
    queue_track_indices.clear();
    queue_track_indices.reserve(track_indices.size());
    for (int tidx : track_indices) {
        if (tidx >= 0 && tidx < static_cast<int>(all_tracks.size())) {
            queue_track_indices.push_back(tidx);
        }
    }
    if (queue_track_indices.empty()) return;
    has_cached_active_track = false;
    active_queue_pos        = 0;
    selected_queue_pos      = 0;
    last_clicked_queue_pos  = 0;
    selected_queue_mask.assign(queue_track_indices.size(), 0);
    selected_queue_mask[0]  = 1;
    reset_shuffle_history();
    rebuild_autodj_planner_pool();
    load_active_queue_track(true);
}

void UiState::queue_jump_to(int qpos) {
    if (qpos < 0 || qpos >= static_cast<int>(queue_track_indices.size())) return;
    has_cached_active_track = false;
    active_queue_pos        = qpos;
    select_queue_pos(qpos, false, false);
    load_active_queue_track(true);
}

void UiState::queue_enqueue_tracks(const std::vector<int>& track_indices) {
    bool added = false;
    for (int tidx : track_indices) {
        if (tidx >= 0 && tidx < static_cast<int>(all_tracks.size())) {
            queue_track_indices.push_back(tidx);
            added = true;
        }
    }
    if (added) {
        sync_queue_selection_size();
        rebuild_autodj_planner_pool();
    }
}

void UiState::open_change_path_modal(int qpos) {
    if (qpos < 0 || qpos >= static_cast<int>(queue_track_indices.size())) return;
    int tidx = queue_track_indices[qpos];
    if (tidx < 0 || tidx >= static_cast<int>(all_tracks.size())) return;

    change_path_modal.queue_pos      = qpos;
    change_path_modal.current_path   = all_tracks[tidx].filepath;
    std::snprintf(change_path_modal.new_path, sizeof(change_path_modal.new_path),
                  "%s", all_tracks[tidx].filepath.c_str());
    change_path_modal.error_msg.clear();
    change_path_modal.open_requested = true;
}

bool UiState::queue_change_entry_path(int qpos, const std::string& new_path, std::string* out_error) {
    if (qpos < 0 || qpos >= static_cast<int>(queue_track_indices.size())) {
        if (out_error) *out_error = "Invalid queue entry index.";
        return false;
    }

    std::string trimmed = trim_str(new_path);
    if (trimmed.empty()) {
        if (out_error) *out_error = "New file path cannot be empty.";
        return false;
    }

    namespace fs = std::filesystem;
    std::error_code ec;
    std::string resolved = trimmed;
    bool file_exists = fs::exists(trimmed, ec) && fs::is_regular_file(trimmed, ec);
    if (file_exists) {
        fs::path canon = fs::weakly_canonical(trimmed, ec);
        if (!ec) resolved = canon.string();
    }

    // Updates ONLY the local active queue entry — NEVER writes to xcmusic.db!
    int target_idx = -1;

    if (file_exists) {
        DbTrackRecord rec;
        std::string scan_err;
        if (!LibraryScanner::scan_single_file(resolved, rec, &scan_err)) {
            if (out_error) {
                *out_error = scan_err.empty()
                                 ? ("Unsupported or unreadable audio file: " + resolved)
                                 : scan_err;
            }
            return false;
        }
        // Check if this path already exists in all_tracks (tracked or ephemeral)
        for (int i = 0; i < static_cast<int>(all_tracks.size()); ++i) {
            if (all_tracks[i].filepath == rec.filepath) {
                target_idx = i;
                break;
            }
        }
        if (target_idx < 0) {
            // Create local ephemeral UiTrack without inserting into SQLite DB
            rec.track_id = 0;
            target_idx = static_cast<int>(all_tracks.size());
            all_tracks.push_back(db_record_to_ui_track(rec, false));
        }
    } else {
        // File not currently present on disk: point local queue entry to placeholder ephemeral track
        target_idx = static_cast<int>(all_tracks.size());
        all_tracks.push_back(make_placeholder_ephemeral_track(resolved));
    }

    queue_track_indices[qpos] = target_idx;
    rebuild_autodj_planner_pool();

    // If this entry is the currently active playing/paused queue item and exists, reload it cleanly
    if (!has_cached_active_track && qpos == active_queue_pos &&
        playback_status != PlaybackStatus::Stopped && file_exists) {
        load_active_queue_track(playback_status == PlaybackStatus::Playing);
    }

    library_status_msg = file_exists
                             ? ("Updated queue entry path: " + all_tracks[target_idx].filename)
                             : ("Updated queue entry path (file not found on disk): " + resolved);
    return true;
}

// =============================================================================
// Focused Structured Query Search Engine (Phase 7)
// Supports ?artist="Name"&album="Title", ?genre="...", ?year="...", ?composer="...", ?bpm="..."
// evaluated left-to-right with case-insensitive exact field matching, or free-text search.
// =============================================================================
ParsedSearchQuery UiState::parse_search_query(const std::string& raw_query) {
    ParsedSearchQuery res;
    std::string trimmed = trim_str(raw_query);
    if (trimmed.empty()) {
        return res;
    }

    if (trimmed[0] != '?') {
        res.is_structured = false;
        res.free_text     = trimmed;
        return res;
    }

    res.is_structured = true;
    size_t i = 1; // Skip leading '?'
    const size_t n = trimmed.size();

    while (i < n) {
        // Skip whitespace and any leading '&' or '?'
        while (i < n && (std::isspace(static_cast<unsigned char>(trimmed[i])) || trimmed[i] == '&' || trimmed[i] == '?')) {
            ++i;
        }
        if (i >= n) break;

        // Read field name until '=' or '&'
        size_t key_start = i;
        while (i < n && trimmed[i] != '=' && trimmed[i] != '&') {
            ++i;
        }
        std::string field_raw = trimmed.substr(key_start, i - key_start);
        std::string field_key = lower_strip_key(field_raw);

        if (i >= n || trimmed[i] != '=') {
            // Incomplete clause without '=' -> store with empty value if key non-empty
            if (!field_key.empty()) {
                res.clauses.push_back({field_key, ""});
            }
            if (i < n && trimmed[i] == '&') ++i;
            continue;
        }

        ++i; // Consume '='
        while (i < n && std::isspace(static_cast<unsigned char>(trimmed[i]))) ++i;

        std::string val;
        if (i < n && (trimmed[i] == '"' || trimmed[i] == '\'')) {
            char quote = trimmed[i++];
            while (i < n) {
                if (trimmed[i] == '\\' && i + 1 < n) {
                    val.push_back(trimmed[i + 1]);
                    i += 2;
                    continue;
                }
                if (trimmed[i] == quote) {
                    ++i;
                    break;
                }
                val.push_back(trimmed[i++]);
            }
            // Skip trailing spaces up to '&'
            while (i < n && std::isspace(static_cast<unsigned char>(trimmed[i]))) ++i;
            if (i < n && trimmed[i] == '&') ++i;
        } else {
            size_t val_start = i;
            while (i < n && trimmed[i] != '&') {
                ++i;
            }
            val = trim_str(trimmed.substr(val_start, i - val_start));
            if (i < n && trimmed[i] == '&') ++i;
        }

        if (!field_key.empty()) {
            res.clauses.push_back({std::move(field_key), std::move(val)});
        }
    }

    return res;
}

bool UiState::matches_search_query(const UiTrack& t, const ParsedSearchQuery& parsed) {
    if (!parsed.is_structured) {
        if (parsed.free_text.empty()) return true;
        const std::string& q = parsed.free_text;
        return contains_case_insensitive(t.title, q) ||
               contains_case_insensitive(t.artist, q) ||
               contains_case_insensitive(t.album, q) ||
               contains_case_insensitive(t.genre, q) ||
               contains_case_insensitive(t.album_artist, q) ||
               contains_case_insensitive(t.composer, q) ||
               contains_case_insensitive(t.publisher, q) ||
               contains_case_insensitive(t.comment, q) ||
               contains_case_insensitive(t.filename, q);
    }

    if (parsed.clauses.empty()) {
        return true;
    }

    // Evaluate all structured clauses strictly left-to-right (AND) with case-insensitive exact matching
    for (const auto& cl : parsed.clauses) {
        const std::string& f = cl.field;
        const std::string& v = cl.value;
        bool ok = false;

        if (f == "artist") {
            ok = equals_case_insensitive(t.artist, v);
        } else if (f == "album") {
            ok = equals_case_insensitive(t.album, v);
        } else if (f == "title") {
            ok = equals_case_insensitive(t.title, v);
        } else if (f == "genre") {
            ok = equals_case_insensitive(t.genre, v);
        } else if (f == "albumartist") {
            ok = equals_case_insensitive(t.album_artist, v);
        } else if (f == "composer") {
            ok = equals_case_insensitive(t.composer, v);
        } else if (f == "publisher" || f == "label") {
            ok = equals_case_insensitive(t.publisher, v);
        } else if (f == "comment") {
            ok = equals_case_insensitive(t.comment, v);
        } else if (f == "year" || f == "date") {
            std::string ys = (t.year > 0) ? std::to_string(t.year) : "";
            ok = equals_case_insensitive(ys, v);
        } else if (f == "track" || f == "tracknum" || f == "tracknumber") {
            ok = (t.track_num == std::atoi(v.c_str()) && !v.empty());
        } else if (f == "disc" || f == "discnum" || f == "discnumber") {
            ok = (t.disc_num == std::atoi(v.c_str()) && !v.empty());
        } else if (f == "rating") {
            ok = (!v.empty() && t.rating == std::atoi(v.c_str()));
        } else if (f == "bpm") {
            char* end_p = nullptr;
            float q_bpm = std::strtof(v.c_str(), &end_p);
            if (end_p != v.c_str() && std::isfinite(q_bpm)) {
                const bool has_decimal = (v.find('.') != std::string::npos);
                const float tol = has_decimal ? 0.06f : 0.50f;
                ok = (std::fabs(t.bpm - q_bpm) <= tol);
            }
        } else if (f == "key" || f == "camelot" || f == "initialkey") {
            int parsed_k = LibraryScanner::parse_camelot_key_tag(v);
            if (parsed_k >= 0) {
                ok = (t.camelot_key == static_cast<uint8_t>(parsed_k));
            } else {
                ok = equals_case_insensitive(UiState::camelot_key_name(t.camelot_key), v);
            }
        } else if (f == "type" || f == "codec") {
            ok = equals_case_insensitive(t.codec_type, v);
        } else if (f == "ext" || f == "extension") {
            std::string norm_v = v;
            if (!norm_v.empty() && norm_v[0] != '.') norm_v.insert(norm_v.begin(), '.');
            ok = equals_case_insensitive(t.extension, norm_v);
        } else if (f == "filename") {
            ok = equals_case_insensitive(t.filename, v);
        } else if (f == "filepath" || f == "path") {
            ok = equals_case_insensitive(t.filepath, v);
        } else {
            ok = false;
        }

        if (!ok) {
            return false;
        }
    }
    return true;
}

bool UiState::matches_search_query(const UiTrack& track, const std::string& raw_query) {
    return matches_search_query(track, parse_search_query(raw_query));
}

bool UiState::is_artist_selected(int idx) const {
    if (idx < 0 || idx >= static_cast<int>(artist_filters.size())) return false;
    if (idx < static_cast<int>(selected_artist_mask.size())) {
        return selected_artist_mask[idx] != 0;
    }
    return selected_artist_idx == idx;
}

bool UiState::is_album_selected(int idx) const {
    if (idx < 0 || idx >= static_cast<int>(album_filters.size())) return false;
    if (idx < static_cast<int>(selected_album_mask.size())) {
        return selected_album_mask[idx] != 0;
    }
    return selected_album_idx == idx;
}

bool UiState::is_library_row_selected(int row) const {
    if (row < 0 || row >= static_cast<int>(filtered_track_indices.size())) return false;
    if (row < static_cast<int>(selected_library_mask.size())) {
        return selected_library_mask[row] != 0;
    }
    return selected_library_row == row;
}

void UiState::select_library_row(int row, bool ctrl_held, bool shift_held) {
    const int n = static_cast<int>(filtered_track_indices.size());
    if (row < 0 || row >= n) return;
    if (static_cast<int>(selected_library_mask.size()) != n) {
        selected_library_mask.assign(static_cast<size_t>(n), 0);
    }

    if (shift_held) {
        int anchor = std::clamp(last_clicked_library_row, 0, n - 1);
        if (!ctrl_held) {
            std::fill(selected_library_mask.begin(), selected_library_mask.end(), 0);
        }
        int lo = std::min(anchor, row);
        int hi = std::max(anchor, row);
        for (int r = lo; r <= hi; ++r) {
            selected_library_mask[r] = 1;
        }
        selected_library_row = row;
    } else if (ctrl_held) {
        selected_library_mask[row] = (selected_library_mask[row] == 0) ? 1 : 0;
        last_clicked_library_row   = row;
        selected_library_row       = row;
    } else {
        std::fill(selected_library_mask.begin(), selected_library_mask.end(), 0);
        selected_library_mask[row] = 1;
        last_clicked_library_row   = row;
        selected_library_row       = row;
    }
}

std::vector<int> UiState::get_selected_library_track_indices() const {
    std::vector<int> out;
    const int n = static_cast<int>(filtered_track_indices.size());
    if (static_cast<int>(selected_library_mask.size()) == n) {
        for (int r = 0; r < n; ++r) {
            if (selected_library_mask[r] != 0) {
                out.push_back(filtered_track_indices[r]);
            }
        }
    }
    if (out.empty() && selected_library_row >= 0 && selected_library_row < n) {
        out.push_back(filtered_track_indices[selected_library_row]);
    }
    return out;
}

void UiState::library_select_all() {
    selected_library_mask.assign(filtered_track_indices.size(), 1);
    if (!filtered_track_indices.empty()) {
        selected_library_row = std::clamp(selected_library_row, 0, static_cast<int>(filtered_track_indices.size()) - 1);
    }
}

void UiState::play_filtered_tracks_from_row(int row) {
    if (filtered_track_indices.empty()) return;
    int target = std::clamp(row, 0, static_cast<int>(filtered_track_indices.size()) - 1);
    queue_track_indices     = filtered_track_indices;
    has_cached_active_track = false;
    active_queue_pos        = target;
    selected_queue_pos      = target;
    last_clicked_queue_pos  = target;
    selected_queue_mask.assign(queue_track_indices.size(), 0);
    selected_queue_mask[target] = 1;
    reset_shuffle_history();
    rebuild_autodj_planner_pool();
    load_active_queue_track(true);
}

void UiState::reset_library_filter_selections() {
    selected_artist_idx     = 0;
    selected_album_idx      = 0;
    last_clicked_artist_idx = 0;
    last_clicked_album_idx  = 0;
    selected_artist_mask.assign(artist_filters.size(), 0);
    if (!selected_artist_mask.empty()) selected_artist_mask[0] = 1;
    selected_album_mask.assign(album_filters.size(), 0);
    if (!selected_album_mask.empty()) selected_album_mask[0] = 1;
}

void UiState::select_artist_item(int idx, bool ctrl_held, bool shift_held) {
    if (idx < 0 || idx >= static_cast<int>(artist_filters.size())) return;
    if (selected_artist_mask.size() != artist_filters.size()) {
        selected_artist_mask.assign(artist_filters.size(), 0);
        if (!selected_artist_mask.empty()) selected_artist_mask[0] = 1;
    }

    if (idx == 0) {
        // Clicking "All Artists" resets artist & album selection to All
        std::fill(selected_artist_mask.begin(), selected_artist_mask.end(), 0);
        selected_artist_mask[0] = 1;
        selected_artist_idx     = 0;
        last_clicked_artist_idx = 0;
        selected_album_idx      = 0;
        last_clicked_album_idx  = 0;
        selected_album_mask.clear();
        rebuild_library_filters();
        return;
    }

    if (shift_held) {
        int anchor = (last_clicked_artist_idx > 0 &&
                      last_clicked_artist_idx < static_cast<int>(artist_filters.size()))
                         ? last_clicked_artist_idx
                         : idx;
        if (!ctrl_held) {
            std::fill(selected_artist_mask.begin(), selected_artist_mask.end(), 0);
        }
        selected_artist_mask[0] = 0;
        int lo = std::max(1, std::min(anchor, idx));
        int hi = std::min(static_cast<int>(artist_filters.size()) - 1, std::max(anchor, idx));
        for (int k = lo; k <= hi; ++k) {
            selected_artist_mask[k] = 1;
        }
    } else if (ctrl_held) {
        selected_artist_mask[0] = 0;
        selected_artist_mask[idx] = (selected_artist_mask[idx] == 0) ? 1 : 0;
        last_clicked_artist_idx = idx;
    } else {
        std::fill(selected_artist_mask.begin(), selected_artist_mask.end(), 0);
        selected_artist_mask[idx] = 1;
        last_clicked_artist_idx   = idx;
        // Normal single-click on an artist resets Album pane to "All Albums"
        selected_album_idx     = 0;
        last_clicked_album_idx = 0;
        selected_album_mask.clear();
    }

    // Check if any specific artist (> 0) is selected; if none, fall back to "All Artists" (index 0)
    int first_sel = 0;
    for (int i = 1; i < static_cast<int>(selected_artist_mask.size()); ++i) {
        if (selected_artist_mask[i] != 0) {
            first_sel = i;
            break;
        }
    }
    if (first_sel == 0) {
        selected_artist_mask[0] = 1;
    }
    selected_artist_idx = first_sel;

    rebuild_library_filters();
}

void UiState::select_album_item(int idx, bool ctrl_held, bool shift_held) {
    if (idx < 0 || idx >= static_cast<int>(album_filters.size())) return;
    if (selected_album_mask.size() != album_filters.size()) {
        selected_album_mask.assign(album_filters.size(), 0);
        if (!selected_album_mask.empty()) selected_album_mask[0] = 1;
    }

    if (idx == 0) {
        std::fill(selected_album_mask.begin(), selected_album_mask.end(), 0);
        selected_album_mask[0] = 1;
        selected_album_idx     = 0;
        last_clicked_album_idx = 0;
        rebuild_library_filters();
        return;
    }

    if (shift_held) {
        int anchor = (last_clicked_album_idx > 0 &&
                      last_clicked_album_idx < static_cast<int>(album_filters.size()))
                         ? last_clicked_album_idx
                         : idx;
        if (!ctrl_held) {
            std::fill(selected_album_mask.begin(), selected_album_mask.end(), 0);
        }
        selected_album_mask[0] = 0;
        int lo = std::max(1, std::min(anchor, idx));
        int hi = std::min(static_cast<int>(album_filters.size()) - 1, std::max(anchor, idx));
        for (int k = lo; k <= hi; ++k) {
            selected_album_mask[k] = 1;
        }
    } else if (ctrl_held) {
        selected_album_mask[0] = 0;
        selected_album_mask[idx] = (selected_album_mask[idx] == 0) ? 1 : 0;
        last_clicked_album_idx = idx;
    } else {
        std::fill(selected_album_mask.begin(), selected_album_mask.end(), 0);
        selected_album_mask[idx] = 1;
        last_clicked_album_idx   = idx;
    }

    int first_sel = 0;
    for (int i = 1; i < static_cast<int>(selected_album_mask.size()); ++i) {
        if (selected_album_mask[i] != 0) {
            first_sel = i;
            break;
        }
    }
    if (first_sel == 0) {
        selected_album_mask[0] = 1;
    }
    selected_album_idx = first_sel;

    rebuild_library_filters();
}

std::vector<int> UiState::get_tracks_for_artist_selection() const {
    const ParsedSearchQuery parsed_q = parse_search_query(search_query);
    std::set<std::string> active_artists;
    if (selected_artist_mask.size() == artist_filters.size() &&
        !selected_artist_mask.empty() && selected_artist_mask[0] == 0) {
        for (size_t i = 1; i < artist_filters.size(); ++i) {
            if (selected_artist_mask[i] != 0) {
                active_artists.insert(artist_filters[i].artist);
            }
        }
    } else if (selected_artist_idx > 0 && selected_artist_idx < static_cast<int>(artist_filters.size())) {
        active_artists.insert(artist_filters[selected_artist_idx].artist);
    }

    std::vector<int> out;
    for (int i = 0; i < static_cast<int>(all_tracks.size()); ++i) {
        const auto& t = all_tracks[i];
        if (!t.in_library) continue;
        bool matches_q = matches_search_query(t, parsed_q);
        bool matches_artist = active_artists.empty() || (active_artists.count(t.artist) > 0);
        if (matches_q && matches_artist) {
            out.push_back(i);
        }
    }
    return out;
}

std::vector<int> UiState::get_tracks_for_album_selection() const {
    return filtered_track_indices;
}

void UiState::sort_artist_filters() {
    if (artist_filters.size() <= 2) return; // Row 0 is pinned "All Artists"

    std::set<std::string> sel_names;
    for (size_t i = 1; i < artist_filters.size() && i < selected_artist_mask.size(); ++i) {
        if (selected_artist_mask[i] != 0) {
            sel_names.insert(artist_filters[i].artist);
        }
    }

    const int col = artist_sort_col;
    const bool asc = artist_sort_ascending;
    std::stable_sort(artist_filters.begin() + 1, artist_filters.end(),
                     [col, asc](const ArtistFilterRow& a, const ArtistFilterRow& b) {
                         int cmp = 0;
                         switch (col) {
                             case ART_COL_ARTIST: cmp = compare_case_insensitive(a.artist, b.artist); break;
                             case ART_COL_ALBUMS: cmp = (a.album_count < b.album_count) ? -1 : (a.album_count > b.album_count ? 1 : 0); break;
                             case ART_COL_TRACKS: cmp = (a.track_count < b.track_count) ? -1 : (a.track_count > b.track_count ? 1 : 0); break;
                             case ART_COL_SIZE:   cmp = (a.total_size_bytes < b.total_size_bytes) ? -1 : (a.total_size_bytes > b.total_size_bytes ? 1 : 0); break;
                             case ART_COL_LENGTH: cmp = (a.total_duration_sec < b.total_duration_sec) ? -1 : (a.total_duration_sec > b.total_duration_sec ? 1 : 0); break;
                             default: break;
                         }
                         if (cmp == 0) cmp = compare_case_insensitive(a.artist, b.artist);
                         return asc ? (cmp < 0) : (cmp > 0);
                     });

    if (!sel_names.empty()) {
        selected_artist_mask.assign(artist_filters.size(), 0);
        int first = 0;
        for (int i = 1; i < static_cast<int>(artist_filters.size()); ++i) {
            if (sel_names.count(artist_filters[i].artist) > 0) {
                selected_artist_mask[i] = 1;
                if (first == 0) first = i;
            }
        }
        if (first == 0) selected_artist_mask[0] = 1;
        selected_artist_idx     = first;
        last_clicked_artist_idx = first;
    }
}

void UiState::sort_album_filters() {
    if (album_filters.size() <= 2) return; // Row 0 is pinned "All Albums"

    std::set<std::string> sel_keys;
    for (size_t i = 1; i < album_filters.size() && i < selected_album_mask.size(); ++i) {
        if (selected_album_mask[i] != 0) {
            sel_keys.insert(album_filters[i].key);
        }
    }

    const int col = album_sort_col;
    const bool asc = album_sort_ascending;
    std::stable_sort(album_filters.begin() + 1, album_filters.end(),
                     [col, asc](const AlbumFilterRow& a, const AlbumFilterRow& b) {
                         int cmp = 0;
                         switch (col) {
                             case ALB_COL_ALBUM:      cmp = compare_case_insensitive(a.album, b.album); break;
                             case ALB_COL_YEAR:       cmp = (a.year < b.year) ? -1 : (a.year > b.year ? 1 : 0); break;
                             case ALB_COL_TRACKS:     cmp = (a.track_count < b.track_count) ? -1 : (a.track_count > b.track_count ? 1 : 0); break;
                             case ALB_COL_ALBUM_GAIN: cmp = compare_optional_float(a.has_album_gain, a.album_gain_db, b.has_album_gain, b.album_gain_db); break;
                             case ALB_COL_SIZE:       cmp = (a.total_size_bytes < b.total_size_bytes) ? -1 : (a.total_size_bytes > b.total_size_bytes ? 1 : 0); break;
                             case ALB_COL_LENGTH:     cmp = (a.total_duration_sec < b.total_duration_sec) ? -1 : (a.total_duration_sec > b.total_duration_sec ? 1 : 0); break;
                             default: break;
                         }
                         if (cmp == 0) cmp = compare_case_insensitive(a.album, b.album);
                         return asc ? (cmp < 0) : (cmp > 0);
                     });

    if (!sel_keys.empty()) {
        selected_album_mask.assign(album_filters.size(), 0);
        int first = 0;
        for (int i = 1; i < static_cast<int>(album_filters.size()); ++i) {
            if (sel_keys.count(album_filters[i].key) > 0) {
                selected_album_mask[i] = 1;
                if (first == 0) first = i;
            }
        }
        if (first == 0) selected_album_mask[0] = 1;
        selected_album_idx     = first;
        last_clicked_album_idx = first;
    }
}

void UiState::apply_artist_column_sort(int col_id, bool ascending) {
    if (col_id < 0 || col_id >= ART_COL_COUNT) return;
    artist_sort_col       = col_id;
    artist_sort_ascending = ascending;
    artists_table_layout.sort_col_id    = col_id;
    artists_table_layout.sort_ascending = ascending;
    sort_artist_filters();
}

void UiState::apply_album_column_sort(int col_id, bool ascending) {
    if (col_id < 0 || col_id >= ALB_COL_COUNT) return;
    album_sort_col       = col_id;
    album_sort_ascending = ascending;
    albums_table_layout.sort_col_id    = col_id;
    albums_table_layout.sort_ascending = ascending;
    sort_album_filters();
}

void UiState::rebuild_library_filters() {
    const ParsedSearchQuery parsed_q = parse_search_query(search_query);

    // Preserve currently selected artist names and album keys prior to rebuilding filter lists
    std::set<std::string> prev_selected_artists;
    if (selected_artist_mask.size() == artist_filters.size() &&
        !selected_artist_mask.empty() && selected_artist_mask[0] == 0) {
        for (size_t i = 1; i < artist_filters.size(); ++i) {
            if (selected_artist_mask[i] != 0) {
                prev_selected_artists.insert(artist_filters[i].artist);
            }
        }
    } else if (selected_artist_idx > 0 && selected_artist_idx < static_cast<int>(artist_filters.size())) {
        prev_selected_artists.insert(artist_filters[selected_artist_idx].artist);
    }

    std::set<std::string> prev_selected_albums;
    if (selected_album_mask.size() == album_filters.size() &&
        !selected_album_mask.empty() && selected_album_mask[0] == 0) {
        for (size_t i = 1; i < album_filters.size(); ++i) {
            if (selected_album_mask[i] != 0) {
                prev_selected_albums.insert(album_filters[i].key);
            }
        }
    } else if (selected_album_idx > 0 && selected_album_idx < static_cast<int>(album_filters.size())) {
        prev_selected_albums.insert(album_filters[selected_album_idx].key);
    }

    // 1. Collect matching artists & aggregate stats across tracked library tracks matching search_query
    struct ArtistAgg {
        std::set<std::string> albums;
        int      track_count        = 0;
        uint64_t total_size_bytes   = 0;
        double   total_duration_sec = 0.0;
    };
    std::map<std::string, ArtistAgg> artist_aggs;
    std::set<std::string> all_unique_albums;
    int      total_search_tracks = 0;
    uint64_t total_search_bytes  = 0;
    double   total_search_dur    = 0.0;

    for (const auto& t : all_tracks) {
        if (!t.in_library) continue;
        if (matches_search_query(t, parsed_q)) {
            std::string akey = make_album_group_key(t.album, t.year);
            auto& agg = artist_aggs[t.artist];
            agg.albums.insert(akey);
            agg.track_count++;
            agg.total_size_bytes   += t.file_size_bytes;
            agg.total_duration_sec += t.duration_sec;

            all_unique_albums.insert(akey);
            total_search_tracks++;
            total_search_bytes += t.file_size_bytes;
            total_search_dur   += t.duration_sec;
        }
    }

    artist_filters.clear();
    ArtistFilterRow all_art_row{};
    all_art_row.artist             = "All Artists";
    all_art_row.album_count        = static_cast<int>(all_unique_albums.size());
    all_art_row.track_count        = total_search_tracks;
    all_art_row.total_size_bytes   = total_search_bytes;
    all_art_row.total_duration_sec = total_search_dur;
    all_art_row.is_all_row         = true;
    artist_filters.push_back(std::move(all_art_row));

    for (const auto& kv : artist_aggs) {
        ArtistFilterRow row{};
        row.artist             = kv.first;
        row.album_count        = static_cast<int>(kv.second.albums.size());
        row.track_count        = kv.second.track_count;
        row.total_size_bytes   = kv.second.total_size_bytes;
        row.total_duration_sec = kv.second.total_duration_sec;
        row.is_all_row         = false;
        artist_filters.push_back(std::move(row));
    }

    selected_artist_mask.assign(artist_filters.size(), 0);
    sort_artist_filters();

    // Rebuild selected_artist_mask & active_artists set
    std::set<std::string> active_artists;
    int first_artist_idx = 0;
    for (int i = 1; i < static_cast<int>(artist_filters.size()); ++i) {
        if (prev_selected_artists.count(artist_filters[i].artist) > 0) {
            selected_artist_mask[i] = 1;
            active_artists.insert(artist_filters[i].artist);
            if (first_artist_idx == 0) first_artist_idx = i;
        }
    }
    if (first_artist_idx == 0) {
        selected_artist_mask[0] = 1;
        selected_artist_idx     = 0;
        last_clicked_artist_idx = 0;
    } else {
        selected_artist_idx = first_artist_idx;
        if (last_clicked_artist_idx >= static_cast<int>(artist_filters.size())) {
            last_clicked_artist_idx = first_artist_idx;
        }
    }

    // 2. Collect matching albums & aggregate stats for selected artist(s) + search_query
    std::map<std::string, AlbumFilterRow> album_aggs;
    int      total_art_tracks = 0;
    uint64_t total_art_bytes  = 0;
    double   total_art_dur    = 0.0;

    for (const auto& t : all_tracks) {
        if (!t.in_library) continue;
        bool matches_q = matches_search_query(t, parsed_q);
        bool matches_artist = active_artists.empty() || (active_artists.count(t.artist) > 0);
        if (matches_q && matches_artist) {
            std::string akey = make_album_group_key(t.album, t.year);
            auto& row = album_aggs[akey];
            if (row.key.empty()) {
                row.key   = akey;
                row.album = t.album;
                row.year  = t.year;
            }
            row.track_count++;
            row.total_size_bytes   += t.file_size_bytes;
            row.total_duration_sec += t.duration_sec;
            if (t.has_album_gain && !row.has_album_gain) {
                row.has_album_gain = true;
                row.album_gain_db  = t.album_gain_db;
            }
            total_art_tracks++;
            total_art_bytes += t.file_size_bytes;
            total_art_dur   += t.duration_sec;
        }
    }

    album_filters.clear();
    AlbumFilterRow all_alb_row{};
    all_alb_row.key                = "";
    all_alb_row.album              = "All Albums";
    all_alb_row.year               = 0;
    all_alb_row.track_count        = total_art_tracks;
    all_alb_row.has_album_gain     = false;
    all_alb_row.total_size_bytes   = total_art_bytes;
    all_alb_row.total_duration_sec = total_art_dur;
    all_alb_row.is_all_row         = true;
    album_filters.push_back(std::move(all_alb_row));

    for (auto& kv : album_aggs) {
        album_filters.push_back(std::move(kv.second));
    }

    selected_album_mask.assign(album_filters.size(), 0);
    sort_album_filters();

    // Rebuild selected_album_mask & active_albums set
    std::set<std::string> active_albums;
    int first_album_idx = 0;
    for (int i = 1; i < static_cast<int>(album_filters.size()); ++i) {
        if (prev_selected_albums.count(album_filters[i].key) > 0) {
            selected_album_mask[i] = 1;
            active_albums.insert(album_filters[i].key);
            if (first_album_idx == 0) first_album_idx = i;
        }
    }
    if (first_album_idx == 0) {
        selected_album_mask[0] = 1;
        selected_album_idx     = 0;
        last_clicked_album_idx = 0;
    } else {
        selected_album_idx = first_album_idx;
        if (last_clicked_album_idx >= static_cast<int>(album_filters.size())) {
            last_clicked_album_idx = first_album_idx;
        }
    }

    // 3. Populate filtered_track_indices across all selected artists and selected albums
    filtered_track_indices.clear();
    for (int i = 0; i < static_cast<int>(all_tracks.size()); ++i) {
        const auto& t = all_tracks[i];
        if (!t.in_library) continue;
        bool matches_q      = matches_search_query(t, parsed_q);
        bool matches_artist = active_artists.empty() || (active_artists.count(t.artist) > 0);
        std::string akey    = make_album_group_key(t.album, t.year);
        bool matches_album  = active_albums.empty() || (active_albums.count(akey) > 0);

        if (matches_q && matches_artist && matches_album) {
            filtered_track_indices.push_back(i);
        }
    }

    sort_filtered_tracks();

    if (selected_library_row >= static_cast<int>(filtered_track_indices.size())) {
        selected_library_row = 0;
    }
    selected_library_mask.assign(filtered_track_indices.size(), 0);
    if (!selected_library_mask.empty() && selected_library_row >= 0 &&
        selected_library_row < static_cast<int>(selected_library_mask.size())) {
        selected_library_mask[selected_library_row] = 1;
    }

    if (autodj_source_idx == 2) {
        rebuild_autodj_planner_pool();
        if (autodj_pool_status.ready && !autodj_transition_active && !autodj_telemetry.transition_active) {
            compute_autodj_next_plan(false);
        }
    }
}

void UiState::apply_column_sort(int col_id, bool ascending) {
    if (col_id < 0 || col_id >= COL_COUNT) {
        return;
    }
    sort_column_idx = col_id;
    sort_ascending  = ascending;
    tracks_table_layout.sort_col_id    = col_id;
    tracks_table_layout.sort_ascending = ascending;

    // Remove previous occurrence of col_id in sort_history and append at end
    sort_history.erase(
        std::remove_if(sort_history.begin(), sort_history.end(),
                       [col_id](const std::pair<int, bool>& entry) { return entry.first == col_id; }),
        sort_history.end()
    );
    sort_history.emplace_back(col_id, ascending);

    // Apply std::stable_sort for this new primary column directly on filtered_track_indices
    // so the previous sorted order is preserved for all equal elements!
    if (filtered_track_indices.size() > 1) {
        std::stable_sort(filtered_track_indices.begin(), filtered_track_indices.end(),
                         [this, col_id, ascending](int idx_a, int idx_b) {
                             int cmp = compare_tracks_by_col(all_tracks[idx_a], all_tracks[idx_b], col_id);
                             return ascending ? (cmp < 0) : (cmp > 0);
                         });
    }
}

void UiState::reset_track_sort() {
    sort_history.clear();
    sort_column_idx = -1;
    sort_ascending  = true;
    tracks_table_layout.sort_col_id    = -1;
    tracks_table_layout.sort_ascending = true;
    rebuild_library_filters();
}

void UiState::sort_filtered_tracks() {
    if (filtered_track_indices.size() <= 1) {
        return;
    }

    if (sort_history.empty() && sort_column_idx >= 0 && sort_column_idx < COL_COUNT) {
        sort_history.emplace_back(sort_column_idx, sort_ascending);
    }

    // Replay cumulative stable sorts from oldest to newest
    for (const auto& [col_id, asc] : sort_history) {
        std::stable_sort(filtered_track_indices.begin(), filtered_track_indices.end(),
                         [this, col_id, asc](int idx_a, int idx_b) {
                             int cmp = compare_tracks_by_col(all_tracks[idx_a], all_tracks[idx_b], col_id);
                             return asc ? (cmp < 0) : (cmp > 0);
                         });
    }
}

bool UiState::is_column_visible(int col_id) const noexcept {
    if (col_id < 0 || col_id >= COL_COUNT) return false;
    if (col_id == COL_TITLE) return true; // Keep Title always visible
    return (table_column_mask & (1ULL << col_id)) != 0;
}

void UiState::set_column_visible(int col_id, bool visible) noexcept {
    if (col_id < 0 || col_id == COL_TITLE || col_id >= COL_COUNT) return;
    if (visible) {
        table_column_mask |= (1ULL << col_id);
    } else {
        table_column_mask &= ~(1ULL << col_id);
    }
    tracks_table_layout.visibility_mask = table_column_mask;
    tracks_layout_apply_pending = true;
}

void UiState::save_session_to_db() {
    if (!db_manager) return;

    DbSessionState s;
    s.volume_pct           = volume_pct;
    s.pan_balance          = pan_balance;
    s.elapsed_sec          = elapsed_sec;
    s.active_queue_pos     = active_queue_pos;
    s.selected_queue_pos   = selected_queue_pos;
    s.repeat_mode          = static_cast<int>(repeat_mode);
    s.shuffle_enabled      = shuffle_enabled;
    s.clock_show_remaining = clock_show_remaining;
    s.mini_vis_mode        = static_cast<int>(mini_vis_mode);
    s.vis_smoothing        = vis_smoothing;
    s.theme_id             = static_cast<int>(theme_id);
    s.workspace_tab        = static_cast<int>(workspace_tab);
    s.top_deck_tab         = static_cast<int>(top_deck_tab);
    s.library_nav          = static_cast<int>(library_nav);
    s.playlist_collapsed   = playlist_collapsed;
    s.eq_auto              = eq_auto;
    s.eq_preset_idx        = eq_preset_idx;

    if (master_eq) {
        s.eq_enabled = master_eq->enabled;
        s.preamp_db  = master_eq->preamp_db;
        for (size_t b = 0; b < XCM_EQ_BAND_COUNT; ++b) {
            s.eq_bands_db[b] = master_eq->band_gains_db[b];
        }
    }

    s.sort_column_idx     = sort_column_idx;
    s.sort_ascending      = sort_ascending;
    s.browser_current_dir = browser_current_dir;
    s.audio_backend_idx   = audio_backend_idx;
    s.buffer_latency_ms   = buffer_latency_ms;
    s.gapless_playback    = gapless_playback;
    s.replaygain_enabled  = replaygain_enabled;
    s.close_to_tray       = close_to_tray;
    s.ui_scale_mode       = ui_scale_mode;
    s.table_column_mask   = table_column_mask;

    tracks_table_layout.visibility_mask  = table_column_mask;
    tracks_table_layout.sort_col_id      = sort_column_idx;
    tracks_table_layout.sort_ascending   = sort_ascending;
    artists_table_layout.sort_col_id     = artist_sort_col;
    artists_table_layout.sort_ascending  = artist_sort_ascending;
    albums_table_layout.sort_col_id      = album_sort_col;
    albums_table_layout.sort_ascending   = album_sort_ascending;

    s.tracks_table_layout    = tracks_table_layout.serialize();
    s.artists_table_layout   = artists_table_layout.serialize();
    s.albums_table_layout    = albums_table_layout.serialize();
    s.autodj_source_idx      = std::clamp(autodj_source_idx, 0, 2);
    s.music_square_valence   = std::clamp(music_square_bias.target_valence, 0.0f, 1.0f);
    s.music_square_arousal   = std::clamp(music_square_bias.target_arousal, 0.0f, 1.0f);
    s.music_square_sharpness = std::clamp(music_square_bias.sharpness,      0.0f, 1.0f);
    s.music_square_enabled   = music_square_bias.enabled;
    s.standard_crossfade_sec = std::clamp(standard_crossfade_sec, 0.0f, 12.0f);
    s.full_vis_mode          = std::clamp(static_cast<int>(full_vis_mode), 0, 5);
    s.aero_tint_preset       = std::clamp(aero_tint_preset, 0, 4);
    s.aero_glass_opacity     = std::clamp(aero_glass_opacity, 0.25f, 0.90f);
    s.active_theme_key       = active_theme_key.empty()
                                   ? ThemeRegistry::legacy_enum_to_key(theme_id)
                                   : active_theme_key;

    s.queue_track_ids.reserve(queue_track_indices.size());
    s.queue_items.reserve(queue_track_indices.size());
    for (int idx : queue_track_indices) {
        if (idx < 0 || idx >= static_cast<int>(all_tracks.size())) continue;
        const UiTrack& t = all_tracks[idx];
        DbSessionQueueItem qi;
        if (t.in_library && t.track_id != 0) {
            qi.track_id = t.track_id;
            s.queue_track_ids.push_back(t.track_id);
            s.queue_items.push_back(std::move(qi));
        } else if (!t.filepath.empty()) {
            // Untracked / ephemeral queue item: persisted in session_queue by filepath only
            qi.track_id = 0;
            qi.filepath = t.filepath;
            s.queue_items.push_back(std::move(qi));
        }
    }

    db_manager->save_session_state(s);
}

void UiState::load_session_from_db() {
    if (!db_manager) return;

    DbSessionState s;
    if (!db_manager->load_session_state(s)) {
        return;
    }

    volume_pct           = std::clamp(s.volume_pct, 0.0f, 100.0f);
    pan_balance          = std::clamp(s.pan_balance, -1.0f, 1.0f);
    repeat_mode          = static_cast<RepeatMode>(std::clamp(s.repeat_mode, 0, 2));
    shuffle_enabled      = s.shuffle_enabled;
    clock_show_remaining = s.clock_show_remaining;
    // Migrate legacy MiniVisMode::Both (2) cleanly to Spectrum (0)
    mini_vis_mode        = (s.mini_vis_mode == 1) ? MiniVisMode::Oscilloscope : MiniVisMode::Spectrum;
    full_vis_mode        = static_cast<FullVisMode>(std::clamp(s.full_vis_mode, 0, 5));
    vis_smoothing        = std::clamp(s.vis_smoothing, 0.1f, 0.95f);
    theme_id             = static_cast<ThemeId>(std::clamp(s.theme_id, 0, 4));
    active_theme_key     = s.active_theme_key.empty()
                               ? std::string(ThemeRegistry::legacy_enum_to_key(theme_id))
                               : s.active_theme_key;
    aero_tint_preset     = std::clamp(s.aero_tint_preset, 0, 4);
    aero_glass_opacity   = std::clamp(s.aero_glass_opacity, 0.25f, 0.90f);
    workspace_tab        = static_cast<WorkspaceTab>(std::clamp(s.workspace_tab, 0, 3));
    // Migrate legacy TopDeckRightTab::ColorThemes (2) cleanly to Equalizer (0)
    top_deck_tab         = (s.top_deck_tab == 1) ? TopDeckRightTab::Options : TopDeckRightTab::Equalizer;
    library_nav          = static_cast<LibraryNavNode>(std::clamp(s.library_nav, 0, 3));
    playlist_collapsed   = s.playlist_collapsed;
    eq_auto              = s.eq_auto;
    eq_preset_idx        = std::clamp(s.eq_preset_idx, 0, 5);

    if (master_eq) {
        master_eq->enabled   = s.eq_enabled;
        master_eq->preamp_db = std::clamp(s.preamp_db, -12.0f, 12.0f);
        for (size_t b = 0; b < XCM_EQ_BAND_COUNT; ++b) {
            xcm_eq10_set_band_gain(master_eq, b, std::clamp(s.eq_bands_db[b], -12.0f, 12.0f));
        }
    }

    sort_column_idx    = (s.sort_column_idx >= 0 && s.sort_column_idx < COL_COUNT) ? s.sort_column_idx : -1;
    sort_ascending     = s.sort_ascending;
    sort_history.clear();

    audio_backend_idx  = std::clamp(s.audio_backend_idx, 0, 2);
    buffer_latency_ms  = std::clamp(s.buffer_latency_ms, 4, 40);
    gapless_playback   = s.gapless_playback;
    standard_crossfade_sec = std::clamp(s.standard_crossfade_sec, 0.0f, 12.0f);
    replaygain_enabled = s.replaygain_enabled;
    close_to_tray      = s.close_to_tray;
    ui_scale_mode      = std::clamp(s.ui_scale_mode, 0, 5);
    autodj_source_idx  = std::clamp(s.autodj_source_idx, 0, 2);
    music_square_bias.enabled        = s.music_square_enabled;
    music_square_bias.target_valence = std::clamp(s.music_square_valence,   0.0f, 1.0f);
    music_square_bias.target_arousal = std::clamp(s.music_square_arousal,   0.0f, 1.0f);
    music_square_bias.sharpness      = std::clamp(s.music_square_sharpness, 0.0f, 1.0f);
    music_square_replan_pending      = false;
    music_square_replan_timer        = 0.0;
    autodj_planner.set_music_square_bias(music_square_bias);
    table_column_mask  = (s.table_column_mask != 0)
                             ? ((s.table_column_mask & kAllTrackTableColMask) | (1ULL << COL_TITLE))
                             : kDefaultTrackTableColMask;

    // Restore persistent column layouts (order, widths, visibility, sort) for Tracks, Artists, Albums
    if (DbTableLayout::deserialize(s.tracks_table_layout, tracks_table_layout)) {
        // Migrate legacy 29-column layout (which included removed '#' COL_ROW_INDEX at slot 0) -> 28 columns
        if (static_cast<int>(tracks_table_layout.column_order.size()) == COL_COUNT + 1) {
            int16_t removed_disp_ord = tracks_table_layout.column_order[0];
            tracks_table_layout.column_order.erase(tracks_table_layout.column_order.begin());
            for (int16_t& ord : tracks_table_layout.column_order) {
                if (ord > removed_disp_ord) --ord;
            }
            if (static_cast<int>(tracks_table_layout.column_widths.size()) == COL_COUNT + 1) {
                tracks_table_layout.column_widths.erase(tracks_table_layout.column_widths.begin());
            }
            tracks_table_layout.visibility_mask = (tracks_table_layout.visibility_mask >> 1) & kAllTrackTableColMask;
            tracks_table_layout.sort_col_id     = (tracks_table_layout.sort_col_id > 0)
                                                      ? (tracks_table_layout.sort_col_id - 1)
                                                      : -1;
            sort_column_idx = tracks_table_layout.sort_col_id;
        }
        if (tracks_table_layout.visibility_mask != 0) {
            table_column_mask = (tracks_table_layout.visibility_mask & kAllTrackTableColMask) |
                                (1ULL << COL_TITLE);
        }
        tracks_table_layout.visibility_mask = table_column_mask;
        tracks_layout_apply_pending = true;
    } else {
        tracks_table_layout = DbTableLayout{};
        tracks_table_layout.visibility_mask = table_column_mask;
        tracks_layout_apply_pending = true;
    }

    if (sort_column_idx >= 0 && sort_column_idx < COL_COUNT) {
        sort_history.emplace_back(sort_column_idx, sort_ascending);
    }

    if (DbTableLayout::deserialize(s.artists_table_layout, artists_table_layout)) {
        if (artists_table_layout.visibility_mask == 0) {
            artists_table_layout.visibility_mask = kDefaultArtistTableColMask;
        }
        artists_table_layout.visibility_mask |= (1ULL << ART_COL_ARTIST);
        if (artists_table_layout.sort_col_id >= 0 && artists_table_layout.sort_col_id < ART_COL_COUNT) {
            artist_sort_col       = artists_table_layout.sort_col_id;
            artist_sort_ascending = artists_table_layout.sort_ascending;
        }
        artists_layout_apply_pending = true;
    } else {
        artists_table_layout = DbTableLayout{};
        artists_table_layout.visibility_mask = kDefaultArtistTableColMask;
    }

    if (DbTableLayout::deserialize(s.albums_table_layout, albums_table_layout)) {
        if (albums_table_layout.visibility_mask == 0) {
            albums_table_layout.visibility_mask = kDefaultAlbumTableColMask;
        }
        albums_table_layout.visibility_mask |= (1ULL << ALB_COL_ALBUM);
        if (albums_table_layout.sort_col_id >= 0 && albums_table_layout.sort_col_id < ALB_COL_COUNT) {
            album_sort_col       = albums_table_layout.sort_col_id;
            album_sort_ascending = albums_table_layout.sort_ascending;
        }
        albums_layout_apply_pending = true;
    } else {
        albums_table_layout = DbTableLayout{};
        albums_table_layout.visibility_mask = kDefaultAlbumTableColMask;
    }

    std::error_code ec;
    if (!s.browser_current_dir.empty() && std::filesystem::is_directory(s.browser_current_dir, ec)) {
        refresh_browser_dir(s.browser_current_dir);
    }

    sort_artist_filters();
    sort_album_filters();
    sort_filtered_tracks();

    if (audio_engine) {
        audio_engine->set_volume_pan(volume_pct, pan_balance);
        audio_engine->set_replaygain_enabled(replaygain_enabled);
        audio_engine->set_gapless_enabled(gapless_playback);
        audio_engine->set_standard_crossfade_sec(standard_crossfade_sec);
    }

    // Restore queue (tracked by track_id + untracked lazily parsed from filepath only) & active track
    std::unordered_map<uint64_t, int> id_to_idx;
    std::unordered_map<std::string, int> path_to_idx;
    id_to_idx.reserve(all_tracks.size());
    path_to_idx.reserve(all_tracks.size());
    for (int i = 0; i < static_cast<int>(all_tracks.size()); ++i) {
        if (all_tracks[i].in_library && all_tracks[i].track_id != 0) {
            id_to_idx[all_tracks[i].track_id] = i;
        }
        if (!all_tracks[i].filepath.empty()) {
            path_to_idx[all_tracks[i].filepath] = i;
        }
    }

    queue_track_indices.clear();
    if (!s.queue_items.empty()) {
        for (const auto& qi : s.queue_items) {
            if (qi.track_id != 0) {
                auto it = id_to_idx.find(qi.track_id);
                if (it != id_to_idx.end()) {
                    queue_track_indices.push_back(it->second);
                }
            } else if (!qi.filepath.empty()) {
                auto pit = path_to_idx.find(qi.filepath);
                if (pit != path_to_idx.end()) {
                    queue_track_indices.push_back(pit->second);
                    continue;
                }
                // Lazily parse untracked file metadata in-player on startup/load without writing to tracks DB
                DbTrackRecord rec;
                int new_idx = -1;
                if (LibraryScanner::scan_single_file(qi.filepath, rec)) {
                    auto pit2 = path_to_idx.find(rec.filepath);
                    if (pit2 != path_to_idx.end()) {
                        new_idx = pit2->second;
                    } else {
                        rec.track_id = 0;
                        new_idx = static_cast<int>(all_tracks.size());
                        all_tracks.push_back(db_record_to_ui_track(rec, false));
                        path_to_idx[rec.filepath] = new_idx;
                        path_to_idx[qi.filepath]  = new_idx;
                    }
                } else {
                    new_idx = static_cast<int>(all_tracks.size());
                    all_tracks.push_back(make_placeholder_ephemeral_track(qi.filepath));
                    path_to_idx[qi.filepath] = new_idx;
                }
                queue_track_indices.push_back(new_idx);
            }
        }
    } else {
        for (uint64_t tid : s.queue_track_ids) {
            auto it = id_to_idx.find(tid);
            if (it != id_to_idx.end()) {
                queue_track_indices.push_back(it->second);
            }
        }
    }

    has_cached_active_track = false;
    selected_queue_mask.assign(queue_track_indices.size(), 0);
    reset_shuffle_history();
    if (!queue_track_indices.empty()) {
        int max_pos            = static_cast<int>(queue_track_indices.size()) - 1;
        active_queue_pos       = std::clamp(s.active_queue_pos, 0, max_pos);
        selected_queue_pos     = std::clamp(s.selected_queue_pos, 0, max_pos);
        last_clicked_queue_pos = selected_queue_pos;
        selected_queue_mask[selected_queue_pos] = 1;
        load_active_queue_track(false);
        if (s.elapsed_sec > 0.0) {
            transport_seek(s.elapsed_sec);
        }
    } else {
        active_queue_pos       = 0;
        selected_queue_pos     = 0;
        last_clicked_queue_pos = 0;
    }
    rebuild_autodj_planner_pool();
    if (autodj_pool_status.ready) {
        compute_autodj_next_plan(false);
    }
    sync_active_replaygain();
}

void UiState::apply_eq_preset(int preset_idx) {
    eq_preset_idx = preset_idx;
    if (!master_eq) return;

    static const float kPresets[6][XCM_EQ_BAND_COUNT] = {
        // 0: Flat
        { 0.0f,  0.0f,  0.0f,  0.0f,  0.0f,  0.0f,  0.0f,  0.0f,  0.0f,  0.0f},
        // 1: Electronic / Club
        { 4.5f,  4.0f,  1.5f,  0.0f, -1.5f,  1.5f,  1.0f,  2.5f,  4.0f,  4.5f},
        // 2: Rock
        { 4.5f,  3.0f, -2.5f, -3.5f, -1.0f,  2.0f,  4.0f,  5.0f,  5.0f,  5.0f},
        // 3: Bass Boost
        { 6.5f,  5.5f,  4.0f,  1.5f,  0.0f,  0.0f,  0.0f,  0.0f,  0.0f,  0.0f},
        // 4: Vocal Presence
        {-2.0f, -1.5f, -1.0f,  1.0f,  3.5f,  4.5f,  4.0f,  2.0f,  0.0f, -1.0f},
        // 5: Classical / Warm
        { 3.0f,  2.0f,  1.0f,  0.0f,  0.0f,  0.0f, -1.0f, -1.5f, -2.0f, -3.0f}
    };

    int idx = std::clamp(preset_idx, 0, 5);
    for (size_t b = 0; b < XCM_EQ_BAND_COUNT; ++b) {
        xcm_eq10_set_band_gain(master_eq, b, kPresets[idx][b]);
    }
}

void UiState::select_theme_by_key(const std::string& key) {
    auto& reg = ThemeRegistry::instance();
    reg.ensure_loaded();
    const ThemeDefinition& def = reg.resolve(key, ThemeRegistry::key_to_legacy_enum(key));
    active_theme_key  = def.id;
    theme_id          = ThemeRegistry::key_to_legacy_enum(def.id);
    spectrogram_dirty = true;
}

void UiState::tick(double dt_sec) {
    anim_time_sec += dt_sec;
    if (playback_status == PlaybackStatus::Playing) {
        marquee_scroll_sec += dt_sec;
    }
    session_autosave_timer += dt_sec;
    if (session_autosave_timer >= 5.0) {
        session_autosave_timer = 0.0;
        save_session_to_db();
    }

    // Check if background TagLib scanner finished (MIR analysis is triggered explicitly per Mix Pool)
    if (scanner.consume_scan_completed()) {
        reload_from_database();
    }

    // Check if background AutoDJ MIR STFT indexer finished
    if (mir_indexer.consume_indexing_completed()) {
        reload_from_database();
    }

    // Check if standalone ReplayGain 2.0 (EBU R128) scanner finished
    poll_replaygain_scanner();

    // Debounced Music Squares replan (Phase 11): avoids running Beam Search on every drag frame
    if (music_square_replan_pending) {
        music_square_replan_timer -= dt_sec;
        if (music_square_replan_timer <= 0.0) {
            music_square_replan_pending = false;
            music_square_replan_timer   = 0.0;
            if (autodj_pool_status.ready && !autodj_transition_active && !autodj_telemetry.transition_active) {
                compute_autodj_next_plan(false, true);
            }
        }
    }

    if (audio_engine) {
        audio_engine->set_volume_pan(volume_pct, pan_balance);
        audio_engine->set_autodj_enabled(autodj_enabled);
        audio_engine->set_gapless_enabled(gapless_playback);
        audio_engine->set_standard_crossfade_sec(standard_crossfade_sec);

        // 1. Handle seamless Standard Queue promotion (Sample-Accurate Gapless or Equal-Power Crossfade)
        //    BEFORE calling set_playing() to prevent any EOF/state race with the DSP worker.
        if (audio_engine->consume_queue_next_promoted()) {
            const int promoted_qpos = preloaded_next_queue_pos;
            preloaded_next_queue_pos = -1;
            preloaded_next_filepath.clear();

            if (promoted_qpos == -2 && has_cached_active_track) {
                elapsed_sec        = audio_engine->playback_pos_sec();
                marquee_scroll_sec = 0.0;
                seek_bar_dragging  = false;
            } else if (promoted_qpos >= 0 && promoted_qpos < static_cast<int>(queue_track_indices.size())) {
                if (shuffle_enabled && queue_track_indices.size() > 1 && repeat_mode != RepeatMode::One) {
                    if (shuffle_history_cursor >= 0 &&
                        shuffle_history_cursor + 1 < static_cast<int>(shuffle_history.size()) &&
                        shuffle_history[shuffle_history_cursor + 1] == promoted_qpos) {
                        shuffle_history_cursor++;
                    } else {
                        record_shuffle_visit(promoted_qpos);
                    }
                    pending_shuffle_next_pos = -1;
                }
                has_cached_active_track = false;
                active_queue_pos        = promoted_qpos;
                select_queue_pos(active_queue_pos, false, false);
                elapsed_sec        = audio_engine->playback_pos_sec();
                marquee_scroll_sec = 0.0;
                seek_bar_dragging  = false;

                int tidx = queue_track_indices[active_queue_pos];
                if (tidx >= 0 && tidx < static_cast<int>(all_tracks.size()) && all_tracks[tidx].in_library) {
                    autodj_deck_a_track = tidx;
                }

                AudioStreamInfo sinfo = audio_engine->active_stream_info();
                if (UiTrack* mut_cur = current_track_mut()) {
                    mut_cur->sample_rate_hz = sinfo.sample_rate_hz;
                    mut_cur->channels       = sinfo.channels;
                    mut_cur->bitrate_kbps   = sinfo.bitrate_kbps;
                    if (sinfo.duration_sec > 0.1) {
                        mut_cur->duration_sec = sinfo.duration_sec;
                    }
                }

                if (const UiTrack* promoted = current_track()) {
                    LibraryScanner::extract_cover_art_rgba(
                        promoted->filepath, cover_art_width, cover_art_height, cover_art_rgba, &cover_art_uri);
                    cover_art_dirty = true;
                    if (db_manager && promoted->in_library && promoted->track_id != 0) {
                        db_manager->record_play_history(promoted->track_id, false);
                        if (UiTrack* mut_cur = current_track_mut()) {
                            mut_cur->play_count++;
                            mut_cur->last_played_at = static_cast<int64_t>(std::time(nullptr));
                        }
                        history_records = db_manager->load_play_history(200);
                    }
                    if (promoted->in_library && promoted->track_id != 0 && autodj_pool_status.ready) {
                        compute_autodj_next_plan(false, true);
                    }
                }
            }
        }

        // 2. Handle automated AutoDJ transition (T1-T4) completion (Deck B -> Deck A)
        if (audio_engine->consume_autodj_transition_completed() &&
            !all_tracks.empty() &&
            autodj_deck_b_track >= 0 &&
            autodj_deck_b_track < static_cast<int>(all_tracks.size())) {
            autodj_deck_a_track = autodj_deck_b_track;
            autodj_transition_active   = false;
            autodj_transition_progress = 0.0f;
            autodj_prefetch_triggered  = false;
            autodj_loaded_deck_b_id    = 0;

            // Synchronize queue position with promoted track
            int found_qpos = -1;
            for (int q = 0; q < static_cast<int>(queue_track_indices.size()); ++q) {
                if (queue_track_indices[q] == autodj_deck_a_track) {
                    found_qpos = q;
                    break;
                }
            }
            if (found_qpos >= 0) {
                active_queue_pos = found_qpos;
            } else {
                queue_track_indices.push_back(autodj_deck_a_track);
                sync_queue_selection_size();
                active_queue_pos = static_cast<int>(queue_track_indices.size()) - 1;
            }
            has_cached_active_track = false;
            select_queue_pos(active_queue_pos, false, false);
            elapsed_sec = audio_engine->playback_pos_sec();
            marquee_scroll_sec = 0.0;

            if (const UiTrack* promoted = current_track()) {
                LibraryScanner::extract_cover_art_rgba(
                    promoted->filepath, cover_art_width, cover_art_height, cover_art_rgba, &cover_art_uri);
                cover_art_dirty = true;
                if (db_manager && promoted->track_id != 0) {
                    db_manager->record_play_history(promoted->track_id, true);
                    history_records = db_manager->load_play_history(200);
                }
            }

            compute_autodj_next_plan(true);
        }

        // 3. Handle true Deck A EOF (when non-gapless or final track in queue) BEFORE set_playing()
        if (audio_engine->consume_track_finished()) {
            if (has_cached_active_track) {
                // Removed track was kept cached until EOF — stop cleanly now (unless Repeat One)
                if (repeat_mode == RepeatMode::One) {
                    transport_seek(0.0);
                    transport_play();
                } else {
                    transport_stop();
                }
            } else if (autodj_enabled && autodj_pool_status.ready &&
                       autodj_deck_b_track >= 0 &&
                       autodj_deck_b_track < static_cast<int>(all_tracks.size())) {
                // If Deck A finished while AutoDJ is enabled, advance to planned Deck B track
                autodj_deck_a_track = autodj_deck_b_track;
                int found_qpos = -1;
                for (int q = 0; q < static_cast<int>(queue_track_indices.size()); ++q) {
                    if (queue_track_indices[q] == autodj_deck_a_track) {
                        found_qpos = q;
                        break;
                    }
                }
                if (found_qpos >= 0) {
                    active_queue_pos = found_qpos;
                } else {
                    queue_track_indices.push_back(autodj_deck_a_track);
                    sync_queue_selection_size();
                    active_queue_pos = static_cast<int>(queue_track_indices.size()) - 1;
                }
                select_queue_pos(active_queue_pos, false, false);
                load_active_queue_track(true);
                compute_autodj_next_plan(true);
            } else if (repeat_mode == RepeatMode::One) {
                transport_seek(0.0);
                transport_play();
            } else {
                transport_next();
            }
        }

        audio_engine->set_playing(playback_status == PlaybackStatus::Playing);
        sync_active_replaygain();

        if (playback_status == PlaybackStatus::Playing) {
            elapsed_sec = audio_engine->playback_pos_sec();

            // Per AutoDJ Spec Section 7: Trigger Planner & Pre-Fetcher as soon as Deck A
            // passes 50% of its scheduled playback window
            const UiTrack* cur = current_track();
            double window_end = cur ? cur->duration_sec : audio_engine->track_duration_sec();
            if (autodj_planner.last_plan().valid && autodj_planner.last_plan().command.out_cue.timestamp_sec > 1.0) {
                window_end = autodj_planner.last_plan().command.out_cue.timestamp_sec;
            }
            if (autodj_enabled && autodj_pool_status.ready && !autodj_prefetch_triggered &&
                !autodj_transition_active && !autodj_telemetry.transition_active &&
                window_end > 1.0 && elapsed_sec >= 0.5 * window_end) {
                autodj_prefetch_triggered = true;
                compute_autodj_next_plan(false);
            }

            // Standard Queue Continuity (non-AutoDJ): pre-load upcoming track for Gapless / Crossfade
            if (!autodj_enabled) {
                sync_standard_next_track_preload();
            }
        }

        autodj_telemetry = audio_engine->autodj_telemetry();
        if (autodj_telemetry.transition_active) {
            autodj_transition_active   = true;
            autodj_transition_progress = autodj_telemetry.transition_progress;
            autodj_active_template     = autodj_telemetry.active_template;
        } else {
            autodj_transition_active   = false;
            autodj_transition_progress = 0.0f;
        }
    } else {
        const UiTrack* cur = current_track();
        if (playback_status == PlaybackStatus::Playing && cur) {
            elapsed_sec += dt_sec;
            if (elapsed_sec >= cur->duration_sec) {
                if (has_cached_active_track) {
                    if (repeat_mode == RepeatMode::One) {
                        elapsed_sec = 0.0;
                    } else {
                        transport_stop();
                    }
                } else if (repeat_mode == RepeatMode::One) {
                    elapsed_sec = 0.0;
                } else {
                    transport_next();
                }
            }
        }
        if (autodj_enabled && autodj_transition_active &&
            autodj_deck_b_track >= 0 && autodj_deck_b_track < static_cast<int>(all_tracks.size())) {
            autodj_transition_progress += static_cast<float>(dt_sec * 0.08);
            if (autodj_transition_progress >= 1.0f) {
                autodj_transition_progress = 0.0f;
                autodj_transition_active = false;
                autodj_deck_a_track = autodj_deck_b_track;
                compute_autodj_next_plan(true);
            }
        }
    }

    // Update FFT spectrum bars, stereo/mono oscilloscope waveforms & stereo/beat telemetry
    bool updated_from_fft = false;
    if (audio_engine) {
        updated_from_fft = audio_engine->update_visualizer(
            spectrum_bars, spectrum_peaks, scope_samples, vis_smoothing, dt_sec,
            scope_left, scope_right, &vis_telemetry
        );
    }

    if (!updated_from_fft && !audio_engine) {
        const bool is_play = (playback_status == PlaybackStatus::Playing);
        float bass_sum = 0.0f;
        for (int i = 0; i < 64; ++i) {
            float target = 0.02f;
            if (is_play) {
                float freq_norm = static_cast<float>(i) / 63.0f;
                float beat_wave = 0.5f + 0.5f * std::sin(static_cast<float>(anim_time_sec * 8.2) - freq_norm * 2.5f);
                float sub_harm  = 0.5f + 0.5f * std::cos(static_cast<float>(anim_time_sec * 13.7) + i * 0.6f);
                float tilt      = 1.0f - 0.55f * freq_norm;
                target = std::clamp((0.25f + 0.45f * beat_wave * beat_wave + 0.28f * sub_harm) * tilt, 0.04f, 0.98f);
            }
            spectrum_bars[i] = spectrum_bars[i] * vis_smoothing + target * (1.0f - vis_smoothing);
            if (spectrum_bars[i] > spectrum_peaks[i]) {
                spectrum_peaks[i] = spectrum_bars[i];
            } else {
                spectrum_peaks[i] = std::max(0.02f, spectrum_peaks[i] - static_cast<float>(dt_sec * 0.32));
            }
            if (i < 14) bass_sum += spectrum_bars[i];
        }
        double sum_l2 = 0.0, sum_r2 = 0.0, sum_lr = 0.0;
        float pl = 0.0f, pr = 0.0f;
        const float amp = is_play ? 0.55f : 0.0f;
        for (int i = 0; i < 256; ++i) {
            float t  = static_cast<float>(i) / 255.0f;
            float ph = static_cast<float>(anim_time_sec * 9.0) + t * 12.56637f;
            float l  = amp * (0.65f * std::sin(ph) + 0.25f * std::sin(ph * 2.1f + 0.4f));
            float r  = amp * (0.62f * std::sin(ph + 0.35f) + 0.28f * std::cos(ph * 2.1f - 0.2f));
            scope_left[i]    = l;
            scope_right[i]   = r;
            scope_samples[i] = 0.5f * (l + r);
            sum_l2 += l * l;
            sum_r2 += r * r;
            sum_lr += l * r;
            pl = std::max(pl, std::fabs(l));
            pr = std::max(pr, std::fabs(r));
        }
        vis_telemetry.rms_left   = static_cast<float>(std::sqrt(sum_l2 / 256.0));
        vis_telemetry.rms_right  = static_cast<float>(std::sqrt(sum_r2 / 256.0));
        vis_telemetry.peak_left  = pl;
        vis_telemetry.peak_right = pr;
        double denom = std::sqrt(sum_l2 * sum_r2);
        vis_telemetry.phase_correlation = (denom > 1e-8) ? static_cast<float>(std::clamp(sum_lr / denom, -1.0, 1.0)) : 0.0f;
        vis_telemetry.bass_energy = bass_sum / 14.0f;
        vis_telemetry.beat_onset  = is_play ? std::clamp(0.5f + 0.5f * std::sin(static_cast<float>(anim_time_sec * 8.2)), 0.0f, 1.0f) : 0.0f;
    }

    // Smooth Stereo VU / Peak Hold / Phase Correlation & Beat Pulse for Visualization Studio
    const float vu_attack  = 1.0f - std::exp(-static_cast<float>(dt_sec) / 0.025f);
    const float vu_release = 1.0f - std::exp(-static_cast<float>(dt_sec) / 0.160f);
    auto smooth_meter = [&](float cur, float tgt) -> float {
        float k = (tgt > cur) ? vu_attack : vu_release;
        return cur + (tgt - cur) * k;
    };
    vu_rms_left   = smooth_meter(vu_rms_left,   vis_telemetry.rms_left);
    vu_rms_right  = smooth_meter(vu_rms_right,  vis_telemetry.rms_right);
    vu_peak_left  = smooth_meter(vu_peak_left,  vis_telemetry.peak_left);
    vu_peak_right = smooth_meter(vu_peak_right, vis_telemetry.peak_right);

    if (vis_telemetry.peak_left >= vu_peak_hold_left) {
        vu_peak_hold_left    = vis_telemetry.peak_left;
        vu_peak_hold_timer_l = 1.15;
    } else if (vu_peak_hold_timer_l > 0.0) {
        vu_peak_hold_timer_l -= dt_sec;
    } else {
        vu_peak_hold_left = std::max(0.0f, vu_peak_hold_left - static_cast<float>(dt_sec * 0.55));
    }

    if (vis_telemetry.peak_right >= vu_peak_hold_right) {
        vu_peak_hold_right   = vis_telemetry.peak_right;
        vu_peak_hold_timer_r = 1.15;
    } else if (vu_peak_hold_timer_r > 0.0) {
        vu_peak_hold_timer_r -= dt_sec;
    } else {
        vu_peak_hold_right = std::max(0.0f, vu_peak_hold_right - static_cast<float>(dt_sec * 0.55));
    }

    const float corr_k = 1.0f - std::exp(-static_cast<float>(dt_sec) / 0.090f);
    vu_phase_corr += (vis_telemetry.phase_correlation - vu_phase_corr) * corr_k;

    // Beat pulse driven by classical bass-flux onset + optional AutoDJ beat phase
    float beat_trigger = vis_telemetry.beat_onset;
    if (playback_status == PlaybackStatus::Playing && autodj_enabled) {
        const uint8_t beat_bar = autodj_telemetry.beat_in_bar % 4U;
        if (beat_bar != prev_autodj_beat_bar) {
            prev_autodj_beat_bar = beat_bar;
            beat_trigger = std::max(beat_trigger, (beat_bar == 0) ? 1.0f : 0.72f);
        }
    } else {
        prev_autodj_beat_bar = 255;
    }
    if (beat_trigger > vis_beat_pulse) {
        vis_beat_pulse = vis_beat_pulse * 0.25f + beat_trigger * 0.75f;
    } else {
        vis_beat_pulse = std::max(0.0f, vis_beat_pulse - static_cast<float>(dt_sec * 3.2));
    }

    // Push rolling columns into Waterfall Spectrogram buffer (~45 columns/sec while playing)
    if (spectrogram_history.size() != static_cast<size_t>(kSpectrogramCols * 64)) {
        spectrogram_history.assign(static_cast<size_t>(kSpectrogramCols * 64), 0.02f);
        spectrogram_write_col = 0;
    }
    if (playback_status == PlaybackStatus::Playing) {
        spectrogram_accum_sec += dt_sec;
        constexpr double kSpecStepSec = 1.0 / 45.0;
        while (spectrogram_accum_sec >= kSpecStepSec) {
            spectrogram_accum_sec -= kSpecStepSec;
            float* col_dst = &spectrogram_history[static_cast<size_t>(spectrogram_write_col) * 64];
            std::memcpy(col_dst, spectrum_bars, 64 * sizeof(float));
            spectrogram_write_col = (spectrogram_write_col + 1) % kSpectrogramCols;
            spectrogram_dirty     = true;
        }
    }
}

void UiState::refresh_browser_dir(const std::string& path) {
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::path p = fs::canonical(path, ec);
    if (ec) {
        p = fs::current_path(ec);
    }
    browser_current_dir = p.string();
    browser_entries.clear();

    if (p.has_parent_path() && p.parent_path() != p) {
        browser_entries.emplace_back("..", true);
    }

    for (const auto& entry : fs::directory_iterator(p, fs::directory_options::skip_permission_denied, ec)) {
        if (ec) break;
        std::string name = entry.path().filename().string();
        if (name.empty()) continue;
        bool is_dir = entry.is_directory(ec);
        browser_entries.emplace_back(name, is_dir);
    }

    std::sort(browser_entries.begin(), browser_entries.end(),
              [](const auto& a, const auto& b) {
                  if (a.first == "..") return true;
                  if (b.first == "..") return false;
                  if (a.second != b.second) return a.second > b.second;
                  return a.first < b.first;
              });
    browser_selected_idx = 0;
}

const UiTrack* UiState::current_track() const {
    if (has_cached_active_track) return &cached_active_track;
    if (queue_track_indices.empty() || all_tracks.empty()) return nullptr;
    if (active_queue_pos < 0 || active_queue_pos >= static_cast<int>(queue_track_indices.size())) return nullptr;
    int track_idx = queue_track_indices[active_queue_pos];
    if (track_idx < 0 || track_idx >= static_cast<int>(all_tracks.size())) return nullptr;
    return &all_tracks[track_idx];
}

UiTrack* UiState::current_track_mut() {
    if (has_cached_active_track) return &cached_active_track;
    if (queue_track_indices.empty() || all_tracks.empty()) return nullptr;
    if (active_queue_pos < 0 || active_queue_pos >= static_cast<int>(queue_track_indices.size())) return nullptr;
    int track_idx = queue_track_indices[active_queue_pos];
    if (track_idx < 0 || track_idx >= static_cast<int>(all_tracks.size())) return nullptr;
    return &all_tracks[track_idx];
}

std::string UiState::format_time(double seconds, bool negative_prefix) {
    int total_sec = static_cast<int>(std::max(0.0, std::floor(seconds)));
    int mins = total_sec / 60;
    int secs = total_sec % 60;
    char buf[32];
    if (mins >= 60) {
        int hrs = mins / 60;
        mins %= 60;
        std::snprintf(buf, sizeof(buf), "%s%d:%02d:%02d", negative_prefix ? "-" : "", hrs, mins, secs);
    } else {
        std::snprintf(buf, sizeof(buf), "%s%02d:%02d", negative_prefix ? "-" : "", mins, secs);
    }
    return std::string(buf);
}

std::string UiState::format_time_mmss(double seconds) {
    int total_sec = static_cast<int>(std::max(0.0, std::floor(seconds)));
    int mins = total_sec / 60;
    int secs = total_sec % 60;
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%02d:%02d", mins, secs);
    return std::string(buf);
}

std::string UiState::format_file_size(uint64_t bytes) {
    char buf[32];
    if (bytes >= (1024ULL * 1024ULL * 1024ULL)) {
        std::snprintf(buf, sizeof(buf), "%.2f GB", static_cast<double>(bytes) / (1024.0 * 1024.0 * 1024.0));
    } else if (bytes >= (1024ULL * 1024ULL)) {
        std::snprintf(buf, sizeof(buf), "%.1f MB", static_cast<double>(bytes) / (1024.0 * 1024.0));
    } else if (bytes >= 1024ULL) {
        std::snprintf(buf, sizeof(buf), "%.1f KB", static_cast<double>(bytes) / 1024.0);
    } else {
        std::snprintf(buf, sizeof(buf), "%llu B", static_cast<unsigned long long>(bytes));
    }
    return std::string(buf);
}

std::string UiState::format_timestamp(int64_t unix_sec) {
    if (unix_sec <= 0) return "---";
    std::time_t tt = static_cast<std::time_t>(unix_sec);
    std::tm tm_buf{};
    if (!localtime_r(&tt, &tm_buf)) return "---";
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d %02d:%02d",
                  tm_buf.tm_year + 1900, tm_buf.tm_mon + 1, tm_buf.tm_mday,
                  tm_buf.tm_hour, tm_buf.tm_min);
    return std::string(buf);
}

std::string UiState::format_gain_db(bool has_gain, float gain_db) {
    if (!has_gain) return "---";
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%+.2f dB", gain_db);
    return std::string(buf);
}

const char* UiState::camelot_key_name(uint8_t key) {
    static const char* kCamelotNames[24] = {
        "1A", "2A", "3A", "4A", "5A", "6A", "7A", "8A", "9A", "10A", "11A", "12A",
        "1B", "2B", "3B", "4B", "5B", "6B", "7B", "8B", "9B", "10B", "11B", "12B"
    };
    return kCamelotNames[key % 24];
}

} // namespace xcm
