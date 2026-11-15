#pragma once

#include "autodj/autodj_types.h"
#include "db/database.hpp"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace xcm {

struct PlannerWeights {
    float w_bpm    = 0.35f;
    float w_key    = 0.30f;
    float w_voc    = 0.15f;
    float w_timbre = 0.10f;
    float w_energy = 0.10f;
};

struct PlannerTrackNode {
    uint64_t              track_id           = 0;
    std::string           filepath;
    std::string           title;
    std::string           artist;
    std::string           album;
    uint32_t              artist_hash        = 0;
    uint32_t              album_hash         = 0;
    double                duration_sec       = 0.0;
    float                 nominal_bpm        = 120.0f;
    uint8_t               global_camelot_key = 7;
    float                 global_energy      = 0.70f;
    float                 vocal_activity     = 0.25f;
    int                   mir_status         = 0;
    std::vector<double>   beat_timestamps;
    std::vector<uint8_t>  is_downbeat;
    std::vector<CuePoint> cues;
};

struct CuePairEvaluation {
    CuePoint             out_cue{};
    CuePoint             in_cue{};
    float                d_bpm          = 0.0f;
    float                d_key          = 0.0f;
    float                d_voc          = 0.0f;
    float                d_timbre       = 0.0f;
    float                d_energy       = 0.0f;
    float                delta_bpm_rel  = 0.0f;
    int8_t               semitone_shift = 0;
    TransitionTemplateId template_id    = TRANS_T1_PHRASE_BLEND_BASS_SWAP;
    uint8_t              overlap_bars   = 8;
    float                base_edge_cost = 0.0f;
};

struct BeamPathCandidate {
    std::vector<uint64_t> track_ids;       // [v_0, v_1, ..., v_D]
    TransitionCommand     first_step_cmd{}; // Transition from v_0 -> v_1
    float                 accumulated_cost = 0.0f;
    float                 deadend_penalty  = 0.0f;
    float                 total_score      = 0.0f;
    float                 boltzmann_prob   = 0.0f;
    int                   viable_out_deg   = 0;
};

struct TransitionPlanResult {
    bool                           valid = false;
    TransitionCommand              command{};
    std::vector<uint64_t>          selected_beam_path; // [v_0, v_1, ..., v_D]
    std::vector<BeamPathCandidate> top_beam_paths;     // Up to W = 8 beam candidates
    float                          target_energy = 0.5f;
    int                            arc_step      = 0;
};

/**
 * AutoDJ Graph Pathfinder & Beam Search Engine (Milestone 5.2, per _temp/AutoDJ_Spec.md Section 5 & 6.1).
 *
 * Implements:
 *  - 5.1: Pairwise Cue Transition Cost Function (d_bpm, d_key, d_voc, d_timbre, d_energy)
 *         with 10-track sinusoidal energy arc: E_target(t) = 0.5 + 0.35 * sin(2*pi*t / 10).
 *  - 5.2: Hard Session Tabu Set (90% saturation -> 25% FIFO eviction),
 *         Artist (K_a = 4) & Album (K_b = 3) cooldown ring buffers,
 *         Depth-3, Width-8 Lookahead Beam Search with dead-end penalty,
 *         and Boltzmann soft-min selection (tau = 0.12).
 *  - 6.1: Deterministic Transition Strategy Selector (T1 - T4).
 */
class AutoDjPlanner {
public:
    static constexpr int   kBeamDepth         = 3;
    static constexpr int   kBeamWidth         = 8;
    static constexpr int   kArtistCooldownCap = 4;
    static constexpr int   kAlbumCooldownCap  = 3;
    static constexpr int   kEnergyArcPeriod   = 10;
    static constexpr float kDiscountGamma     = 0.8f;
    static constexpr float kViableCostThresh  = 1.5f;
    static constexpr float kBoltzmannTau      = 0.12f;

    AutoDjPlanner() = default;
    ~AutoDjPlanner() = default;

    /**
     * Loads or refreshes the in-memory track graph from DatabaseManager.
     * If filter_track_ids is non-null and non-empty, restricts the active pool to those tracks.
     */
    void rebuild_graph_from_db(DatabaseManager& db,
                               const std::vector<uint64_t>* filter_track_ids = nullptr);

    /**
     * Loads the in-memory track graph directly from a vector of PlannerTrackNode descriptors
     * (useful for headless simulation or UI-filtered pools).
     */
    void set_track_pool(std::vector<PlannerTrackNode> nodes);

    /**
     * Resets the session Tabu set, artist/album cooldown queues, and energy arc counter.
     */
    void reset_session();

    /**
     * Records that a track was played in the current AutoDJ session:
     *  - Inserts track_id into H_played (triggering 25% FIFO eviction if >= 90% of pool is saturated).
     *  - Pushes artist_hash to Q_artist (size K_a = 4) and album_hash to Q_album (size K_b = 3).
     *  - Advances the sinusoidal energy arc step t.
     */
    void record_track_played(uint64_t track_id);

    /**
     * Computes target energy E_target(t) = 0.5 + 0.35 * sin(2*pi*t / P_arc) for step t.
     */
    static float target_energy_at_step(int arc_step) noexcept;

    /**
     * Computes relative tempo distance delta and d_bpm per Section 5.1.
     */
    static float compute_tempo_distance(float bpm_a, float bpm_b, float* out_delta = nullptr) noexcept;

    /**
     * Computes Camelot torus harmonic distance d_key (0.0, 0.15, 0.35, or 1.5)
     * and optimal semitone shift (-1, 0, +1) per Section 5.1.
     */
    static float compute_harmonic_distance(uint8_t key_a,
                                           uint8_t key_b,
                                           float bpm_a,
                                           float bpm_b,
                                           int8_t* out_semitone_shift = nullptr) noexcept;

    /**
     * Computes vocal clash penalty d_voc per Section 5.1.
     */
    static float compute_vocal_penalty(float vocal_out, float vocal_in) noexcept;

    /**
     * Computes cosine distance 1 - (mu_a . mu_b) / (||mu_a|| ||mu_b||) between 13-D MFCC vectors.
     */
    static float compute_timbral_distance(const float mfcc_a[13], const float mfcc_b[13]) noexcept;

    /**
     * Evaluates a specific (c_out, c_in) cue pair between Track A and Track B at arc_step.
     */
    CuePairEvaluation evaluate_cue_pair(const PlannerTrackNode& track_a,
                                        const CuePoint& c_out,
                                        const PlannerTrackNode& track_b,
                                        const CuePoint& c_in,
                                        int arc_step) const noexcept;

    /**
     * Selects the optimal (c_out, c_in) cue pair minimizing J_edge between Track A and Track B.
     */
    CuePairEvaluation select_best_cue_pair(const PlannerTrackNode& track_a,
                                           const PlannerTrackNode& track_b,
                                           int arc_step) const noexcept;

    /**
     * Executes Depth-3, Width-8 Lookahead Beam Search from current_track_id,
     * applies Boltzmann soft-min selection (tau = 0.12), and returns the planned transition.
     * If commit_to_session is true, automatically records the selected incoming track in the Tabu/cooldown state.
     */
    TransitionPlanResult plan_next_transition(uint64_t current_track_id,
                                              bool commit_to_session = false,
                                              bool deterministic_argmin = false);

    // Accessors for UI inspection & telemetry
    const std::vector<PlannerTrackNode>& nodes() const noexcept { return nodes_; }
    const PlannerTrackNode* find_node(uint64_t track_id) const noexcept;
    size_t tabu_size() const noexcept { return tabu_set_.size(); }
    int    current_arc_step() const noexcept { return arc_step_; }
    const std::deque<uint32_t>& artist_cooldown_queue() const noexcept { return artist_queue_; }
    const std::deque<uint32_t>& album_cooldown_queue() const noexcept { return album_queue_; }
    const TransitionPlanResult& last_plan() const noexcept { return last_plan_; }

    static const char* template_short_name(TransitionTemplateId id) noexcept;
    static const char* section_type_name(SectionType type) noexcept;

    static void ensure_fallback_cues(PlannerTrackNode& node);

private:
    void enforce_tabu_saturation_limit();
    float cooldown_penalty_for(const PlannerTrackNode& candidate,
                               const std::deque<uint32_t>& q_artist,
                               const std::deque<uint32_t>& q_album) const noexcept;

    PlannerWeights                        weights_{};
    std::vector<PlannerTrackNode>         nodes_;
    std::unordered_map<uint64_t, size_t>  id_to_index_;

    // Session state (Section 5.2)
    std::unordered_set<uint64_t>          tabu_set_;
    std::deque<uint64_t>                  tabu_fifo_;
    std::deque<uint32_t>                  artist_queue_;
    std::deque<uint32_t>                  album_queue_;
    int                                   arc_step_   = 0;
    uint32_t                              prng_state_ = 0xA53C9E47U;
    TransitionPlanResult                  last_plan_{};
};

} // namespace xcm
