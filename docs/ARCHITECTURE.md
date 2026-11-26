# xcMusic — System Architecture

## 1. High-Level Overview

`xcMusic` is a native Linux/Wayland desktop music player written in **C17** and **C++20** that combines a classic high-density pro-audio interface (inspired by Winamp / foobar2000, defined in [`_temp/UI_prototype.html`](../_temp/UI_prototype.html)) with a deterministic **Classical DSP Autonomous DJ Engine (`AutoDJ`)** (defined in [`_temp/AutoDJ_Spec.md`](../_temp/AutoDJ_Spec.md)) and **MPRIS2 D-Bus** desktop integration.

---

## 2. Threading & Concurrency Model

```mermaid
flowchart LR
    subgraph Offline["Background Worker Threads"]
        SCAN["Library Tag Scanner (TagLib)"]
        MIR["AutoDJ MIR Indexer (FFTW3f STFT/ODF/SSM)"]
        PLAN["AutoDJ Beam Search Planner & PCM Pre-Fetcher"]
    end

    subgraph Storage["Persistence"]
        DB[("SQLite3 WAL Database\nxcmusic.db")]
    end

    subgraph AudioPipeline["Audio & DSP Pipeline"]
        DECKA["Deck A Decoder & RubberBand / LR4 / Looper"]
        DECKB["Deck B Decoder & RubberBand / LR4 / Looper"]
        MIX["DSP Mixing Worker Thread\nMaster Bus + 10-Band EQ"]
        SPSC[["Lock-Free SPSC Ring Buffer"]]
        RT["miniaudio RT Thread\n(< 15ms latency)"]
        VISTAP[["Lock-Free Visualizer SPSC"]]
    end

    subgraph MainThread["Main Thread (Wayland + UI + IPC)"]
        UI["SDL3 Wayland + Dear ImGui\n(60-144 FPS)"]
        MPRIS["MPRIS2 & System Tray\n(sd-bus / SDL_Tray)"]
    end

    SCAN --> DB
    MIR --> DB
    DB --> PLAN
    DB --> UI
    PLAN --> DECKA
    PLAN --> DECKB
    DECKA --> MIX
    DECKB --> MIX
    MIX --> SPSC
    SPSC --> RT
    MIX --> VISTAP
    VISTAP --> UI
    UI <--> MIX
    MPRIS <--> UI
```

1. **Main UI & Window Thread (`src/ui/`, `src/mpris/`)**:
   - Modular C++20 Dear ImGui architecture: `src/ui/app_window.cpp` coordinates the `SDL3` Wayland event loop, OpenGL 3.3 Core rendering context, GPU texture uploads, keyboard shortcuts, and native file/folder dialogs, while `UiState` is decomposed into 6 cohesive modules (`ui_state_{core,search,queue,metadata,autodj,session}.cpp`), shared widgets live in `src/ui/widgets/{popup_helpers,table_helpers}.*`, and UI panels live in `src/ui/panels/{title_bar,top_deck,media_library_panel,autodj_panel,visualizations_panel,browser_panel,playlist_queue_panel,modals}.cpp`.
   - **Non-Blocking UI Async Worker (`src/ui/ui_async_worker.*`)**: Offloads synchronous main-thread stalls (active & Metadata Editor 256px area-resampled thumbnails, high-resolution up-to-1600px Album Art Viewer decoding via `LibraryScanner::extract_cover_art`, standard queue next-track preloading, and AutoDJ Beam Search + Deck B preloading using O(1) `std::shared_ptr<const GraphSnapshot>` planner clones) onto 5 latest-wins generation-tagged lanes so UI rendering remains hitch-free.
   - **Dirty-Tracked Session Persistence (`src/ui/ui_state_session.cpp`, `src/db/database.*`)**: Tracks separate `session_dirty_` and `queue_dirty_` flags backed by `xxHash64` snapshots so idle 5-second autosaves perform zero SQLite writes and session-only updates skip rewriting `session_queue`.
   - **Distro-Agnostic Font Discovery & External INI Theme Engine (`src/ui/theme.*`, `src/ui/theme_loader.*`, `themes/*.theme`)**: Resolves primary monospace and multilingual Unicode fallback fonts via Fontconfig (`FcCharSet` script queries with `.ttc` `FontNo` face-index support), bundled `assets/fonts/` probes, and multi-distro fallback paths. Loads the 5 bundled `.theme` definitions (`classic_dark`, `winamp_retro`, `amber_crt`, `wireframe_light`, `windows7_aero`, with compiled-in safe fallbacks) and dynamically discovers user custom/override `.theme` files under `~/.config/xcMusic/themes/`. Supports `[meta]`, `[palette]` (distinct chrome vs Explorer content pane tokens + custom 5-stop spectrogram ramps), `[metrics]`, `[glass]` (`SDL_WINDOW_TRANSPARENT` + `SDL_GL_ALPHA_SIZE = 8`, Wayland compositor blur via `WaylandBackdropBlur` binding `ext_background_effect_manager_v1` / `org_kde_kwin_blur_manager`, and OpenGL 3.3 Core 4-pass Kawase frosted-glass blur + specular sheen via `AeroGlassRenderer`), and `[chrome]` (double-bevel rims, glossy headers, diagonal streaks, text halo).
   - Supports **Close-to-Tray (Background Minimization)**: when enabled in settings, pressing `[X]` hides the `SDL_Window` (`SDL_HideWindow`) and suspends OpenGL frame rendering while keeping the event/state loop, `AudioEngine`, AutoDJ planner, tray menu, and MPRIS2 D-Bus service running until the window is restored (via tray left-click or context menu) or `Quit` (`Ctrl+Q` / tray `Quit`) is invoked.
2. **Real-Time Audio Output Thread (`src/audio/`)**:
   - Managed by `miniaudio` with live-configurable backend priority (`PipeWire` / `PulseAudio` / `ALSA Direct`) and buffer latency (`4..40 ms` driving `periodSizeInFrames` and ring-buffer headroom) via `AudioEngine::reconfigure_output()`.
   - Reads pre-mixed stereo `float` frames from the master lock-free `SPSC` ring buffer and exclusively owns `read_pos` (draining atomic `flush_requested` signals safely inside `xcm_spsc_pop()`). Never blocks or allocates.
3. **DSP Mixing Worker Thread (`src/dsp/`, `src/autodj/`)**:
   - Reads decoded PCM from **Deck A**, **Deck B** (AutoDJ), and a dedicated **Standard Queue Pre-Load Decoder** (`queue_next_decoder_`, isolated from AutoDJ Deck B).
   - In **Standard Mode**: Plays Deck A with true **sample-accurate Gapless Playback** (pre-loading the upcoming queue track prior to EOF and splicing the exact remaining mid-block frames with zero silence gap and per-segment ReplayGain smoothing), or smooth **Equal-Power Standard Queue Crossfade** (`0`–`12 s` user-configurable $\cos / \sin$ fade active exclusively outside AutoDJ), plus hardware ring-buffer EOF draining (`deck_a_eof_draining_`) to avoid truncating tail audio or racing UI track advancement.
   - In **AutoDJ Mode**: Advances the master fractional beat clock, applies `librubberband` real-time time-stretching/pitch-shifting, 2/4-bar beat looping (`BeatLooper`), 3-band Linkwitz-Riley (LR4, $24\text{ dB/oct}$ at $200\text{ Hz}$ and $3500\text{ Hz}$) crossovers with sharp downbeat bass hand-off, Dub Echo Freeze-Out (`xcm_dub_echo_t`), Mid-Side center-channel carving (`xcm_ms_carve_t`), Schroeder/Freeverb stereo reverb wash + stereo widener (`xcm_freeverb_t`), 4-point cubic Hermite variable-rate turntable brake & backspin (`xcm_varispeed_t` + rolling 2 s Deck A history buffer), windowed 1-beat Hann micro-loop riser (`MicroLoopRiser`), and sidechain `1–4 kHz` transient-gated rhythmic chop (`xcm_transient_gate_t`) across templates `T1`–`T10`, supporting immediate **Out-Cue Skip** when `Next` is triggered.
   - Passes the summed stereo signal through **Master Bus 0** (click-free ReplayGain loudness normalization using tracked `track_gain_db` / `album_gain_db`), **Master Bus 1** (Preamp & 10-Band Graphic Equalizer synchronized atomically from the UI thread at DSP block boundaries via `sync_master_eq_on_dsp_thread()`), **Master Bus 2** (Volume/Balance), and **Master Bus 3** (Play/Pause/Stop micro-fade envelope), pushing frames to both the Audio Output `SPSC` buffer and the Visualizer `SPSC` tap.
4. **Planner & Pre-Fetcher Thread (`src/autodj/`)**:
   - Triggered when the active deck passes $50\%$ of its scheduled playback window (and debounced/deferred on UI Music Squares drag release so dragging never blocks the main UI thread).
   - Strictly restricts the track graph to the currently selected Mix Pool (`Current Queue`, `Entire Library`, or `Active Filter View`) with non-forcing MIR version gating (`kMinPlayableMirVersion = 4` remains playable with `T1`–`T4` + `T6`–`T8`, while `kCurrentMirVersion = 5` unlocks `T5`/`T9`/`T10` via `[Analyze MIR]`; requires `>= 2` validly analyzed tracked tracks, zero synthetic fallback cues, and no silent fallback to `Entire Library`).
   - Executes Depth-3, Width-8 Beam Search with Tabu set, artist/album cooldown queues, and an explicitly toggleable **Music Squares** 2D mood bias (`valence` $\times$ `arousal` with controllable Bias Sharpness $\gamma$ and **Progressive Waypoint Pathfinding** interpolating 2–4 intermediate stepping-stone waypoints from the active track toward the focused target circle before orbiting continuously inside it), selects incoming Track B and transition template (`T1`–`T10`, automatically gating `T7`–`T10` FX transitions by track arousal/energy and the persisted `autodj_allow_fx_transitions` toggle), pre-decodes Track B around `c_in`, and posts a `TransitionCommand` to the DSP Mixing Worker.
5. **Offline Library, MIR & ReplayGain Worker Pools (`src/db/`, `src/autodj/`, `src/audio/replaygain_scanner.*`)**:
   - **Pass 1 (Fast Tag Scan)**: Uses `TagLib` to index metadata and cover art into `tracks`.
   - **Pass 2 (On-Demand Deep MIR v5 Scan per Mix Pool)**: Triggered explicitly via `[Analyze MIR]` for pending/upgradeable tracks in the selected Mix Pool. Resamples tracks to $44.1\text{ kHz}$ stereo float PCM, executes Hann-windowed STFT ($N=2048, H=512$) via `fftw3f`, and extracts beat grid, downbeats, Foote's checkerboard novelty cues, Mid/Side vocal activity, per-cue stereo width ratio (`side_mid_ratio`) and percussive transient density (`onset_density`), MFCCs, Krumhansl-Kessler Camelot keys, a compact 160-bin 3-band RMS waveform (`waveform_blob`), and Zero-ML continuous `arousal` / `valence` coordinates at $\ge 20\times$ real-time per core.
   - **Standalone ReplayGain 2.0 Scanner (`src/audio/replaygain_scanner.*`)**: Completely independent cancellable worker pool implementing **ITU-R BS.1770-4 / EBU R128** loudness & true-peak analysis at native file sample rates (2-stage sample-rate-adaptive K-weighting biquads, overlapping `400 ms` / `100 ms` hop blocks with `-70 LKFS` absolute & `-10 LU` relative gates referenced to `-18.0 LUFS`, `4×` oversampled 12-tap Kaiser-sinc polyphase FIR true-peak tracking, and pooled multi-track Album Loudness gating). Invoked on demand from the Metadata Editor (`[Calculate Track Gain]` / `[Calculate Album Gain]`) and persisted to SQLite overrides and/or standards-compliant `REPLAYGAIN_*_GAIN`/`PEAK` (and RFC 7845 Opus `R128_*_GAIN` Q7.8) file tags via TagLib.

---

## 3. Unified SQLite3 WAL Database Schema (`xcmusic.db`)

Database is opened with:
```sql
PRAGMA journal_mode = WAL;
PRAGMA synchronous = NORMAL;
PRAGMA foreign_keys = ON;
```

### Core Tables
```sql
CREATE TABLE IF NOT EXISTS library_folders (
    folder_id   INTEGER PRIMARY KEY AUTOINCREMENT,
    path        TEXT NOT NULL UNIQUE,
    added_at    INTEGER NOT NULL,
    last_scan   INTEGER DEFAULT 0
);

CREATE TABLE IF NOT EXISTS tracks (
    track_id        INTEGER PRIMARY KEY, -- xxHash64(canonical_path + mtime)
    filepath        TEXT NOT NULL UNIQUE,
    mtime           INTEGER NOT NULL,
    file_size       INTEGER NOT NULL DEFAULT 0,
    title           TEXT NOT NULL DEFAULT '',
    artist          TEXT NOT NULL DEFAULT '',
    artist_hash     INTEGER NOT NULL DEFAULT 0, -- xxHash32 of normalized artist
    album           TEXT NOT NULL DEFAULT '',
    album_hash      INTEGER NOT NULL DEFAULT 0, -- xxHash32 of normalized album
    album_artist    TEXT NOT NULL DEFAULT '',
    genre           TEXT NOT NULL DEFAULT '',
    composer        TEXT NOT NULL DEFAULT '',
    publisher       TEXT NOT NULL DEFAULT '',
    comment         TEXT NOT NULL DEFAULT '',
    codec_type      TEXT NOT NULL DEFAULT '',
    year            INTEGER NOT NULL DEFAULT 0,
    track_num       INTEGER NOT NULL DEFAULT 0,
    disc_num        INTEGER NOT NULL DEFAULT 1,
    duration_sec    REAL NOT NULL DEFAULT 0.0,
    bitrate_kbps    INTEGER NOT NULL DEFAULT 0,
    sample_rate     INTEGER NOT NULL DEFAULT 0,
    channels        INTEGER NOT NULL DEFAULT 2,
    rating          INTEGER NOT NULL DEFAULT 0, -- 0..5 stars
    play_count      INTEGER NOT NULL DEFAULT 0,
    last_played_at  INTEGER NOT NULL DEFAULT 0,
    album_gain_db   REAL,                       -- ReplayGain album gain in dB (NULL if absent)
    track_gain_db   REAL,                       -- ReplayGain track gain in dB (NULL if absent)
    tag_bpm         REAL NOT NULL DEFAULT 0.0,  -- Authoritative tag/edited BPM (>0 overrides MIR nominal_bpm)
    date_added      INTEGER NOT NULL DEFAULT 0, -- Preserved across folder rescans
    last_updated_at INTEGER NOT NULL DEFAULT 0  -- Updated on scan or metadata edit
);

CREATE INDEX IF NOT EXISTS idx_tracks_artist ON tracks(artist);
CREATE INDEX IF NOT EXISTS idx_tracks_album  ON tracks(album);
CREATE INDEX IF NOT EXISTS idx_tracks_title  ON tracks(title);

CREATE TABLE IF NOT EXISTS track_metadata_overrides (
    track_id        INTEGER PRIMARY KEY REFERENCES tracks(track_id) ON DELETE CASCADE,
    override_mask   INTEGER NOT NULL DEFAULT 0, -- Bitmask of DB-overridden metadata fields
    title           TEXT NOT NULL DEFAULT '',
    artist          TEXT NOT NULL DEFAULT '',
    album           TEXT NOT NULL DEFAULT '',
    album_artist    TEXT NOT NULL DEFAULT '',
    genre           TEXT NOT NULL DEFAULT '',
    composer        TEXT NOT NULL DEFAULT '',
    publisher       TEXT NOT NULL DEFAULT '',
    comment         TEXT NOT NULL DEFAULT '',
    year            INTEGER NOT NULL DEFAULT 0,
    track_num       INTEGER NOT NULL DEFAULT 0,
    disc_num        INTEGER NOT NULL DEFAULT 1,
    tag_bpm         REAL NOT NULL DEFAULT 0.0,
    camelot_key     INTEGER NOT NULL DEFAULT 0,
    album_gain_db   REAL,
    track_gain_db   REAL,
    updated_at      INTEGER NOT NULL DEFAULT 0
);

CREATE TABLE IF NOT EXISTS autodj_analysis (
    track_id        INTEGER PRIMARY KEY REFERENCES tracks(track_id) ON DELETE CASCADE,
    status          INTEGER NOT NULL DEFAULT 0, -- 0=PENDING, 1=DONE, 2=FAILED
    mir_version     INTEGER NOT NULL DEFAULT 0, -- Per-track MIR schema version (min playable = 4, current = 5)
    nominal_bpm     REAL NOT NULL DEFAULT 0.0,
    camelot_key     INTEGER NOT NULL DEFAULT 0, -- 0..23 (1A..12A, 1B..12B)
    global_energy   REAL NOT NULL DEFAULT 0.0,  -- [0.0, 1.0]
    arousal         REAL NOT NULL DEFAULT 0.5,  -- Continuous [0.0, 1.0]: Calm <-> Exciting
    valence         REAL NOT NULL DEFAULT 0.5,  -- Continuous [0.0, 1.0]: Passionate <-> Joyful
    num_beats       INTEGER NOT NULL DEFAULT 0,
    beats_blob      BLOB,                       -- Packed beat_timestamps[] + is_downbeat[]
    waveform_blob   BLOB                        -- Packed 160-bin x 3-band (Low, Mid, High) uint8 waveform (480 bytes)
);

CREATE TABLE IF NOT EXISTS autodj_cues (
    cue_id          INTEGER PRIMARY KEY AUTOINCREMENT,
    track_id        INTEGER NOT NULL REFERENCES tracks(track_id) ON DELETE CASCADE,
    section_type    INTEGER NOT NULL,           -- 0=INTRO, 1=BODY, 2=DROP, 3=OUTRO
    beat_index      INTEGER NOT NULL,
    timestamp_sec   REAL NOT NULL,
    phrase_bars     INTEGER NOT NULL,           -- 4, 8, or 16
    camelot_key     INTEGER NOT NULL,           -- 0..23
    rms_low         REAL NOT NULL,
    rms_mid         REAL NOT NULL,
    rms_high        REAL NOT NULL,
    vocal_prob      REAL NOT NULL,              -- [0.0, 1.0]
    mfcc_blob       BLOB NOT NULL,              -- float[13]
    side_mid_ratio  REAL NOT NULL DEFAULT 0.0,  -- MIR v5: RMS(S)/RMS(M) stereo width ratio
    onset_density   REAL NOT NULL DEFAULT 0.0   -- MIR v5: [0.0, 1.0] percussive transient density
);

CREATE INDEX IF NOT EXISTS idx_autodj_cues_track ON autodj_cues(track_id);

CREATE TABLE IF NOT EXISTS playlists (
    playlist_id     INTEGER PRIMARY KEY AUTOINCREMENT,
    name            TEXT NOT NULL UNIQUE,
    created_at      INTEGER NOT NULL,
    updated_at      INTEGER NOT NULL
);

CREATE TABLE IF NOT EXISTS playlist_items (
    item_id         INTEGER PRIMARY KEY AUTOINCREMENT,
    playlist_id     INTEGER NOT NULL REFERENCES playlists(playlist_id) ON DELETE CASCADE,
    position        INTEGER NOT NULL,
    track_id        INTEGER NOT NULL REFERENCES tracks(track_id) ON DELETE CASCADE
);

CREATE TABLE IF NOT EXISTS play_history (
    history_id      INTEGER PRIMARY KEY AUTOINCREMENT,
    track_id        INTEGER NOT NULL REFERENCES tracks(track_id) ON DELETE CASCADE,
    played_at       INTEGER NOT NULL,
    autodj_session  INTEGER NOT NULL DEFAULT 0
);

CREATE TABLE IF NOT EXISTS session_queue (
    position        INTEGER PRIMARY KEY,
    track_id        INTEGER NOT NULL DEFAULT 0, -- Non-zero for tracked library files; 0 for untracked queue items
    filepath        TEXT NOT NULL DEFAULT ''    -- Non-empty only for untracked queue items (persisted by filepath only)
);
```

---

## 4. UI Layout Mapping (`_temp/UI_prototype.html`)

1. **Row 1 (`26px` fixed height)**: Custom Wayland client-side title & menu bar (`[Icon] File | Play | Options | View | Help`, centered `xcMusic`, `[_] [□] [X]`). All top-bar menus and submenus (including `View -> Themes` with built-in/custom INI themes, live Aero tint/opacity tuning, `Reload Themes`, `Open Themes Folder`, and `Help -> Custom Theme Guide...`) open flush-aligned via `src/ui/widgets/popup_helpers.*`.
2. **Row 2 (`155px` fixed height — Top Deck, 4 Columns)**:
   - **Col 2A (`280px`)**: Transport buttons (`Prev`, unified `Play/Pause`, `Stop`, `Next`, `Eject`), `Volume` & `Pan/Bal` sliders, `Seek Bar` & `Shuffle`/`Repeat`.
   - **Col 2B (`1fr`)**: Scrolling Track Title Marquee, Digital Clock (`MM:SS / MM:SS`), compact Spectrum / Oscilloscope mini-visualizer (decoupled from the 6-mode `[Visualizations]` studio), Stream Specs (`kbps`, `kHz`, `Stereo`).
   - **Col 2C (`220px`)**: Streamlined 2-tab panel (`[EQ]` 10-band equalizer + preamp + parent-aligned `Presets` dropdown, `[Options]` audio backend, buffer latency, UI scale, queue crossfade, gapless, ReplayGain, and Close-to-Tray).
   - **Col 2D (`400px`)**: `1:1` Album Art preview (`135px`) + Now Playing Details (`Artist`, `Album`, `Genre`, `Year`, 5-star `Rating`).
3. **Row 3 (`1fr` remaining height — Main Workspace)**:
   - **Left Workspace (`1fr`)**: Mode switcher tabs (`[Media Library]`, `[AutoDJ]`, `[Visualizations]` with 6 classical DSP studio modes: Spectrum, Dual-Trace Stereo Oscilloscope, Circular Beat Visualizer, Stereo Vectorscope / Goniometer, Scrolling Waterfall Spectrogram, and Dual Stereo VU / Peak + Phase Correlation Bar, `[Browser / File Info]`).
     - In `[Media Library]`: Left Tree Navigation (`200px`: `Local Media`, `Playlists`, `Devices / Portables`, `History`, `[Library Actions / Manage]`) + Right Content Area (Search bar, dual Artist/Album filter panes at `42%` height, virtualized Track Table View, and bottom status/action bar).
   - **Right Docked Pane (`300px`, collapsible)**: Playlist Editor / Current Queue with `Ctrl+Click`/`Shift+Click` multi-selection, cached active playback if the playing/paused track is removed from the queue, persistent untracked external queue entries (stored in `session_queue` by `filepath` only), bottom dropdowns (`[+Add]` native `SDL_ShowOpenFileDialog` / `SDL_ShowOpenFolderDialog`, `[-Rem]`, `[Sel]`, `[Misc]` with `File Info & Path` + `Sort Queue` hover submenus), queue duration, `[List Opts]`, and a unified track right-click context menu shared across Local Media, Active Queue, Playlists, and History (including `Explore Item Folder` via `org.freedesktop.FileManager1` / `SDL_OpenURL`).

---

## 5. Production Architecture (`v0.8.0` – `v1.0.0`) & Parallel Long-Term Tracks

### 5.1 Build Targets, Real-Time Hardening & Portable Linux Packaging (`v0.8.0` & `v1.0.0`)
- **Single-Compilation Target Split**: All non-entrypoint application sources compile once into the internal `xcmusic_core` static library target. `xcMusic` links `xcmusic_core` + slim `src/main.cpp` (supporting `--version`, `--print-paths`, `--portable`, `--db-path`, and launch paths) with zero embedded test code; when `-DXCMUSIC_BUILD_TESTS=ON`, CMake additionally builds a standalone `xcMusic_tests` executable (`tests/*.cpp`) registered with `CTest`.
- **Audio & DSP Concurrency Invariants**:
  - Top Deck `[Options]` backend (`PipeWire` / `PulseAudio` / `ALSA Direct`) and buffer latency (`4..40 ms`) drive `ma_context_init` backend priority and `periodSizeInFrames` live inside `AudioEngine`.
  - `master_eq_` parameters are published from the UI thread via atomic values / version counter and synced safely at DSP block boundaries on the DSP worker thread (eliminating unsynchronized cross-thread biquad coefficient writes).
  - Clearing `master_ring_` uses an atomic `flush_requested_` flag consumed inside `ma_data_callback` so only the single consumer modifies `read_pos`.
- **UI State Modularization & Dirty Persistence**: `src/ui/ui_state_*.cpp` splits state into cohesive modules (`core`, `search`, `queue`, `metadata`, `autodj`, `session`), tracks dirty bits separately for `player_session` vs `session_queue`, and offloads cover-art extraction, AutoDJ Beam Search, and Deck B preloading onto `UiAsyncWorker`.
- **Storage, Desktop Identity & Portable Linux Packaging**:
  - Default `xcmusic.db` resolves to `$XDG_DATA_HOME/xcMusic/xcmusic.db` (`~/.local/share/xcMusic/xcmusic.db`) with `--portable` storing the database beside the binary. Bundled `themes/`, `LICENSE.md`, and `assets/icons/xcmusic.png` resolve relative to the executable directory first (`<exe_dir>/...`) before falling back to CWD.
  - `AppWindow::init()` sets SDL3 application metadata and Wayland `app_id = "xcmusic"` (matching `xcmusic.desktop`, `StartupWMClass=xcmusic`, and MPRIS2 `DesktopEntry="xcmusic"`) and applies `assets/icons/xcmusic.png` via `SDL_SetWindowIcon()`.
  - `CMakeLists.txt` configures `BUILD_RPATH`/`INSTALL_RPATH = "$ORIGIN/lib"` with `-Wl,--disable-new-dtags` (`DT_RPATH` for transitive resolution without `patchelf`) and install rules for `xcMusic`, `themes/*.theme`, `assets/`, `LICENSE.md`, and `packaging/` scripts (`xcMusic.desktop`, `run_xcmusic.sh`, `install_desktop.sh`).
  - `scripts/package_linux.sh` builds a stripped Release binary (`XCMUSIC_BUILD_TESTS=OFF`), collects transitive non-core shared libraries via `ldd` (excluding base glibc, C/C++ runtime, OpenGL/EGL, Wayland/X11, systemd/D-Bus, audio daemons, and host font/GLib ABI libraries), produces `dist/xcMusic-<version>-linux-x86_64.tar.gz` + `.sha256`, and runs full automated verification in a clean temporary directory outside the repository tree.

### 5.2 Relational Numeric Search & High-Res Album Art Viewer (Phase 15 / `v0.8.1`)
- **Query Grammar**: Extend structured `?` clauses with comparison operators `=`, `<`, `<=`, `>`, `>=` (accepting both `?field=<val` and `?field<val` forms, chained with `&`) across all numeric fields (`year`, `track`, `disc`, `rating`, `bpm`, `length`/`duration`, `bitrate`, `playcount`, `filesize`, `samplerate`, `trackgain`, `albumgain`), strictly excluding unset `0` / `NULL` values on `<` / `<=`.
- **Artwork Pipeline**: Replace nearest-neighbor `256×256` downsampling with quality area/bilinear resampling and expose a high-resolution texture path (up to native / `1600×1600` cap) for the interactive click-to-enlarge **Album Art Viewer** modal triggered from the Top Deck cover box and Metadata Editor artwork preview.

### 5.3 Expanded Classical DSP AutoDJ Transition Engine (`T1`–`T10`, Phase 16 / `v0.9.0`)
- **MIR Schema v5 (`autodj_cues` additions, backward-compatible with `v4`)**:
  - `side_mid_ratio REAL NOT NULL DEFAULT 0.0` — phrase-window $\text{RMS}(S)/\text{RMS}(M)$ stereo width ratio.
  - `onset_density REAL NOT NULL DEFAULT 0.0` — normalized `[0.0, 1.0]` percussive transient density (`1–4 kHz` & sub-bass flux).
- **Zero-ML Transition Strategy Matrix**:

| Template | Name | Best BPM Delta | Trigger Condition / Musical Profile | Primary Classical DSP Primitives |
| :--- | :--- | :--- | :--- | :--- |
| **`T1`** | Phrase Blend + Bass Swap | `0–4%` | Compatible tempo/key; refined downbeat-locked low-end hand-off | 3-band LR4 crossover (`200 Hz`, `3.5 kHz`) + RubberBand |
| **`T2`** | Intro Beat-Loop Roll-In | `0–4.5%` | Short Track B intro phrase (`< 8` bars) | `BeatLooper` (5 ms Hann splice) + sweeping HPF (`800 -> 20 Hz`) |
| **`T3`** | Harmonic Pitch Bridge | `0–5.5%` | `±1` semitone Camelot transposition | RubberBand pitch bridge + 4-bar post-transition glide |
| **`T4`** | Dub Echo Freeze-Out | `> 5.5%` or key clash | Harmonic/vocal clash escape | 3/4-beat feedback delay + sweeping resonant HPF (`60 -> 1.2 kHz`) |
| **`T5`** | Mid-Side Center-Channel Carving | `0–4%` | Vocal Track A outro $\rightarrow$ wide-stereo Track B intro (high `side_mid_ratio`) | $L/R \leftrightarrow M/S$ matrix + aggressive Deck B Mid HPF |
| **`T6`** | Wash-Out / Reverb-Tail Drop | Any (`6%+` ideal) | Large BPM jump or high-impact Track B downbeat drop/hook | Resonant HPF (`20 Hz -> 2 kHz`) + Stereo Schroeder/Freeverb (`3–5 s`) + Stereo Widener |
| **`T7`** *(FX)* | Vinyl Brake Cut | Any (`10%+` ideal) | Genre/tempo shift into stripped or fresh downbeat | 4-point Hermite variable-rate buffer reader (`1.0x -> 0.0x` quadratic + LPF) |
| **`T8`** *(FX)* | Backspin Cut | Any (`10%+` ideal) | High-energy peak into abrupt kick downbeat | 4-point Hermite variable-rate buffer reader (`-1.0x -> -4.0x` reverse + fade-out) |
| **`T9`** *(FX)* | Micro-Loop Buildup ("Riser" Roll) | `0–6%` | Repetitive percussive Track A outro (high `onset_density`) $\rightarrow$ immediate Track B drop | 1-beat Hann-windowed micro-looper halving `1 -> 1/16` + pitch-rise (`+1..+4` st) + HPF |
| **`T10`** *(FX)* | Transient-Gated Chop | `0–3%` | High rhythmic contrast (minimal Track A $\rightarrow$ busy Track B) | `1–4 kHz` BPF + sidechain envelope follower ducking Deck A & VCA-gating Deck B |

- **Mood & FX Gating**: High-energy FX strategies (`T7`–`T10`) require elevated track energy/arousal and respect a persisted `autodj_allow_fx_transitions` toggle so calm/ambient sessions remain smooth.

### 5.4 Parallel Long-Term Tracks Architecture
- **Track W (`feat/win7-port` — Windows 7 SP1 x64, Completed on Feature Branch)**:
  - Isolates OS-specific integrations cleanly behind `src/platform/` (`platform_fs` UTF-8 $\leftrightarrow$ UTF-16 + Windows logical drive/portable discovery, `platform_desktop` + `win32_desktop_service.cpp`, `platform_glass` + `win32_dwm_glass.cpp`), `src/core/app_paths.cpp` (`%LOCALAPPDATA%\xcMusic\xcmusic.db`, `GetModuleFileNameW`, `--portable`), `src/ui/theme_loader.cpp` (`%APPDATA%\xcMusic\themes`), and `src/ui/theme.cpp` (`%WINDIR%\Fonts`: `Consolas`, `Segoe UI`, `Meiryo`, `MS YaHei`, `Malgun Gothic`, `Tahoma`).
  - Cross-compiled from Fedora Linux via `MinGW-w64` (`_WIN32_WINNT=0x0601`, `msvcrt.dll`, zero Win8+/UCRT PE imports) using vendored header-only `xxhash.h` + static `RubberBandSingle.cpp` (`rubberband_win`) alongside `mingw64-*` libraries and embedded Win32 icon/DPI/compatibility manifest (`packaging/win7/`).
  - Supports **OpenGL 3.3 Core (`#version 330 core`)** primary rendering with automatic **OpenGL 2.1 (`#version 120` + `GL_EXT_framebuffer_object`)** fallback for legacy WDDM 1.1 drivers and VMs, runtime-loaded Windows 7 **DWM Aero Glass** (`DwmIsCompositionEnabled` / `DwmEnableBlurBehindWindow` in `dwmapi.dll`) with automatic Kawase OpenGL fallback, `miniaudio` **`WASAPI` / `DirectSound` / `WinMM`** live backend switching, Win32 `Shell_NotifyIconW` tray + `WM_APPCOMMAND` / `VK_MEDIA_*` hotkeys + `ITaskbarList3` progress & Aero Peek thumbnail buttons + `SHOpenFolderAndSelectItems`, and end-to-end UTF-16 (`wchar_t*`) file/TagLib/Vorbis/Opus/miniaudio/SQLite/M3U8 I/O. Packaged into a self-contained `dist/xcMusic-<version>-win7-x64.zip` via `scripts/package_win7.sh`.
- **Track N1 (`feat/lan-mesh` — LAN Federation & Hybrid Mixing)**:
  - Uses a custom versioned HTTPS/TLS `/xcmusic/v1/*` API + LAN peer discovery (mDNS/UDP beacon) and PIN/TOFU pairing to mirror remote library metadata and compact MIR descriptors (`autodj_analysis` / `autodj_cues`) into SQLite (`network_peers`, `remote_tracks`).
  - Enforces RT audio safety via a background **HTTP Byte-Range Prefetch & LRU Cache (`RemoteTrackCache`)** feeding `TrackDecoder`, allowing local files and LAN-streamed tracks to be mixed seamlessly through the exact same Dual-Deck AutoDJ pipeline.
- **Track N2 (`feat/wan-gateway` — Self-Hosted WAN Gateway & Android Companion)**:
  - Promotes one LAN node (or headless `xcMusic --gateway` daemon) into an authenticated HTTPS gateway federating all LAN peers' libraries for internet access, offering `/xcmusic/v1/*` (full MIR/AutoDJ/sync), on-the-fly Opus transcoding for cellular networks, and an optional **OpenSubsonic (`/rest/*`)** compatibility layer alongside a dedicated native Android companion app (Kotlin / Jetpack Compose / Media3).
