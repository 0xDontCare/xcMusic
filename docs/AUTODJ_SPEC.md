# Classical DSP Autonomous DJ Engine (`AutoDJ`) — Technical Specification

Technical architecture and mathematical specification for the deterministic C/C++ Autonomous DJ Engine (`AutoDJ`) in `xcMusic`. This document defines the core offline MIR analysis pipeline, graph pathfinding model, and baseline transition templates (`T1`–`T4`), which are extended in production with MIR v5 descriptors (`side_mid_ratio`, `onset_density`, `arousal`/`valence`, multi-band waveforms), Music Squares 2D mood guidance, and templates `T5`–`T10` (see [ARCHITECTURE.md](ARCHITECTURE.md)).

## 1. System Overview & Design Constraints

* **Objective:** Analyze a local audio library offline, accept a seed track and optional library filter at runtime, dynamically plan a non-repeating track sequence, and render real-time, beat-matched, and harmonically aligned transitions using deterministic DSP.
* **Zero-ML Constraint:** All feature extraction, vocal detection, segmentation, and mixing must use deterministic signal processing, linear algebra, and graph theory. No neural network weights or inference runtimes are permitted.
* **Target Latency & Footprint:** Real-time audio callback thread must operate lock-free with $< 15\text{ ms}$ buffer latency; offline analysis should process at $\ge 20\times$ real-time speed per CPU core.

## 2. System Architecture

The system is partitioned into three decoupled subsystems:

1. **Offline Indexer (`autodj-indexer`):** Scans directories, decodes audio to mono/stereo PCM, runs STFT-based MIR extraction, identifies structural cue points, and writes track descriptors to a local binary/SQLite index.
2. **Graph Pathfinder (`autodj-planner`):** Loads the track index into an in-memory directed graph, maintains session state (Tabu list, artist cooldowns, energy-arc / mood phase), and runs a multi-step Beam Search to select the next track, transition cue pair, and DSP transition template.
3. **Real-Time Dual-Deck DSP Engine (`autodj-mixer`):** Maintains two virtual playback decks (Deck A, Deck B) feeding a master ring buffer. Executes time-stretching, pitch-shifting, 3-band EQ crossover filtering, beat-looping, and delay freeze-outs synced to a master fractional beat clock.

## 3. Data Structures & Storage Schema

### 3.1. In-Memory & Binary Track Descriptor

```c
typedef enum {
    SEC_INTRO = 0,
    SEC_BODY  = 1,
    SEC_DROP  = 2,
    SEC_OUTRO = 3
} SectionType;

typedef struct {
    uint32_t beat_index;          // Index into the track's beat array
    double   timestamp_sec;       // Exact time in seconds
    SectionType type;             // Structural role
    uint8_t  phrase_length_bars;  // Typically 4, 8, or 16 bars
    uint8_t  camelot_key;         // 0..23 (0..11 = 1A..12A, 12..23 = 1B..12B)
    float    rms_low;             // 20 - 250 Hz average energy
    float    rms_mid;             // 250 - 4000 Hz average energy
    float    rms_high;            // 4000 - 20000 Hz average energy
    float    vocal_activity;      // [0.0, 1.0] probability of active lead vocals
    float    mfcc_mean[13];       // 13-dim timbral vector for cosine similarity
} CuePoint;

typedef struct {
    uint64_t track_id;            // xxHash64 of canonical file path + mtime
    char     filepath[512];
    uint32_t artist_hash;         // FNV-1a / xxHash32 of normalized artist string
    uint32_t album_hash;          // FNV-1a / xxHash32 of normalized album string
    double   duration_sec;
    float    nominal_bpm;         // Global median BPM
    uint8_t  global_camelot_key;  // 0..23
    float    global_energy;       // Normalized [0.0, 1.0] integrated loudness/RMS
    uint32_t num_beats;
    double  *beat_timestamps;     // Array of length num_beats (every quarter note)
    uint8_t *is_downbeat;         // Boolean mask: 1 if beat_timestamps[i] is Bar Beat 1
    uint32_t num_cues;
    CuePoint cues[16];            // Up to 16 candidate entry/exit keypoints
} TrackRecord;
```

### 3.2. SQLite Persistence Schema

* `tracks`: `(track_id INTEGER PRIMARY KEY, filepath TEXT UNIQUE, mtime INT, artist_hash INT, album_hash INT, duration REAL, bpm REAL, camelot_key INT, global_energy REAL, beats_blob BLOB)`
* `cues`: `(cue_id INTEGER PRIMARY KEY, track_id INT, direction INT, beat_index INT, timestamp REAL, phrase_bars INT, camelot_key INT, rms_low REAL, rms_mid REAL, rms_high REAL, vocal_prob REAL, mfcc_blob BLOB)`

## 4. Offline MIR Analysis Pipeline Specification

All offline analysis operates on decoded 32-bit float PCM resampled to $f_s = 44100\text{ Hz}$ using a Hann-windowed STFT with frame size $N = 2048$ ($46.4\text{ ms}$) and hop size $H = 512$ ($11.6\text{ ms}$).

### 4.1. Beat & Downbeat Tracking

1. **Sub-Band Onset Detection Function (ODF):** Compute positive log-spectral flux focused on the kick/snare bands ($30\text{–}200\text{ Hz}$ and $1.5\text{–}4\text{ kHz}$):

$$O(n) = \sum_{k \in K_{\text{perc}}} \max\left(0, \log(1 + \gamma \vert{}X(n, k)\vert{}) - \log(1 + \gamma \vert{}X(n-1, k)\vert{})\right)$$

2. **Tempo Estimation:** Compute the autocorrelation of $O(n)$ over a lag window corresponding to $65\text{–}185\text{ BPM}$. Fold octave ambiguities into a primary range of $[85, 170]\text{ BPM}$.
3. **Dynamic Programming Beat Sequence:** Apply Ellis’s DP tracker to find the sequence of frame indices $\{b_1, b_2, \dots, b_M\}$ maximizing:

$$C(\{b_i\}) = \sum_{i=1}^{M} O(b_i) - \alpha \sum_{i=2}^{M} \left(\log\frac{b_i - b_{i-1}}{\tau_{\text{BPM}}}\right)^2$$

4. **Downbeat Phase Alignment:** Evaluate the 4 possible bar phases $\phi \in \{0, 1, 2, 3\}$. Select $\phi^*$ that maximizes the weighted sum of low-band ($30\text{–}120\text{ Hz}$) onset energy and beat-synchronous chroma flux at indices $b_i \equiv \phi \pmod 4$.

### 4.2. Structural Segmentation & Cue Point Extraction

1. **Beat-Synchronous Features:** Aggregate STFT frames between each consecutive beat $b_i$ and $b_{i+1}$ into a single feature vector $\mathbf{v}_i \in \mathbb{R}^{25}$ consisting of 12 L2-normalized Chroma bins and 13 L2-normalized MFCCs.
2. **Self-Similarity Matrix (SSM):** Construct an $M \times M$ matrix $S(i, j) = \frac{\mathbf{v}_i \cdot \mathbf{v}_j}{\Vert{}\mathbf{v}_i\Vert{} \Vert{}\mathbf{v}_j\Vert{}}$.
3. **Foote’s Checkerboard Novelty:** Convolve a radially Gaussian-tapered $64 \times 64$ beat checkerboard kernel (16 bars) along the main diagonal of $S$:

$$N(i) = \sum_{u=-32}^{31} \sum_{v=-32}^{31} K(u, v) S(i+u, i+v)$$

4. **Cue Selection:** Pick local maxima of $N(i)$ that coincide with downbeats ($i \equiv \phi^* \pmod 4$). Classify candidates in the first 35% of the track as **In-Cues** (`SEC_INTRO` / `SEC_BODY`) and candidates in the final 40% as **Out-Cues** (`SEC_OUTRO` / `SEC_DROP`).

### 4.3. Classical Vocal Activity Detection

For each 8-bar window following a candidate cue point, compute stereo Mid/Side signals $M(t) = \frac{L(t)+R(t)}{2}$ and $S(t) = \frac{L(t)-R(t)}{2}$:

1. Isolate the vocal bandpass region $B_v = [300\text{ Hz}, 3400\text{ Hz}]$.
2. Compute Mid-to-Side Ratio: $R_{MS} = \frac{\sum_{k \in B_v} \vert{}X_M(n, k)\vert{}^2}{\sum_{k \in B_v} \vert{}X_S(n, k)\vert{}^2 + \epsilon}$.
3. Compute Spectral Flatness (Wiener entropy) $SFM_M$ in $B_v$ on the Mid channel to reject center-panned percussion (snares/kicks have high flatness; vowels have low flatness / strong harmonic peaks).
4. Flag frames where $R_{MS} > \theta_{MS}$ and $SFM_M < \theta_{SFM}$; the fraction of active frames over the 8-bar phrase yields `vocal_activity` $\in [0, 1]$.

### 4.4. Harmonic Key Detection

Aggregate Chroma vectors across each candidate phrase and correlate against the 24 Krumhansl-Kessler major/minor profiles. Map the highest Pearson correlation to its corresponding Camelot index $0..23$.

## 5. Track Selection & Graph Pathfinding Engine

### 5.1. Pairwise Cue Transition Cost Function

Given outgoing Track $A$ (at Out-Cue $c_{\text{out}}$) and candidate Track $B$ (at In-Cue $c_{\text{in}}$), the base transition cost $J_{\text{edge}}(A, c_{\text{out}}, B, c_{\text{in}})$ is:

$$J_{\text{edge}} = w_{\text{bpm}} \cdot d_{\text{bpm}} + w_{\text{key}} \cdot d_{\text{key}} + w_{\text{voc}} \cdot d_{\text{voc}} + w_{\text{timbre}} \cdot d_{\text{timbre}} + w_{\text{energy}} \cdot d_{\text{energy}}$$

* **Tempo Distance ($d_{\text{bpm}}$):** Let $\delta = \min_{m \in \{0.5, 1.0, 2.0\}} \frac{\vert{}m \cdot \text{BPM}_B - \text{BPM}_A\vert{}}{\text{BPM}_A}$.
  If $\delta \le 0.06$ (within 6%), $d_{\text{bpm}} = (\delta / 0.06)^2$. If $\delta > 0.06$, $d_{\text{bpm}} = 2.0 + 10.0 \cdot (\delta - 0.06)$ (forces an Echo Freeze-Out transition instead of beatmatching).
* **Harmonic Distance ($d_{\text{key}}$):** Computed on the Camelot torus after accounting for any pitch drift caused by time-stretching (or explicit $\pm 1$ semitone pitch-shift):
  * Same key $(k_A = k_B)$: $0.0$
  * Adjacent step $(\Delta k = \pm 1 \pmod{12}$, same mode) or relative major/minor: $0.15$
  * $\pm 1$ semitone shift $(\Delta k = \pm 7 \pmod{12})$: $0.35$
  * Incompatible clash: $1.5$
* **Vocal Clash Penalty ($d_{\text{voc}}$):** $d_{\text{voc}} = \text{vocal\_activity}(c_{\text{out}}) \times \text{vocal\_activity}(c_{\text{in}})$. (Squared penalty if both exceed $0.35$).
* **Timbral Distance ($d_{\text{timbre}}$):** Cosine distance $1 - \frac{\mathbf{\mu}_A \cdot \mathbf{\mu}_B}{\Vert{}\mathbf{\mu}_A\Vert{} \Vert{}\mathbf{\mu}_B\Vert{}}$ between the 13-element MFCC vectors.
* **Energy Step ($d_{\text{energy}}$):** $\vert{}E(B) - E_{\text{target}}(t)\vert{}$, where $E_{\text{target}}(t) = 0.5 + 0.35 \sin\left(\frac{2\pi t}{P_{\text{arc}}}\right)$ modulates intensity over a macro cycle of $P_{\text{arc}} = 10$ tracks (superseded at runtime in `xcMusic` by the user-controllable Music Squares 2D mood target).

### 5.2. Anti-Looping & Lookahead Beam Search

To prevent local clustering and dead-end transitions:

1. **Hard Session Tabu Set ($H_{\text{played}}$):** Every played `track_id` is inserted into a bitset/hash-set. Any $B \in H_{\text{played}}$ receives $J = \infty$. If $\vert{}H_{\text{played}}\vert{}$ reaches $90\%$ of the active library subset, evict the oldest $25\%$ of entries (FIFO).
2. **Artist & Album Ring Buffers:** Maintain fixed-size queues $Q_{\text{artist}}$ (size $K_a = 4$) and $Q_{\text{album}}$ (size $K_b = 3$). Add penalty $+5.0$ if `B.artist_hash` $\in Q_{\text{artist}}$ and $+3.0$ if `B.album_hash` $\in Q_{\text{album}}$.
3. **Depth-$D$ Beam Search ($D = 3$, Width $W = 8$):**
   At each track transition, expand the top $W$ unvisited candidate tracks to depth $D$:

$$\text{Score}(v_0 \to v_1 \to \dots \to v_D) = \sum_{i=0}^{D-1} \gamma^i J_{\text{edge}}(v_i, v_{i+1}) + P_{\text{deadend}}(v_D)$$

where $\gamma = 0.8$ and $P_{\text{deadend}}(v_D) = \max(0, 4 - \text{deg}_{\text{viable}}(v_D)) \times 2.5$ penalizes nodes that have fewer than 4 viable outgoing transitions ($\text{Cost} < 1.5$) among remaining unvisited tracks.
4. **Boltzmann Soft-Min Selection:** Select the next track $v_1$ from the top $W$ beam paths with probability $P(v_1) \propto \exp(-\text{Score}(v_1)/\tau)$ using temperature $\tau = 0.12$.

## 6. Real-Time DSP Mixing Engine Specification

### 6.1. Transition Strategy Selector (Decision Matrix)

Once $(A, c_{\text{out}}, B, c_{\text{in}})$ is selected, the planner assigns one of four baseline deterministic transition templates (`T1`–`T4`; extended with `T5`–`T10` in [ARCHITECTURE.md](ARCHITECTURE.md#53-expanded-classical-dsp-autodj-transition-engine-t1t10-phase-16--v090)):

| Template ID | Trigger Condition | Overlap Length | DSP Execution Recipe |
| --- | --- | --- | --- |
| **T1: Phrase Blend + Bass Swap** | $\delta_{\text{bpm}} \le 0.04$, Compatible Key, Low Vocal Overlap | 8 or 16 Bars | Time-stretch B to A; ramp A/B mid/high gains via equal-power curves; hard swap 200 Hz Linkwitz-Riley Low band at bar midpoint. |
| **T2: Intro Beat-Loop Roll-In** | $\delta_{\text{bpm}} \le 0.04$, `c_in.phrase_length_bars` $< 8$ | 8 Bars | Capture 2- or 4-bar zero-crossing loop at $c_{\text{in}}$; repeat $2\times\text{–}3\times$ with sweeping High-Pass Filter ($800\text{ Hz} \to 20\text{ Hz}$); release loop on final bar. |
| **T3: Harmonic Pitch Bridge** | $\delta_{\text{bpm}} \le 0.05$, Semitone distance $= \pm 1$ | 8 Bars | Shift pitch of B by $\pm 100$ cents to match A during overlap; gradually glide pitch back to $0$ cents over 4 bars after A exits. |
| **T4: Dub Echo Freeze-Out** | $\delta_{\text{bpm}} > 0.06$ or Key Clash | 1–2 Bars | Engage beat-synced feedback delay ($3/4$ beat) + High-Pass sweep ($60\text{ Hz} \to 1.2\text{ kHz}$) on A's final bar; mute A dry signal on downbeat; drop B unstretched at $c_{\text{in}}$. |

### 6.2. Signal Processing Primitives

* **3-Band Linkwitz-Riley Crossover (LR4, 24 dB/oct):**
  Implemented per deck as two cascaded 2nd-order Butterworth biquad filters at $f_{\text{low}} = 200\text{ Hz}$ and $f_{\text{high}} = 3500\text{ Hz}$, ensuring flat summed magnitude response and zero phase inversion at crossover points.
* **Equal-Power Crossfader Curves:**
  Normalized transition progress $p \in [0.0, 1.0]$ drives Mid and High band gains:

$$G_A(p) = \cos\left(p \cdot \frac{\pi}{2}\right), \quad G_B(p) = \sin\left(p \cdot \frac{\pi}{2}\right)$$

* **Bass-Swap Envelope:**
  To prevent low-end phase cancellation or clipping, Low-band gains follow a sharp piecewise crossover centered at $p = 0.5$ (the midpoint downbeat of the transition phrase) over a single beat duration ($\Delta p \approx \frac{1}{N_{\text{beats}}}$).
* **Phase-Vocoder Time-Stretcher:**
  Integrate `librubberband` in real-time mode (`RubberBandStretcher::OptionProcessRealTime`) or an overlap-add WSOLA/phase-vocoder with phase-locking around transient peaks. Instantaneous time ratio at beat $k$ is:

$$R_{\text{time}}(k) = \frac{t_{B,\text{beat}}(k+1) - t_{B,\text{beat}}(k)}{t_{A,\text{beat}}(k+1) - t_{A,\text{beat}}(k)}$$

* **Click-Free Loop Splicing:**
  When repeating a 4-bar segment $[s_{\text{start}}, s_{\text{end}}]$, apply a $5\text{ ms}$ ($220$-sample) raised-cosine micro-crossfade between the tail samples following $s_{\text{end}}$ and the pre-roll samples preceding $s_{\text{start}}$.

## 7. Threading Model & Execution Lifecycle

1. **Audio Output Thread (Real-Time Priority):** Runs a lock-free callback (via PipeWire / ALSA / miniaudio). Reads pre-stretched/filtered frames from a lock-free Single-Producer Single-Consumer (SPSC) ring buffer. Never allocates memory or performs disk/SQLite I/O.
2. **DSP Mixing Worker Thread:** Reads decoded PCM blocks for Deck A and Deck B, advances the master beat clock, evaluates active transition automation curves, feeds the phase vocoder and LR4 crossover biquads, and pushes mixed stereo frames into the audio SPSC ring buffer.
3. **Planner & Pre-Fetcher Thread:** Triggered asynchronously as soon as Deck A passes $50\%$ of its scheduled playback window. Runs the Beam Search over the SQLite/in-memory graph, selects Track B, decodes Track B's PCM into the dormant deck buffer, and posts the `TransitionCommand` struct to the DSP Worker queue.

## 8. Implementation & Verification Milestones

1. **Milestone 1 (Core DSP & Dual-Deck Clock):** Implement PCM decoding, LR4 3-band crossover biquads, and a sample-accurate master beat clock capable of crossfading two hardcoded tracks at known timestamps.
2. **Milestone 2 (Offline MIR Indexer):** Implement the STFT pipeline, sub-band spectral flux beat tracker, Foote's SSM novelty cue detector, and Krumhansl key profiler; verify beat-grid accuracy against a test corpus of 20 tracks.
3. **Milestone 3 (Graph Planner & Anti-Looping):** Implement the pairwise cost matrix, Tabu set, artist cooldown queues, and depth-3 Beam Search; verify via headless simulation that a 500-song library produces a 100-track sequence with zero repeats and smooth energy arcs.
4. **Milestone 4 (Automated Transition Templates):** Wire the Phase Vocoder, Beat-Looper, and Dub Echo Freeze-Out into the state machine driven by `TransitionCommand` descriptors.
