#include "ui/ui_state.hpp"

#include "audio/audio_engine.hpp"
#include "autodj/mixer.hpp"
#include "net/mini_json.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <unordered_map>

namespace xcm {

namespace {

uint64_t fnv1a_mix(uint64_t h, const void* data, size_t len) noexcept {
    const auto* p = static_cast<const uint8_t*>(data);
    for (size_t i = 0; i < len; ++i) {
        h ^= static_cast<uint64_t>(p[i]);
        h *= 1099511628211ULL;
    }
    return h;
}

uint64_t fnv1a_str(uint64_t h, const std::string& s) noexcept {
    h = fnv1a_mix(h, s.data(), s.size());
    const uint8_t sep = 0x1Fu;
    return fnv1a_mix(h, &sep, 1);
}

const char* transition_template_label(TransitionTemplateId tpl) noexcept {
    switch (tpl) {
        case TRANS_T1_PHRASE_BLEND_BASS_SWAP: return "Phrase Blend + Bass Swap (T1)";
        case TRANS_T2_INTRO_BEAT_LOOP_ROLL:   return "Intro Beat-Loop Roll-In (T2)";
        case TRANS_T3_HARMONIC_PITCH_BRIDGE:  return "Harmonic Pitch Bridge (T3)";
        case TRANS_T4_DUB_ECHO_FREEZE_OUT:    return "Dub Echo Freeze-Out (T4)";
        case TRANS_T5_MS_CENTER_CARVE:        return "Mid-Side Center Carve (T5)";
        case TRANS_T6_WASHOUT_REVERB_DROP:    return "Wash-Out Reverb Drop (T6)";
        case TRANS_T7_VINYL_BRAKE_CUT:        return "Vinyl Brake Cut (T7)";
        case TRANS_T8_BACKSPIN_CUT:           return "Backspin Cut (T8)";
        case TRANS_T9_MICRO_LOOP_RISER:       return "Micro-Loop Riser (T9)";
        case TRANS_T10_TRANSIENT_CHOP:        return "Transient Chop (T10)";
        default:                              return "Phrase Blend (T1)";
    }
}

net::RadioTrackView ui_track_to_radio_view(const UiTrack& t) {
    net::RadioTrackView v;
    v.track_id        = t.track_id;
    v.title           = t.title;
    v.artist          = t.artist;
    v.album           = t.album;
    v.album_artist    = t.album_artist;
    v.genre           = t.genre;
    v.composer        = t.composer;
    v.publisher       = t.publisher;
    v.comment         = t.comment;
    v.codec_type      = t.codec_type;
    v.filename        = t.filename;
    v.extension       = t.extension;
    v.year            = t.year;
    v.track_num       = t.track_num;
    v.disc_num        = t.disc_num;
    v.duration_sec    = t.duration_sec;
    v.bitrate_kbps    = t.bitrate_kbps;
    v.sample_rate_hz  = t.sample_rate_hz;
    v.file_size_bytes = t.file_size_bytes;
    v.bpm             = t.bpm;
    v.camelot_key     = t.camelot_key;
    v.rating          = t.rating;
    v.play_count      = t.play_count;
    v.has_mir         = t.is_mir_playable();
    v.mir_version     = t.mir_version;
    v.mir_from_peer   = (t.mir_origin == TrackMirOrigin::Peer);
    v.source_label    = t.source_label();
    v.in_library      = t.in_library;
    v.is_local        = (t.source_kind != TrackSourceKind::PeersOnly && !t.is_offline_remote && !t.local_filepath.empty());
    v.local_filepath  = t.local_filepath;
    if (!t.remote_sources.empty()) {
        for (const auto& rs : t.remote_sources) {
            if (rs.online) {
                v.remote_peer_uuid = rs.peer_uuid;
                v.remote_track_id  = rs.remote_track_id;
                break;
            }
        }
        if (v.remote_peer_uuid.empty()) {
            v.remote_peer_uuid = t.remote_sources.front().peer_uuid;
            v.remote_track_id  = t.remote_sources.front().remote_track_id;
        }
    }
    return v;
}

UiTrack radio_view_to_temp_ui_track(const net::RadioTrackView& v) {
    UiTrack t;
    t.track_id        = v.track_id;
    t.title           = v.title;
    t.artist          = v.artist;
    t.album           = v.album;
    t.album_artist    = v.album_artist;
    t.genre           = v.genre;
    t.composer        = v.composer;
    t.publisher       = v.publisher;
    t.comment         = v.comment;
    t.codec_type      = v.codec_type;
    t.filename        = v.filename;
    t.extension       = v.extension;
    t.year            = v.year;
    t.track_num       = v.track_num;
    t.disc_num        = v.disc_num;
    t.duration_sec    = v.duration_sec;
    t.bitrate_kbps    = v.bitrate_kbps;
    t.sample_rate_hz  = v.sample_rate_hz;
    t.file_size_bytes = v.file_size_bytes;
    t.bpm             = v.bpm;
    t.camelot_key     = v.camelot_key;
    t.rating          = v.rating;
    t.play_count      = v.play_count;
    t.mir_status      = v.has_mir ? 1 : 0;
    t.mir_version     = v.mir_version;
    t.mir_origin      = v.has_mir
                            ? (v.mir_from_peer ? TrackMirOrigin::Peer : TrackMirOrigin::Local)
                            : TrackMirOrigin::None;
    t.in_library      = v.in_library;
    if (v.source_label == "Both") {
        t.source_kind = TrackSourceKind::Both;
    } else if (v.source_label == "Peer(s)") {
        t.source_kind = TrackSourceKind::PeersOnly;
    } else {
        t.source_kind = TrackSourceKind::LocalOnly;
    }
    return t;
}

} // namespace

void UiState::init_radio_integration() {
    radio_service.init(db_manager, audio_engine, &lan_service);
    radio_service.set_catalog_filter_fn(
        [](const std::string& query, const std::vector<net::RadioTrackView>& tracks) -> std::vector<size_t> {
            std::vector<size_t> out;
            const ParsedSearchQuery parsed = UiState::parse_search_query(query);
            out.reserve(tracks.size());
            for (size_t i = 0; i < tracks.size(); ++i) {
                const UiTrack temp = radio_view_to_temp_ui_track(tracks[i]);
                if (UiState::matches_search_query(temp, parsed)) {
                    out.push_back(i);
                }
            }
            return out;
        });
    sync_radio_ui_buffers_from_config();
    sync_radio_catalog_snapshot();
    sync_radio_now_playing_snapshot(true);
}

void UiState::sync_radio_ui_buffers_from_config() {
    const DbRadioConfig cfg = radio_service.get_config_snapshot();
    std::snprintf(radio_station_name_input, sizeof(radio_station_name_input), "%s", cfg.station_name.c_str());
    std::snprintf(radio_public_url_input, sizeof(radio_public_url_input), "%s", cfg.public_url.c_str());
    std::snprintf(radio_custom_cert_input, sizeof(radio_custom_cert_input), "%s", cfg.custom_cert_path.c_str());
    std::snprintf(radio_custom_key_input, sizeof(radio_custom_key_input), "%s", cfg.custom_key_path.c_str());
    radio_port_input     = static_cast<int>(cfg.port);
    radio_bitrate_kbps   = std::clamp(cfg.bitrate_kbps, 96, 192);
    radio_public_stream  = cfg.public_stream;
    radio_bind_localhost = (cfg.bind_address == "127.0.0.1");
    radio_tls_mode       = std::clamp(cfg.tls_mode, 0, 2);
    mute_local_speakers  = cfg.mute_local_speakers;
    if (audio_engine) {
        audio_engine->set_local_speakers_muted(mute_local_speakers);
    }
}

bool UiState::apply_radio_settings_from_ui(bool restart_if_running) {
    DbRadioConfig cfg = radio_service.get_config_snapshot();
    cfg.station_name        = radio_station_name_input;
    cfg.public_url          = radio_public_url_input;
    cfg.custom_cert_path    = radio_custom_cert_input;
    cfg.custom_key_path     = radio_custom_key_input;
    cfg.port                = static_cast<uint16_t>(std::clamp(radio_port_input, 1024, 65535));
    cfg.bitrate_kbps        = std::clamp(radio_bitrate_kbps, 96, 192);
    cfg.public_stream       = radio_public_stream;
    cfg.bind_address        = radio_bind_localhost ? "127.0.0.1" : "0.0.0.0";
    cfg.tls_mode            = std::clamp(radio_tls_mode, 0, 2);
    cfg.mute_local_speakers = mute_local_speakers;

    std::string err;
    if (!radio_service.update_config(cfg, restart_if_running, &err)) {
        radio_ui_status_msg = err.empty() ? "Failed to apply Live Radio settings." : err;
        return false;
    }
    radio_ui_status_msg = "Live Radio settings saved.";
    sync_radio_ui_buffers_from_config();
    return true;
}

void UiState::set_local_speakers_muted(bool muted) {
    if (mute_local_speakers == muted &&
        (!audio_engine || audio_engine->is_local_speakers_muted() == muted)) {
        return;
    }
    mute_local_speakers = muted;
    if (audio_engine) {
        audio_engine->set_local_speakers_muted(muted);
    }
    DbRadioConfig cfg = radio_service.get_config_snapshot();
    cfg.mute_local_speakers = muted;
    radio_service.update_config(cfg, false, nullptr);
    sync_radio_now_playing_snapshot(true);
}

void UiState::sync_radio_catalog_snapshot() {
    auto cat = std::make_shared<net::RadioCatalogSnapshot>();
    cat->tracks.reserve(all_tracks.size());
    for (const auto& t : all_tracks) {
        if (!t.in_library || t.track_id == 0) continue;
        const size_t idx = cat->tracks.size();
        cat->id_to_index[t.track_id] = idx;
        cat->tracks.push_back(ui_track_to_radio_view(t));
    }
    if (db_manager) {
        cat->playlists.reserve(playlists.size());
        for (const auto& pl : playlists) {
            net::RadioPlaylistView pv;
            pv.playlist_id = pl.playlist_id;
            pv.name        = pl.name;
            pv.track_ids   = db_manager->load_playlist_tracks(pl.playlist_id);
            cat->playlists.push_back(std::move(pv));
        }
    }
    radio_service.publish_catalog_snapshot(std::move(cat));
}

void UiState::sync_radio_now_playing_snapshot(bool force_sse) {
    auto np = std::make_shared<net::RadioNowPlayingSnapshot>();
    np->playback_status = (playback_status == PlaybackStatus::Playing)
                              ? "playing"
                              : (playback_status == PlaybackStatus::Paused ? "paused" : "stopped");
    np->elapsed_sec            = elapsed_sec;
    np->shuffle_enabled        = shuffle_enabled;
    np->repeat_mode            = (repeat_mode == RepeatMode::Off)
                                     ? "off"
                                     : (repeat_mode == RepeatMode::One ? "one" : "all");
    np->autodj_enabled         = autodj_enabled;
    np->autodj_pool_ready      = autodj_pool_status.ready;
    np->autodj_block_reason    = autodj_pool_status.block_reason;
    np->autodj_source_idx      = autodj_source_idx;
    np->autodj_allow_fx        = autodj_allow_fx_transitions;
    np->autodj_active_tpl      = transition_template_label(autodj_active_template);
    np->autodj_transition_active   = autodj_transition_active || autodj_telemetry.transition_active;
    np->autodj_transition_progress = np->autodj_transition_active
                                         ? std::clamp(autodj_telemetry.transition_progress, 0.0f, 1.0f)
                                         : 0.0f;

    const auto& last_plan = autodj_planner.last_plan();
    if (autodj_enabled) {
        const UiTrack* cur_trk = current_track();
        const uint64_t cur_id  = cur_trk ? cur_trk->track_id : 0;
        const bool plan_matches_cur = last_plan.valid &&
            (cur_id == 0 || last_plan.command.outgoing_track_id == cur_id);
        const bool tel_has_plan = (autodj_telemetry.transition_scheduled || autodj_telemetry.transition_active) &&
            (cur_id == 0 || autodj_telemetry.outgoing_track_id == cur_id);

        if (plan_matches_cur || tel_has_plan) {
            np->autodj_has_plan = true;
            const TransitionTemplateId tpl_id = tel_has_plan
                ? autodj_telemetry.active_template
                : last_plan.command.template_id;
            np->autodj_planned_tpl  = transition_template_label(tpl_id);
            np->autodj_out_cue_sec  = (tel_has_plan && autodj_telemetry.out_cue_sec > 0.0)
                                          ? autodj_telemetry.out_cue_sec
                                          : (plan_matches_cur ? last_plan.command.out_cue.timestamp_sec : 0.0);
            np->autodj_in_cue_sec   = (tel_has_plan && autodj_telemetry.in_cue_sec >= 0.0)
                                          ? autodj_telemetry.in_cue_sec
                                          : (plan_matches_cur ? last_plan.command.in_cue.timestamp_sec : 0.0);
            np->autodj_overlap_bars = static_cast<int>(tel_has_plan
                                          ? autodj_telemetry.overlap_bars
                                          : last_plan.command.overlap_bars);

            const uint64_t next_id = tel_has_plan && autodj_telemetry.incoming_track_id != 0
                                         ? autodj_telemetry.incoming_track_id
                                         : (plan_matches_cur ? last_plan.command.incoming_track_id : 0);
            int next_idx = (next_id != 0) ? find_track_index_by_id_or_path(next_id, "") : -1;
            if (next_idx < 0 && autodj_deck_b_track >= 0 &&
                autodj_deck_b_track < static_cast<int>(all_tracks.size())) {
                next_idx = autodj_deck_b_track;
            }
            if (next_idx >= 0 && next_idx < static_cast<int>(all_tracks.size())) {
                np->has_autodj_next_track = true;
                np->autodj_next_track     = ui_track_to_radio_view(all_tracks[static_cast<size_t>(next_idx)]);
            }
        } else if (autodj_deck_b_track >= 0 &&
                   autodj_deck_b_track < static_cast<int>(all_tracks.size())) {
            np->has_autodj_next_track = true;
            np->autodj_next_track     = ui_track_to_radio_view(all_tracks[static_cast<size_t>(autodj_deck_b_track)]);
        }
    }

    np->music_square_enabled   = music_square_bias.enabled;
    np->music_square_valence   = music_square_bias.target_valence;
    np->music_square_arousal   = music_square_bias.target_arousal;
    np->music_square_sharpness = music_square_bias.sharpness;
    np->mute_local_speakers    = mute_local_speakers;
    np->active_queue_pos       = has_cached_active_track ? -1 : active_queue_pos;

    if (const UiTrack* cur = current_track()) {
        np->has_current_track = true;
        np->current_track     = ui_track_to_radio_view(*cur);
        np->duration_sec      = cur->duration_sec;
    }

    np->queue.reserve(queue_track_indices.size());
    for (int tidx : queue_track_indices) {
        if (tidx >= 0 && tidx < static_cast<int>(all_tracks.size())) {
            np->queue.push_back(ui_track_to_radio_view(all_tracks[static_cast<size_t>(tidx)]));
        }
    }

    const auto peers = lan_service.list_paired_peers_status();
    np->lan_total_peers = static_cast<int>(peers.size());
    for (const auto& p : peers) {
        if (p.online) ++np->lan_online_peers;
    }

    // Compute structural hash (excluding sub-second elapsed_sec ticks) so SSE notifies on real changes
    uint64_t h = 14695981039346656037ULL;
    h = fnv1a_str(h, np->playback_status);
    h = fnv1a_str(h, np->repeat_mode);
    const uint8_t flags =
        (np->shuffle_enabled ? 1u : 0u) |
        (np->autodj_enabled ? 2u : 0u) |
        (np->autodj_pool_ready ? 4u : 0u) |
        (np->autodj_allow_fx ? 8u : 0u) |
        (np->music_square_enabled ? 16u : 0u) |
        (np->mute_local_speakers ? 32u : 0u) |
        (np->has_current_track ? 64u : 0u) |
        (np->autodj_has_plan ? 128u : 0u);
    h = fnv1a_mix(h, &flags, 1);
    const uint8_t flags2 =
        (np->autodj_transition_active ? 1u : 0u) |
        (np->has_autodj_next_track ? 2u : 0u);
    h = fnv1a_mix(h, &flags2, 1);
    h = fnv1a_str(h, np->autodj_planned_tpl);
    const int out_cue_ds = static_cast<int>(np->autodj_out_cue_sec * 10.0);
    h = fnv1a_mix(h, &out_cue_ds, sizeof(out_cue_ds));
    h = fnv1a_mix(h, &np->autodj_overlap_bars, sizeof(np->autodj_overlap_bars));
    if (np->has_autodj_next_track) {
        h = fnv1a_mix(h, &np->autodj_next_track.track_id, sizeof(np->autodj_next_track.track_id));
    }
    if (np->autodj_transition_active) {
        const int prog_bucket = static_cast<int>(np->autodj_transition_progress * 20.0f);
        h = fnv1a_mix(h, &prog_bucket, sizeof(prog_bucket));
    }
    h = fnv1a_mix(h, &np->active_queue_pos, sizeof(np->active_queue_pos));
    h = fnv1a_mix(h, &np->autodj_source_idx, sizeof(np->autodj_source_idx));
    const int ms_v = static_cast<int>(np->music_square_valence * 100.0f);
    const int ms_a = static_cast<int>(np->music_square_arousal * 100.0f);
    const int ms_s = static_cast<int>(np->music_square_sharpness * 100.0f);
    h = fnv1a_mix(h, &ms_v, sizeof(ms_v));
    h = fnv1a_mix(h, &ms_a, sizeof(ms_a));
    h = fnv1a_mix(h, &ms_s, sizeof(ms_s));
    const size_t qsz = np->queue.size();
    h = fnv1a_mix(h, &qsz, sizeof(qsz));
    if (np->has_current_track) {
        h = fnv1a_mix(h, &np->current_track.track_id, sizeof(np->current_track.track_id));
        h = fnv1a_str(h, np->current_track.title);
        h = fnv1a_str(h, np->current_track.artist);
    }

    const bool major = force_sse || (h != radio_last_np_hash_);
    radio_last_np_hash_ = h;
    radio_service.publish_now_playing_snapshot(std::move(np), major);
}

void UiState::poll_radio_control_commands() {
    auto cmds = radio_service.poll_control_commands();
    if (cmds.empty()) return;

    auto resolve_track_indices = [this](const std::vector<uint64_t>& ids) -> std::vector<int> {
        std::vector<int> out;
        out.reserve(ids.size());
        for (uint64_t tid : ids) {
            int idx = find_track_index_by_id_or_path(tid, "");
            if (idx >= 0) out.push_back(idx);
        }
        return out;
    };

    for (const auto& cmd : cmds) {
        switch (cmd.action) {
            case net::RadioControlAction::PlaybackPlay:
                transport_play();
                break;
            case net::RadioControlAction::PlaybackPause:
                if (playback_status == PlaybackStatus::Playing) {
                    transport_pause_toggle();
                }
                break;
            case net::RadioControlAction::PlaybackToggle:
                transport_play_pause_toggle();
                break;
            case net::RadioControlAction::PlaybackStop:
                transport_stop();
                break;
            case net::RadioControlAction::PlaybackNext:
                transport_next();
                break;
            case net::RadioControlAction::PlaybackPrev:
                transport_prev();
                break;
            case net::RadioControlAction::PlaybackSeek:
                transport_seek(cmd.seek_sec);
                break;
            case net::RadioControlAction::SetModes:
                if (cmd.has_shuffle && shuffle_enabled != cmd.shuffle) {
                    shuffle_enabled = cmd.shuffle;
                    reset_shuffle_history();
                    mark_session_dirty();
                }
                if (cmd.has_repeat) {
                    repeat_mode = static_cast<RepeatMode>(std::clamp(cmd.repeat_mode, 0, 2));
                    mark_session_dirty();
                }
                break;
            case net::RadioControlAction::QueuePlayTrack: {
                const int idx = find_track_index_by_id_or_path(cmd.track_id, "");
                if (idx >= 0) {
                    queue_play_tracks({idx});
                }
                break;
            }
            case net::RadioControlAction::QueuePlayTracks: {
                const auto indices = resolve_track_indices(cmd.track_ids);
                if (!indices.empty()) {
                    queue_play_tracks(indices);
                }
                break;
            }
            case net::RadioControlAction::QueueEnqueueTracks: {
                const auto indices = resolve_track_indices(cmd.track_ids);
                if (!indices.empty()) {
                    queue_enqueue_tracks(indices);
                }
                break;
            }
            case net::RadioControlAction::QueuePlayNextTracks: {
                const auto indices = resolve_track_indices(cmd.track_ids);
                if (!indices.empty()) {
                    const size_t insert_at = (!queue_track_indices.empty() && !has_cached_active_track)
                        ? static_cast<size_t>(std::clamp(active_queue_pos + 1, 0, static_cast<int>(queue_track_indices.size())))
                        : queue_track_indices.size();
                    queue_track_indices.insert(queue_track_indices.begin() + static_cast<std::ptrdiff_t>(insert_at),
                                               indices.begin(), indices.end());
                    sync_queue_selection_size();
                    invalidate_standard_next_preload();
                    mark_queue_dirty();
                    rebuild_autodj_planner_pool();
                }
                break;
            }
            case net::RadioControlAction::QueuePlayPlaylist: {
                if (db_manager) {
                    const auto ids = db_manager->load_playlist_tracks(cmd.playlist_id);
                    const auto indices = resolve_track_indices(ids);
                    if (!indices.empty()) {
                        queue_play_tracks(indices);
                    }
                }
                break;
            }
            case net::RadioControlAction::QueueJumpIndex:
                if (cmd.index_a >= 0 && cmd.index_a < static_cast<int>(queue_track_indices.size())) {
                    queue_jump_to(cmd.index_a);
                }
                break;
            case net::RadioControlAction::QueueRemoveIndex:
                if (cmd.index_a >= 0 && cmd.index_a < static_cast<int>(queue_track_indices.size())) {
                    queue_remove_positions({cmd.index_a});
                }
                break;
            case net::RadioControlAction::QueueRemoveIndices: {
                const int n = static_cast<int>(queue_track_indices.size());
                std::vector<int> valid;
                valid.reserve(cmd.indices.size());
                for (int idx : cmd.indices) {
                    if (idx >= 0 && idx < n) valid.push_back(idx);
                }
                if (!valid.empty()) {
                    queue_remove_positions(valid);
                }
                break;
            }
            case net::RadioControlAction::QueueClear:
                queue_clear();
                break;
            case net::RadioControlAction::QueueMoveItem: {
                const int n = static_cast<int>(queue_track_indices.size());
                if (cmd.index_a >= 0 && cmd.index_a < n && cmd.index_b >= 0 && cmd.index_b < n &&
                    cmd.index_a != cmd.index_b) {
                    const int moved = queue_track_indices[static_cast<size_t>(cmd.index_a)];
                    queue_track_indices.erase(queue_track_indices.begin() + cmd.index_a);
                    queue_track_indices.insert(queue_track_indices.begin() + cmd.index_b, moved);
                    if (!has_cached_active_track) {
                        if (active_queue_pos == cmd.index_a) {
                            active_queue_pos = cmd.index_b;
                        } else if (cmd.index_a < active_queue_pos && cmd.index_b >= active_queue_pos) {
                            --active_queue_pos;
                        } else if (cmd.index_a > active_queue_pos && cmd.index_b <= active_queue_pos) {
                            ++active_queue_pos;
                        }
                    }
                    sync_queue_selection_size();
                    invalidate_standard_next_preload();
                    mark_queue_dirty();
                }
                break;
            }
            case net::RadioControlAction::QueueMoveIndices: {
                const int n = static_cast<int>(queue_track_indices.size());
                if (n <= 1 || cmd.indices.empty()) break;
                std::vector<uint8_t> selected(static_cast<size_t>(n), 0u);
                int sel_count = 0;
                for (int idx : cmd.indices) {
                    if (idx >= 0 && idx < n && selected[static_cast<size_t>(idx)] == 0u) {
                        selected[static_cast<size_t>(idx)] = 1u;
                        ++sel_count;
                    }
                }
                if (sel_count <= 0 || sel_count >= n) break;

                // Split into selected block (preserving relative order) and unselected remainder,
                // keeping track of which original slot holds active_queue_pos.
                std::vector<std::pair<int, int>> sel_items;   // (track_idx, orig_pos)
                std::vector<std::pair<int, int>> other_items; // (track_idx, orig_pos)
                sel_items.reserve(static_cast<size_t>(sel_count));
                other_items.reserve(static_cast<size_t>(n - sel_count));
                for (int i = 0; i < n; ++i) {
                    if (selected[static_cast<size_t>(i)]) {
                        sel_items.emplace_back(queue_track_indices[static_cast<size_t>(i)], i);
                    } else {
                        other_items.emplace_back(queue_track_indices[static_cast<size_t>(i)], i);
                    }
                }
                const int insert_at = std::clamp(cmd.index_b, 0, static_cast<int>(other_items.size()));
                std::vector<int> reordered;
                reordered.reserve(static_cast<size_t>(n));
                int new_active = active_queue_pos;
                for (int i = 0; i < insert_at; ++i) {
                    if (!has_cached_active_track && other_items[static_cast<size_t>(i)].second == active_queue_pos) {
                        new_active = static_cast<int>(reordered.size());
                    }
                    reordered.push_back(other_items[static_cast<size_t>(i)].first);
                }
                for (const auto& sp : sel_items) {
                    if (!has_cached_active_track && sp.second == active_queue_pos) {
                        new_active = static_cast<int>(reordered.size());
                    }
                    reordered.push_back(sp.first);
                }
                for (int i = insert_at; i < static_cast<int>(other_items.size()); ++i) {
                    if (!has_cached_active_track && other_items[static_cast<size_t>(i)].second == active_queue_pos) {
                        new_active = static_cast<int>(reordered.size());
                    }
                    reordered.push_back(other_items[static_cast<size_t>(i)].first);
                }
                queue_track_indices = std::move(reordered);
                if (!has_cached_active_track) {
                    active_queue_pos = new_active;
                }
                sync_queue_selection_size();
                invalidate_standard_next_preload();
                mark_queue_dirty();
                break;
            }
            case net::RadioControlAction::SetAutoDj:
                if (cmd.has_autodj_src) {
                    set_autodj_source(cmd.autodj_source_idx);
                }
                if (cmd.has_autodj_fx) {
                    set_autodj_allow_fx_transitions(cmd.autodj_allow_fx);
                }
                if (cmd.has_autodj_en) {
                    set_autodj_enabled(cmd.autodj_enabled);
                }
                break;
            case net::RadioControlAction::SetMusicSquares: {
                const bool  en = cmd.has_ms_enabled ? cmd.ms_enabled   : music_square_bias.enabled;
                const float v  = cmd.has_ms_coords  ? cmd.ms_valence   : music_square_bias.target_valence;
                const float a  = cmd.has_ms_coords  ? cmd.ms_arousal   : music_square_bias.target_arousal;
                const float sh = cmd.has_ms_sharp   ? cmd.ms_sharpness : music_square_bias.sharpness;
                set_music_square_bias(en, v, a, sh, true);
                break;
            }
        }
    }

    sync_radio_now_playing_snapshot(true);
}

} // namespace xcm
