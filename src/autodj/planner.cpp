#include "autodj/planner.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace xcm {

namespace {

constexpr float kPi = 3.14159265358979323846f;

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

void AutoDjPlanner::ensure_fallback_cues(PlannerTrackNode& node) {
    if (!node.cues.empty()) {
        return;
    }

    const double dur = std::max(10.0, node.duration_sec);
    const double beat_sec = 60.0 / std::max(60.0, static_cast<double>(node.nominal_bpm));

    auto make_synth_cue = [&](SectionType role, double rel_time, uint8_t bars) -> CuePoint {
        CuePoint c{};
        c.timestamp_sec      = dur * rel_time;
        c.beat_index         = static_cast<uint32_t>(std::round(c.timestamp_sec / beat_sec)) & ~3U;
        c.type               = role;
        c.phrase_length_bars = bars;
        c.camelot_key        = node.global_camelot_key % 24;
        c.rms_low            = 0.35f * node.global_energy;
        c.rms_mid            = 0.45f * node.global_energy;
        c.rms_high           = 0.20f * node.global_energy;
        c.vocal_activity     = (role == SEC_INTRO || role == SEC_OUTRO)
                                   ? (node.vocal_activity * 0.5f)
                                   : node.vocal_activity;
        for (int m = 0; m < 13; ++m) {
            uint64_t mix = node.track_id ^ (static_cast<uint64_t>(m + 1) * 0x9E3779B97F4A7C15ULL);
            float norm = static_cast<float>((mix >> 16) & 0xFFFFU) / 65535.0f;
            c.mfcc_mean[m] = (m == 0) ? (2.0f + norm) : ((norm - 0.5f) * 1.2f);
        }
        return c;
    };

    node.cues.push_back(make_synth_cue(SEC_INTRO, 0.10, 8));
    node.cues.push_back(make_synth_cue(SEC_BODY,  0.30, 16));
    node.cues.push_back(make_synth_cue(SEC_DROP,  0.65, 16));
    node.cues.push_back(make_synth_cue(SEC_OUTRO, 0.82, 8));
}

void AutoDjPlanner::rebuild_graph_from_db(DatabaseManager& db,
                                          const std::vector<uint64_t>* filter_track_ids) {
    auto db_tracks = db.load_all_tracks();
    auto mir_list  = db.load_all_mir_analyses();

    std::unordered_map<uint64_t, MirTrackAnalysis> mir_map;
    mir_map.reserve(mir_list.size());
    for (auto& m : mir_list) {
        mir_map[m.track_id] = std::move(m);
    }

    std::unordered_set<uint64_t> allowed_ids;
    if (filter_track_ids && !filter_track_ids->empty()) {
        allowed_ids.insert(filter_track_ids->begin(), filter_track_ids->end());
    }

    std::vector<PlannerTrackNode> built;
    built.reserve(db_tracks.size());

    for (const auto& r : db_tracks) {
        if (!allowed_ids.empty() && allowed_ids.count(r.track_id) == 0) {
            continue;
        }

        PlannerTrackNode node;
        node.track_id           = r.track_id;
        node.filepath           = r.filepath;
        node.title              = r.title;
        node.artist             = r.artist;
        node.album              = r.album;
        node.artist_hash        = r.artist_hash;
        node.album_hash         = r.album_hash;
        node.duration_sec       = r.duration_sec;
        node.nominal_bpm        = r.nominal_bpm;
        node.global_camelot_key = r.camelot_key % 24;
        node.global_energy      = r.global_energy;
        node.vocal_activity     = r.vocal_activity;
        node.mir_status         = r.mir_status;

        auto it = mir_map.find(r.track_id);
        if (it != mir_map.end()) {
            // Authoritative BPM precedence: populated tag_bpm (file tag or DB override) overrides MIR nominal_bpm
            const float mir_bpm = it->second.nominal_bpm;
            const float eff_bpm = (r.tag_bpm > 0.0f) ? r.tag_bpm : mir_bpm;
            node.nominal_bpm        = eff_bpm;
            node.global_camelot_key = ((r.override_mask & OVR_CAMELOT_KEY) != 0u)
                                          ? (r.camelot_key % 24)
                                          : (it->second.camelot_key % 24);
            node.global_energy      = it->second.global_energy;
            node.vocal_activity     = it->second.vocal_activity;
            node.beat_timestamps    = it->second.beat_timestamps;
            node.is_downbeat        = it->second.is_downbeat;
            node.cues               = it->second.cues;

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
        }
        ensure_fallback_cues(node);
        built.push_back(std::move(node));
    }

    set_track_pool(std::move(built));
}

void AutoDjPlanner::set_track_pool(std::vector<PlannerTrackNode> nodes) {
    nodes_ = std::move(nodes);
    id_to_index_.clear();
    id_to_index_.reserve(nodes_.size());
    for (size_t i = 0; i < nodes_.size(); ++i) {
        ensure_fallback_cues(nodes_[i]);
        id_to_index_[nodes_[i].track_id] = i;
    }

    // Prune any Tabu entries no longer in the active pool
    std::deque<uint64_t> filtered_fifo;
    tabu_set_.clear();
    for (uint64_t tid : tabu_fifo_) {
        if (id_to_index_.count(tid) > 0) {
            filtered_fifo.push_back(tid);
            tabu_set_.insert(tid);
        }
    }
    tabu_fifo_ = std::move(filtered_fifo);
    enforce_tabu_saturation_limit();
}

void AutoDjPlanner::reset_session() {
    tabu_set_.clear();
    tabu_fifo_.clear();
    artist_queue_.clear();
    album_queue_.clear();
    arc_step_  = 0;
    last_plan_ = TransitionPlanResult{};
}

void AutoDjPlanner::enforce_tabu_saturation_limit() {
    const size_t pool_size = nodes_.size();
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

    arc_step_ = (arc_step_ + 1) % kEnergyArcPeriod;
}

float AutoDjPlanner::target_energy_at_step(int arc_step) noexcept {
    // E_target(t) = 0.5 + 0.35 * sin(2 * pi * t / P_arc), P_arc = 10
    const float phase = (2.0f * kPi * static_cast<float>(arc_step % kEnergyArcPeriod)) /
                        static_cast<float>(kEnergyArcPeriod);
    return std::clamp(0.5f + 0.35f * std::sin(phase), 0.0f, 1.0f);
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
    //    - dk == 5 (+1 st -> 0) or dk == 7 (-1 st -> 0): exact key lock after +-1 semitone shift
    //    - dk == 4 (+1 st -> 11) or dk == 8 (-1 st -> 1): adjacent fifth lock after +-1 semitone shift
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
                                                   int arc_step) const noexcept {
    CuePairEvaluation ev{};
    ev.out_cue = c_out;
    ev.in_cue  = c_in;

    ev.d_bpm    = compute_tempo_distance(track_a.nominal_bpm, track_b.nominal_bpm, &ev.delta_bpm_rel);
    ev.d_key    = compute_harmonic_distance(c_out.camelot_key, c_in.camelot_key,
                                            track_a.nominal_bpm, track_b.nominal_bpm,
                                            &ev.semitone_shift);
    ev.d_voc    = compute_vocal_penalty(c_out.vocal_activity, c_in.vocal_activity);
    ev.d_timbre = compute_timbral_distance(c_out.mfcc_mean, c_in.mfcc_mean);

    const float e_target = target_energy_at_step(arc_step);
    ev.d_energy = std::fabs(track_b.global_energy - e_target);

    ev.base_edge_cost =
        weights_.w_bpm    * ev.d_bpm +
        weights_.w_key    * ev.d_key +
        weights_.w_voc    * ev.d_voc +
        weights_.w_timbre * ev.d_timbre +
        weights_.w_energy * ev.d_energy;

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

    // Section 6.1 Transition Strategy Selector (Decision Matrix T1 - T4)
    // Scale overlap_bars at high BPMs (>= 138 BPM) so transitions are musical (12-25s) and never abrupt
    const bool fast_tempo = (track_a.nominal_bpm >= 138.0f);
    const bool vocal_clash_escape = (c_out.type == SEC_DROP &&
                                     c_out.vocal_activity > 0.80f &&
                                     c_in.vocal_activity > 0.80f);
    const bool drop_turnaround    = ((arc_step % 5 == 4) && ev.delta_bpm_rel > 0.022f);

    if (ev.delta_bpm_rel > 0.055f || ev.d_key >= 1.2f || vocal_clash_escape || drop_turnaround) {
        ev.template_id    = TRANS_T4_DUB_ECHO_FREEZE_OUT;
        ev.overlap_bars   = fast_tempo ? 8 : 4;
        ev.semitone_shift = 0;
    } else if (ev.delta_bpm_rel <= 0.055f && ev.semitone_shift != 0) {
        ev.template_id    = TRANS_T3_HARMONIC_PITCH_BRIDGE;
        ev.overlap_bars   = fast_tempo ? 16 : 8;
    } else if (ev.delta_bpm_rel <= 0.045f &&
               (c_in.phrase_length_bars < 8 || (c_in.type == SEC_INTRO && (arc_step % 3 == 1)))) {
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
                                                      int arc_step) const noexcept {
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
        if (is_in_cue_role(c.type) && (dur_b < 60.0 || (rel_b <= 0.22 && c.timestamp_sec <= 42.0))) {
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

            CuePairEvaluation cand = evaluate_cue_pair(track_a, *co, track_b, *ci, arc_step);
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
    res.arc_step      = arc_step_;
    res.target_energy = target_energy_at_step(arc_step_);

    if (nodes_.empty()) {
        last_plan_ = res;
        return res;
    }

    enforce_tabu_saturation_limit();

    size_t v0_idx = 0;
    auto it = id_to_index_.find(current_track_id);
    if (it != id_to_index_.end()) {
        v0_idx = it->second;
    } else {
        current_track_id = nodes_[0].track_id;
    }

    // Ensure v0 is recorded in Tabu set if we are starting a session from it
    if (tabu_set_.count(current_track_id) == 0) {
        tabu_set_.insert(current_track_id);
        tabu_fifo_.push_back(current_track_id);
        push_ring_buffer(artist_queue_, nodes_[v0_idx].artist_hash, kArtistCooldownCap);
        push_ring_buffer(album_queue_,  nodes_[v0_idx].album_hash,  kAlbumCooldownCap);
        enforce_tabu_saturation_limit();
    }

    // If only 1 track exists in pool, return self-transition fallback
    if (nodes_.size() == 1) {
        CuePairEvaluation ev = select_best_cue_pair(nodes_[0], nodes_[0], arc_step_);
        res.valid                      = true;
        res.command.outgoing_track_id  = nodes_[0].track_id;
        res.command.incoming_track_id  = nodes_[0].track_id;
        res.command.out_cue            = ev.out_cue;
        res.command.in_cue             = ev.in_cue;
        res.command.template_id        = ev.template_id;
        res.command.overlap_bars       = ev.overlap_bars;
        res.command.semitone_shift     = ev.semitone_shift;
        res.command.edge_cost          = ev.base_edge_cost;
        res.selected_beam_path         = {nodes_[0].track_id, nodes_[0].track_id};
        last_plan_                     = res;
        return res;
    }

    // Internal Beam State during Depth-D expansion
    struct BeamState {
        std::vector<size_t>   node_indices; // [v_0, v_1, ..., v_d]
        TransitionCommand     first_cmd{};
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

    const size_t unvisited_avail = (nodes_.size() > tabu_set_.size())
                                       ? (nodes_.size() - tabu_set_.size())
                                       : 1;
    const int eff_depth = std::clamp(static_cast<int>(unvisited_avail), 1, kBeamDepth);

    for (int d = 0; d < eff_depth; ++d) {
        const float discount = std::pow(kDiscountGamma, static_cast<float>(d));
        const int   step_t   = (arc_step_ + d) % kEnergyArcPeriod;

        std::vector<BeamState> next_beam;
        next_beam.reserve(active_beam.size() * kBeamWidth);

        for (const auto& state : active_beam) {
            const size_t u_idx = state.node_indices.back();
            const PlannerTrackNode& track_u = nodes_[u_idx];

            struct StepCandidate {
                size_t            v_idx = 0;
                CuePairEvaluation eval{};
                float             step_cost = 0.0f;
            };
            std::vector<StepCandidate> local_cands;
            local_cands.reserve(nodes_.size());

            for (size_t v_idx = 0; v_idx < nodes_.size(); ++v_idx) {
                const uint64_t vid = nodes_[v_idx].track_id;
                if (tabu_set_.count(vid) > 0) continue;

                bool already_in_path = false;
                for (size_t idx_in_path : state.node_indices) {
                    if (idx_in_path == v_idx) {
                        already_in_path = true;
                        break;
                    }
                }
                if (already_in_path) continue;

                CuePairEvaluation ev = select_best_cue_pair(track_u, nodes_[v_idx], step_t);
                float cd_pen = cooldown_penalty_for(nodes_[v_idx], state.sim_artist_q, state.sim_album_q);
                float step_j = ev.base_edge_cost + cd_pen;
                local_cands.push_back({v_idx, ev, step_j});
            }

            // Fallback if all remaining tracks were filtered out
            if (local_cands.empty()) {
                for (size_t v_idx = 0; v_idx < nodes_.size(); ++v_idx) {
                    if (v_idx == u_idx) continue;
                    CuePairEvaluation ev = select_best_cue_pair(track_u, nodes_[v_idx], step_t);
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
                push_ring_buffer(child.sim_artist_q, nodes_[sc.v_idx].artist_hash, kArtistCooldownCap);
                push_ring_buffer(child.sim_album_q,  nodes_[sc.v_idx].album_hash,  kAlbumCooldownCap);

                if (d == 0) {
                    child.first_cmd.outgoing_track_id = track_u.track_id;
                    child.first_cmd.incoming_track_id = nodes_[sc.v_idx].track_id;
                    child.first_cmd.out_cue           = sc.eval.out_cue;
                    child.first_cmd.in_cue            = sc.eval.in_cue;
                    child.first_cmd.template_id       = sc.eval.template_id;
                    child.first_cmd.overlap_bars      = sc.eval.overlap_bars;
                    child.first_cmd.semitone_shift    = sc.eval.semitone_shift;
                    child.first_cmd.edge_cost         = sc.step_cost;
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
    const int terminal_step = (arc_step_ + eff_depth) % kEnergyArcPeriod;
    res.top_beam_paths.reserve(active_beam.size());

    for (const auto& bs : active_beam) {
        const size_t vd_idx = bs.node_indices.back();
        const PlannerTrackNode& track_vd = nodes_[vd_idx];

        int viable_deg = 0;
        for (size_t u_idx = 0; u_idx < nodes_.size(); ++u_idx) {
            if (tabu_set_.count(nodes_[u_idx].track_id) > 0) continue;
            bool in_path = false;
            for (size_t p_idx : bs.node_indices) {
                if (p_idx == u_idx) {
                    in_path = true;
                    break;
                }
            }
            if (in_path) continue;

            CuePairEvaluation ev = select_best_cue_pair(track_vd, nodes_[u_idx], terminal_step);
            if (ev.base_edge_cost < kViableCostThresh) {
                viable_deg++;
                if (viable_deg >= 4) break; // Penalty reaches 0 at deg >= 4
            }
        }

        // If library is very small (< 6 tracks total), scale required degree proportionally
        const int target_deg = std::min(4, std::max(0, static_cast<int>(nodes_.size()) - static_cast<int>(bs.node_indices.size())));
        const float deadend_pen = static_cast<float>(std::max(0, target_deg - viable_deg)) * 2.5f;

        BeamPathCandidate cand{};
        cand.track_ids.reserve(bs.node_indices.size());
        for (size_t idx : bs.node_indices) {
            cand.track_ids.push_back(nodes_[idx].track_id);
        }
        cand.first_step_cmd   = bs.first_cmd;
        cand.accumulated_cost = bs.accum_cost;
        cand.deadend_penalty  = deadend_pen;
        cand.total_score      = bs.accum_cost + deadend_pen;
        cand.viable_out_deg   = viable_deg;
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
    auto it = id_to_index_.find(track_id);
    if (it == id_to_index_.end()) return nullptr;
    return &nodes_[it->second];
}

const char* AutoDjPlanner::template_short_name(TransitionTemplateId id) noexcept {
    switch (id) {
        case TRANS_T1_PHRASE_BLEND_BASS_SWAP: return "T1: Phrase Blend + Bass Swap";
        case TRANS_T2_INTRO_BEAT_LOOP_ROLL:   return "T2: Intro Beat-Loop Roll-In";
        case TRANS_T3_HARMONIC_PITCH_BRIDGE:  return "T3: Harmonic Pitch Bridge";
        case TRANS_T4_DUB_ECHO_FREEZE_OUT:    return "T4: Dub Echo Freeze-Out";
        default:                              return "T1: Phrase Blend";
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

} // namespace xcm
