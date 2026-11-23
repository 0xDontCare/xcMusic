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
   - Modular C++20 Dear ImGui architecture: `src/ui/app_window.cpp` coordinates the `SDL3` Wayland event loop, OpenGL 3.3 Core rendering context, GPU texture uploads, keyboard shortcuts, and headless verification while dedicated modules implement shared widgets (`src/ui/widgets/popup_helpers.*`, `table_helpers.*`) and independent UI panels (`src/ui/panels/{title_bar,top_deck,media_library_panel,autodj_panel,visualizations_panel,browser_panel,playlist_queue_panel,modals}.cpp`).
   - **External INI-Based Custom Theme Engine (`src/ui/theme_loader.*`, `src/ui/theme.*`, `themes/*.theme`)**: Loads the 5 bundled `.theme` definitions (`classic_dark`, `winamp_retro`, `amber_crt`, `wireframe_light`, `windows7_aero`, with compiled-in safe fallbacks) and dynamically discovers user custom/override `.theme` files under `~/.config/xcMusic/themes/`. Supports `[meta]`, `[palette]` (distinct chrome vs Explorer content pane tokens + custom 5-stop spectrogram ramps), `[metrics]`, `[glass]` (`SDL_WINDOW_TRANSPARENT` + `SDL_GL_ALPHA_SIZE = 8`, Wayland compositor blur via `WaylandBackdropBlur` binding `ext_background_effect_manager_v1` / `org_kde_kwin_blur_manager`, and OpenGL 3.3 Core 4-pass Kawase frosted-glass blur + specular sheen via `AeroGlassRenderer`), and `[chrome]` (double-bevel rims, glossy headers, diagonal streaks, text halo).
   - Supports **Close-to-Tray (Background Minimization)**: when enabled in settings, pressing `[X]` hides the `SDL_Window` (`SDL_HideWindow`) and suspends OpenGL frame rendering while keeping the event/state loop, `AudioEngine`, AutoDJ planner, tray menu, and MPRIS2 D-Bus service running until the window is restored (via tray left-click or context menu) or `Quit` (`Ctrl+Q` / tray `Quit`) is invoked.
2. **Real-Time Audio Output Thread (`src/audio/`)**:
   - Managed by `miniaudio` (PipeWire $\rightarrow$ PulseAudio $\rightarrow$ ALSA fallback) with $< 15\text{ ms}$ target latency.
   - Reads pre-mixed stereo `float` frames from the master lock-free `SPSC` ring buffer. Never blocks or allocates.
3. **DSP Mixing Worker Thread (`src/dsp/`, `src/autodj/`)**:
   - Reads decoded PCM from **Deck A**, **Deck B** (AutoDJ), and a dedicated **Standard Queue Pre-Load Decoder** (`queue_next_decoder_`, isolated from AutoDJ Deck B).
   - In **Standard Mode**: Plays Deck A with true **sample-accurate Gapless Playback** (pre-loading the upcoming queue track prior to EOF and splicing the exact remaining mid-block frames with zero silence gap and per-segment ReplayGain smoothing), or smooth **Equal-Power Standard Queue Crossfade** (`0`–`12 s` user-configurable $\cos / \sin$ fade active exclusively outside AutoDJ), plus hardware ring-buffer EOF draining (`deck_a_eof_draining_`) to avoid truncating tail audio or racing UI track advancement.
   - In **AutoDJ Mode**: Advances the master fractional beat clock, applies `librubberband` real-time time-stretching/pitch-shifting, 4-bar beat looping, 3-band Linkwitz-Riley (LR4, $24\text{ dB/oct}$ at $200\text{ Hz}$ and $3500\text{ Hz}$) crossovers, and Dub Echo Freeze-Out transitions (`T1`–`T4`), supporting immediate **Out-Cue Skip** when `Next` is triggered (seeking Deck A directly to its scheduled `out_cue` and engaging the planned transition phase-locked into Deck B).
   - Passes the summed stereo signal through **Master Bus 0** (click-free ReplayGain loudness normalization using tracked `track_gain_db` / `album_gain_db`), **Master Bus 1** (Preamp, 10-Band Graphic Equalizer), **Master Bus 2** (Volume/Balance), and **Master Bus 3** (Play/Pause/Stop micro-fade envelope), pushing frames to both the Audio Output `SPSC` buffer and the Visualizer `SPSC` tap.
4. **Planner & Pre-Fetcher Thread (`src/autodj/`)**:
   - Triggered when the active deck passes $50\%$ of its scheduled playback window (and debounced/deferred on UI Music Squares drag release so dragging never blocks the main UI thread).
   - Strictly restricts the track graph to the currently selected Mix Pool (`Current Queue`, `Entire Library`, or `Active Filter View`) with per-track `mir_version` freshness gating (`>= 2` validly analyzed tracked tracks, zero synthetic fallback cues, and no silent fallback to `Entire Library`).
   - Executes Depth-3, Width-8 Beam Search with Tabu set, artist/album cooldown queues, and an explicitly toggleable **Music Squares** 2D mood bias (`valence` $\times$ `arousal` with controllable Bias Sharpness $\gamma$ and **Progressive Waypoint Pathfinding** interpolating 2–4 intermediate stepping-stone waypoints from the active track toward the focused target circle before orbiting continuously inside it), selects incoming Track B and transition template (`T1`–`T4`), pre-decodes Track B around `c_in`, and posts a `TransitionCommand` to the DSP Mixing Worker.
5. **Offline Library, MIR & ReplayGain Worker Pools (`src/db/`, `src/autodj/`, `src/audio/replaygain_scanner.*`)**:
   - **Pass 1 (Fast Tag Scan)**: Uses `TagLib` to index metadata and cover art into `tracks`.
   - **Pass 2 (On-Demand Deep MIR Scan per Mix Pool)**: Triggered explicitly via `[Analyze MIR]` for stale/pending tracks in the selected Mix Pool. Resamples tracks to $44.1\text{ kHz}$ stereo float PCM, executes Hann-windowed STFT ($N=2048, H=512$) via `fftw3f`, and extracts beat grid, downbeats, Foote's checkerboard novelty cues, Mid/Side vocal activity, MFCCs, Krumhansl-Kessler Camelot keys, a compact 160-bin 3-band RMS waveform (`waveform_blob`), and Zero-ML continuous `arousal` / `valence` coordinates at $\ge 20\times$ real-time per core.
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
    mir_version     INTEGER NOT NULL DEFAULT 0, -- Per-track MIR feature schema freshness (current = 4)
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
    mfcc_blob       BLOB NOT NULL               -- float[13]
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
