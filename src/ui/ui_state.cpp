#include "ui/ui_state.hpp"
#include "audio/audio_engine.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>
#include <set>
#include <unordered_map>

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
        case COL_BPM_KEY:
            if (std::fabs(a.bpm - b.bpm) > 0.05f) {
                return (a.bpm < b.bpm) ? -1 : 1;
            }
            return (a.camelot_key < b.camelot_key) ? -1 : (a.camelot_key > b.camelot_key ? 1 : 0);
        case COL_BITRATE:
            return (a.bitrate_kbps < b.bitrate_kbps) ? -1 : (a.bitrate_kbps > b.bitrate_kbps ? 1 : 0);
        case COL_PLAY_COUNT:
            return (a.play_count < b.play_count) ? -1 : (a.play_count > b.play_count ? 1 : 0);
        case COL_LENGTH:
            return (a.duration_sec < b.duration_sec) ? -1 : (a.duration_sec > b.duration_sec ? 1 : 0);
        default:
            return 0;
    }
}

UiTrack db_record_to_ui_track(const DbTrackRecord& r) {
    UiTrack t;
    t.track_id        = r.track_id;
    t.filepath        = r.filepath;
    t.title           = r.title;
    t.artist          = r.artist;
    t.album           = r.album;
    t.genre           = r.genre;
    t.year            = r.year;
    t.track_num       = r.track_num;
    t.disc_num        = std::max(1, r.disc_num);
    t.duration_sec    = r.duration_sec;
    t.bitrate_kbps    = r.bitrate_kbps;
    t.sample_rate_hz  = r.sample_rate;
    t.channels        = r.channels;
    t.file_size_bytes = r.file_size;
    t.rating          = r.rating;
    t.play_count      = r.play_count;
    t.last_played_at  = r.last_played_at;
    t.bpm             = r.nominal_bpm;
    t.camelot_key     = r.camelot_key;
    t.global_energy   = r.global_energy;
    t.vocal_activity  = r.vocal_activity;
    t.mir_status      = r.mir_status;
    t.num_beats       = r.num_beats;
    return t;
}

DbTrackRecord ui_track_to_db_record(const UiTrack& t, int64_t mtime = 0) {
    DbTrackRecord r;
    r.track_id       = t.track_id;
    r.filepath       = t.filepath;
    r.mtime          = mtime;
    r.file_size      = t.file_size_bytes;
    r.title          = t.title;
    r.artist         = t.artist;
    r.artist_hash    = DatabaseManager::compute_string_hash32(DatabaseManager::normalize_for_hash(t.artist));
    r.album          = t.album;
    r.album_hash     = DatabaseManager::compute_string_hash32(DatabaseManager::normalize_for_hash(t.album));
    r.genre          = t.genre;
    r.year           = t.year;
    r.track_num      = t.track_num;
    r.disc_num       = std::max(1, t.disc_num);
    r.duration_sec   = t.duration_sec;
    r.bitrate_kbps   = t.bitrate_kbps;
    r.sample_rate    = t.sample_rate_hz;
    r.channels       = t.channels;
    r.rating         = t.rating;
    r.play_count     = t.play_count;
    r.last_played_at = t.last_played_at;
    r.mir_status     = t.mir_status;
    r.nominal_bpm    = t.bpm;
    r.camelot_key    = t.camelot_key;
    r.global_energy  = t.global_energy;
    r.vocal_activity = t.vocal_activity;
    r.num_beats      = t.num_beats;
    return r;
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
    reset_shuffle_history();
    active_queue_pos = 0;
    selected_queue_pos = 0;
    elapsed_sec = 0.0;
    seek_bar_dragging = false;
    seek_preview_sec = 0.0f;
    playback_status = PlaybackStatus::Stopped;
    table_column_mask = kDefaultTrackTableColMask;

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

        // If library is empty on initial launch and we have watched folders, start background scan;
        // otherwise if any existing tracks still have pending MIR status (0), start background MIR indexing!
        if (all_tracks.empty() && !watched_folders.empty()) {
            trigger_library_rescan();
        } else {
            bool has_pending_mir = false;
            for (const auto& t : all_tracks) {
                if (t.mir_status == 0) {
                    has_pending_mir = true;
                    break;
                }
            }
            if (has_pending_mir) {
                trigger_mir_indexing(false);
            }
        }
    } else {
        rebuild_library_filters();
    }

    refresh_portable_devices();
    refresh_browser_dir(default_music_dir);

    if (db_manager) {
        load_session_from_db();
    }
}

void UiState::reload_from_database() {
    if (!db_manager) {
        rebuild_library_filters();
        return;
    }

    // Preserve currently queued & active track_ids across database reloads
    uint64_t active_tid = 0;
    if (const UiTrack* cur = current_track()) {
        active_tid = cur->track_id;
    }
    std::vector<uint64_t> prev_queue_tids;
    prev_queue_tids.reserve(queue_track_indices.size());
    for (int idx : queue_track_indices) {
        if (idx >= 0 && idx < static_cast<int>(all_tracks.size())) {
            prev_queue_tids.push_back(all_tracks[idx].track_id);
        }
    }

    // Reload watched folders
    watched_folders.clear();
    for (const auto& f : db_manager->list_library_folders()) {
        watched_folders.push_back(f.path);
    }

    // Reload tracks
    auto db_tracks = db_manager->load_all_tracks();
    all_tracks.clear();
    all_tracks.reserve(db_tracks.size());
    std::unordered_map<uint64_t, int> id_to_idx;
    id_to_idx.reserve(db_tracks.size());

    for (const auto& r : db_tracks) {
        int idx = static_cast<int>(all_tracks.size());
        id_to_idx[r.track_id] = idx;
        all_tracks.push_back(db_record_to_ui_track(r));
    }

    // Rebuild queue indices mapped to new all_tracks vector
    queue_track_indices.clear();
    int restored_active_pos = 0;
    for (uint64_t tid : prev_queue_tids) {
        auto it = id_to_idx.find(tid);
        if (it != id_to_idx.end()) {
            if (tid == active_tid) {
                restored_active_pos = static_cast<int>(queue_track_indices.size());
            }
            queue_track_indices.push_back(it->second);
        }
    }
    active_queue_pos = restored_active_pos;
    selected_queue_pos = std::clamp(selected_queue_pos, 0, std::max(0, static_cast<int>(queue_track_indices.size()) - 1));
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

    size_t mir_done = 0;
    for (const auto& t : all_tracks) {
        if (t.mir_status == 1) mir_done++;
    }

    char msg[192];
    if (scanner.files_rejected() > 0) {
        std::snprintf(msg, sizeof(msg), "SQLite WAL Library: %zu tracks (%zu MIR analyzed, %zu skipped), %zu playlists",
                      all_tracks.size(), mir_done, scanner.files_rejected(), playlists.size());
    } else {
        std::snprintf(msg, sizeof(msg), "SQLite WAL Library: %zu tracks (%zu MIR analyzed), %zu playlists",
                      all_tracks.size(), mir_done, playlists.size());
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
    library_status_msg = "Running Pass 2 AutoDJ MIR STFT analysis...";
    mir_indexer.start_async_indexing(*db_manager, reanalyze_all);
}

void UiState::rebuild_autodj_planner_pool() {
    if (!db_manager) return;

    std::vector<uint64_t> filter_ids;
    const std::vector<uint64_t>* filter_ptr = nullptr;

    if (autodj_source_idx == 0 && !queue_track_indices.empty()) {
        filter_ids.reserve(queue_track_indices.size());
        for (int idx : queue_track_indices) {
            if (idx >= 0 && idx < static_cast<int>(all_tracks.size())) {
                filter_ids.push_back(all_tracks[idx].track_id);
            }
        }
        if (filter_ids.size() >= 2) {
            filter_ptr = &filter_ids;
        }
    } else if (autodj_source_idx == 2 && !filtered_track_indices.empty()) {
        filter_ids.reserve(filtered_track_indices.size());
        for (int idx : filtered_track_indices) {
            if (idx >= 0 && idx < static_cast<int>(all_tracks.size())) {
                filter_ids.push_back(all_tracks[idx].track_id);
            }
        }
        if (filter_ids.size() >= 2) {
            filter_ptr = &filter_ids;
        }
    }

    autodj_planner.rebuild_graph_from_db(*db_manager, filter_ptr);
}

void UiState::compute_autodj_next_plan(bool commit_step) {
    if (all_tracks.empty()) return;

    if (autodj_planner.nodes().empty() && db_manager) {
        rebuild_autodj_planner_pool();
    }
    if (autodj_planner.nodes().empty()) return;

    autodj_deck_a_track = std::clamp(autodj_deck_a_track, 0, static_cast<int>(all_tracks.size()) - 1);
    const UiTrack& trk_a = all_tracks[autodj_deck_a_track];
    uint64_t deck_a_tid = trk_a.track_id;

    TransitionPlanResult plan = autodj_planner.plan_next_transition(deck_a_tid, commit_step, false);
    if (!plan.valid) return;

    autodj_active_template      = plan.command.template_id;
    autodj_tracks_played_in_arc = plan.arc_step;

    for (int i = 0; i < static_cast<int>(all_tracks.size()); ++i) {
        if (all_tracks[i].track_id == plan.command.incoming_track_id) {
            autodj_deck_b_track = i;
            break;
        }
    }

    if (audio_engine && autodj_deck_b_track >= 0 && autodj_deck_b_track < static_cast<int>(all_tracks.size())) {
        const PlannerTrackNode* pn_a = autodj_planner.find_node(deck_a_tid);
        if (pn_a) {
            audio_engine->set_deck_a_beat_grid(pn_a->nominal_bpm, pn_a->beat_timestamps, pn_a->is_downbeat);
        } else {
            audio_engine->set_deck_a_beat_grid(trk_a.bpm, {}, {});
        }

        const UiTrack& next_b = all_tracks[autodj_deck_b_track];
        audio_engine->load_deck_b(next_b.filepath, next_b.bpm, next_b.camelot_key, next_b.duration_sec);

        const PlannerTrackNode* pn_b = autodj_planner.find_node(next_b.track_id);
        if (pn_b) {
            audio_engine->set_deck_b_beat_grid(pn_b->nominal_bpm, pn_b->beat_timestamps, pn_b->is_downbeat);
        } else {
            audio_engine->set_deck_b_beat_grid(next_b.bpm, {}, {});
        }

        audio_engine->schedule_autodj_transition(plan.command, false);
        autodj_prefetch_triggered = true;
    }
}

void UiState::trigger_autodj_transition_now() {
    if (all_tracks.empty()) return;
    autodj_enabled = true;
    if (!queue_track_indices.empty()) {
        int qpos = std::clamp(active_queue_pos, 0, static_cast<int>(queue_track_indices.size()) - 1);
        autodj_deck_a_track = std::clamp(queue_track_indices[qpos], 0, static_cast<int>(all_tracks.size()) - 1);
    }
    if (!autodj_planner.last_plan().valid ||
        autodj_planner.last_plan().command.outgoing_track_id != all_tracks[autodj_deck_a_track].track_id) {
        compute_autodj_next_plan(false);
    }
    autodj_transition_active   = true;
    autodj_transition_progress = 0.0f;
    autodj_prefetch_triggered  = true;
    if (audio_engine) {
        audio_engine->set_autodj_enabled(true);
        audio_engine->trigger_autodj_transition_now(autodj_active_template);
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
    reset_shuffle_history();
    db_manager->clear_all_tracks();
    reload_from_database();
    library_status_msg = "Cleared all tracks from SQLite database.";
}

void UiState::set_track_rating(int track_idx, int rating) {
    if (track_idx < 0 || track_idx >= static_cast<int>(all_tracks.size())) return;
    int clamped = std::clamp(rating, 0, 5);
    all_tracks[track_idx].rating = clamped;
    if (db_manager) {
        db_manager->update_track_rating(all_tracks[track_idx].track_id, clamped);
    }
}

void UiState::create_new_playlist(const std::string& name, bool from_current_queue) {
    if (!db_manager || name.empty()) return;
    int64_t pid = db_manager->create_playlist(name);
    if (pid > 0 && from_current_queue) {
        std::vector<uint64_t> tids;
        tids.reserve(queue_track_indices.size());
        for (int idx : queue_track_indices) {
            if (idx >= 0 && idx < static_cast<int>(all_tracks.size())) {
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
    reset_shuffle_history();
    load_active_queue_track(auto_play);
}

void UiState::save_current_queue_to_selected_playlist() {
    if (!db_manager || playlists.empty()) return;
    int idx = std::clamp(selected_playlist_idx, 0, static_cast<int>(playlists.size()) - 1);
    std::vector<uint64_t> tids;
    tids.reserve(queue_track_indices.size());
    for (int tidx : queue_track_indices) {
        if (tidx >= 0 && tidx < static_cast<int>(all_tracks.size())) {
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

    std::vector<DbTrackRecord> newly_scanned;
    std::vector<int> new_queue;
    for (const auto& fp : filepaths) {
        auto it = path_map.find(fp);
        if (it != path_map.end()) {
            new_queue.push_back(it->second);
        } else {
            DbTrackRecord rec;
            if (LibraryScanner::scan_single_file(fp, rec)) {
                newly_scanned.push_back(rec);
                int new_idx = static_cast<int>(all_tracks.size());
                all_tracks.push_back(db_record_to_ui_track(rec));
                path_map[rec.filepath] = new_idx;
                new_queue.push_back(new_idx);
            }
        }
    }

    if (db_manager && !newly_scanned.empty()) {
        db_manager->upsert_tracks_batch(newly_scanned);
    }

    if (!new_queue.empty()) {
        queue_track_indices = std::move(new_queue);
        active_queue_pos = 0;
        selected_queue_pos = 0;
        reset_shuffle_history();
        rebuild_library_filters();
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
    shuffle_history_cursor = -1;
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
    const UiTrack* cur = current_track();
    if (!cur) {
        playback_status = PlaybackStatus::Stopped;
        elapsed_sec = 0.0;
        cover_art_rgba.clear();
        cover_art_width = 0;
        cover_art_height = 0;
        cover_art_uri.clear();
        cover_art_dirty = true;
        if (audio_engine) audio_engine->stop();
        return;
    }

    elapsed_sec = 0.0;
    seek_bar_dragging = false;
    seek_preview_sec = 0.0f;
    autodj_prefetch_triggered = false;

    if (!queue_track_indices.empty()) {
        int qpos = std::clamp(active_queue_pos, 0, static_cast<int>(queue_track_indices.size()) - 1);
        autodj_deck_a_track = std::clamp(queue_track_indices[qpos], 0, std::max(0, static_cast<int>(all_tracks.size()) - 1));
    }

    if (audio_engine) {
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

        const PlannerTrackNode* pn_a = autodj_planner.find_node(cur->track_id);
        if (pn_a) {
            audio_engine->set_deck_a_beat_grid(pn_a->nominal_bpm, pn_a->beat_timestamps, pn_a->is_downbeat);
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

        if (autodj_enabled) {
            compute_autodj_next_plan(false);
        }
    }

    playback_status = auto_play ? PlaybackStatus::Playing : PlaybackStatus::Paused;
    record_shuffle_visit(active_queue_pos);

    // Extract embedded or folder cover art via TagLib + stb_image & resolve MPRIS2 artUrl
    LibraryScanner::extract_cover_art_rgba(
        cur->filepath, cover_art_width, cover_art_height, cover_art_rgba, &cover_art_uri);
    cover_art_dirty = true;

    // Record play in SQLite play_history
    if (auto_play && db_manager && cur->track_id != 0) {
        db_manager->record_play_history(cur->track_id, autodj_enabled);
        if (UiTrack* mut_cur = current_track_mut()) {
            mut_cur->play_count++;
        }
        history_records = db_manager->load_play_history(200);
    }
}

void UiState::transport_play() {
    if (queue_track_indices.empty()) {
        // If queue is empty but library has tracks, enqueue selected or first track
        if (!filtered_track_indices.empty()) {
            int row = std::clamp(selected_library_row, 0, static_cast<int>(filtered_track_indices.size()) - 1);
            queue_track_indices.push_back(filtered_track_indices[row]);
            active_queue_pos = 0;
            selected_queue_pos = 0;
            reset_shuffle_history();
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
    elapsed_sec = 0.0;
    seek_bar_dragging = false;
    seek_preview_sec = 0.0f;
    if (audio_engine) {
        audio_engine->stop();
    }
}

void UiState::transport_prev() {
    if (queue_track_indices.empty()) return;
    if (elapsed_sec > 4.0) {
        transport_seek(0.0);
        return;
    }

    // If Shuffle is enabled and we have visited previous tracks in shuffle_history, step back through them
    if (shuffle_enabled && shuffle_history_cursor > 0 &&
        shuffle_history_cursor < static_cast<int>(shuffle_history.size())) {
        shuffle_history_cursor--;
        int prev_pos = shuffle_history[shuffle_history_cursor];
        if (prev_pos >= 0 && prev_pos < static_cast<int>(queue_track_indices.size())) {
            active_queue_pos   = prev_pos;
            selected_queue_pos = active_queue_pos;
            load_active_queue_track(playback_status == PlaybackStatus::Playing);
            return;
        }
    }

    if (active_queue_pos > 0) {
        active_queue_pos--;
    } else if (repeat_mode == RepeatMode::All) {
        active_queue_pos = static_cast<int>(queue_track_indices.size()) - 1;
    }
    selected_queue_pos = active_queue_pos;
    load_active_queue_track(playback_status == PlaybackStatus::Playing);
}

void UiState::transport_next() {
    if (queue_track_indices.empty()) return;

    if (shuffle_enabled && queue_track_indices.size() > 1) {
        // Ensure current track is in shuffle_history
        if (shuffle_history.empty()) {
            record_shuffle_visit(active_queue_pos);
        }

        // 1. If we previously stepped backward with Prev, replay forward through shuffle_history
        if (shuffle_history_cursor >= 0 &&
            shuffle_history_cursor + 1 < static_cast<int>(shuffle_history.size())) {
            shuffle_history_cursor++;
            int next_pos = shuffle_history[shuffle_history_cursor];
            if (next_pos >= 0 && next_pos < static_cast<int>(queue_track_indices.size())) {
                active_queue_pos   = next_pos;
                selected_queue_pos = active_queue_pos;
                load_active_queue_track(playback_status == PlaybackStatus::Playing);
                return;
            }
        }

        // 2. Otherwise pick an unvisited track from the current cycle (or any track != active_queue_pos)
        const int q_size = static_cast<int>(queue_track_indices.size());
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
        record_shuffle_visit(active_queue_pos);
    } else if (active_queue_pos + 1 < static_cast<int>(queue_track_indices.size())) {
        active_queue_pos++;
    } else if (repeat_mode == RepeatMode::All) {
        active_queue_pos = 0;
    } else {
        transport_stop();
        return;
    }

    selected_queue_pos = active_queue_pos;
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

void UiState::play_external_file(const std::string& filepath) {
    DbTrackRecord rec;
    std::string err_msg;
    if (!LibraryScanner::scan_single_file(filepath, rec, &err_msg)) {
        playback_error_msg = err_msg.empty()
                                 ? ("Cannot play incompatible or corrupted file: " + filepath)
                                 : err_msg;
        library_status_msg        = playback_error_msg;
        show_playback_error_modal = true;
        return;
    }

    if (db_manager) {
        db_manager->upsert_track(rec);
    }

    // Check if track already exists in all_tracks
    int found_idx = -1;
    for (int i = 0; i < static_cast<int>(all_tracks.size()); ++i) {
        if (all_tracks[i].filepath == rec.filepath || all_tracks[i].track_id == rec.track_id) {
            all_tracks[i] = db_record_to_ui_track(rec);
            found_idx = i;
            break;
        }
    }
    if (found_idx < 0) {
        found_idx = static_cast<int>(all_tracks.size());
        all_tracks.push_back(db_record_to_ui_track(rec));
    }

    queue_track_indices.push_back(found_idx);
    active_queue_pos = static_cast<int>(queue_track_indices.size()) - 1;
    selected_queue_pos = active_queue_pos;

    rebuild_library_filters();
    load_active_queue_track(true);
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
    std::string q(search_query);
    std::set<std::string> active_artists;
    if (selected_artist_mask.size() == artist_filters.size() &&
        !selected_artist_mask.empty() && selected_artist_mask[0] == 0) {
        for (size_t i = 1; i < artist_filters.size(); ++i) {
            if (selected_artist_mask[i] != 0) {
                active_artists.insert(artist_filters[i].first);
            }
        }
    } else if (selected_artist_idx > 0 && selected_artist_idx < static_cast<int>(artist_filters.size())) {
        active_artists.insert(artist_filters[selected_artist_idx].first);
    }

    std::vector<int> out;
    for (int i = 0; i < static_cast<int>(all_tracks.size()); ++i) {
        const auto& t = all_tracks[i];
        bool matches_q = q.empty() ||
                         contains_case_insensitive(t.title, q) ||
                         contains_case_insensitive(t.artist, q) ||
                         contains_case_insensitive(t.album, q) ||
                         contains_case_insensitive(t.genre, q);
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

void UiState::rebuild_library_filters() {
    std::string q(search_query);

    // Preserve currently selected artist names and album labels prior to rebuilding filter lists
    std::set<std::string> prev_selected_artists;
    if (selected_artist_mask.size() == artist_filters.size() &&
        !selected_artist_mask.empty() && selected_artist_mask[0] == 0) {
        for (size_t i = 1; i < artist_filters.size(); ++i) {
            if (selected_artist_mask[i] != 0) {
                prev_selected_artists.insert(artist_filters[i].first);
            }
        }
    } else if (selected_artist_idx > 0 && selected_artist_idx < static_cast<int>(artist_filters.size())) {
        prev_selected_artists.insert(artist_filters[selected_artist_idx].first);
    }

    std::set<std::string> prev_selected_albums;
    if (selected_album_mask.size() == album_filters.size() &&
        !selected_album_mask.empty() && selected_album_mask[0] == 0) {
        for (size_t i = 1; i < album_filters.size(); ++i) {
            if (selected_album_mask[i] != 0) {
                prev_selected_albums.insert(album_filters[i].first);
            }
        }
    } else if (selected_album_idx > 0 && selected_album_idx < static_cast<int>(album_filters.size())) {
        prev_selected_albums.insert(album_filters[selected_album_idx].first);
    }

    // 1. Collect matching artists across tracks matching search_query
    std::map<std::string, int> artist_counts;
    int total_search_matches = 0;
    for (const auto& t : all_tracks) {
        bool matches_q = q.empty() ||
                         contains_case_insensitive(t.title, q) ||
                         contains_case_insensitive(t.artist, q) ||
                         contains_case_insensitive(t.album, q) ||
                         contains_case_insensitive(t.genre, q);
        if (matches_q) {
            artist_counts[t.artist]++;
            total_search_matches++;
        }
    }

    artist_filters.clear();
    artist_filters.emplace_back("All Artists", total_search_matches);
    for (const auto& kv : artist_counts) {
        artist_filters.emplace_back(kv.first, kv.second);
    }

    // Rebuild selected_artist_mask & active_artists set
    selected_artist_mask.assign(artist_filters.size(), 0);
    std::set<std::string> active_artists;
    int first_artist_idx = 0;
    for (int i = 1; i < static_cast<int>(artist_filters.size()); ++i) {
        if (prev_selected_artists.count(artist_filters[i].first) > 0) {
            selected_artist_mask[i] = 1;
            active_artists.insert(artist_filters[i].first);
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

    // 2. Collect matching albums for selected artist(s) + search_query
    std::map<std::string, int> album_counts;
    int total_artist_matches = 0;
    for (const auto& t : all_tracks) {
        bool matches_q = q.empty() ||
                         contains_case_insensitive(t.title, q) ||
                         contains_case_insensitive(t.artist, q) ||
                         contains_case_insensitive(t.album, q) ||
                         contains_case_insensitive(t.genre, q);
        bool matches_artist = active_artists.empty() || (active_artists.count(t.artist) > 0);
        if (matches_q && matches_artist) {
            std::string album_label = (t.year > 0)
                ? (t.album + " (" + std::to_string(t.year) + ")")
                : t.album;
            album_counts[album_label]++;
            total_artist_matches++;
        }
    }

    album_filters.clear();
    album_filters.emplace_back("All Albums", total_artist_matches);
    for (const auto& kv : album_counts) {
        album_filters.emplace_back(kv.first, kv.second);
    }

    // Rebuild selected_album_mask & active_albums set
    selected_album_mask.assign(album_filters.size(), 0);
    std::set<std::string> active_albums;
    int first_album_idx = 0;
    for (int i = 1; i < static_cast<int>(album_filters.size()); ++i) {
        if (prev_selected_albums.count(album_filters[i].first) > 0) {
            selected_album_mask[i] = 1;
            active_albums.insert(album_filters[i].first);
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
        bool matches_q = q.empty() ||
                         contains_case_insensitive(t.title, q) ||
                         contains_case_insensitive(t.artist, q) ||
                         contains_case_insensitive(t.album, q) ||
                         contains_case_insensitive(t.genre, q);
        bool matches_artist = active_artists.empty() || (active_artists.count(t.artist) > 0);
        std::string album_label = (t.year > 0)
            ? (t.album + " (" + std::to_string(t.year) + ")")
            : t.album;
        bool matches_album = active_albums.empty() || (active_albums.count(album_label) > 0);

        if (matches_q && matches_artist && matches_album) {
            filtered_track_indices.push_back(i);
        }
    }

    sort_filtered_tracks();

    if (selected_library_row >= static_cast<int>(filtered_track_indices.size())) {
        selected_library_row = 0;
    }
}

void UiState::apply_column_sort(int col_id, bool ascending) {
    if (col_id <= COL_ROW_INDEX || col_id >= COL_COUNT) {
        return;
    }
    sort_column_idx = col_id;
    sort_ascending  = ascending;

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
    sort_column_idx = 0;
    sort_ascending  = true;
    rebuild_library_filters();
}

void UiState::sort_filtered_tracks() {
    if (filtered_track_indices.size() <= 1) {
        return;
    }

    if (sort_history.empty() && sort_column_idx > COL_ROW_INDEX && sort_column_idx < COL_COUNT) {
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
    if (col_id == COL_ROW_INDEX || col_id == COL_TITLE) return true; // Keep # and Title always visible
    return (table_column_mask & (1U << col_id)) != 0;
}

void UiState::set_column_visible(int col_id, bool visible) noexcept {
    if (col_id <= COL_ROW_INDEX || col_id == COL_TITLE || col_id >= COL_COUNT) return;
    if (visible) {
        table_column_mask |= (1U << col_id);
    } else {
        table_column_mask &= ~(1U << col_id);
    }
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

    s.queue_track_ids.reserve(queue_track_indices.size());
    for (int idx : queue_track_indices) {
        if (idx >= 0 && idx < static_cast<int>(all_tracks.size())) {
            s.queue_track_ids.push_back(all_tracks[idx].track_id);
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
    mini_vis_mode        = static_cast<MiniVisMode>(std::clamp(s.mini_vis_mode, 0, 2));
    vis_smoothing        = std::clamp(s.vis_smoothing, 0.1f, 0.95f);
    theme_id             = static_cast<ThemeId>(std::clamp(s.theme_id, 0, 3));
    workspace_tab        = static_cast<WorkspaceTab>(std::clamp(s.workspace_tab, 0, 3));
    top_deck_tab         = static_cast<TopDeckRightTab>(std::clamp(s.top_deck_tab, 0, 2));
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

    sort_column_idx    = std::clamp(s.sort_column_idx, 0, COL_COUNT - 1);
    sort_ascending     = s.sort_ascending;
    sort_history.clear();
    if (sort_column_idx > COL_ROW_INDEX) {
        sort_history.emplace_back(sort_column_idx, sort_ascending);
    }

    audio_backend_idx  = std::clamp(s.audio_backend_idx, 0, 2);
    buffer_latency_ms  = std::clamp(s.buffer_latency_ms, 4, 40);
    gapless_playback   = s.gapless_playback;
    replaygain_enabled = s.replaygain_enabled;
    close_to_tray      = s.close_to_tray;
    ui_scale_mode      = std::clamp(s.ui_scale_mode, 0, 5);
    table_column_mask  = (s.table_column_mask != 0)
                             ? (s.table_column_mask | (1U << COL_ROW_INDEX) | (1U << COL_TITLE))
                             : kDefaultTrackTableColMask;

    std::error_code ec;
    if (!s.browser_current_dir.empty() && std::filesystem::is_directory(s.browser_current_dir, ec)) {
        refresh_browser_dir(s.browser_current_dir);
    }

    sort_filtered_tracks();

    if (audio_engine) {
        audio_engine->set_volume_pan(volume_pct, pan_balance);
    }

    // Restore queue & active track + seek position
    std::unordered_map<uint64_t, int> id_to_idx;
    id_to_idx.reserve(all_tracks.size());
    for (int i = 0; i < static_cast<int>(all_tracks.size()); ++i) {
        id_to_idx[all_tracks[i].track_id] = i;
    }

    queue_track_indices.clear();
    for (uint64_t tid : s.queue_track_ids) {
        auto it = id_to_idx.find(tid);
        if (it != id_to_idx.end()) {
            queue_track_indices.push_back(it->second);
        }
    }

    reset_shuffle_history();
    if (!queue_track_indices.empty()) {
        int max_pos        = static_cast<int>(queue_track_indices.size()) - 1;
        active_queue_pos   = std::clamp(s.active_queue_pos, 0, max_pos);
        selected_queue_pos = std::clamp(s.selected_queue_pos, 0, max_pos);
        load_active_queue_track(false);
        if (s.elapsed_sec > 0.0) {
            transport_seek(s.elapsed_sec);
        }
    }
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

void UiState::tick(double dt_sec) {
    anim_time_sec += dt_sec;
    session_autosave_timer += dt_sec;
    if (session_autosave_timer >= 5.0) {
        session_autosave_timer = 0.0;
        save_session_to_db();
    }

    // Check if background TagLib scanner finished
    if (scanner.consume_scan_completed()) {
        reload_from_database();
        trigger_mir_indexing(false);
    }

    // Check if background AutoDJ MIR STFT indexer finished
    if (mir_indexer.consume_indexing_completed()) {
        reload_from_database();
    }

    if (audio_engine) {
        audio_engine->set_volume_pan(volume_pct, pan_balance);
        audio_engine->set_autodj_enabled(autodj_enabled);
        audio_engine->set_playing(playback_status == PlaybackStatus::Playing);

        if (playback_status == PlaybackStatus::Playing) {
            elapsed_sec = audio_engine->playback_pos_sec();

            // Per AutoDJ Spec Section 7: Trigger Planner & Pre-Fetcher as soon as Deck A
            // passes 50% of its scheduled playback window
            const UiTrack* cur = current_track();
            double window_end = cur ? cur->duration_sec : audio_engine->track_duration_sec();
            if (autodj_planner.last_plan().valid && autodj_planner.last_plan().command.out_cue.timestamp_sec > 1.0) {
                window_end = autodj_planner.last_plan().command.out_cue.timestamp_sec;
            }
            if (autodj_enabled && !autodj_prefetch_triggered &&
                !autodj_transition_active && !autodj_telemetry.transition_active &&
                window_end > 1.0 && elapsed_sec >= 0.5 * window_end) {
                autodj_prefetch_triggered = true;
                compute_autodj_next_plan(false);
            }
        }

        // Check if an automated AutoDJ transition (T1-T4) completed and promoted Deck B -> Deck A
        if (audio_engine->consume_autodj_transition_completed() && !all_tracks.empty()) {
            autodj_deck_a_track = std::clamp(autodj_deck_b_track, 0, static_cast<int>(all_tracks.size()) - 1);
            autodj_transition_active   = false;
            autodj_transition_progress = 0.0f;
            autodj_prefetch_triggered  = false;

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
                active_queue_pos = static_cast<int>(queue_track_indices.size()) - 1;
            }
            selected_queue_pos = active_queue_pos;
            elapsed_sec = audio_engine->playback_pos_sec();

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

        autodj_telemetry = audio_engine->autodj_telemetry();
        if (autodj_telemetry.transition_active) {
            autodj_transition_active   = true;
            autodj_transition_progress = autodj_telemetry.transition_progress;
            autodj_active_template     = autodj_telemetry.active_template;
        } else {
            autodj_transition_active   = false;
            autodj_transition_progress = 0.0f;
        }

        if (audio_engine->consume_track_finished()) {
            if (autodj_enabled && !all_tracks.empty()) {
                // If Deck A finished while AutoDJ is enabled, advance to planned Deck B track
                autodj_deck_a_track = std::clamp(autodj_deck_b_track, 0, static_cast<int>(all_tracks.size()) - 1);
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
                    active_queue_pos = static_cast<int>(queue_track_indices.size()) - 1;
                }
                selected_queue_pos = active_queue_pos;
                load_active_queue_track(true);
                compute_autodj_next_plan(true);
            } else if (repeat_mode == RepeatMode::One) {
                transport_seek(0.0);
                transport_play();
            } else {
                transport_next();
            }
        }
    } else {
        const UiTrack* cur = current_track();
        if (playback_status == PlaybackStatus::Playing && cur) {
            elapsed_sec += dt_sec;
            if (elapsed_sec >= cur->duration_sec) {
                if (repeat_mode == RepeatMode::One) {
                    elapsed_sec = 0.0;
                } else {
                    transport_next();
                }
            }
        }
        if (autodj_enabled && autodj_transition_active && !all_tracks.empty()) {
            autodj_transition_progress += static_cast<float>(dt_sec * 0.08);
            if (autodj_transition_progress >= 1.0f) {
                autodj_transition_progress = 0.0f;
                autodj_transition_active = false;
                autodj_deck_a_track = autodj_deck_b_track % static_cast<int>(all_tracks.size());
                compute_autodj_next_plan(true);
            }
        }
    }

    // Update FFT spectrum bars & oscilloscope waveform from real AudioEngine DSP stream
    bool updated_from_fft = false;
    if (audio_engine) {
        updated_from_fft = audio_engine->update_visualizer(
            spectrum_bars, spectrum_peaks, scope_samples, vis_smoothing, dt_sec
        );
    }

    if (!updated_from_fft && !audio_engine) {
        for (int i = 0; i < 64; ++i) {
            float target = 0.03f;
            if (playback_status == PlaybackStatus::Playing) {
                float freq_norm = static_cast<float>(i) / 63.0f;
                float beat_pulse = 0.5f + 0.5f * std::sin(static_cast<float>(anim_time_sec * 8.2) - freq_norm * 2.5f);
                float sub_harm   = 0.5f + 0.5f * std::cos(static_cast<float>(anim_time_sec * 13.7) + i * 0.6f);
                float tilt       = 1.0f - 0.55f * freq_norm;
                target = std::clamp((0.25f + 0.45f * beat_pulse * beat_pulse + 0.28f * sub_harm) * tilt, 0.04f, 0.98f);
            }
            spectrum_bars[i] = spectrum_bars[i] * vis_smoothing + target * (1.0f - vis_smoothing);
            if (spectrum_bars[i] > spectrum_peaks[i]) {
                spectrum_peaks[i] = spectrum_bars[i];
            } else {
                spectrum_peaks[i] = std::max(0.02f, spectrum_peaks[i] - static_cast<float>(dt_sec * 0.32));
            }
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
    if (queue_track_indices.empty() || all_tracks.empty()) return nullptr;
    int pos = std::clamp(active_queue_pos, 0, static_cast<int>(queue_track_indices.size()) - 1);
    int track_idx = queue_track_indices[pos];
    if (track_idx < 0 || track_idx >= static_cast<int>(all_tracks.size())) return nullptr;
    return &all_tracks[track_idx];
}

UiTrack* UiState::current_track_mut() {
    if (queue_track_indices.empty() || all_tracks.empty()) return nullptr;
    int pos = std::clamp(active_queue_pos, 0, static_cast<int>(queue_track_indices.size()) - 1);
    int track_idx = queue_track_indices[pos];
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

const char* UiState::camelot_key_name(uint8_t key) {
    static const char* kCamelotNames[24] = {
        "1A", "2A", "3A", "4A", "5A", "6A", "7A", "8A", "9A", "10A", "11A", "12A",
        "1B", "2B", "3B", "4B", "5B", "6B", "7B", "8B", "9B", "10B", "11B", "12B"
    };
    return kCamelotNames[key % 24];
}

} // namespace xcm
