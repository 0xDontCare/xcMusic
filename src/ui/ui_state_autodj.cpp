#include "ui/ui_state_internal.hpp"

#include <algorithm>
#include <cstdio>
#include <unordered_map>
#include <unordered_set>

namespace xcm {

using namespace ui_detail;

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
    std::vector<uint64_t> local_pool_ids;
    if (force_reanalyze) {
        std::unordered_map<uint64_t, bool> is_rem;
        for (const auto& t : all_tracks) {
            if (t.track_id != 0 && t.is_remote_only()) {
                is_rem[t.track_id] = true;
            }
        }
        for (uint64_t tid : autodj_pool_status.pool_tracked_ids) {
            if (is_rem.find(tid) == is_rem.end()) {
                local_pool_ids.push_back(tid);
            }
        }
    }
    const std::vector<uint64_t>& target_ids =
        force_reanalyze ? local_pool_ids
                        : autodj_pool_status.stale_or_pending_ids;

    if (target_ids.empty()) {
        if (autodj_pool_status.tracked_count == 0) {
            library_status_msg = "No tracked library tracks in the selected Mix Pool to analyze.";
        } else {
            library_status_msg = "Local tracks in selected Mix Pool already have up-to-date MIR analysis (remote LAN tracks are analyzed on their owning peer).";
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
    std::unordered_map<uint64_t, uint64_t> peer_mir_fallback_map;
    size_t remote_unanalyzed_cnt = 0;

    auto collect_track_index = [&](int idx) {
        if (idx < 0 || idx >= static_cast<int>(all_tracks.size())) return;
        const UiTrack& t = all_tracks[idx];
        autodj_pool_status.total_items++;
        if (!t.in_library || t.track_id == 0 || t.is_offline_remote) {
            autodj_pool_status.untracked_count++;
            return;
        }
        if (!seen_ids.insert(t.track_id).second) {
            return;
        }
        autodj_pool_status.pool_tracked_ids.push_back(t.track_id);
        if (!t.is_remote_only() && t.mir_fallback_synthetic_id != 0) {
            peer_mir_fallback_map[t.track_id] = t.mir_fallback_synthetic_id;
            autodj_pool_status.peer_mir_fallback_count++;
        }
        if (t.mir_status == 1 && t.mir_version >= kCurrentMirVersion) {
            autodj_pool_status.analyzed_fresh_count++;
        } else if (t.mir_status == 1 && t.mir_version >= kMinPlayableMirVersion) {
            autodj_pool_status.analyzed_compat_count++;
            // Owner-only MIR rule: never schedule remote Peer(s) tracks for local MIR scanning
            if (!t.is_remote_only()) {
                autodj_pool_status.stale_or_pending_ids.push_back(t.track_id);
            }
        } else if (t.is_remote_only()) {
            // Unanalyzed remote LAN tracks are left as-is (owning peer is responsible for MIR analysis)
            remote_unanalyzed_cnt++;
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
        // Entire Library (deduplicated online + local library entries only; offline peers strictly excluded)
        for (int idx = 0; idx < static_cast<int>(all_tracks.size()); ++idx) {
            if (!all_tracks[idx].in_library || all_tracks[idx].track_id == 0 ||
                all_tracks[idx].is_offline_remote) {
                continue;
            }
            collect_track_index(idx);
        }
    }

    autodj_pool_status.tracked_count = autodj_pool_status.pool_tracked_ids.size();

    if (db_manager) {
        // Always pass pool_tracked_ids so offline peers & collapsed duplicates stay strictly excluded,
        // along with any strict audio_hash peer MIR fallback mappings for local tracks.
        autodj_planner.rebuild_graph_from_db(*db_manager,
                                             &autodj_pool_status.pool_tracked_ids,
                                             &peer_mir_fallback_map);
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
                std::string(pool_label) + " needs at least 2 tracked library tracks (untracked/offline files excluded).";
        } else {
            autodj_pool_status.block_reason =
                std::string(pool_label) + " needs at least 2 tracked library tracks for AutoDJ.";
        }
    } else if (autodj_pool_status.pending_or_stale_cnt > 0) {
        autodj_pool_status.ready = false;
        char buf[192];
        std::snprintf(buf, sizeof(buf),
                      "%zu local track(s) in %s need MIR analysis — click [Analyze MIR].",
                      autodj_pool_status.pending_or_stale_cnt,
                      pool_label);
        autodj_pool_status.block_reason = buf;
    } else if (autodj_pool_status.ready_graph_nodes < 2) {
        autodj_pool_status.ready = false;
        if (remote_unanalyzed_cnt > 0) {
            autodj_pool_status.block_reason =
                std::string(pool_label) + " lacks 2 MIR-analyzed tracks (remote LAN tracks must be analyzed on their owning peer).";
        } else {
            autodj_pool_status.block_reason =
                std::string(pool_label) + " needs at least 2 validly analyzed tracks with MIR cues.";
        }
    } else {
        autodj_pool_status.ready = true;
        autodj_pool_status.block_reason.clear();
    }

    // Automatically disengage AutoDJ if the active Mix Pool became unready (e.g. queue/filter shrank)
    if (autodj_enabled && !autodj_pool_status.ready) {
        async_worker.cancel_autodj_plan();
        autodj_enabled             = false;
        autodj_transition_active   = false;
        autodj_transition_progress = 0.0f;
        autodj_prefetch_triggered  = false;
        mark_session_dirty();
        if (audio_engine) {
            audio_engine->set_autodj_enabled(false);
        }
        sync_active_replaygain();
        library_status_msg = "AutoDJ disabled: " + autodj_pool_status.block_reason;
    }

    if (!autodj_pool_status.ready || !autodj_planner.last_plan().valid) {
        if (!autodj_pool_status.ready) {
            async_worker.cancel_autodj_plan();
        }
        autodj_deck_b_track     = -1;
        autodj_loaded_deck_b_id = 0;
    }

    if (autodj_pool_status.ready && !autodj_planner.last_plan().valid &&
        !autodj_transition_active && !autodj_telemetry.transition_active) {
        request_autodj_next_plan_async(false, !autodj_enabled);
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
        async_worker.cancel_autodj_plan();
        autodj_enabled            = true;
        autodj_prefetch_triggered = false;
        autodj_loaded_deck_b_id   = 0;
        mark_session_dirty();
        invalidate_standard_next_preload();
        if (audio_engine) {
            audio_engine->set_autodj_enabled(true);
        }
        // Keep enablement immediate so an instant Next (Out-Cue Skip) has Deck B ready
        compute_autodj_next_plan(false, false);
        sync_active_replaygain();
        char buf[160];
        std::snprintf(buf, sizeof(buf), "AutoDJ enabled (%zu analyzed tracks in active Mix Pool).",
                      autodj_pool_status.ready_graph_nodes);
        library_status_msg = buf;
        return true;
    }

    async_worker.cancel_autodj_plan();
    autodj_enabled             = false;
    autodj_transition_active   = false;
    autodj_transition_progress = 0.0f;
    autodj_prefetch_triggered  = false;
    autodj_loaded_deck_b_id    = 0;
    mark_session_dirty();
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
    mark_session_dirty();
    rebuild_autodj_planner_pool();
    if (autodj_pool_status.ready && !autodj_transition_active && !autodj_telemetry.transition_active) {
        request_autodj_next_plan_async(false, !autodj_enabled);
    }
}

void UiState::set_autodj_allow_fx_transitions(bool allow) {
    if (autodj_allow_fx_transitions == allow) return;
    autodj_allow_fx_transitions = allow;
    autodj_planner.set_allow_fx_transitions(allow);
    mark_session_dirty();
    if (autodj_pool_status.ready && !autodj_transition_active && !autodj_telemetry.transition_active) {
        request_autodj_next_plan_async(false, !autodj_enabled);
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
    mark_session_dirty();

    if (!autodj_pool_status.ready || autodj_transition_active || autodj_telemetry.transition_active) {
        music_square_replan_pending = false;
        music_square_replan_timer   = 0.0;
        return;
    }

    if (immediate_replan) {
        music_square_replan_pending = false;
        music_square_replan_timer   = 0.0;
        request_autodj_next_plan_async(false, true);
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

        UiTrack& next_b = all_tracks[autodj_deck_b_track];
        bool deck_b_ready_for_sched = (autodj_loaded_deck_b_id == next_b.track_id && autodj_prefetch_triggered);
        if (!deck_b_ready_for_sched) {
            const double prestage_sec = std::max(0.0, plan.command.in_cue.timestamp_sec);
            double prestage_win = 6.0;
            if (plan.command.template_id == TRANS_T2_INTRO_BEAT_LOOP_ROLL) {
                const double b_beat = 60.0 / std::clamp<double>(next_b.bpm, 60.0, 200.0);
                const uint32_t bars = (plan.command.in_cue.phrase_length_bars >= 4) ? 4U : 2U;
                prestage_win = std::clamp(static_cast<double>(bars * 4U) * b_beat + 4.0, 6.0, 12.0);
            }
            const auto candidates = build_playback_source_candidates(next_b);
            for (size_t ci = 0; ci < candidates.size(); ++ci) {
                if (audio_engine->load_deck_b(candidates[ci], next_b.bpm, next_b.camelot_key,
                                              next_b.duration_sec, prestage_sec, prestage_win)) {
                    if (ci > 0) {
                        const std::string src_name = apply_resolved_source_uri(next_b, candidates[ci]);
                        library_status_msg = "AutoDJ Deck B failed over to " + src_name + ".";
                    }
                    audio_engine->set_deck_b_replaygain_db(next_b.effective_replaygain_db(false));

                    const PlannerTrackNode* pn_b = autodj_planner.find_node(next_b.track_id);
                    if (pn_b) {
                        audio_engine->set_deck_b_beat_grid(pn_b->nominal_bpm, pn_b->beat_timestamps, pn_b->is_downbeat);
                    }
                    autodj_loaded_deck_b_id = next_b.track_id;
                    deck_b_ready_for_sched  = true;
                    break;
                }
            }
        }

        if (deck_a_is_current_audio && deck_b_ready_for_sched) {
            audio_engine->schedule_autodj_transition(plan.command, false);
            autodj_prefetch_triggered = true;
        }
    }
}

void UiState::request_autodj_next_plan_async(bool commit_step, bool deterministic_preview) {
    if (all_tracks.empty() || !autodj_pool_status.ready || autodj_planner.nodes().size() < 2) {
        async_worker.cancel_autodj_plan();
        autodj_deck_b_track = -1;
        return;
    }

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

    AsyncAutoDjPlanRequest req{};
    req.planner_snapshot      = autodj_planner.clone_for_async_planning();
    req.deck_a_tid            = deck_a_tid;
    req.commit_step           = commit_step;
    req.deterministic_preview = deterministic_preview;
    req.preload_deck_b        = (autodj_enabled && audio_engine != nullptr);
    req.already_loaded_b_id   = autodj_prefetch_triggered ? autodj_loaded_deck_b_id : 0;
    req.engine                = audio_engine;

    if (req.preload_deck_b) {
        req.track_rg_db_map.reserve(all_tracks.size());
        for (const auto& t : all_tracks) {
            if (t.in_library && t.track_id != 0) {
                req.track_rg_db_map[t.track_id] = t.effective_replaygain_db(false);
                auto cands = build_playback_source_candidates(t);
                if (cands.size() > 1) {
                    req.track_fallback_uris[t.track_id] = std::move(cands);
                }
            }
        }
    }

    async_worker.enqueue_autodj_plan(std::move(req));
}

} // namespace xcm
