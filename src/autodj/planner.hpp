#pragma once

#include "autodj/autodj_types.h"
#include "db/database.hpp"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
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
};

/**
 * Music Squares 2D Fuzzy Bias Target (Phase 9, extended in Phase 11 with explicit On/Off
 * toggle and Progressive Waypoint Pathfinding).
 *
 *  - Horizontal axis (valence): Passionate (0.0) <-> Joyful (1.0)
 *  - Vertical axis   (arousal): Calm (0.0)       <-> Exciting (1.0)
 *  - Sharpness       [0.0, 1.0]: Controls Gaussian kernel focus (gamma) when enabled
 *  - Enabled         bool: Explicit On/Off toggle separating neutral harmonic/BPM mixing
 *                          (false) from mood-guided progressive pathfinding (true)
 *
 * When enabled and the current track sits outside the focused target zone, the planner
 * interpolates smooth intermediate waypoints over 2-4 transitions toward (target_valence,
 * target_arousal), then continuously hovers/orbits inside the absolute target circle once
 * reached using a bounded Gaussian affinity kernel that prevents premature pool exhaustion.
 */
struct MusicSquareBias {
    float target_valence = 0.50f;
    float target_arousal = 0.50f;
    float sharpness      = 0.35f;
    bool  enabled        = false;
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
    float                 arousal            = 0.50f; // Continuous [0.0, 1.0]: Calm <-> Exciting
    float                 valence            = 0.50f; // Continuous [0.0, 1.0]: Passionate <-> Joyful
    int                   mir_status         = 0;
    int                   mir_version        = 0;
    std::vector<double>   beat_timestamps;
    std::vector<uint8_t>  is_downbeat;
    std::vector<uint8_t>  waveform_rgb; // kMirWaveformBins * 3 (Low, Mid, High u8 per bin)
    std::vector<CuePoint> cues;
};

struct CuePairEvaluation {
    CuePoint             out_cue{};
    CuePoint             in_cue{};
    float                d_bpm          = 0.0f;
    float                d_key          = 0.0f;
    float                d_voc          = 0.0f;
    float                d_timbre       = 0.0f;
    float                d_mood         = 0.0f;
    float                delta_bpm_rel  = 0.0f;
    int8_t               semitone_shift = 0;
    TransitionTemplateId template_id    = TRANS_T1_PHRASE_BLEND_BASS_SWAP;
    uint8_t              overlap_bars   = 8;
    float                base_edge_cost = 0.0f;
};

struct BeamPathCandidate {
    std::vector<uint64_t> track_ids;        // [v_0, v_1, ..., v_D]
    TransitionCommand     first_step_cmd{}; // Transition from v_0 -> v_1
    float                 first_step_d_key  = 0.0f;
    float                 first_step_d_mood = 0.0f;
    float                 accumulated_cost  = 0.0f;
    float                 deadend_penalty   = 0.0f;
    float                 total_score       = 0.0f;
    float                 boltzmann_prob    = 0.0f;
    int                   viable_out_deg    = 0;
};

struct TransitionPlanResult {
    bool                           valid = false;
    TransitionCommand              command{};
    std::vector<uint64_t>          selected_beam_path; // [v_0, v_1, ..., v_D]
    std::vector<BeamPathCandidate> top_beam_paths;     // Up to W = 8 beam candidates
    MusicSquareBias                applied_bias{};
    bool                           has_progressive_waypoint = false;
    float                          waypoint_valence         = 0.50f;
    float                          waypoint_arousal         = 0.50f;
    int                            waypoint_steps_remaining = 0;
    int                            transition_index         = 0;
};

/**
 * AutoDJ Graph Pathfinder & Beam Search Engine (per _temp/AutoDJ_Spec.md Section 5 & 6.1,
 * extended in Phase 9 with strict Mix Pool integrity and Music Squares 2D fuzzy search bias).
 *
 * Implements:
 *  - 5.1: Pairwise Cue Transition Cost Function (d_bpm, d_key, d_voc, d_timbre)
 *         plus absolute 2D Gaussian Music Squares mood bias (valence/arousal + sharpness).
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
    static constexpr float kDiscountGamma     = 0.8f;
    static constexpr float kViableCostThresh  = 1.5f;
    static constexpr float kBoltzmannTau      = 0.12f;

    AutoDjPlanner();
    ~AutoDjPlanner() = default;
    AutoDjPlanner(const AutoDjPlanner&) = default;
    AutoDjPlanner& operator=(const AutoDjPlanner&) = default;
    AutoDjPlanner(AutoDjPlanner&&) noexcept = default;
    AutoDjPlanner& operator=(AutoDjPlanner&&) noexcept = default;

    /**
     * Returns an O(1) shallow-graph clone sharing the immutable PlannerTrackNode graph
     * snapshot so Depth-3 Width-8 Beam Search can run safely off the UI thread.
     */
    AutoDjPlanner clone_for_async_planning() const { return *this; }

    /**
     * Applies a TransitionPlanResult computed asynchronously on a background thread
     * back onto this planner instance, updating last_plan_ and (when commit_to_session)
     * recording the selected incoming track in Tabu/cooldown state.
     */
    void apply_async_plan_result(const TransitionPlanResult& plan,
                                 bool commit_to_session,
                                 uint32_t next_prng_state);
    uint32_t prng_state() const noexcept { return prng_state_; }

    /**
     * Loads or refreshes the in-memory track graph from DatabaseManager.
     * - When filter_track_ids is non-null, strictly restricts the active pool to those IDs
     *   (an empty vector yields an empty pool and NEVER falls back to the entire library).
     * - Strictly excludes tracks lacking completed playable MIR analysis
     *   (status == 1 && mir_version >= kMinPlayableMirVersion && !cues.empty()).
     *   Legacy v4 tracks remain playable with T1-T4 + T6-T8; v5 tracks unlock T5/T9/T10.
     * - Supports dynamic strict audio_hash Peer MIR Fallback for local tracks via optional
     *   peer_mir_fallback_map (local_track_id -> remote synthetic_track_id) or automatic
     *   unmuted-peer audio_hash lookup in remote_autodj_*.
     */
    void rebuild_graph_from_db(DatabaseManager& db,
                               const std::vector<uint64_t>* filter_track_ids = nullptr,
                               const std::unordered_map<uint64_t, uint64_t>* peer_mir_fallback_map = nullptr);

    /**
     * Loads the in-memory track graph directly from a vector of PlannerTrackNode descriptors
     * (filtering out any node without valid cue points).
     */
    void set_track_pool(std::vector<PlannerTrackNode> nodes);

    /**
     * Updates the Music Squares 2D absolute fuzzy bias target and kernel sharpness.
     */
    void set_music_square_bias(const MusicSquareBias& bias) noexcept;
    const MusicSquareBias& music_square_bias() const noexcept { return music_square_bias_; }

    /**
     * Enables/disables high-energy FX transitions (T7 Vinyl Brake, T8 Backspin,
     * T9 Micro-Loop Riser, T10 Transient Chop). Even when enabled, FX transitions are
     * automatically gated off for calm/ambient low-arousal tracks.
     */
    void set_allow_fx_transitions(bool allow) noexcept { allow_fx_transitions_ = allow; }
    bool allow_fx_transitions() const noexcept { return allow_fx_transitions_; }
    static bool is_fx_template(TransitionTemplateId id) noexcept;

    /**
     * Resets the session Tabu set, artist/album cooldown queues, and transition counter.
     */
    void reset_session();

    /**
     * Records that a track was played in the current AutoDJ session:
     *  - Inserts track_id into H_played (triggering 25% FIFO eviction if >= 90% of pool is saturated).
     *  - Pushes artist_hash to Q_artist (size K_a = 4) and album_hash to Q_album (size K_b = 3).
     *  - Advances the session transition counter.
     */
    void record_track_played(uint64_t track_id);

    /**
     * Computes smooth Gaussian mood penalty for candidate (valence, arousal)
     * relative to MusicSquareBias (target_valence, target_arousal, sharpness, enabled).
     * Returns 0.0 when !bias.enabled or sharpness <= 0.0; never hard-excludes any track.
     */
    static float compute_mood_distance(float valence,
                                       float arousal,
                                       const MusicSquareBias& bias) noexcept;

    /**
     * Computes the progressive waypoint target for Beam Search hop `hop_d` (0-indexed)
     * starting from the currently playing track's `(start_valence, start_arousal)`.
     *  - If `!bias.enabled` or distance <= focused zone radius, targets `(target_valence, target_arousal)` directly.
     *  - Otherwise interpolates linearly over 2..4 transitions toward the target circle.
     * Returns the planned total step count `N_steps` (1 if already inside the zone, 2..4 while traveling).
     */
    static int compute_progressive_waypoint(float start_valence,
                                            float start_arousal,
                                            const MusicSquareBias& bias,
                                            int hop_d,
                                            float& out_wp_valence,
                                            float& out_wp_arousal) noexcept;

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
     * Evaluates a specific (c_out, c_in) cue pair between Track A and Track B.
     * When override_bias is non-null, evaluates mood affinity against that hop's progressive waypoint.
     */
    CuePairEvaluation evaluate_cue_pair(const PlannerTrackNode& track_a,
                                        const CuePoint& c_out,
                                        const PlannerTrackNode& track_b,
                                        const CuePoint& c_in,
                                        int step_index = 0,
                                        const MusicSquareBias* override_bias = nullptr) const noexcept;

    /**
     * Selects the optimal (c_out, c_in) cue pair minimizing J_edge between Track A and Track B.
     */
    CuePairEvaluation select_best_cue_pair(const PlannerTrackNode& track_a,
                                           const PlannerTrackNode& track_b,
                                           int step_index = 0,
                                           const MusicSquareBias* override_bias = nullptr) const noexcept;

    /**
     * Executes Depth-3, Width-8 Lookahead Beam Search from current_track_id,
     * applies Boltzmann soft-min selection (tau = 0.12), and returns the planned transition.
     * Requires at least 2 tracks in the active pool (returns valid = false otherwise).
     * If commit_to_session is true, automatically records the selected incoming track in Tabu/cooldown state.
     */
    TransitionPlanResult plan_next_transition(uint64_t current_track_id,
                                              bool commit_to_session = false,
                                              bool deterministic_argmin = false);

    // Accessors for UI inspection & telemetry
    const std::vector<PlannerTrackNode>& nodes() const noexcept { return graph_->nodes; }
    const PlannerTrackNode* find_node(uint64_t track_id) const noexcept;
    size_t tabu_size() const noexcept { return tabu_set_.size(); }
    int    transition_count() const noexcept { return transition_count_; }
    const std::deque<uint32_t>& artist_cooldown_queue() const noexcept { return artist_queue_; }
    const std::deque<uint32_t>& album_cooldown_queue() const noexcept { return album_queue_; }
    const TransitionPlanResult& last_plan() const noexcept { return last_plan_; }

    static const char* template_short_name(TransitionTemplateId id) noexcept;
    static const char* template_musical_name(TransitionTemplateId id) noexcept;
    static const char* section_type_name(SectionType type) noexcept;
    static std::string harmonic_match_label(uint8_t key_a, uint8_t key_b, int8_t semitone_shift);
    static const char* mood_quadrant_label(float valence, float arousal) noexcept;

private:
    struct GraphSnapshot {
        std::vector<PlannerTrackNode>        nodes;
        std::unordered_map<uint64_t, size_t> id_to_index;
    };

    void enforce_tabu_saturation_limit();
    float cooldown_penalty_for(const PlannerTrackNode& candidate,
                               const std::deque<uint32_t>& q_artist,
                               const std::deque<uint32_t>& q_album) const noexcept;

    PlannerWeights                        weights_{};
    MusicSquareBias                       music_square_bias_{};
    bool                                  allow_fx_transitions_ = true;
    std::shared_ptr<const GraphSnapshot>  graph_;

    // Session state (Section 5.2)
    std::unordered_set<uint64_t>          tabu_set_;
    std::deque<uint64_t>                  tabu_fifo_;
    std::deque<uint32_t>                  artist_queue_;
    std::deque<uint32_t>                  album_queue_;
    int                                   transition_count_ = 0;
    uint32_t                              prng_state_       = 0xA53C9E47U;
    TransitionPlanResult                  last_plan_{};
};

} // namespace xcm
