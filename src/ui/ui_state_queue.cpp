#include "ui/ui_state_internal.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <random>
#include <set>
#include <unordered_map>

namespace xcm {

using namespace ui_detail;

void UiState::reset_shuffle_history() {
    shuffle_history.clear();
    shuffle_history_cursor   = -1;
    pending_shuffle_next_pos = -1;
    invalidate_standard_next_preload();
}

void UiState::invalidate_standard_next_preload() {
    async_worker.cancel_preload_next();
    preload_inflight_qpos = -1;
    preload_inflight_filepath.clear();
    preloaded_next_queue_pos = -1;
    preloaded_next_filepath.clear();
    if (audio_engine && !audio_engine->is_standard_crossfade_active()) {
        audio_engine->clear_next_queue_track();
    }
}

int UiState::peek_next_queue_pos() {
    if (has_cached_active_track || queue_track_indices.empty()) {
        return -1;
    }
    const int q_size = static_cast<int>(queue_track_indices.size());
    auto is_qpos_playable = [&](int pos) -> bool {
        if (pos < 0 || pos >= q_size) return false;
        const int tidx = queue_track_indices[pos];
        if (tidx < 0 || tidx >= static_cast<int>(all_tracks.size())) return false;
        return !all_tracks[tidx].is_offline_remote;
    };

    if (repeat_mode == RepeatMode::One) {
        const int cur = std::clamp(active_queue_pos, 0, q_size - 1);
        return is_qpos_playable(cur) ? cur : -1;
    }

    if (shuffle_enabled && q_size > 1) {
        if (shuffle_history.empty()) {
            record_shuffle_visit(active_queue_pos);
        }
        // Replay forward through shuffle_history if user stepped backward with Prev
        if (shuffle_history_cursor >= 0 &&
            shuffle_history_cursor + 1 < static_cast<int>(shuffle_history.size())) {
            int next_pos = shuffle_history[shuffle_history_cursor + 1];
            if (is_qpos_playable(next_pos)) {
                return next_pos;
            }
        }
        // Reuse already pre-chosen next shuffle position so Gapless/Crossfade and Next stay aligned
        if (pending_shuffle_next_pos >= 0 &&
            pending_shuffle_next_pos < q_size &&
            pending_shuffle_next_pos != active_queue_pos &&
            is_qpos_playable(pending_shuffle_next_pos)) {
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
            if (pos != active_queue_pos && recent.count(pos) == 0 && is_qpos_playable(pos)) {
                candidates.push_back(pos);
            }
        }
        if (candidates.empty()) {
            for (int pos = 0; pos < q_size; ++pos) {
                if (pos != active_queue_pos && is_qpos_playable(pos)) candidates.push_back(pos);
            }
        }
        if (candidates.empty()) return -1;

        shuffle_prng_state = shuffle_prng_state * 1664525U + 1013904223U;
        const int pick_idx = static_cast<int>(shuffle_prng_state % candidates.size());
        pending_shuffle_next_pos = candidates[pick_idx];
        return pending_shuffle_next_pos;
    }

    for (int pos = active_queue_pos + 1; pos < q_size; ++pos) {
        if (is_qpos_playable(pos)) return pos;
    }
    if (repeat_mode == RepeatMode::All) {
        for (int pos = 0; pos <= std::min(active_queue_pos, q_size - 1); ++pos) {
            if (is_qpos_playable(pos)) return pos;
        }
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
        if (preloaded_next_queue_pos != -1 || !preloaded_next_filepath.empty() ||
            preload_inflight_qpos != -1 || !preload_inflight_filepath.empty()) {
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
        if (preloaded_next_queue_pos != -1 || !preloaded_next_filepath.empty() ||
            preload_inflight_qpos != -1 || !preload_inflight_filepath.empty()) {
            invalidate_standard_next_preload();
        }
        return;
    }

    if ((preloaded_next_queue_pos == target_qpos &&
         preloaded_next_filepath == target_track->filepath) ||
        (preload_inflight_qpos == target_qpos &&
         preload_inflight_filepath == target_track->filepath)) {
        return;
    }

    // Offload AudioEngine::preload_next_queue_track() to UiAsyncWorker so the UI thread never stalls
    const bool  prefer_album = !shuffle_enabled;
    const float next_rg_db   = target_track->effective_replaygain_db(prefer_album);
    auto        fallbacks    = build_playback_source_candidates(*target_track, target_track->filepath);
    preload_inflight_qpos     = target_qpos;
    preload_inflight_filepath = target_track->filepath;
    async_worker.enqueue_preload_next(audio_engine, target_qpos, target_track->filepath,
                                      next_rg_db, target_track->duration_sec, std::move(fallbacks));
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
    mark_session_dirty();
    if (!queue_track_indices.empty()) {
        active_queue_pos = std::clamp(active_queue_pos, 0, static_cast<int>(queue_track_indices.size()) - 1);
    }

    const UiTrack* cur = current_track();
    if (!cur) {
        playback_status = PlaybackStatus::Stopped;
        elapsed_sec = 0.0;
        marquee_scroll_sec = 0.0;
        invalidate_standard_next_preload();
        request_cover_art_async("");
        if (audio_engine) audio_engine->stop();
        return;
    }

    // Offline LAN peer placeholder: never pop an error modal; skip cleanly to next playable item if auto_play
    if (cur->is_offline_remote) {
        const std::string off_peer = cur->offline_peer_name.empty() ? "LAN Peer" : cur->offline_peer_name;
        library_status_msg = "Skipped offline LAN track (" + off_peer + ").";
        if (auto_play) {
            const int next_pos = peek_next_queue_pos();
            if (next_pos >= 0 && next_pos != active_queue_pos) {
                active_queue_pos = next_pos;
                select_queue_pos(active_queue_pos, false, false);
                load_active_queue_track(true);
                return;
            }
        }
        playback_status = PlaybackStatus::Stopped;
        elapsed_sec     = 0.0;
        invalidate_standard_next_preload();
        request_cover_art_async("");
        if (audio_engine) audio_engine->stop();
        return;
    }

    elapsed_sec = 0.0;
    marquee_scroll_sec = 0.0;
    seek_bar_dragging = false;
    seek_preview_sec = 0.0f;
    autodj_prefetch_triggered = false;
    autodj_loaded_deck_b_id   = 0;
    async_worker.cancel_preload_next();
    preload_inflight_qpos = -1;
    preload_inflight_filepath.clear();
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

        const auto candidates = build_playback_source_candidates(*cur);
        std::string loaded_uri;
        bool loaded_ok   = false;
        bool failed_over = false;
        for (size_t ci = 0; ci < candidates.size(); ++ci) {
            if (audio_engine->load_track(candidates[ci], cur->bpm, cur->camelot_key, cur->duration_sec, auto_play)) {
                loaded_uri  = candidates[ci];
                loaded_ok   = true;
                failed_over = (ci > 0);
                break;
            }
        }
        if (!loaded_ok) {
            playback_status = PlaybackStatus::Stopped;
            playback_error_msg = audio_engine->last_error();
            if (playback_error_msg.empty()) {
                playback_error_msg = "Track is incompatible or could not be decoded: " + cur->filepath;
            }
            library_status_msg = playback_error_msg;
            std::string p_uuid;
            uint64_t r_tid = 0;
            const bool was_remote = DatabaseManager::parse_remote_stream_uri(cur->filepath, p_uuid, r_tid);
            if (was_remote) {
                if (lan_service.is_enabled()) {
                    lan_service.trigger_immediate_heartbeat();
                }
                // Avoid blocking modal if a LAN peer just disconnected mid-session
                return;
            }
            show_playback_error_modal = true;
            return;
        }
        if (failed_over) {
            if (UiTrack* mut_cur = current_track_mut()) {
                const std::string src_name = apply_resolved_source_uri(*mut_cur, loaded_uri);
                library_status_msg = "Primary source unavailable; seamlessly switched to " + src_name + ".";
                cur = mut_cur;
            }
            if (lan_service.is_enabled()) {
                lan_service.trigger_immediate_heartbeat();
            }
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
            request_autodj_next_plan_async(false, !autodj_enabled);
        }
    } else if (cur->in_library && cur->track_id != 0 && autodj_pool_status.ready) {
        request_autodj_next_plan_async(false, !autodj_enabled);
    }

    playback_status = auto_play ? PlaybackStatus::Playing : PlaybackStatus::Paused;
    record_shuffle_visit(active_queue_pos);

    // Offload cover art decoding (TagLib + stb_image) to UiAsyncWorker
    request_cover_art_async(cur->filepath);

    // Record play in SQLite play_history (isolated remote_play_history for Peer(s), local play_history for Local/Both)
    if (auto_play && db_manager && cur->in_library && cur->track_id != 0) {
        const UiTrack snap = *cur;
        if (UiTrack* mut_cur = current_track_mut()) {
            mut_cur->play_count++;
            mut_cur->last_played_at = static_cast<int64_t>(std::time(nullptr));
        }
        record_track_play_stats(snap, autodj_enabled);
    }
}

void UiState::transport_play() {
    if (has_cached_active_track && playback_status != PlaybackStatus::Stopped) {
        playback_status = PlaybackStatus::Playing;
        mark_session_dirty();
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
            mark_queue_dirty();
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
    mark_session_dirty();
    if (audio_engine) {
        audio_engine->set_playing(true);
    }
}

void UiState::transport_pause_toggle() {
    if (playback_status == PlaybackStatus::Paused) {
        playback_status = PlaybackStatus::Playing;
        mark_session_dirty();
        if (audio_engine) audio_engine->set_playing(true);
    } else if (playback_status == PlaybackStatus::Playing) {
        playback_status = PlaybackStatus::Paused;
        mark_session_dirty();
        if (audio_engine) audio_engine->set_playing(false);
    }
}

void UiState::transport_play_pause_toggle() {
    if (playback_status == PlaybackStatus::Playing) {
        playback_status = PlaybackStatus::Paused;
        mark_session_dirty();
        if (audio_engine) audio_engine->set_playing(false);
    } else if (playback_status == PlaybackStatus::Paused) {
        playback_status = PlaybackStatus::Playing;
        mark_session_dirty();
        if (audio_engine) audio_engine->set_playing(true);
    } else {
        transport_play();
    }
}

void UiState::transport_stop() {
    playback_status = PlaybackStatus::Stopped;
    has_cached_active_track = false;
    mark_session_dirty();
    if (!queue_track_indices.empty() && active_queue_pos < 0) {
        active_queue_pos = 0;
    }
    elapsed_sec = 0.0;
    marquee_scroll_sec = 0.0;
    seek_bar_dragging = false;
    seek_preview_sec = 0.0f;
    async_worker.cancel_preload_next();
    preload_inflight_qpos = -1;
    preload_inflight_filepath.clear();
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
            mark_session_dirty();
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

    const int next_pos = peek_next_queue_pos();
    if (next_pos < 0) {
        transport_stop();
        return;
    }
    if (shuffle_enabled && queue_track_indices.size() > 1) {
        if (shuffle_history_cursor >= 0 &&
            shuffle_history_cursor + 1 < static_cast<int>(shuffle_history.size()) &&
            shuffle_history[shuffle_history_cursor + 1] == next_pos) {
            shuffle_history_cursor++;
        } else {
            record_shuffle_visit(next_pos);
        }
        pending_shuffle_next_pos = -1;
    }
    active_queue_pos = next_pos;
    select_queue_pos(active_queue_pos, false, false);
    load_active_queue_track(playback_status == PlaybackStatus::Playing);
}

void UiState::transport_seek(double sec) {
    const UiTrack* cur = current_track();
    double max_dur = cur ? cur->duration_sec : 240.0;
    elapsed_sec = std::clamp(sec, 0.0, std::max(1.0, max_dur));
    mark_session_dirty();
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
    mark_queue_dirty();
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
    const fs::path dp = fs_from_utf8(dir_path);
    if (!fs::exists(dp, ec) || !fs::is_directory(dp, ec)) {
        library_status_msg = "Directory does not exist: " + dir_path;
        return 0;
    }

    std::vector<std::string> candidate_files;
    for (const auto& entry : fs::recursive_directory_iterator(
             dp, fs::directory_options::skip_permission_denied, ec)) {
        if (ec) {
            ec.clear();
            continue;
        }
        if (!entry.is_regular_file(ec)) continue;
        std::string p = fs_to_utf8(entry.path());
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
    mark_queue_dirty();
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

    mark_queue_dirty();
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
        if (fp.empty() || !std::filesystem::exists(fs_from_utf8(fp), ec)) {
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

    mark_queue_dirty();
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
    mark_queue_dirty();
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
        mark_queue_dirty();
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
    const fs::path trimmed_p = fs_from_utf8(trimmed);
    bool file_exists = fs::exists(trimmed_p, ec) && fs::is_regular_file(trimmed_p, ec);
    if (file_exists) {
        fs::path canon = fs::weakly_canonical(trimmed_p, ec);
        if (!ec) resolved = fs_to_utf8(canon);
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
    mark_queue_dirty();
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

} // namespace xcm
