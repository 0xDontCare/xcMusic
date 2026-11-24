#ifndef XCMUSIC_AUTODJ_TYPES_H
#define XCMUSIC_AUTODJ_TYPES_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Structural role of a candidate cue point (per _temp/AutoDJ_Spec.md Section 3.1).
 */
typedef enum {
    SEC_INTRO = 0,
    SEC_BODY  = 1,
    SEC_DROP  = 2,
    SEC_OUTRO = 3
} SectionType;

/**
 * Deterministic transition templates (T1-T4 per _temp/AutoDJ_Spec.md Section 6.1,
 * expanded with T5-T10 in Phase 16).
 */
typedef enum {
    TRANS_T1_PHRASE_BLEND_BASS_SWAP = 0,
    TRANS_T2_INTRO_BEAT_LOOP_ROLL   = 1,
    TRANS_T3_HARMONIC_PITCH_BRIDGE  = 2,
    TRANS_T4_DUB_ECHO_FREEZE_OUT    = 3,
    TRANS_T5_MS_CENTER_CARVE        = 4,
    TRANS_T6_WASHOUT_REVERB_DROP    = 5,
    TRANS_T7_VINYL_BRAKE_CUT        = 6,
    TRANS_T8_BACKSPIN_CUT           = 7,
    TRANS_T9_MICRO_LOOP_RISER       = 8,
    TRANS_T10_TRANSIENT_CHOP        = 9
} TransitionTemplateId;

/**
 * Candidate entry/exit keypoint extracted by the offline MIR analyzer.
 */
typedef struct {
    uint32_t    beat_index;          // Index into the track's beat array
    double      timestamp_sec;       // Exact time in seconds
    SectionType type;                // Structural role
    uint8_t     phrase_length_bars;  // Typically 4, 8, or 16 bars
    uint8_t     camelot_key;         // 0..23 (0..11 = 1A..12A, 12..23 = 1B..12B)
    float       rms_low;             // 20 - 250 Hz average energy
    float       rms_mid;             // 250 - 4000 Hz average energy
    float       rms_high;            // 4000 - 20000 Hz average energy
    float       vocal_activity;      // [0.0, 1.0] probability of active lead vocals
    float       mfcc_mean[13];       // 13-dim timbral vector for cosine similarity
    float       side_mid_ratio;      // Phase 16 (MIR v5): RMS(S) / RMS(M) stereo width ratio
    float       onset_density;       // Phase 16 (MIR v5): Normalized [0.0, 1.0] percussive transient density
} CuePoint;

/**
 * In-memory track descriptor for the AutoDJ graph pathfinder.
 */
typedef struct {
    uint64_t track_id;               // xxHash64 of canonical file path + mtime
    char     filepath[512];
    uint32_t artist_hash;            // xxHash32 of normalized artist string
    uint32_t album_hash;             // xxHash32 of normalized album string
    double   duration_sec;
    float    nominal_bpm;            // Global median BPM
    uint8_t  global_camelot_key;     // 0..23
    float    global_energy;          // Normalized [0.0, 1.0] integrated loudness/RMS
    uint32_t num_beats;
    double  *beat_timestamps;        // Array of length num_beats (every quarter note)
    uint8_t *is_downbeat;            // Boolean mask: 1 if beat_timestamps[i] is Bar Beat 1
    uint32_t num_cues;
    CuePoint cues[16];               // Up to 16 candidate entry/exit keypoints
} TrackRecord;

/**
 * Scheduled transition descriptor sent from Planner Thread to DSP Mixing Thread.
 */
typedef struct {
    uint64_t             outgoing_track_id;
    uint64_t             incoming_track_id;
    CuePoint             out_cue;
    CuePoint             in_cue;
    TransitionTemplateId template_id;
    uint8_t              overlap_bars;
    int8_t               semitone_shift;
    float                edge_cost;
} TransitionCommand;

#ifdef __cplusplus
}
#endif

#endif // XCMUSIC_AUTODJ_TYPES_H
