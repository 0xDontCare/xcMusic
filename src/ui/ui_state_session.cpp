#include "ui/ui_state.hpp"
#include "ui/ui_state_internal.hpp"
#include "audio/audio_engine.hpp"
#include "ui/theme_loader.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <unordered_map>
#include <xxhash.h>

namespace xcm {

using namespace ui_detail;

namespace {

template <typename T>
void hash_pod(XXH64_state_t* st, const T& v) noexcept {
    XXH64_update(st, &v, sizeof(T));
}

void hash_str(XXH64_state_t* st, const std::string& s) noexcept {
    const uint64_t len = static_cast<uint64_t>(s.size());
    XXH64_update(st, &len, sizeof(len));
    if (!s.empty()) {
        XXH64_update(st, s.data(), s.size());
    }
}

DbSessionState build_session_fields_snapshot(UiState& ui) {
    DbSessionState s;
    s.volume_pct           = ui.volume_pct;
    s.pan_balance          = ui.pan_balance;
    s.elapsed_sec          = ui.elapsed_sec;
    s.active_queue_pos     = ui.active_queue_pos;
    s.selected_queue_pos   = ui.selected_queue_pos;
    s.repeat_mode          = static_cast<int>(ui.repeat_mode);
    s.shuffle_enabled      = ui.shuffle_enabled;
    s.clock_show_remaining = ui.clock_show_remaining;
    s.mini_vis_mode        = static_cast<int>(ui.mini_vis_mode);
    s.vis_smoothing        = ui.vis_smoothing;
    s.theme_id             = static_cast<int>(ui.theme_id);
    s.workspace_tab        = static_cast<int>(ui.workspace_tab);
    s.top_deck_tab         = static_cast<int>(ui.top_deck_tab);
    s.library_nav          = static_cast<int>(ui.library_nav);
    s.playlist_collapsed   = ui.playlist_collapsed;
    s.eq_enabled           = ui.eq_enabled;
    s.eq_auto              = ui.eq_auto;
    s.eq_preset_idx        = ui.eq_preset_idx;
    s.preamp_db            = ui.eq_preamp_db;
    for (size_t b = 0; b < XCM_EQ_BAND_COUNT; ++b) {
        s.eq_bands_db[b] = ui.eq_bands_db[b];
    }

    s.sort_column_idx     = ui.sort_column_idx;
    s.sort_ascending      = ui.sort_ascending;
    s.browser_current_dir = ui.browser_current_dir;
    s.audio_backend_idx   = ui.audio_backend_idx;
    s.buffer_latency_ms   = ui.buffer_latency_ms;
    s.gapless_playback    = ui.gapless_playback;
    s.replaygain_enabled  = ui.replaygain_enabled;
    s.close_to_tray       = ui.close_to_tray;
    s.ui_scale_mode       = ui.ui_scale_mode;
    s.table_column_mask   = ui.table_column_mask;

    ui.tracks_table_layout.visibility_mask  = ui.table_column_mask;
    ui.tracks_table_layout.sort_col_id      = ui.sort_column_idx;
    ui.tracks_table_layout.sort_ascending   = ui.sort_ascending;
    ui.artists_table_layout.sort_col_id     = ui.artist_sort_col;
    ui.artists_table_layout.sort_ascending  = ui.artist_sort_ascending;
    ui.albums_table_layout.sort_col_id      = ui.album_sort_col;
    ui.albums_table_layout.sort_ascending   = ui.album_sort_ascending;

    s.tracks_table_layout    = ui.tracks_table_layout.serialize();
    s.artists_table_layout   = ui.artists_table_layout.serialize();
    s.albums_table_layout    = ui.albums_table_layout.serialize();
    s.autodj_source_idx      = std::clamp(ui.autodj_source_idx, 0, 2);
    s.autodj_allow_fx_transitions = ui.autodj_allow_fx_transitions;
    s.music_square_valence   = std::clamp(ui.music_square_bias.target_valence, 0.0f, 1.0f);
    s.music_square_arousal   = std::clamp(ui.music_square_bias.target_arousal, 0.0f, 1.0f);
    s.music_square_sharpness = std::clamp(ui.music_square_bias.sharpness,      0.0f, 1.0f);
    s.music_square_enabled   = ui.music_square_bias.enabled;
    s.standard_crossfade_sec = std::clamp(ui.standard_crossfade_sec, 0.0f, 12.0f);
    s.full_vis_mode          = std::clamp(static_cast<int>(ui.full_vis_mode), 0, 5);
    s.aero_tint_preset       = std::clamp(ui.aero_tint_preset, 0, 4);
    s.aero_glass_opacity     = std::clamp(ui.aero_glass_opacity, 0.25f, 0.90f);
    s.active_theme_key       = ui.active_theme_key.empty()
                                   ? ThemeRegistry::legacy_enum_to_key(ui.theme_id)
                                   : ui.active_theme_key;
    return s;
}

uint64_t compute_session_fields_hash(const DbSessionState& s) {
    XXH64_state_t* st = XXH64_createState();
    if (!st) return 0;
    XXH64_reset(st, 0x58434D53455353ULL);

    hash_pod(st, s.volume_pct);
    hash_pod(st, s.pan_balance);
    const int64_t elapsed_ms = static_cast<int64_t>(std::llround(s.elapsed_sec * 100.0));
    hash_pod(st, elapsed_ms);
    hash_pod(st, s.active_queue_pos);
    hash_pod(st, s.selected_queue_pos);
    hash_pod(st, s.repeat_mode);
    hash_pod(st, s.shuffle_enabled);
    hash_pod(st, s.clock_show_remaining);
    hash_pod(st, s.mini_vis_mode);
    hash_pod(st, s.vis_smoothing);
    hash_pod(st, s.theme_id);
    hash_pod(st, s.workspace_tab);
    hash_pod(st, s.top_deck_tab);
    hash_pod(st, s.library_nav);
    hash_pod(st, s.playlist_collapsed);
    hash_pod(st, s.eq_enabled);
    hash_pod(st, s.eq_auto);
    hash_pod(st, s.eq_preset_idx);
    hash_pod(st, s.preamp_db);
    XXH64_update(st, s.eq_bands_db, sizeof(s.eq_bands_db));
    hash_pod(st, s.sort_column_idx);
    hash_pod(st, s.sort_ascending);
    hash_str(st, s.browser_current_dir);
    hash_pod(st, s.audio_backend_idx);
    hash_pod(st, s.buffer_latency_ms);
    hash_pod(st, s.gapless_playback);
    hash_pod(st, s.replaygain_enabled);
    hash_pod(st, s.close_to_tray);
    hash_pod(st, s.ui_scale_mode);
    hash_pod(st, s.table_column_mask);
    hash_str(st, s.tracks_table_layout);
    hash_str(st, s.artists_table_layout);
    hash_str(st, s.albums_table_layout);
    hash_pod(st, s.autodj_source_idx);
    hash_pod(st, s.autodj_allow_fx_transitions);
    hash_pod(st, s.music_square_valence);
    hash_pod(st, s.music_square_arousal);
    hash_pod(st, s.music_square_sharpness);
    hash_pod(st, s.music_square_enabled);
    hash_pod(st, s.standard_crossfade_sec);
    hash_pod(st, s.full_vis_mode);
    hash_pod(st, s.aero_tint_preset);
    hash_pod(st, s.aero_glass_opacity);
    hash_str(st, s.active_theme_key);

    const uint64_t digest = XXH64_digest(st);
    XXH64_freeState(st);
    return digest;
}

uint64_t compute_queue_hash(const UiState& ui) {
    XXH64_state_t* st = XXH64_createState();
    if (!st) return 0;
    XXH64_reset(st, 0x58434D51554555ULL);

    const uint64_t count = static_cast<uint64_t>(ui.queue_track_indices.size());
    hash_pod(st, count);
    for (int idx : ui.queue_track_indices) {
        if (idx < 0 || idx >= static_cast<int>(ui.all_tracks.size())) continue;
        const UiTrack& t = ui.all_tracks[idx];
        if (t.track_id != 0 && (t.in_library || t.is_offline_remote)) {
            const uint8_t kind = 1;
            hash_pod(st, kind);
            hash_pod(st, t.track_id);
        } else if (!t.filepath.empty()) {
            const uint8_t kind = 2;
            hash_pod(st, kind);
            hash_str(st, t.filepath);
        }
    }

    const uint64_t digest = XXH64_digest(st);
    XXH64_freeState(st);
    return digest;
}

} // namespace

void UiState::snapshot_clean_session_hashes() {
    DbSessionState snap = build_session_fields_snapshot(*this);
    last_saved_session_hash_ = compute_session_fields_hash(snap);
    last_saved_queue_hash_   = compute_queue_hash(*this);
    session_dirty_           = false;
    queue_dirty_             = false;
}

void UiState::save_session_to_db(bool force) {
    if (!db_manager) return;

    DbSessionState s = build_session_fields_snapshot(*this);
    const uint64_t cur_sess_hash  = compute_session_fields_hash(s);
    const uint64_t cur_queue_hash = compute_queue_hash(*this);

    const bool need_session = force || session_dirty_ || (cur_sess_hash != last_saved_session_hash_);
    const bool need_queue   = force || queue_dirty_   || (cur_queue_hash != last_saved_queue_hash_);

    if (!need_session && !need_queue) {
        return;
    }

    if (need_queue) {
        s.queue_track_ids.reserve(queue_track_indices.size());
        s.queue_items.reserve(queue_track_indices.size());
        for (int idx : queue_track_indices) {
            if (idx < 0 || idx >= static_cast<int>(all_tracks.size())) continue;
            const UiTrack& t = all_tracks[idx];
            DbSessionQueueItem qi;
            if (t.track_id != 0 && (t.in_library || t.is_offline_remote)) {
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
    }

    if (db_manager->save_session_state(s, need_session, need_queue)) {
        if (need_session) {
            last_saved_session_hash_ = cur_sess_hash;
            session_dirty_           = false;
            session_persisted_once_  = true;
        }
        if (need_queue) {
            last_saved_queue_hash_ = cur_queue_hash;
            queue_dirty_           = false;
        }
    }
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
    library_nav          = static_cast<LibraryNavNode>(std::clamp(s.library_nav, 0, 6));
    playlist_collapsed   = s.playlist_collapsed;
    eq_enabled           = s.eq_enabled;
    eq_auto              = s.eq_auto;
    eq_preset_idx        = std::clamp(s.eq_preset_idx, 0, 5);
    eq_preamp_db         = std::clamp(s.preamp_db, -12.0f, 12.0f);
    for (size_t b = 0; b < XCM_EQ_BAND_COUNT; ++b) {
        eq_bands_db[b] = std::clamp(s.eq_bands_db[b], -12.0f, 12.0f);
    }
    sync_eq_to_audio_engine();

    sort_column_idx    = (s.sort_column_idx >= 0 && s.sort_column_idx < COL_COUNT) ? s.sort_column_idx : -1;
    sort_ascending     = s.sort_ascending;
    sort_history.clear();

    audio_backend_idx      = std::clamp(s.audio_backend_idx, 0, 2);
    buffer_latency_ms      = std::clamp(s.buffer_latency_ms, 4, 40);
    gapless_playback       = s.gapless_playback;
    standard_crossfade_sec = std::clamp(s.standard_crossfade_sec, 0.0f, 12.0f);
    replaygain_enabled     = s.replaygain_enabled;
    close_to_tray          = s.close_to_tray;
    ui_scale_mode          = std::clamp(s.ui_scale_mode, 0, 8);
    autodj_source_idx      = std::clamp(s.autodj_source_idx, 0, 2);
    autodj_allow_fx_transitions = s.autodj_allow_fx_transitions;
    autodj_planner.set_allow_fx_transitions(autodj_allow_fx_transitions);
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

    if (DbTableLayout::deserialize(s.tracks_table_layout, tracks_table_layout)) {
        // Migrate pre-Track-N1 28-column layouts cleanly to 29 columns by appending COL_SOURCE = 28
        if (static_cast<int>(tracks_table_layout.column_order.size()) == COL_COUNT - 1) {
            tracks_table_layout.column_order.push_back(static_cast<int16_t>(COL_SOURCE));
            if (static_cast<int>(tracks_table_layout.column_widths.size()) == COL_COUNT - 1) {
                tracks_table_layout.column_widths.push_back(68.0f);
            }
            tracks_table_layout.visibility_mask |= (1ULL << COL_SOURCE);
            table_column_mask |= (1ULL << COL_SOURCE);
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
    if (!s.browser_current_dir.empty() && std::filesystem::is_directory(fs_from_utf8(s.browser_current_dir), ec)) {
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
        audio_engine->reconfigure_output(audio_backend_idx, buffer_latency_ms);
    }

    std::unordered_map<uint64_t, int> id_to_idx;
    std::unordered_map<std::string, int> path_to_idx;
    id_to_idx.reserve(all_tracks.size());
    path_to_idx.reserve(all_tracks.size());
    for (int i = 0; i < static_cast<int>(all_tracks.size()); ++i) {
        if (all_tracks[i].track_id != 0 && (all_tracks[i].in_library || all_tracks[i].is_offline_remote)) {
            id_to_idx[all_tracks[i].track_id] = i;
        }
        for (const auto& rs : all_tracks[i].remote_sources) {
            if (rs.synthetic_track_id != 0) id_to_idx[rs.synthetic_track_id] = i;
            if (!rs.stream_uri.empty()) path_to_idx[rs.stream_uri] = i;
        }
        if (!all_tracks[i].filepath.empty()) {
            path_to_idx[all_tracks[i].filepath] = i;
        }
    }

    // Build lazy lookup of cached remote tracks so queued remote items from currently-offline peers
    // either resolve to a local duplicate or materialize as non-interfering [Offline: <Peer>] rows.
    std::unordered_map<uint64_t, DbRemoteTrackRecord> cached_rem_by_syn;
    std::unordered_map<std::string, std::string> peer_names;
    bool loaded_rem_cache = false;
    auto resolve_offline_remote_queue_id = [&](uint64_t syn_id) -> int {
        if (!loaded_rem_cache && db_manager) {
            loaded_rem_cache = true;
            for (const auto& p : db_manager->list_network_peers()) {
                peer_names[p.peer_uuid] = p.display_name.empty() ? p.peer_uuid : p.display_name;
            }
            for (auto& rt : db_manager->load_remote_tracks()) {
                if (rt.synthetic_track_id != 0) {
                    cached_rem_by_syn.emplace(rt.synthetic_track_id, std::move(rt));
                }
            }
        }
        auto rit = cached_rem_by_syn.find(syn_id);
        if (rit == cached_rem_by_syn.end()) return -1;
        const DbRemoteTrackRecord& rt = rit->second;

        // Prefer any available local/online duplicate if one exists
        for (int i = 0; i < static_cast<int>(all_tracks.size()); ++i) {
            const UiTrack& lt = all_tracks[i];
            if (!lt.in_library) continue;
            if (rt.audio_hash != 0 && lt.audio_hash == rt.audio_hash) {
                id_to_idx[syn_id] = i;
                return i;
            }
            if (rt.recording_key != 0 && lt.recording_key == rt.recording_key &&
                (!rt.artist.empty() || !rt.album.empty()) &&
                std::fabs(lt.duration_sec - rt.duration_sec) <= 2.0) {
                id_to_idx[syn_id] = i;
                return i;
            }
        }

        std::string pname = "LAN Peer";
        if (auto pit = peer_names.find(rt.peer_uuid); pit != peer_names.end()) {
            pname = pit->second;
        }
        const int new_idx = static_cast<int>(all_tracks.size());
        all_tracks.push_back(ui_detail::remote_record_to_ui_track(rt, pname, false, 0.0f, 0.0f));
        id_to_idx[syn_id] = new_idx;
        path_to_idx[all_tracks[new_idx].filepath] = new_idx;
        return new_idx;
    };

    queue_track_indices.clear();
    if (!s.queue_items.empty()) {
        for (const auto& qi : s.queue_items) {
            if (qi.track_id != 0) {
                auto it = id_to_idx.find(qi.track_id);
                if (it != id_to_idx.end()) {
                    queue_track_indices.push_back(it->second);
                } else {
                    int off_idx = resolve_offline_remote_queue_id(qi.track_id);
                    if (off_idx >= 0) {
                        queue_track_indices.push_back(off_idx);
                    }
                }
            } else if (!qi.filepath.empty()) {
                auto pit = path_to_idx.find(qi.filepath);
                if (pit != path_to_idx.end()) {
                    queue_track_indices.push_back(pit->second);
                    continue;
                }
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
        request_autodj_next_plan_async(false, !autodj_enabled);
    }
    sync_active_replaygain();
    session_persisted_once_ = true;
    snapshot_clean_session_hashes();
}

} // namespace xcm
