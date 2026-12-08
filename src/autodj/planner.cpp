#include "autodj/planner.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace xcm {

namespace {

bool is_out_cue_role(SectionType t) noexcept {
    return t == SEC_OUTRO || t == SEC_DROP;
}

bool is_in_cue_role(SectionType t) noexcept {
    return t == SEC_INTRO || t == SEC_BODY;
}

void push_ring_buffer(std::deque<uint32_t>& q, uint32_t hash_val, size_t max_cap) {
    if (hash_val == 0) return;
    while (q.size() >= max_cap) {
        q.pop_front();
    }
    q.push_back(hash_val);
}

bool ring_buffer_contains(const std::deque<uint32_t>& q, uint32_t hash_val) noexcept {
    if (hash_val == 0) return false;
    for (uint32_t v : q) {
        if (v == hash_val) return true;
    }
    return false;
}

} // namespace

AutoDjPlanner::AutoDjPlanner()
    : graph_(std::make_shared<const GraphSnapshot>()) {}

void AutoDjPlanner::apply_async_plan_result(const TransitionPlanResult& plan,
                                            bool commit_to_session,
                                            uint32_t next_prng_state) {
    prng_state_ = next_prng_state;
    if (!plan.valid) {
        last_plan_ = plan;
        return;
    }
    if (find_node(plan.command.outgoing_track_id) == nullptr ||
        find_node(plan.command.incoming_track_id) == nullptr) {
        return;
    }
    if (tabu_set_.count(plan.command.outgoing_track_id) == 0) {
        tabu_set_.insert(plan.command.outgoing_track_id);
        tabu_fifo_.push_back(plan.command.outgoing_track_id);
        if (const PlannerTrackNode* out_n = find_node(plan.command.outgoing_track_id)) {
            push_ring_buffer(artist_queue_, out_n->artist_hash, kArtistCooldownCap);
            push_ring_buffer(album_queue_,  out_n->album_hash,  kAlbumCooldownCap);
        }
        enforce_tabu_saturation_limit();
    }
    if (commit_to_session) {
        record_track_played(plan.command.incoming_track_id);
    }
    last_plan_ = plan;
}

void AutoDjPlanner::rebuild_graph_from_db(DatabaseManager& db,
                                          const std::vector<uint64_t>* filter_track_ids,
                                          const std::unordered_map<uint64_t, uint64_t>* peer_mir_fallback_map) {
    // Strictly respect subset filter: an empty filter vector yields an empty pool and NEVER
    // falls back silently to the entire library.
    std::unordered_set<uint64_t> allowed_ids;
    const bool has_filter = (filter_track_ids != nullptr);
    if (has_filter) {
        if (filter_track_ids->empty()) {
            set_track_pool({});
            return;
        }
        allowed_ids.reserve(filter_track_ids->size());
        for (uint64_t id : *filter_track_ids) {
            if (id != 0) {
                allowed_ids.insert(id);
            }
        }
        if (allowed_ids.empty()) {
            set_track_pool({});
            return;
        }
    }

    auto db_tracks = db.load_all_tracks();

    std::unordered_map<uint64_t, MirTrackAnalysis> mir_map;
    if (has_filter && allowed_ids.size() <= 64) {
        // Targeted load for small queues/filters avoids reading thousands of MIR blobs into RAM
        mir_map.reserve(allowed_ids.size());
        for (uint64_t tid : allowed_ids) {
            MirTrackAnalysis single_mir{};
            if (db.load_mir_analysis(tid, single_mir)) {
                mir_map.emplace(tid, std::move(single_mir));
            }
        }
    } else {
        auto mir_list = db.load_all_mir_analyses();
        mir_map.reserve(mir_list.size());
        for (auto& m : mir_list) {
            if (!has_filter || allowed_ids.count(m.track_id) > 0) {
                mir_map.emplace(m.track_id, std::move(m));
            }
        }
    }

    // Lazy strict audio_hash fallback index across unmuted paired peers (used if caller did not pass
    // an explicit peer_mir_fallback_map or if a local track needs peer MIR fallback).
    bool auto_fallback_index_loaded = false;
    std::unordered_map<uint64_t, uint64_t> auto_fallback_syn_by_audio_hash;
    std::unordered_map<uint64_t, MirTrackAnalysis> borrowed_mir_cache;

    auto ensure_auto_fallback_index = [&]() {
        if (auto_fallback_index_loaded) return;
        auto_fallback_index_loaded = true;
        std::unordered_set<std::string> muted_peers;
        for (const auto& p : db.list_network_peers()) {
            if (p.muted) muted_peers.insert(p.peer_uuid);
        }
        struct BestMeta {
            uint64_t    syn_id      = 0;
            int         mir_version = 0;
            std::string peer_uuid;
            uint64_t    rem_tid     = 0;
        };
        std::unordered_map<uint64_t, BestMeta> best_by_hash;
        for (const auto& rt : db.load_remote_tracks()) {
            if (rt.audio_hash == 0 || rt.synthetic_track_id == 0) continue;
            if (muted_peers.count(rt.peer_uuid) > 0) continue;
            if (rt.mir_status != 1 || rt.mir_version < kMinPlayableMirVersion || rt.num_beats == 0) continue;
            auto bit = best_by_hash.find(rt.audio_hash);
            if (bit == best_by_hash.end() ||
                rt.mir_version > bit->second.mir_version ||
                (rt.mir_version == bit->second.mir_version &&
                 (rt.peer_uuid < bit->second.peer_uuid ||
                  (rt.peer_uuid == bit->second.peer_uuid && rt.remote_track_id < bit->second.rem_tid)))) {
                best_by_hash[rt.audio_hash] = BestMeta{rt.synthetic_track_id, rt.mir_version, rt.peer_uuid, rt.remote_track_id};
            }
        }
        auto_fallback_syn_by_audio_hash.reserve(best_by_hash.size());
        for (const auto& kv : best_by_hash) {
            auto_fallback_syn_by_audio_hash.emplace(kv.first, kv.second.syn_id);
        }
    };

    auto load_borrowed_peer_mir = [&](uint64_t syn_id) -> const MirTrackAnalysis* {
        if (syn_id == 0) return nullptr;
        auto cit = borrowed_mir_cache.find(syn_id);
        if (cit != borrowed_mir_cache.end()) {
            return &cit->second;
        }
        MirTrackAnalysis loaded{};
        if (!db.load_mir_analysis(syn_id, loaded)) {
            return nullptr;
        }
        auto [ins_it, ok] = borrowed_mir_cache.emplace(syn_id, std::move(loaded));
        return &ins_it->second;
    };

    std::vector<PlannerTrackNode> built;
    built.reserve(has_filter ? allowed_ids.size() : mir_map.size());

    for (auto& r : db_tracks) {
        if (r.track_id == 0) continue;
        if (has_filter && allowed_ids.count(r.track_id) == 0) {
            continue;
        }

        // Strictly require completed playable MIR analysis with real extracted cues
        // (v4 remains playable with T1-T4 + T6-T8; v5 unlocks T5, T9, T10).
        // Phase 19: If local MIR is missing/unplayable (or legacy v4), dynamically fall back
        // to synced peer MIR matched strictly by audio_hash without duplicating DB blobs.
        auto it = mir_map.find(r.track_id);
        const bool local_playable = (it != mir_map.end() &&
                                     it->second.status == 1 &&
                                     it->second.mir_version >= kMinPlayableMirVersion &&
                                     !it->second.cues.empty());
        const bool local_fresh    = local_playable && (it->second.mir_version >= kCurrentMirVersion);

        const MirTrackAnalysis* borrowed_mir = nullptr;
        if (!local_fresh) {
            uint64_t fallback_syn_id = 0;
            if (peer_mir_fallback_map != nullptr) {
                auto fit = peer_mir_fallback_map->find(r.track_id);
                if (fit != peer_mir_fallback_map->end()) {
                    fallback_syn_id = fit->second;
                }
            } else if (r.audio_hash != 0) {
                ensure_auto_fallback_index();
                auto ait = auto_fallback_syn_by_audio_hash.find(r.audio_hash);
                if (ait != auto_fallback_syn_by_audio_hash.end()) {
                    fallback_syn_id = ait->second;
                }
            }
            if (fallback_syn_id != 0) {
                const MirTrackAnalysis* cand = load_borrowed_peer_mir(fallback_syn_id);
                if (cand && cand->status == 1 &&
                    cand->mir_version >= kMinPlayableMirVersion &&
                    !cand->cues.empty() &&
                    (!local_playable || cand->mir_version > it->second.mir_version)) {
                    borrowed_mir = cand;
                }
            }
        }

        if (!local_playable && borrowed_mir == nullptr) {
            if (it != mir_map.end()) mir_map.erase(it);
            continue;
        }

        const MirTrackAnalysis& mir_ref = (borrowed_mir != nullptr) ? *borrowed_mir : it->second;

        PlannerTrackNode node;
        node.track_id           = r.track_id;
        node.filepath           = std::move(r.filepath);
        node.title              = std::move(r.title);
        node.artist             = std::move(r.artist);
        node.album              = std::move(r.album);
        node.artist_hash        = r.artist_hash;
        node.album_hash         = r.album_hash;
        node.duration_sec       = r.duration_sec;

        // Authoritative BPM & Key precedence: local tag/override always takes priority over local or borrowed MIR
        const float mir_bpm     = mir_ref.nominal_bpm;
        const float eff_bpm     = (r.tag_bpm > 0.0f) ? r.tag_bpm : mir_bpm;
        node.nominal_bpm        = eff_bpm;
        node.global_camelot_key = ((r.override_mask & OVR_CAMELOT_KEY) != 0u)
                                      ? (r.camelot_key % 24)
                                      : ((r.tag_camelot_key >= 0 && r.tag_camelot_key < 24)
                                             ? static_cast<uint8_t>(r.tag_camelot_key)
                                             : (mir_ref.camelot_key % 24));
        node.global_energy      = mir_ref.global_energy;
        node.vocal_activity     = mir_ref.vocal_activity;
        node.arousal            = std::clamp(mir_ref.arousal, 0.0f, 1.0f);
        node.valence            = std::clamp(mir_ref.valence, 0.0f, 1.0f);
        node.mir_status         = mir_ref.status;
        node.mir_version        = mir_ref.mir_version;
        if (borrowed_mir != nullptr) {
            // Copy from shared borrowed cache so multiple local files with the same audio_hash can reuse it
            node.beat_timestamps = mir_ref.beat_timestamps;
            node.is_downbeat     = mir_ref.is_downbeat;
            node.waveform_rgb    = mir_ref.waveform_rgb;
            node.cues            = mir_ref.cues;
        } else {
            node.beat_timestamps = std::move(it->second.beat_timestamps);
            node.is_downbeat     = std::move(it->second.is_downbeat);
            node.waveform_rgb    = std::move(it->second.waveform_rgb);
            node.cues            = std::move(it->second.cues);
        }

        // If authoritative tag_bpm diverges significantly (>3%) from the cached MIR beat grid,
        // anchor a clean studio beat grid at eff_bpm from the first downbeat so PLL/RubberBand stays locked.
        if (r.tag_bpm > 0.0f && mir_bpm > 0.0f &&
            std::fabs(eff_bpm - mir_bpm) / eff_bpm > 0.03f &&
            node.duration_sec > 1.0) {
            double anchor = 0.0;
            for (size_t b = 0; b < node.beat_timestamps.size() && b < node.is_downbeat.size(); ++b) {
                if (node.is_downbeat[b] != 0) {
                    anchor = node.beat_timestamps[b];
                    break;
                }
            }
            const double beat_sec = 60.0 / static_cast<double>(eff_bpm);
            while (anchor >= beat_sec) anchor -= beat_sec;
            node.beat_timestamps.clear();
            node.is_downbeat.clear();
            size_t bi = 0;
            for (double t = anchor; t < node.duration_sec; t += beat_sec, ++bi) {
                node.beat_timestamps.push_back(t);
                node.is_downbeat.push_back((bi % 4 == 0) ? 1 : 0);
            }
        }

        built.push_back(std::move(node));
        if (it != mir_map.end()) {
            mir_map.erase(it);
        }
    }

    if (!mir_map.empty()) {
        auto rem_tracks = db.load_remote_tracks();
        for (auto& rt : rem_tracks) {
            if (rt.synthetic_track_id == 0) continue;
            if (has_filter && allowed_ids.count(rt.synthetic_track_id) == 0) {
                continue;
            }
            auto it = mir_map.find(rt.synthetic_track_id);
            if (it == mir_map.end()) continue;
            MirTrackAnalysis& mir = it->second;
            if (mir.status != 1 || mir.mir_version < kMinPlayableMirVersion || mir.cues.empty()) {
                continue;
            }

            PlannerTrackNode node;
            node.track_id           = rt.synthetic_track_id;
            node.filepath           = DatabaseManager::make_remote_stream_uri(
                                          rt.peer_uuid, rt.remote_track_id, rt.filename);
            node.title              = std::move(rt.title);
            node.artist             = std::move(rt.artist);
            node.album              = std::move(rt.album);
            node.artist_hash        = rt.artist_hash;
            node.album_hash         = rt.album_hash;
            node.duration_sec       = rt.duration_sec;

            const float mir_bpm     = mir.nominal_bpm;
            const float eff_bpm     = (rt.tag_bpm > 0.0f) ? rt.tag_bpm : mir_bpm;
            node.nominal_bpm        = eff_bpm;
            node.global_camelot_key = mir.camelot_key % 24;
            node.global_energy      = mir.global_energy;
            node.vocal_activity     = mir.vocal_activity;
            node.arousal            = std::clamp(mir.arousal, 0.0f, 1.0f);
            node.valence            = std::clamp(mir.valence, 0.0f, 1.0f);
            node.mir_status         = mir.status;
            node.mir_version        = mir.mir_version;
            node.beat_timestamps    = std::move(mir.beat_timestamps);
            node.is_downbeat        = std::move(mir.is_downbeat);
            node.waveform_rgb       = std::move(mir.waveform_rgb);
            node.cues               = std::move(mir.cues);

            if (rt.tag_bpm > 0.0f && mir_bpm > 0.0f &&
                std::fabs(eff_bpm - mir_bpm) / eff_bpm > 0.03f &&
                node.duration_sec > 1.0) {
                double anchor = 0.0;
                for (size_t b = 0; b < node.beat_timestamps.size() && b < node.is_downbeat.size(); ++b) {
                    if (node.is_downbeat[b] != 0) {
                        anchor = node.beat_timestamps[b];
                        break;
                    }
                }
                const double beat_sec = 60.0 / static_cast<double>(eff_bpm);
                while (anchor >= beat_sec) anchor -= beat_sec;
                node.beat_timestamps.clear();
                node.is_downbeat.clear();
                size_t bi = 0;
                for (double t = anchor; t < node.duration_sec; t += beat_sec, ++bi) {
                    node.beat_timestamps.push_back(t);
                    node.is_downbeat.push_back((bi % 4 == 0) ? 1 : 0);
                }
            }

            built.push_back(std::move(node));
            mir_map.erase(it);
        }
    }

    set_track_pool(std::move(built));
}

void AutoDjPlanner::set_track_pool(std::vector<PlannerTrackNode> nodes) {
    auto next_graph = std::make_shared<GraphSnapshot>();
    next_graph->nodes.reserve(nodes.size());
    next_graph->id_to_index.reserve(nodes.size());

    // Never synthesize fallback cues: exclude nodes lacking real MIR cue points
    for (auto& n : nodes) {
        if (n.track_id == 0 || n.cues.empty()) continue;
        if (next_graph->id_to_index.count(n.track_id) > 0) continue;
        n.arousal = std::clamp(n.arousal, 0.0f, 1.0f);
        n.valence = std::clamp(n.valence, 0.0f, 1.0f);
        next_graph->id_to_index[n.track_id] = next_graph->nodes.size();
        next_graph->nodes.push_back(std::move(n));
    }

    graph_ = std::move(next_graph);
    const auto& id_map = graph_->id_to_index;

    // Prune any Tabu entries no longer in the active pool
    std::deque<uint64_t> filtered_fifo;
    tabu_set_.clear();
    for (uint64_t tid : tabu_fifo_) {
        if (id_map.count(tid) > 0) {
            filtered_fifo.push_back(tid);
            tabu_set_.insert(tid);
        }
    }
    tabu_fifo_ = std::move(filtered_fifo);
    enforce_tabu_saturation_limit();

    // Invalidate stale transition plan if active pool shrank below 2 or dropped planned tracks
    if (graph_->nodes.size() < 2 ||
        (last_plan_.valid &&
         (id_map.count(last_plan_.command.outgoing_track_id) == 0 ||
          id_map.count(last_plan_.command.incoming_track_id) == 0))) {
        last_plan_ = TransitionPlanResult{};
    }
}

void AutoDjPlanner::set_music_square_bias(const MusicSquareBias& bias) noexcept {
    music_square_bias_.target_valence = std::clamp(bias.target_valence, 0.0f, 1.0f);
    music_square_bias_.target_arousal = std::clamp(bias.target_arousal, 0.0f, 1.0f);
    music_square_bias_.sharpness      = std::clamp(bias.sharpness,      0.0f, 1.0f);
    music_square_bias_.enabled        = bias.enabled;
}

void AutoDjPlanner::reset_session() {
    tabu_set_.clear();
    tabu_fifo_.clear();
    artist_queue_.clear();
    album_queue_.clear();
    transition_count_ = 0;
    last_plan_        = TransitionPlanResult{};
}

void AutoDjPlanner::enforce_tabu_saturation_limit() {
    const size_t pool_size = graph_->nodes.size();
    if (pool_size <= 1) {
        tabu_set_.clear();
        tabu_fifo_.clear();
        return;
    }

    // Section 5.2.1: If |H_played| reaches 90% of the active library subset,
    // evict the oldest 25% of entries (FIFO).
    const size_t threshold = std::max<size_t>(1, static_cast<size_t>(std::ceil(0.90 * static_cast<double>(pool_size))));
    if (tabu_set_.size() >= threshold) {
        const size_t evict_count = std::max<size_t>(1, static_cast<size_t>(std::ceil(0.25 * static_cast<double>(pool_size))));
        for (size_t k = 0; k < evict_count && !tabu_fifo_.empty(); ++k) {
            uint64_t oldest = tabu_fifo_.front();
            tabu_fifo_.pop_front();
            tabu_set_.erase(oldest);
        }
    }
}

void AutoDjPlanner::record_track_played(uint64_t track_id) {
    if (track_id == 0) return;

    if (tabu_set_.insert(track_id).second) {
        tabu_fifo_.push_back(track_id);
    }
    enforce_tabu_saturation_limit();

    if (const PlannerTrackNode* node = find_node(track_id)) {
        push_ring_buffer(artist_queue_, node->artist_hash, kArtistCooldownCap);
        push_ring_buffer(album_queue_,  node->album_hash,  kAlbumCooldownCap);
    }

    transition_count_++;
}

float AutoDjPlanner::compute_mood_distance(float valence,
                                           float arousal,
                                           const MusicSquareBias& bias) noexcept {
    if (!bias.enabled) {
        return 0.0f;
    }
    const float s = std::clamp(bias.sharpness, 0.0f, 1.0f);
    if (s <= 1e-4f) {
        return 0.0f;
    }
    const float dv = std::clamp(valence, 0.0f, 1.0f) - std::clamp(bias.target_valence, 0.0f, 1.0f);
    const float da = std::clamp(arousal, 0.0f, 1.0f) - std::clamp(bias.target_arousal, 0.0f, 1.0f);
    const float d2 = dv * dv + da * da;

    // Smooth Gaussian affinity kernel K_gamma(x) = exp(-gamma * d^2):
    //  - gamma scales continuously with sharpness^2 in [0.5, 12.0]
    //  - penalty weight alpha(s) = 1.25 * s scales mood influence relative to BPM/key costs
    //  - strictly bounded and smooth so tracks outside the target zone remain reachable
    const float gamma = 0.5f + 11.5f * s * s;
    const float alpha = 1.25f * s;
    return alpha * (1.0f - std::exp(-gamma * d2));
}

int AutoDjPlanner::compute_progressive_waypoint(float start_valence,
                                                float start_arousal,
                                                const MusicSquareBias& bias,
                                                int hop_d,
                                                float& out_wp_valence,
                                                float& out_wp_arousal) noexcept {
    const float tv = std::clamp(bias.target_valence, 0.0f, 1.0f);
    const float ta = std::clamp(bias.target_arousal, 0.0f, 1.0f);
    out_wp_valence = tv;
    out_wp_arousal = ta;

    if (!bias.enabled || bias.sharpness <= 1e-4f) {
        return 0;
    }

    const float sv = std::clamp(start_valence, 0.0f, 1.0f);
    const float sa = std::clamp(start_arousal, 0.0f, 1.0f);
    const float dv = tv - sv;
    const float da = ta - sa;
    const float dist = std::sqrt(dv * dv + da * da);

    // Arrival radius derived from Gaussian kernel sigma, clamped to [0.18, 0.28]
    const float s = std::clamp(bias.sharpness, 0.0f, 1.0f);
    const float gamma = 0.5f + 11.5f * s * s;
    const float sigma = 1.0f / std::sqrt(2.0f * gamma);
    const float r_zone = std::clamp(sigma, 0.18f, 0.28f);

    // Already inside the focused absolute target zone -> orbit directly around (tv, ta)
    if (dist <= r_zone) {
        return 1;
    }

    // Outside the target zone -> step smoothly over 2..4 transitions toward (tv, ta)
    const int n_steps = std::clamp(static_cast<int>(std::lround(dist / 0.32f)), 2, 4);
    const float tau = std::clamp(static_cast<float>(hop_d + 1) / static_cast<float>(n_steps), 0.0f, 1.0f);
    out_wp_valence = std::clamp(sv + tau * dv, 0.0f, 1.0f);
    out_wp_arousal = std::clamp(sa + tau * da, 0.0f, 1.0f);
    return n_steps;
}

float AutoDjPlanner::compute_tempo_distance(float bpm_a, float bpm_b, float* out_delta) noexcept {
    const float safe_a = std::max(40.0f, bpm_a);
    const float safe_b = std::max(40.0f, bpm_b);

    // delta = min_{m in {0.5, 1.0, 2.0}} |m * BPM_B - BPM_A| / BPM_A
    const float d05 = std::fabs(0.5f * safe_b - safe_a) / safe_a;
    const float d10 = std::fabs(1.0f * safe_b - safe_a) / safe_a;
    const float d20 = std::fabs(2.0f * safe_b - safe_a) / safe_a;
    const float delta = std::min({d05, d10, d20});

    if (out_delta) {
        *out_delta = delta;
    }

    if (delta <= 0.06f) {
        const float r = delta / 0.06f;
        return r * r;
    }
    return 2.0f + 10.0f * (delta - 0.06f);
}

float AutoDjPlanner::compute_harmonic_distance(uint8_t key_a,
                                               uint8_t key_b,
                                               float /*bpm_a*/,
                                               float /*bpm_b*/,
                                               int8_t* out_semitone_shift) noexcept {
    if (out_semitone_shift) {
        *out_semitone_shift = 0;
    }

    const int ka = static_cast<int>(key_a % 24);
    const int kb = static_cast<int>(key_b % 24);
    const int num_a  = ka % 12;
    const int mode_a = ka / 12; // 0 = Minor (A), 1 = Major (B)
    const int num_b  = kb % 12;
    const int mode_b = kb / 12;

    const int dk = (num_b - num_a + 12) % 12;

    // 1. Exact same key (k_A == k_B) -> 0.0
    if (dk == 0 && mode_a == mode_b) {
        return 0.0f;
    }

    // 2. Adjacent step on Camelot wheel (dk == +-1 mod 12, same mode)
    //    OR relative major/minor (dk == 0, opposite mode) -> 0.15
    if ((mode_a == mode_b && (dk == 1 || dk == 11)) ||
        (mode_a != mode_b && dk == 0)) {
        return 0.15f;
    }

    // 3. +-1 semitone shift (circle-of-fifths transposition):
    //    Shifting B by +1 semitone advances its Camelot index by +7 (mod 12).
    //    Shifting B by -1 semitone advances its Camelot index by +5 == -7 (mod 12).
    if (dk == 7 || dk == 5 || (mode_a == mode_b && (dk == 4 || dk == 8))) {
        if (out_semitone_shift) {
            *out_semitone_shift = (dk == 7 || dk == 8) ? -1 : +1;
        }
        return 0.35f;
    }

    // 4. Incompatible harmonic clash -> 1.5
    return 1.5f;
}

float AutoDjPlanner::compute_vocal_penalty(float vocal_out, float vocal_in) noexcept {
    const float vo = std::clamp(vocal_out, 0.0f, 1.0f);
    const float vi = std::clamp(vocal_in,  0.0f, 1.0f);
    float penalty = vo * vi;
    // Section 5.1: Squared penalty if both exceed 0.35
    if (vo > 0.35f && vi > 0.35f) {
        const float excess = (vo + vi - 0.70f);
        penalty += excess * excess * 2.5f;
    }
    return penalty;
}

float AutoDjPlanner::compute_timbral_distance(const float mfcc_a[13], const float mfcc_b[13]) noexcept {
    float dot = 0.0f;
    float na  = 0.0f;
    float nb  = 0.0f;
    for (int i = 0; i < 13; ++i) {
        dot += mfcc_a[i] * mfcc_b[i];
        na  += mfcc_a[i] * mfcc_a[i];
        nb  += mfcc_b[i] * mfcc_b[i];
    }
    const float denom = std::sqrt(na * nb);
    if (denom < 1e-9f) {
        return 0.0f;
    }
    const float cos_sim = std::clamp(dot / denom, -1.0f, 1.0f);
    return 1.0f - cos_sim;
}

CuePairEvaluation AutoDjPlanner::evaluate_cue_pair(const PlannerTrackNode& track_a,
                                                   const CuePoint& c_out,
                                                   const PlannerTrackNode& track_b,
                                                   const CuePoint& c_in,
                                                   int step_index,
                                                   const MusicSquareBias* override_bias) const noexcept {
    CuePairEvaluation ev{};
    ev.out_cue = c_out;
    ev.in_cue  = c_in;

    const MusicSquareBias& eff_bias = override_bias ? *override_bias : music_square_bias_;

    ev.d_bpm    = compute_tempo_distance(track_a.nominal_bpm, track_b.nominal_bpm, &ev.delta_bpm_rel);
    ev.d_key    = compute_harmonic_distance(c_out.camelot_key, c_in.camelot_key,
                                            track_a.nominal_bpm, track_b.nominal_bpm,
                                            &ev.semitone_shift);
    ev.d_voc    = compute_vocal_penalty(c_out.vocal_activity, c_in.vocal_activity);
    ev.d_timbre = compute_timbral_distance(c_out.mfcc_mean, c_in.mfcc_mean);
    ev.d_mood   = compute_mood_distance(track_b.valence, track_b.arousal, eff_bias);

    ev.base_edge_cost =
        weights_.w_bpm    * ev.d_bpm +
        weights_.w_key    * ev.d_key +
        weights_.w_voc    * ev.d_voc +
        weights_.w_timbre * ev.d_timbre +
        ev.d_mood;

    // If local cue keys happened to match without pitch shift, also check global track Camelot keys
    // so tracks whose overall keys sit +-1 semitone apart can utilize T3 Harmonic Pitch Bridge
    if (ev.semitone_shift == 0) {
        int8_t global_st = 0;
        float g_dkey = compute_harmonic_distance(track_a.global_camelot_key, track_b.global_camelot_key,
                                                 track_a.nominal_bpm, track_b.nominal_bpm,
                                                 &global_st);
        if (global_st != 0 && g_dkey <= 0.35f && ev.d_key > 0.0f) {
            ev.semitone_shift = global_st;
        }
    }

    // Phase 16 Expanded Classical DSP Transition Strategy Selector (T1 - T10)
    const bool fast_tempo = (track_a.nominal_bpm >= 138.0f);
    const bool has_v5_a   = (track_a.mir_version >= kCurrentMirVersion);
    const bool has_v5_b   = (track_b.mir_version >= kCurrentMirVersion);

    // Automatic energy/arousal gating for high-energy FX transitions (T7, T8, T9, T10):
    // Calm/ambient sessions always stay smooth even when "Allow FX Transitions" is enabled.
    const float pair_arousal = 0.5f * (track_a.arousal + track_b.arousal);
    const float pair_energy  = 0.5f * (track_a.global_energy + track_b.global_energy);
    const bool  fx_energy_ok = (track_a.arousal >= 0.55f || pair_arousal >= 0.58f) &&
                               (pair_energy >= 0.45f) &&
                               (track_a.arousal >= 0.42f && track_b.arousal >= 0.40f);
    const bool  fx_allowed   = allow_fx_transitions_ && fx_energy_ok;

    const float e_out        = c_out.rms_low + c_out.rms_mid;
    const float e_in         = c_in.rms_low  + c_in.rms_mid;
    const bool  high_impact_b = (c_in.type == SEC_DROP) ||
                                (e_in > std::max(0.28f, e_out * 1.15f)) ||
                                (c_in.vocal_activity > 0.65f && c_in.phrase_length_bars <= 4);
    const bool  vocal_clash_escape = (c_out.type == SEC_DROP &&
                                      c_out.vocal_activity > 0.80f &&
                                      c_in.vocal_activity > 0.80f);
    const bool  drop_turnaround    = ((step_index % 5 == 4) && ev.delta_bpm_rel > 0.022f);

    if (ev.delta_bpm_rel > 0.10f) {
        // Branch 1: Dramatic tempo/genre jump (> 10%)
        if (fx_allowed) {
            if ((track_a.arousal >= 0.72f || c_out.type == SEC_DROP) &&
                (c_in.rms_low >= 0.30f || high_impact_b)) {
                ev.template_id  = TRANS_T8_BACKSPIN_CUT;
                ev.overlap_bars = fast_tempo ? 2 : 1;
            } else {
                ev.template_id  = TRANS_T7_VINYL_BRAKE_CUT;
                ev.overlap_bars = 2;
            }
        } else {
            ev.template_id  = TRANS_T6_WASHOUT_REVERB_DROP;
            ev.overlap_bars = fast_tempo ? 8 : 4;
        }
        ev.semitone_shift = 0;
    } else if (ev.delta_bpm_rel > 0.06f) {
        // Branch 2: Large BPM delta (> 6% .. 10%) -> atmospheric Wash-Out Reverb Drop (or Dub Echo on key clash)
        if (ev.d_key < 1.2f || high_impact_b) {
            ev.template_id  = TRANS_T6_WASHOUT_REVERB_DROP;
            ev.overlap_bars = fast_tempo ? 8 : 4;
        } else {
            ev.template_id  = TRANS_T4_DUB_ECHO_FREEZE_OUT;
            ev.overlap_bars = fast_tempo ? 8 : 4;
        }
        ev.semitone_shift = 0;
    } else if (ev.delta_bpm_rel > 0.055f || ev.d_key >= 1.2f || vocal_clash_escape) {
        // Branch 3: Harmonic or severe vocal clash escape
        if (ev.d_key < 1.2f && !vocal_clash_escape && high_impact_b) {
            ev.template_id  = TRANS_T6_WASHOUT_REVERB_DROP;
            ev.overlap_bars = fast_tempo ? 8 : 4;
        } else {
            ev.template_id  = TRANS_T4_DUB_ECHO_FREEZE_OUT;
            ev.overlap_bars = fast_tempo ? 8 : 4;
        }
        ev.semitone_shift = 0;
    } else if (ev.delta_bpm_rel <= 0.055f && ev.semitone_shift != 0) {
        // Branch 4: +-1 semitone Camelot transposition
        ev.template_id  = TRANS_T3_HARMONIC_PITCH_BRIDGE;
        ev.overlap_bars = fast_tempo ? 16 : 8;
    } else if (has_v5_b &&
               ev.delta_bpm_rel <= 0.04f &&
               c_out.vocal_activity >= 0.45f &&
               c_in.side_mid_ratio >= 0.45f &&
               c_in.vocal_activity <= 0.55f) {
        // Branch 5 (MIR v5): Vocal Track A outro -> Wide-stereo Track B intro (M/S Center Carve)
        ev.template_id    = TRANS_T5_MS_CENTER_CARVE;
        ev.overlap_bars   = fast_tempo ? 16 : 8;
        ev.semitone_shift = 0;
    } else if (fx_allowed &&
               has_v5_a &&
               ev.delta_bpm_rel <= 0.055f &&
               c_out.onset_density >= 0.55f &&
               c_in.phrase_length_bars <= 4 &&
               (high_impact_b || c_in.rms_low >= 0.30f)) {
        // Branch 6 (MIR v5, FX): Percussive Track A outro -> Short strong Track B drop (Micro-Loop Riser)
        ev.template_id    = TRANS_T9_MICRO_LOOP_RISER;
        ev.overlap_bars   = 4;
        ev.semitone_shift = 0;
    } else if (fx_allowed &&
               has_v5_a &&
               has_v5_b &&
               ev.delta_bpm_rel <= 0.03f &&
               c_out.onset_density <= 0.35f &&
               c_in.onset_density >= 0.60f &&
               (c_in.onset_density - c_out.onset_density) >= 0.30f) {
        // Branch 7 (MIR v5, FX): Tight BPM match with minimal Track A -> busy Track B (Rhythmic Chop)
        ev.template_id    = TRANS_T10_TRANSIENT_CHOP;
        ev.overlap_bars   = fast_tempo ? 16 : 8;
        ev.semitone_shift = 0;
    } else if (c_in.phrase_length_bars <= 4 &&
               (c_in.type == SEC_DROP || (c_in.vocal_activity > 0.65f && c_out.vocal_activity > 0.35f))) {
        // Branch 8: High-impact drop/vocal hook Track B entry with minimal intro
        ev.template_id    = TRANS_T6_WASHOUT_REVERB_DROP;
        ev.overlap_bars   = fast_tempo ? 8 : 4;
        ev.semitone_shift = 0;
    } else if (drop_turnaround) {
        ev.template_id    = TRANS_T4_DUB_ECHO_FREEZE_OUT;
        ev.overlap_bars   = fast_tempo ? 8 : 4;
        ev.semitone_shift = 0;
    } else if (ev.delta_bpm_rel <= 0.045f &&
               (c_in.phrase_length_bars < 8 || (c_in.type == SEC_INTRO && (step_index % 3 == 1)))) {
        ev.template_id    = TRANS_T2_INTRO_BEAT_LOOP_ROLL;
        ev.overlap_bars   = fast_tempo ? 16 : 8;
        ev.semitone_shift = 0;
    } else {
        ev.template_id    = TRANS_T1_PHRASE_BLEND_BASS_SWAP;
        ev.overlap_bars   = (fast_tempo || (c_out.phrase_length_bars >= 16 && c_in.phrase_length_bars >= 16)) ? 16 : 8;
        ev.semitone_shift = 0;
    }

    return ev;
}

CuePairEvaluation AutoDjPlanner::select_best_cue_pair(const PlannerTrackNode& track_a,
                                                      const PlannerTrackNode& track_b,
                                                      int step_index,
                                                      const MusicSquareBias* override_bias) const noexcept {
    // Collect candidate Out-Cues from Track A and In-Cues from Track B
    std::vector<const CuePoint*> out_candidates;
    std::vector<const CuePoint*> in_candidates;

    const double dur_a = std::max(1.0, track_a.duration_sec);
    const double dur_b = std::max(1.0, track_b.duration_sec);
    const double min_rem_a = (dur_a >= 60.0) ? 18.0 : (dur_a * 0.12);

    for (const auto& c : track_a.cues) {
        double rel_a = c.timestamp_sec / dur_a;
        double rem_a = dur_a - c.timestamp_sec;
        float  cue_e = c.rms_low + c.rms_mid;
        if (is_out_cue_role(c.type) && rel_a >= 0.65 && rem_a >= min_rem_a &&
            (dur_a < 60.0 || cue_e > 1e-4f)) {
            out_candidates.push_back(&c);
        }
    }
    if (out_candidates.empty()) {
        for (const auto& c : track_a.cues) {
            if (is_out_cue_role(c.type) && (dur_a - c.timestamp_sec) >= min_rem_a * 0.5) {
                out_candidates.push_back(&c);
            }
        }
    }
    if (out_candidates.empty() && !track_a.cues.empty()) {
        out_candidates.push_back(&track_a.cues.back());
    }

    for (const auto& c : track_b.cues) {
        double rel_b = c.timestamp_sec / dur_b;
        const bool early_drop = (c.type == SEC_DROP && rel_b <= 0.18 && c.timestamp_sec <= 36.0);
        if ((is_in_cue_role(c.type) || early_drop) &&
            (dur_b < 60.0 || (rel_b <= 0.22 && c.timestamp_sec <= 42.0))) {
            in_candidates.push_back(&c);
        }
    }
    if (in_candidates.empty() && !track_b.cues.empty()) {
        in_candidates.push_back(&track_b.cues.front());
    }

    CuePairEvaluation best{};
    best.base_edge_cost = std::numeric_limits<float>::infinity();
    float best_selection_score = std::numeric_limits<float>::infinity();

    for (const CuePoint* co : out_candidates) {
        const float rel_out = static_cast<float>(co->timestamp_sec / dur_a);
        // Prefer Out-Cues in the [0.76, 0.88] sweet spot so tracks play ~80% before mixing out
        const float out_pos_pen = (dur_a >= 60.0) ? (0.35f * std::fabs(rel_out - 0.82f)) : 0.0f;

        for (const CuePoint* ci : in_candidates) {
            const float rel_in = static_cast<float>(ci->timestamp_sec / dur_b);
            // Prefer In-Cues near the beginning of Track B's intro/first phrase
            const float in_pos_pen = (dur_b >= 60.0) ? (0.45f * rel_in) : 0.0f;

            CuePairEvaluation cand = evaluate_cue_pair(track_a, *co, track_b, *ci, step_index, override_bias);
            float sel_score = cand.base_edge_cost + out_pos_pen + in_pos_pen;
            if (sel_score < best_selection_score) {
                best_selection_score = sel_score;
                best = cand;
            }
        }
    }
    return best;
}

float AutoDjPlanner::cooldown_penalty_for(const PlannerTrackNode& candidate,
                                          const std::deque<uint32_t>& q_artist,
                                          const std::deque<uint32_t>& q_album) const noexcept {
    // Section 5.2.2: +5.0 if B.artist_hash in Q_artist, +3.0 if B.album_hash in Q_album
    float pen = 0.0f;
    if (ring_buffer_contains(q_artist, candidate.artist_hash)) {
        pen += 5.0f;
    }
    if (ring_buffer_contains(q_album, candidate.album_hash)) {
        pen += 3.0f;
    }
    return pen;
}

TransitionPlanResult AutoDjPlanner::plan_next_transition(uint64_t current_track_id,
                                                         bool commit_to_session,
                                                         bool deterministic_argmin) {
    TransitionPlanResult res{};
    res.applied_bias     = music_square_bias_;
    res.transition_index = transition_count_;

    const auto& nodes = graph_->nodes;
    const auto& id_to_index = graph_->id_to_index;

    // Require at least 2 fully analyzed tracks in the active pool (no single-track self-loop)
    if (nodes.size() < 2) {
        last_plan_ = res;
        return res;
    }

    enforce_tabu_saturation_limit();

    size_t v0_idx = 0;
    auto it = id_to_index.find(current_track_id);
    if (it != id_to_index.end()) {
        v0_idx = it->second;
    } else {
        current_track_id = nodes[0].track_id;
    }

    // Ensure v0 is recorded in Tabu set if we are starting a session from it
    if (tabu_set_.count(current_track_id) == 0) {
        tabu_set_.insert(current_track_id);
        tabu_fifo_.push_back(current_track_id);
        push_ring_buffer(artist_queue_, nodes[v0_idx].artist_hash, kArtistCooldownCap);
        push_ring_buffer(album_queue_,  nodes[v0_idx].album_hash,  kAlbumCooldownCap);
        enforce_tabu_saturation_limit();
    }

    // Internal Beam State during Depth-D expansion
    struct BeamState {
        std::vector<size_t>   node_indices; // [v_0, v_1, ..., v_d]
        TransitionCommand     first_cmd{};
        float                 first_d_key  = 0.0f;
        float                 first_d_mood = 0.0f;
        std::deque<uint32_t>  sim_artist_q;
        std::deque<uint32_t>  sim_album_q;
        float                 accum_cost = 0.0f;
    };

    BeamState root;
    root.node_indices = {v0_idx};
    root.sim_artist_q = artist_queue_;
    root.sim_album_q  = album_queue_;
    root.accum_cost   = 0.0f;

    std::vector<BeamState> active_beam = {std::move(root)};

    const size_t unvisited_avail = (nodes.size() > tabu_set_.size())
                                       ? (nodes.size() - tabu_set_.size())
                                       : 1;
    const int eff_depth = std::clamp(static_cast<int>(unvisited_avail), 1, kBeamDepth);

    // Progressive Waypoint Pathfinding (Phase 11): when Music Squares is enabled and the
    // currently playing track sits outside the focused target zone, step smoothly over 2..4
    // transitions toward (target_valence, target_arousal), then hover continuously inside it.
    const float start_v = nodes[v0_idx].valence;
    const float start_a = nodes[v0_idx].arousal;
    {
        float wp0_v = music_square_bias_.target_valence;
        float wp0_a = music_square_bias_.target_arousal;
        const int n_steps = compute_progressive_waypoint(start_v, start_a, music_square_bias_, 0, wp0_v, wp0_a);
        res.has_progressive_waypoint = (music_square_bias_.enabled && n_steps >= 2);
        res.waypoint_valence         = wp0_v;
        res.waypoint_arousal         = wp0_a;
        res.waypoint_steps_remaining = (n_steps >= 2) ? n_steps : 0;
    }

    for (int d = 0; d < eff_depth; ++d) {
        const float discount = std::pow(kDiscountGamma, static_cast<float>(d));
        const int   step_idx = transition_count_ + d;

        MusicSquareBias hop_bias = music_square_bias_;
        if (hop_bias.enabled) {
            compute_progressive_waypoint(start_v, start_a, music_square_bias_, d,
                                         hop_bias.target_valence, hop_bias.target_arousal);
        }

        std::vector<BeamState> next_beam;
        next_beam.reserve(active_beam.size() * kBeamWidth);

        for (const auto& state : active_beam) {
            const size_t u_idx = state.node_indices.back();
            const PlannerTrackNode& track_u = nodes[u_idx];

            struct StepCandidate {
                size_t            v_idx = 0;
                CuePairEvaluation eval{};
                float             step_cost = 0.0f;
            };
            std::vector<StepCandidate> local_cands;
            local_cands.reserve(nodes.size());

            for (size_t v_idx = 0; v_idx < nodes.size(); ++v_idx) {
                const uint64_t vid = nodes[v_idx].track_id;
                if (tabu_set_.count(vid) > 0) continue;

                bool already_in_path = false;
                for (size_t idx_in_path : state.node_indices) {
                    if (idx_in_path == v_idx) {
                        already_in_path = true;
                        break;
                    }
                }
                if (already_in_path) continue;

                CuePairEvaluation ev = select_best_cue_pair(track_u, nodes[v_idx], step_idx, &hop_bias);
                float cd_pen = cooldown_penalty_for(nodes[v_idx], state.sim_artist_q, state.sim_album_q);
                float step_j = ev.base_edge_cost + cd_pen;
                local_cands.push_back({v_idx, ev, step_j});
            }

            // Fallback if all remaining tracks were filtered out by Tabu (e.g. 2-track pool)
            if (local_cands.empty()) {
                for (size_t v_idx = 0; v_idx < nodes.size(); ++v_idx) {
                    if (v_idx == u_idx) continue;
                    CuePairEvaluation ev = select_best_cue_pair(track_u, nodes[v_idx], step_idx, &hop_bias);
                    local_cands.push_back({v_idx, ev, ev.base_edge_cost});
                }
            }

            const size_t keep_k = std::min<size_t>(kBeamWidth, local_cands.size());
            std::partial_sort(local_cands.begin(),
                              local_cands.begin() + static_cast<ptrdiff_t>(keep_k),
                              local_cands.end(),
                              [](const StepCandidate& a, const StepCandidate& b) {
                                  return a.step_cost < b.step_cost;
                              });

            for (size_t k = 0; k < keep_k; ++k) {
                const auto& sc = local_cands[k];
                BeamState child = state;
                child.node_indices.push_back(sc.v_idx);
                child.accum_cost += discount * sc.step_cost;
                push_ring_buffer(child.sim_artist_q, nodes[sc.v_idx].artist_hash, kArtistCooldownCap);
                push_ring_buffer(child.sim_album_q,  nodes[sc.v_idx].album_hash,  kAlbumCooldownCap);

                if (d == 0) {
                    child.first_cmd.outgoing_track_id = track_u.track_id;
                    child.first_cmd.incoming_track_id = nodes[sc.v_idx].track_id;
                    child.first_cmd.out_cue           = sc.eval.out_cue;
                    child.first_cmd.in_cue            = sc.eval.in_cue;
                    child.first_cmd.template_id       = sc.eval.template_id;
                    child.first_cmd.overlap_bars      = sc.eval.overlap_bars;
                    child.first_cmd.semitone_shift    = sc.eval.semitone_shift;
                    child.first_cmd.edge_cost         = sc.step_cost;
                    child.first_d_key                 = sc.eval.d_key;
                    child.first_d_mood                = sc.eval.d_mood;
                }
                next_beam.push_back(std::move(child));
            }
        }

        if (next_beam.empty()) break;

        std::sort(next_beam.begin(), next_beam.end(),
                  [](const BeamState& a, const BeamState& b) {
                      return a.accum_cost < b.accum_cost;
                  });

        // Keep up to W = 8 paths, prioritizing distinct first-hop v_1 candidates first
        std::vector<BeamState> pruned;
        pruned.reserve(kBeamWidth);
        std::unordered_set<size_t> seen_v1;
        for (const auto& bs : next_beam) {
            if (pruned.size() >= static_cast<size_t>(kBeamWidth)) break;
            size_t v1 = (bs.node_indices.size() > 1) ? bs.node_indices[1] : bs.node_indices[0];
            if (seen_v1.insert(v1).second) {
                pruned.push_back(bs);
            }
        }
        for (const auto& bs : next_beam) {
            if (pruned.size() >= static_cast<size_t>(kBeamWidth)) break;
            if (std::find_if(pruned.begin(), pruned.end(),
                             [&](const BeamState& p) { return p.node_indices == bs.node_indices; }) == pruned.end()) {
                pruned.push_back(bs);
            }
        }

        active_beam = std::move(pruned);
    }

    // Evaluate Dead-End Penalty P_deadend(v_D) = max(0, 4 - deg_viable(v_D)) * 2.5
    const int terminal_step = transition_count_ + eff_depth;
    MusicSquareBias terminal_bias = music_square_bias_;
    if (terminal_bias.enabled) {
        compute_progressive_waypoint(start_v, start_a, music_square_bias_, eff_depth,
                                     terminal_bias.target_valence, terminal_bias.target_arousal);
    }
    const float eff_sharp = music_square_bias_.enabled ? music_square_bias_.sharpness : 0.0f;
    const float viable_thresh = kViableCostThresh + 0.50f * eff_sharp;
    res.top_beam_paths.reserve(active_beam.size());

    for (const auto& bs : active_beam) {
        const size_t vd_idx = bs.node_indices.back();
        const PlannerTrackNode& track_vd = nodes[vd_idx];

        int viable_deg = 0;
        for (size_t u_idx = 0; u_idx < nodes.size(); ++u_idx) {
            if (tabu_set_.count(nodes[u_idx].track_id) > 0) continue;
            bool in_path = false;
            for (size_t p_idx : bs.node_indices) {
                if (p_idx == u_idx) {
                    in_path = true;
                    break;
                }
            }
            if (in_path) continue;

            CuePairEvaluation ev = select_best_cue_pair(track_vd, nodes[u_idx], terminal_step, &terminal_bias);
            if (ev.base_edge_cost < viable_thresh) {
                viable_deg++;
                if (viable_deg >= 4) break;
            }
        }

        // If library/subset is very small (< 6 tracks total), scale required degree proportionally
        const int target_deg = std::min(4, std::max(0, static_cast<int>(nodes.size()) - static_cast<int>(bs.node_indices.size())));
        const float deadend_pen = static_cast<float>(std::max(0, target_deg - viable_deg)) * 2.5f;

        BeamPathCandidate cand{};
        cand.track_ids.reserve(bs.node_indices.size());
        for (size_t idx : bs.node_indices) {
            cand.track_ids.push_back(nodes[idx].track_id);
        }
        cand.first_step_cmd    = bs.first_cmd;
        cand.first_step_d_key  = bs.first_d_key;
        cand.first_step_d_mood = bs.first_d_mood;
        cand.accumulated_cost  = bs.accum_cost;
        cand.deadend_penalty   = deadend_pen;
        cand.total_score       = bs.accum_cost + deadend_pen;
        cand.viable_out_deg    = viable_deg;
        res.top_beam_paths.push_back(std::move(cand));
    }

    std::sort(res.top_beam_paths.begin(), res.top_beam_paths.end(),
              [](const BeamPathCandidate& a, const BeamPathCandidate& b) {
                  return a.total_score < b.total_score;
              });

    if (res.top_beam_paths.empty()) {
        last_plan_ = res;
        return res;
    }

    // Section 5.2.4: Boltzmann Soft-Min Selection: P(v_1) proportional to exp(-Score(v_1) / tau), tau = 0.12
    const float min_score = res.top_beam_paths.front().total_score;
    float weight_sum = 0.0f;
    for (auto& bp : res.top_beam_paths) {
        float w = std::exp(-(bp.total_score - min_score) / kBoltzmannTau);
        bp.boltzmann_prob = w;
        weight_sum += w;
    }
    if (weight_sum > 0.0f) {
        for (auto& bp : res.top_beam_paths) {
            bp.boltzmann_prob /= weight_sum;
        }
    }

    size_t chosen_idx = 0;
    if (!deterministic_argmin && res.top_beam_paths.size() > 1) {
        prng_state_ = prng_state_ * 1664525U + 1013904223U;
        const float u = static_cast<float>(prng_state_ & 0x00FFFFFFU) / static_cast<float>(0x01000000U);
        float cdf = 0.0f;
        for (size_t i = 0; i < res.top_beam_paths.size(); ++i) {
            cdf += res.top_beam_paths[i].boltzmann_prob;
            if (u <= cdf) {
                chosen_idx = i;
                break;
            }
        }
    }

    const auto& winner     = res.top_beam_paths[chosen_idx];
    res.valid              = true;
    res.command            = winner.first_step_cmd;
    res.selected_beam_path = winner.track_ids;

    if (commit_to_session) {
        record_track_played(res.command.incoming_track_id);
    }

    last_plan_ = res;
    return res;
}

const PlannerTrackNode* AutoDjPlanner::find_node(uint64_t track_id) const noexcept {
    if (!graph_) return nullptr;
    auto it = graph_->id_to_index.find(track_id);
    if (it == graph_->id_to_index.end()) return nullptr;
    return &graph_->nodes[it->second];
}

bool AutoDjPlanner::is_fx_template(TransitionTemplateId id) noexcept {
    switch (id) {
        case TRANS_T7_VINYL_BRAKE_CUT:
        case TRANS_T8_BACKSPIN_CUT:
        case TRANS_T9_MICRO_LOOP_RISER:
        case TRANS_T10_TRANSIENT_CHOP:
            return true;
        default:
            return false;
    }
}

const char* AutoDjPlanner::template_short_name(TransitionTemplateId id) noexcept {
    switch (id) {
        case TRANS_T1_PHRASE_BLEND_BASS_SWAP: return "T1: Phrase Blend + Bass Swap";
        case TRANS_T2_INTRO_BEAT_LOOP_ROLL:   return "T2: Intro Beat-Loop Roll-In";
        case TRANS_T3_HARMONIC_PITCH_BRIDGE:  return "T3: Harmonic Pitch Bridge";
        case TRANS_T4_DUB_ECHO_FREEZE_OUT:    return "T4: Dub Echo Freeze-Out";
        case TRANS_T5_MS_CENTER_CARVE:        return "T5: M/S Center-Channel Carve";
        case TRANS_T6_WASHOUT_REVERB_DROP:    return "T6: Wash-Out Reverb Drop";
        case TRANS_T7_VINYL_BRAKE_CUT:        return "T7: Vinyl Brake Cut";
        case TRANS_T8_BACKSPIN_CUT:           return "T8: Backspin Cut";
        case TRANS_T9_MICRO_LOOP_RISER:       return "T9: Micro-Loop Riser Roll";
        case TRANS_T10_TRANSIENT_CHOP:        return "T10: Transient-Gated Chop";
        default:                              return "T1: Phrase Blend";
    }
}

const char* AutoDjPlanner::template_musical_name(TransitionTemplateId id) noexcept {
    switch (id) {
        case TRANS_T1_PHRASE_BLEND_BASS_SWAP: return "Phrase Blend";
        case TRANS_T2_INTRO_BEAT_LOOP_ROLL:   return "Beat-Loop Roll-In";
        case TRANS_T3_HARMONIC_PITCH_BRIDGE:  return "Harmonic Pitch Bridge";
        case TRANS_T4_DUB_ECHO_FREEZE_OUT:    return "Dub Echo Freeze";
        case TRANS_T5_MS_CENTER_CARVE:        return "M/S Center Carve";
        case TRANS_T6_WASHOUT_REVERB_DROP:    return "Wash-Out Drop";
        case TRANS_T7_VINYL_BRAKE_CUT:        return "Vinyl Brake";
        case TRANS_T8_BACKSPIN_CUT:           return "Backspin Cut";
        case TRANS_T9_MICRO_LOOP_RISER:       return "Micro-Loop Riser";
        case TRANS_T10_TRANSIENT_CHOP:        return "Rhythmic Chop";
        default:                              return "Phrase Blend";
    }
}

const char* AutoDjPlanner::section_type_name(SectionType type) noexcept {
    switch (type) {
        case SEC_INTRO: return "INTRO";
        case SEC_BODY:  return "BODY";
        case SEC_DROP:  return "DROP";
        case SEC_OUTRO: return "OUTRO";
        default:        return "CUE";
    }
}

std::string AutoDjPlanner::harmonic_match_label(uint8_t key_a, uint8_t key_b, int8_t semitone_shift) {
    static const char* kCamelot[24] = {
        "1A", "2A", "3A", "4A", "5A", "6A", "7A", "8A", "9A", "10A", "11A", "12A",
        "1B", "2B", "3B", "4B", "5B", "6B", "7B", "8B", "9B", "10B", "11B", "12B"
    };
    const int ka = static_cast<int>(key_a % 24);
    const int kb = static_cast<int>(key_b % 24);
    const std::string key_str = kCamelot[kb];

    if (semitone_shift != 0) {
        return key_str + ((semitone_shift > 0) ? " (+1 st)" : " (-1 st)");
    }

    const int num_a  = ka % 12;
    const int mode_a = ka / 12;
    const int num_b  = kb % 12;
    const int mode_b = kb / 12;
    const int dk = (num_b - num_a + 12) % 12;

    if (dk == 0 && mode_a == mode_b) return key_str + " (Exact)";
    if (dk == 0 && mode_a != mode_b) return key_str + " (Relative)";
    if (mode_a == mode_b && (dk == 1 || dk == 11)) return key_str + " (Adjacent)";
    return key_str + " (Contrast)";
}

const char* AutoDjPlanner::mood_quadrant_label(float valence, float arousal) noexcept {
    const float v = std::clamp(valence, 0.0f, 1.0f);
    const float a = std::clamp(arousal, 0.0f, 1.0f);

    if (std::fabs(v - 0.5f) < 0.10f && std::fabs(a - 0.5f) < 0.10f) {
        return "Balanced";
    }
    const bool exciting = (a >= 0.5f);
    const bool joyful   = (v >= 0.5f);
    if (exciting && joyful)   return "Exciting · Joyful";
    if (exciting && !joyful)  return "Exciting · Passionate";
    if (!exciting && joyful)  return "Calm · Joyful";
    return "Calm · Passionate";
}

} // namespace xcm
