# xcMusic — System Architecture

## 1. High-Level Overview

`xcMusic` is a high-density cross-platform desktop music player (**Linux/Wayland** and **Windows 7 SP1+ x64**) written in **C17** and **C++20**. It combines a classic pro-audio studio layout (inspired by Winamp / foobar2000, defined in [`_temp/UI_prototype.html`](../_temp/UI_prototype.html)) with a deterministic **Classical DSP Autonomous DJ Engine (`AutoDJ`)** (defined in [`_temp/AutoDJ_Spec.md`](../_temp/AutoDJ_Spec.md)), **ITU-R BS.1770-4 / ReplayGain 2.0** loudness normalization, and native OS desktop integration (**MPRIS2 / StatusNotifierItem** on Linux; **Win32 Tray / `ITaskbarList3` / Media Hotkeys** on Windows).

---

## 2. Threading & Concurrency Model

```mermaid
flowchart LR
    subgraph Offline["Background Worker Pools"]
        SCAN["Library Tag Scanner (TagLib)"]
        MIR["AutoDJ MIR v5 Indexer (Streaming Mid/Side + FFTW3f)"]
        RG["ReplayGain 2.0 Scanner (BS.1770-4 + 4x True-Peak)"]
        ASYNC["UiAsyncWorker (5 Latest-Wins Lanes:\nCovers, 1600px Viewer, Beam Search, Deck Preload)"]
    end

    subgraph Storage["Persistence"]
        DB[("SQLite3 WAL Database\nxcmusic.db")]
    end

    subgraph AudioPipeline["Audio & DSP Pipeline"]
        DECKA["Deck A Decoder & Lazy RubberBand / LR4 / FX"]
        DECKB["Deck B / Queue Preload Decoder"]
        MIX["DSP Mixing Worker Thread\nMaster Bus + Atomic 10-Band EQ"]
        SPSC[["Lock-Free Master SPSC Ring"]]
        RT["miniaudio RT Callback\n(PipeWire/Pulse/ALSA | WASAPI/DSound/WinMM)"]
        VISTAP[["Gated Visualizer SPSC Tap"]]
    end

    subgraph MainThread["Main Thread (Native Window + Dear ImGui + Desktop IPC)"]
        UI["Linux: SDL3 Wayland + OpenGL 3.3/2.1\nWin7+: Native Win32 HWND + D3D9 HAL / D3D11 WARP"]
        IPC["Linux: sd-bus MPRIS2 + SNI Tray\nWin7+: Shell_NotifyIconW + ITaskbarList3 + Hotkeys"]
    end

    SCAN --> DB
    MIR --> DB
    RG --> DB
    DB --> ASYNC
    DB --> UI
    ASYNC --> DECKA
    ASYNC --> DECKB
    ASYNC --> UI
    DECKA --> MIX
    DECKB --> MIX
    MIX --> SPSC
    SPSC --> RT
    MIX --> VISTAP
    VISTAP --> UI
    UI <--> MIX
    IPC <--> UI
```

1. **Main UI & Window Thread (`src/ui/`, `src/platform/`, `src/mpris/`)**:
   - **Platform-Neutral Core + Dual Native Backends**: `src/ui/app_window.cpp` hosts shared window orchestration, dynamic UI scaling (`75%`–`200%` manual presets + automatic compact downscaling on `1024×768` XGA / `1280×800` WXGA), GPU texture lifecycle/hibernation, keyboard shortcuts, and MPRIS/Tray dispatch, backed by two isolated OS implementations:
     - **Linux (`src/ui/app_window_sdl_gl.cpp`)**: `SDL3` Wayland windowing, OpenGL 3.3 Core primary context with automatic OpenGL 2.1 (`#version 120` + `GL_EXT_framebuffer_object`) fallback, Wayland backdrop blur (`ext_background_effect_manager_v1` / `org_kde_kwin_blur_manager`), and lazy `AeroGlassRenderer` Kawase FBO blur.
     - **Windows 7 SP1+ (`src/ui/app_window_win32.cpp`, `src/ui/imgui_dx11_win7.cpp`)**: Zero-`SDL3`, zero-OpenGL native Win32 `HWND` (`WM_NCCALCSIZE` borderless Aero snap/shadow, dynamic `WM_NCHITTEST`, `WM_DROPFILES`, native async `GetOpenFileNameW` / `IFileOpenDialog` / `SHBrowseForFolderW` dialogs) paired with **Direct3D 9 Hardware (`D3DDEVTYPE_HAL`)** primary rendering and automatic runtime-loaded **`d3d11.dll` WARP** fallback (precompiled `level_9_1` DXBC shaders, zero `d3dcompiler_*.dll` dependency).
   - `UiState` is decomposed into 6 cohesive modules (`ui_state_{core,search,queue,metadata,autodj,session}.cpp`), shared widgets live in `src/ui/widgets/{popup_helpers,table_helpers}.*`, and UI panels live in `src/ui/panels/{title_bar,top_deck,media_library_panel,autodj_panel,visualizations_panel,browser_panel,playlist_queue_panel,modals}.cpp`.
   - **Non-Blocking UI Async Worker (`src/ui/ui_async_worker.*`)**: Offloads synchronous main-thread stalls (active & Metadata Editor 256px area-resampled thumbnails, high-resolution up-to-1600px Album Art Viewer decoding via `LibraryScanner::extract_cover_art`, standard queue next-track preloading, and AutoDJ Beam Search + Deck B preloading using O(1) `std::shared_ptr<const GraphSnapshot>` planner clones) onto 5 latest-wins generation-tagged lanes so UI rendering remains hitch-free.
   - **Dirty-Tracked Session Persistence (`src/ui/ui_state_session.cpp`, `src/db/database.*`)**: Tracks separate `session_dirty_` and `queue_dirty_` flags backed by `xxHash64` snapshots so idle 5-second autosaves perform zero SQLite writes and session-only updates skip rewriting `session_queue`.
   - **Zero-Heap Memory-Mapped Font Discovery & External INI Theme Engine (`src/ui/theme.*`, `src/ui/theme_loader.*`, `themes/*.theme`)**: Maps `.ttf`/`.ttc` font files directly via read-only OS shared file mappings (`mmap` on Linux, `CreateFileMappingW` / `MapViewOfFile` on Windows with `FontDataOwnedByAtlas = false` — **0 MB private font heap**) across Fontconfig (`FcCharSet` on Linux) or deduplicated `%WINDIR%\Fonts` script groups (`Consolas`, `Segoe UI`, `Meiryo`, `MS YaHei`, `Malgun Gothic`, `Tahoma` on Windows). Loads the 5 bundled `.theme` definitions (`classic_dark`, `winamp_retro`, `amber_crt`, `wireframe_light`, `windows7_aero`, with compiled-in safe fallbacks) and dynamically discovers user custom `.theme` files under `~/.config/xcMusic/themes/` or `%APPDATA%\xcMusic\themes\`.
   - **Close-to-Tray & Idle Frame Pacing**: When minimized or hidden to tray (`[X]` with Close-to-Tray enabled), window rendering and visualizer FFT ring pushes suspend completely (`0 FPS`) while `AudioEngine`, AutoDJ, and desktop tray/IPC remain active; when visible and idle/stopped, event-driven frame pacing (`SDL_WaitEventTimeout` / `MsgWaitForMultipleObjects`) drops refresh rate to `~20–30 FPS` and wakes instantaneously on user input.
2. **Real-Time Audio Output Thread (`src/audio/`)**:
   - Managed by `miniaudio` with live-configurable backend priority (`PipeWire` / `PulseAudio` / `ALSA Direct` on Linux; `WASAPI` / `DirectSound` / `WinMM` on Windows) and buffer latency (`4..40 ms` driving `periodSizeInFrames` and ring-buffer headroom) via `AudioEngine::reconfigure_output()`.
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
PRAGMA cache_size = -4096; -- Bounded 4 MB SQLite page cache
PRAGMA temp_store = MEMORY;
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

1. **Row 1 (`26px` scaled height)**: Custom client-side title & menu bar (`[xc] File | Play | Options | View | Help`, centered `xcMusic`, `[_] [□] [X]`). Window drag hit-testing (`SDL_SetWindowHitTest` / Win32 `WM_NCHITTEST`) dynamically measures `titlebar_drag_min_x_..titlebar_drag_max_x_` between the right edge of `Help` and the left edge of `[_]` so all menu buttons remain clickable at every resolution and UI scale. All top-bar menus and submenus open flush-aligned via `src/ui/widgets/popup_helpers.*`.
2. **Row 2 (`155px` scaled height — Top Deck, Responsive 4 Columns)**:
   - **Col 2A (`280px` nominal, adapts down to `220px`)**: Transport buttons (`Prev`, unified `Play/Pause`, `Stop`, `Next`, `Eject`), `Volume` & `Pan/Bal` sliders, `Seek Bar` & `Shuffle`/`Repeat`.
   - **Col 2B (`1fr`)**: Scrolling Track Title Marquee, Digital Clock (`MM:SS / MM:SS`), compact Spectrum / Oscilloscope mini-visualizer (decoupled from the 6-mode `[Visualizations]` studio), Stream Specs (`kbps`, `kHz`, `Stereo`).
   - **Col 2C (`220px` nominal, adapts down to `185px`)**: Streamlined 2-tab panel (`[EQ]` 10-band equalizer + preamp + parent-aligned `Presets` dropdown, `[Options]` audio backend, buffer latency, UI scale `Auto` / `75%` / `85%` / `90%` / `100%..200%`, queue crossfade, gapless, ReplayGain, and Close-to-Tray).
   - **Col 2D (`400px` nominal, adapts down to `260px`)**: Center-cropped `1:1` Album Art preview (`135px` nominal, preserving aspect ratio without stretching; clicking opens the uncropped up-to-`1600px` **Album Art Viewer** modal) + Now Playing Details (`Artist`, `Album`, `Genre`, `Year`, 5-star `Rating`).
3. **Row 3 (`1fr` remaining height — Main Workspace)**:
   - **Left Workspace (`1fr`)**: Mode switcher tabs (`[Media Library]`, `[AutoDJ]`, `[Visualizations]` with 6 classical DSP studio modes: Spectrum, Dual-Trace Stereo Oscilloscope, Circular Beat Visualizer, Stereo Vectorscope / Goniometer, Scrolling Waterfall Spectrogram, and Dual Stereo VU / Peak + Phase Correlation Bar, `[Browser / File Info]`).
     - In `[Media Library]`: Left Tree Navigation (`200px` nominal, adapts down to `145px`: `Local Media`, `Playlists`, `Devices / Portables`, `History`, `[Library Actions / Manage]`) + Right Content Area (Relational `?` Search bar, dual Artist/Album filter panes, virtualized Track Table View, and bottom status/action bar).
   - **Right Docked Pane (`300px` nominal, adapts down to `230px`, collapsible)**: Playlist Editor / Current Queue with `Ctrl+Click`/`Shift+Click` multi-selection, cached active playback if the playing/paused track is removed from the queue, persistent untracked external queue entries (stored in `session_queue` by `filepath` only), bottom dropdowns (`[+Add]`, `[-Rem]`, `[Sel]`, `[Misc]`), queue duration, `[List Opts]`, and unified right-click context menu.

---

## 5. Production Architecture (`v0.8.0` – `v1.2.1`) & Parallel Long-Term Tracks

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

### 5.2 Relational Numeric Search, Attribute-Scoped OR & High-Res Album Art Viewer (Phase 15 / `v0.8.1` & Phase 19 / `v1.2.0`)
- **Query Grammar**: Structured `?` clauses combine across different attributes with `&` (logical AND) and support relational comparison operators `=`, `<`, `<=`, `>`, `>=` (accepting both `?field=<val` and `?field<val` forms) across all numeric fields (`year`, `track`, `disc`, `rating`, `bpm`, `length`/`duration`, `bitrate`, `playcount`, `filesize`, `samplerate`, `trackgain`, `albumgain`), strictly excluding unset `0` / `NULL` values on `<` / `<=`.
  - **Phase 19 Extensions**: Attribute-scoped OR (`|`) chains multiple values or numeric relational branches within a **single** attribute (e.g., `?artist="Daft Punk"|"Kavinsky"`, `?year=2001|2005`, `?year<1990|>=2020`), rejecting unquoted cross-attribute OR tokens (`?artist="Daft Punk"|year>=2001` evaluates invalid / `0` matches while preserving quoted literals containing operators). Supports the `?mir` attribute (`true`/`false` + `yes`/`no`/`1`/`0` for playable $\ge$ `v4` MIR including peer fallback, plus optional granular states `v5`, `v4`/`stale`, `failed`, `local`, `peer` combinable with `|`).
  - **Phase 19.5 (`v1.2.1`)**: Decouples editable draft `search_input` from committed `search_query` (executing on `Enter` or `[Search]`, reverting unsent edits on `Esc`, with `[Clear]` and `Search Artist`/`Search Album` committing immediately) and attaches exact character-offset syntax/value diagnostics (`has_error`, `error_message`, `error_pos`, `error_len`) to `ParsedSearchQuery` surfaced inline below the search bar.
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
- **Track W (`v1.0.1` — Windows 7 SP1+ x64 Native Port & Dual-OS Optimization, Released on `main`)**:
  - Isolates OS-specific integrations cleanly behind `SDL3`-free `src/platform/` (`platform_fs` UTF-8 $\leftrightarrow$ UTF-16 + Windows logical drive/portable discovery + `_heapmin()`/`HeapCompact`, `platform_desktop` + `win32_desktop_service.cpp`, `platform_glass` + `win32_dwm_glass.cpp`), `src/core/app_paths.cpp` (`%LOCALAPPDATA%\xcMusic\xcmusic.db`, `GetModuleFileNameW`, `--portable`), `src/ui/theme_loader.cpp` (`%APPDATA%\xcMusic\themes`), and `src/ui/theme.cpp` (read-only `MapViewOfFile` memory-mapped `%WINDIR%\Fonts` deduplicated to 1 font per script group).
  - Cross-compiled from Fedora Linux via `MinGW-w64` (`_WIN32_WINNT=0x0601`, `msvcrt.dll`, zero Win8+/UCRT PE imports, zero `SDL3` / OpenGL linkage on Windows) using vendored header-only `xxhash.h` + static `RubberBandSingle.cpp` (`rubberband_win`) alongside `mingw64-*` libraries and embedded Win32 icon/DPI/compatibility manifest (`packaging/win7/`).
  - Uses a dedicated native Win32 `HWND` + **Direct3D 9 Hardware (`D3DDEVTYPE_HAL`)** primary renderer (`src/ui/app_window_win32.cpp`) for near-zero CPU/GPU overhead and universal compatibility across 2006–2012+ Windows 7 hardware, with automatic runtime-loaded **`d3d11.dll` WARP** fallback (`src/ui/imgui_dx11_win7.cpp`, precompiled `level_9_1` DXBC shaders) for driverless `Standard VGA` VMs, runtime-loaded Windows 7 **DWM Aero Glass** (`DwmIsCompositionEnabled` / `DwmEnableBlurBehindWindow` in `dwmapi.dll`), `miniaudio` **`WASAPI` / `DirectSound` / `WinMM`** live backend switching, Win32 `Shell_NotifyIconW` tray + `WM_APPCOMMAND` / `VK_MEDIA_*` hotkeys + `ITaskbarList3` progress & Aero Peek thumbnail buttons + `SHOpenFolderAndSelectItems`, native Win32 file/folder dialogs, and end-to-end UTF-16 (`wchar_t*`) I/O. Packaged into a self-contained `dist/xcMusic-<version>-win7-x64.zip` via `scripts/package_win7.sh`.
- **Track N1 (`v1.1.0` — LAN Federation & Hybrid Mixing, Released on `main`)**:
  - Uses static vendored **`mbedTLS 3.6 LTS`** (`Apache-2.0`, zero Win8+ PE imports on Windows 7 SP1 `_WIN32_WINNT=0x0601`) + an in-tree C++20 HTTP/1.1 Keep-Alive & Byte-Range (`206 Partial Content`) `/xcmusic/v1/*` transport (`poll()` / `WSAPoll()`, `HttpsClientConnection::abort_io()` for `< 1 ms` cancellation), multi-NIC UDP multicast/broadcast/unicast-echo discovery (`239.255.88.67:42870`) + manual `IP:Port` fallback + non-blocking Linux `firewalld` Polkit setup, and 6-digit PIN mutual TOFU TLS certificate pinning.
  - Sharing is strictly opt-in globally and per watched folder (`library_folders.share_on_lan`, with automatic deletion tombstones when a folder is unshared). Remote catalogs and **owner-analyzed** compact MIR v5 descriptors (`remote_tracks`, `remote_autodj_analysis`, `remote_autodj_cues`) persist in `xcmusic.db` for incremental delta sync while strictly excluding offline peers from unified `Local Media`, `?` search, Shuffle, and AutoDJ Beam Search.
  - Collapses multi-source duplicates via `audio_hash` + `recording_key` (`Self > Reliable Online Peer > Lossless/Quality`), exposes a dedicated **`Source`** Track Table column (`"Local"`, `"Peer(s)"`, `"Both"`) + `"Play From Source -> ..."` context override, isolates personal stats (`rating`, `play_count`, `last_played_at`, `play_history`) locally via `remote_user_stats`, and restricts tag writing to local files (opening `"Peer(s)"` tracks in Read-Only Inspector mode).
  - Streams remote `xcm://<peer_uuid>/<remote_track_id>` tracks through **`RemoteTrackCache`** (`src/audio/remote_track_cache.*`): a dedicated background TLS 1.3 Keep-Alive HTTP `206` byte-range prefetcher feeding a bounded `256 KB` sparse chunked LRU (`8 MB` / `32` chunks max, `1 MB` / `4`-chunk lookahead, chunk `0` + lookahead pinned, eager last-chunk probe, `8 s` idle socket release) wired into `TrackDecoder` (`ma_decoder_init_vfs` for `FLAC`/`WAV`/`AIFF`/`MP3` with `duration_hint_sec` MP3 scan skip, `ov_open_callbacks` for Vorbis, `op_open_callbacks` for Opus).
  - Inside `AudioEngine::render_dsp_block()`, active remote caches execute under a `ScopedDspNonBlocking` RAII guard and `is_remote_ready_for_dsp()` gating (surfacing a Top Deck `[BUFFERING]` badge on transient network stalls without blocking `ma_data_callback` or emitting spurious EOF). `UiAsyncWorker` pre-stages Deck B's `in_cue` (+ `T2` BeatLooper window) and Standard Next tracks off the UI thread, while `UiState` performs automatic multi-source failover (`Peer -> Alternative Peer / Local Disk`) on initial load, mid-stream Deck A disconnect, async next-track preload, and AutoDJ Deck B load.
- **Phase 19 (`v1.2.0` Released on `main` — Peer MIR Fallback & Single-Instance Startup)**:
  - **Dynamic Peer MIR Fallback**: When a local library track lacks playable local MIR (or holds `v4` while a peer provides `v5`), `UiState` and `AutoDjPlanner` dynamically borrow synced `remote_autodj_analysis` / `remote_autodj_cues` matched strictly by identical **`audio_hash`** (guaranteeing millisecond-exact beat/cue alignment with zero DB blob duplication, preferring online unmuted peers while remaining usable from cached peer MIR offline since audio plays from local disk, honoring local authoritative tag overrides, and skipping redundant `[Analyze MIR]` on `v5` peer-covered tracks unless `Force Re-analyze` is requested).
  - **Single-Instance Startup & Local IPC (`src/platform/single_instance.*`)**: Enforces one active `xcMusic` instance per machine/user via OS-native lock + local IPC (Linux: `flock` lockfile + `AF_UNIX` stream socket in `$XDG_RUNTIME_DIR/xcMusic/`; Windows 7+: named `CreateMutexW` + overlapped Named Pipe `\\.\pipe\xcMusic_IPC_s<session>_<id>` + `AllowSetForegroundWindow`). Secondary launches resolve relative CLI paths in their own CWD, restore/focus the primary window (including from Close-to-Tray), forward CLI audio files/folders to enqueue and play, and exit `0`, while info-only flags (`--help`, `--version`, `--print-paths`) bypass the lock.
- **Track L1 (`feat/advanced-library` — Media Library Overhaul, Multi-Release Deduplication & Cross-System Migration)**:
  - Extends the unified SQLite WAL schema with normalized many-to-many relations (`recordings`, `artists`, `albums`, `track_artists`, `track_albums`, `track_genres`) so a single audio file can belong to multiple separate artists, album releases, and genres while deduplicating identical recordings across different releases (`audio_hash` + acoustic/duration checks).
  - Introduces an explicit opt-in **`Advanced Library Management`** mode (off by default) allowing managed move/rename/delete/directory-reorganization operations inside local library directories only after a mandatory dry-run preview & destructive-change confirmation modal, alongside cross-system database + library migration (POSIX $\leftrightarrow$ Windows root remapping and portable archive export/import).
- **Track N2 (`v1.3.0` & `companion-v1.0.0` Released on `main` — Milestones `N2.1`, `N2.2` & `N2.3`)**:
  - **Pre-EQ Live Ogg/Opus Broadcaster & Exact `1×` Null Audio Sink (`src/audio/audio_engine.*`, `src/net/radio_broadcaster.*`)**: Adds a lock-free `SPSC` master-bus broadcast tap (`post-AutoDJ`, `post-ReplayGain`, `pre-Master-EQ`, `pre-local-volume`, `pre-local-mute`) feeding a dedicated **RFC 7845 Ogg/Opus** encoder thread (`96`–`192 kbps`, `48 kHz` stereo with 4-point cubic Hermite resampling via already-linked `libopus`/`libogg`, zero new heavy dependencies) that mirrors whatever the broadcasting node plays (Queue, Playlists, LAN peer tracks, or AutoDJ `T1`–`T10`) with chained Ogg metadata, per-listener page/granule/CRC32 patching for clean mid-stream joins, silence keepalive during pauses, and SSE live Now Playing events. Pairs with a click-free `Mute Local Speakers` ramp and a drift-free rational wall-clock **Null Audio Sink** in `AudioEngine` for soundcard-less servers and `--no-audio` mode.
  - **Isolated Dual-Mode Radio/Companion Server, Host User/QR Auth & Strict Read-Only Boundary (`src/net/radio_http_server.*`, `src/net/radio_service.*`, `src/net/qr_code.*`, `src/ui/panels/live_radio_panel.cpp`)**: Serves on a dedicated configurable port (default `42880`, enforced strictly distinct from LAN Mesh port `42871`) supporting both Reverse-Proxy HTTP (`Transfer-Encoding: chunked` live streams/SSE, `X-Forwarded-For` awareness) and direct `mbedTLS` HTTPS (QR-pinned self-signed ECDSA P-256 or custom PEM cert/key), a Public vs. Private stream toggle, and a minimal zero-dependency Web Listener page at `/`. Host-created named users (`radio_config`, `radio_users`, `radio_pairing_tokens`, `radio_sessions` with SHA-256 hashed one-time codes & revocable bearer tokens in `xcmusic.db`) bind via 8-char codes or ISO/IEC 18004 QR codes (rendered in Dear ImGui and Unicode/ASCII in terminal) with per-user `Control` (playback/queue/AutoDJ/Music Squares via lock-free main-thread command queue) and opt-in `Download` permissions (serving local files and proxying online paired LAN peer tracks with HTTP `206` Range support); all `/radio/v1/*` routes unconditionally enforce strict read-only library and host boundaries (`403 read_only_library_enforced`).
  - **Cross-Platform Headless Terminal/CMD Server Mode & Headless → GUI Takeover (`src/ui/headless_tui.*`, `src/platform/single_instance.*`, `src/main.cpp`, `tools/xcmusic_cli_win.cpp`)**: `--headless` (with `--broadcast`, `--radio-port`, `--public-url`, `--no-audio`, `--non-interactive`) skips all GUI/GPU initialization, runs a zero-dependency ANSI (Linux) / Win32 Console API (Windows 7+) interactive dashboard with single-key controls + inline user/QR management (auto-falling back to timestamped daemon logging when non-TTY, with bundled `xcmusic-radio.service` and Windows `xcMusic-cli.exe` console-subsystem shim). `SingleInstanceGuard` refuses duplicate headless instances (`BusyHeadless`/`BusyGui`), while launching the desktop GUI against an active headless process triggers seamless state transfer (`HANDOFF <json>` + forced SQLite flush) and graceful headless exit before the GUI takes over playback, AutoDJ, and Live Radio on the same port.
  - **Native Android Companion App (`clients/android/`, `scripts/{setup_android_sdk,build_android,package_android,android_emu_test}.sh`)**: 100% FOSS native Android client (`minSdk 26` / `targetSdk 35`, **Kotlin + Jetpack Compose + Material 3 + AndroidX Media3/ExoPlayer + OkHttp HTTP/SSE/OkHttpDataSource + CameraX + ZXing**, zero Google Play Services / zero ML Kit). Implements multi-server profiles with Android Keystore AES-256-GCM encrypted bearer tokens (`ProfileStore`), strict constant-time DER SHA-256 leaf X.509 pinning for QR-paired self-signed HTTPS alongside HTTP LAN and CA HTTPS (`PinningOkHttpFactory`), foreground `MediaSessionService` live Ogg/Opus playback with cache-busted live-edge rejoin and lockscreen disconnect-on-pause (`RadioPlaybackService`), persistent `ListenStrip` clearly separated from Host PC remote playback controls (`NowPlayingScreen`, `QueueScreen`, `LibraryScreen` with `?` query search, `AutoDjScreen` with draggable 2D Music Squares Canvas & Gaussian sharpness halo), and opt-in `MediaStore` track downloads into public `Music/xcMusic/<Artist>/<Album>/` (`TrackDownloadManager`). Packaged as a signed R8-shrunk APK (`dist/xcMusic-companion-<ver>-android.apk`, ~3.1 MB).

---

## 6. End-to-End System Interoperation & Dynamic Resource Lifecycle

This section explains how all subsystems of `xcMusic` initialize, communicate, process audio/metadata, hibernate idle resources, and shut down cleanly as one cohesive program.

```mermaid
sequenceDiagram
    participant Main as main.cpp & AppWindow
    participant UI as UiState & Panels (Main Thread)
    participant Async as UiAsyncWorker & Scanners
    participant DB as SQLite3 WAL (xcmusic.db)
    participant DSP as AudioEngine DSP Worker
    participant RT as miniaudio RT Callback

    Main->>DB: open(resolve_database_path) + WAL + 4MB cache
    Main->>DSP: init_dsp_buffers() (lightweight rings/EQ only; heavy AutoDJ hibernated)
    Main->>UI: init_defaults() -> load library, dirty-tracked session & queue
    Main->>Main: backend_init() (Linux SDL3+GL | Win32 HWND+D3D9/WARP + mmap fonts)

    loop Interactive Frame Loop (60-144 FPS active / ~20 FPS idle / 0 FPS tray)
        Main->>Main: Poll OS events + dynamic titlebar hit-test + compute_effective_ui_scale()
        Main->>UI: tick(dt_sec)
        UI->>Async: Poll completed cover art, Beam Search plan, Deck B / Next preload
        UI->>DSP: Publish atomic EQ/Vol/Pan & schedule Deck B / Standard Next
        DSP->>DSP: Decode Deck A/B + T1-T10 DSP (or Gapless/Crossfade) + Master Bus 0..3
        DSP->>RT: Push mixed stereo frames -> master_ring_ (lock-free SPSC)
        RT->>RT: ma_data_callback pops master_ring_ (zero alloc / zero locks)
        DSP->>UI: Push post-EQ stereo frames -> visualizer_ring_ (only when UI visible)
        Main->>Main: sync_gpu_textures_and_hibernation() + Render ImGui + Present
    end

    Main->>Main: window.shutdown() -> detach tray/subclass -> save dirty session -> join workers
    Main->>DSP: audio.shutdown() -> stop RT device & DSP thread -> free rings
    Main->>DB: close()
```

### 6.1 Startup, Storage & Window Bootstrap (`src/main.cpp`, `src/core/`, `src/ui/`)
1. **CLI & Database Resolution**: `main.cpp` parses CLI arguments (`--portable`, `--db-path`, `--print-paths`, and launch files/folders, using `CommandLineToArgvW` on Windows for full Unicode support). `resolve_database_path()` locates `xcmusic.db` beside the binary in `--portable` mode, or under `$XDG_DATA_HOME/xcMusic` (Linux) / `%LOCALAPPDATA%\xcMusic` (Windows) with crash-safe WAL migration from legacy `./xcmusic.db`.
2. **SQLite3 WAL Initialization**: `DatabaseManager::open()` enables `PRAGMA journal_mode=WAL`, `PRAGMA foreign_keys=ON`, and a bounded `4 MB` page cache (`PRAGMA cache_size=-4096`), applying idempotent schema migrations (`tracks`, `track_metadata_overrides`, `autodj_analysis` MIR v5, `autodj_cues`, `playlists`, `play_history`, `player_session`, `session_queue`).
3. **Lightweight Audio & Desktop Service Startup**: `AudioEngine::init_dsp_buffers()` allocates only the two compact `SPSC` ring buffers (`master_ring_`, `visualizer_ring_`), 10-band biquad EQ state, and `FftAnalyzer` — deferring heavy AutoDJ phase-vocoders and reverbs until needed. `xcm_mpris_create()` registers either the Linux `sd-bus` MPRIS2 + `StatusNotifierItem` tray service or the Win32 `Shell_NotifyIconW` tray + `ITaskbarList3` taskbar service + media hotkeys.
4. **State Restoration & Native Window Creation**: `AppWindow::init()` loads `.theme` definitions (`ThemeRegistry`), restores persisted tracks/playlists/session state into `UiState`, clamps initial window bounds to the monitor's usable work area (`900×580` minimum, fitting `1024×768` XGA desktops cleanly), initializes the OS graphics backend (`SDL3 + OpenGL` on Linux or `Win32 HWND + D3D9 HAL / D3D11 WARP` on Windows), and builds the multilingual glyph atlas from read-only OS memory-mapped font views (`0 MB` private font heap). `AudioEngine::start_device()` then opens the configured hardware output backend (`PipeWire`/`Pulse`/`ALSA` or `WASAPI`/`DirectSound`/`WinMM`) using the restored backend index and buffer latency.

### 6.2 Frame Loop, Input Routing & Compact Viewport Adaptation (`src/ui/`)
- **Dynamic Titlebar Hit-Testing**: During `render_title_bar()`, the exact right edge of the `[Help]` button (`titlebar_drag_min_x_`) and left edge of `[_]` (`titlebar_drag_max_x_`) are recorded every frame. Both `SDL_SetWindowHitTest` (Linux) and `WM_NCHITTEST` (Windows) restrict window-caption dragging strictly to that open title gap (and disable caption dragging whenever a popup menu is open), guaranteeing toolbar buttons remain clickable at every resolution and scale.
- **Responsive UI Scaling**: `compute_effective_ui_scale()` honors explicit user presets (`75%`, `85%`, `90%`, `100%`, `125%`, `150%`, `175%`, `200%`) while `Auto (DPI / Resolution)` automatically scales up on HiDPI/4K monitors and scales down in clean `5%` steps on compact displays (`~0.85x–0.90x` on `1280×800` WXGA, `~0.75x–0.80x` on `1024×768` XGA), paired with proportional Top Deck, Library Tree, and Queue pane widths.
- **Main-Thread `UiState::tick(dt_sec)`**: Polls `AudioEngine` playback position/EOF/transition completion, drains finished tasks from `UiAsyncWorker`, checks `LibraryScanner` / `MirIndexer` / `ReplayGainScanner` completion flags, triggers lookahead next-track or AutoDJ planning past `50%` track progress, updates `FftAnalyzer` spectrum/oscilloscope/VU telemetry (when visible), and runs `xxHash64` dirty-checked session autosave every `5 s` (performing zero SQLite I/O when state is unchanged).

### 6.3 Media Ingestion, Streaming MIR v5 Analysis & Heap Reclamation (`src/db/`, `src/autodj/`, `src/audio/`)
1. **Pass 1 — Metadata & Artwork Indexing (`LibraryScanner`)**: Walks configured library folders across a worker pool, validates magic codec headers (`TrackDecoder::probe_magic_signature`) so non-audio or corrupt files never enter the database, extracts tags via `TagLib::FileRef`, and batch-upserts `tracks` while preserving user overrides in `track_metadata_overrides`.
2. **Pass 2 — Streaming Classical DSP MIR v5 (`MirIndexer`)**: Triggered explicitly via `[Analyze MIR]` on the active Mix Pool (`<= 4` concurrent workers). `analyze_single_file()` stream-decodes `16384`-frame chunks directly into `44.1 kHz` planar `mid_pcm` and `side_pcm` vectors (with exact streaming linear resampling for `48 kHz` Opus/Vorbis, avoiding duplicate full-track stereo buffers), extracts STFT/ODF beats, downbeats, Foote novelty cues, vocal activity, `side_mid_ratio`, `onset_density`, Camelot key, 3-band waveform, and `arousal`/`valence`, immediately `.swap()`-frees `mid_pcm`/`side_pcm` after cue extraction, and flushes every `8` tracks to SQLite.
3. **Post-Batch Memory Reclamation**: Upon completion of any `LibraryScanner`, `MirIndexer`, or `ReplayGainScanner` batch, `DatabaseManager::release_cache_memory()` (`sqlite3_db_release_memory`) and `release_unused_process_memory()` (`malloc_trim(0)` on glibc Linux; `_heapmin()` + `HeapCompact` on Windows) return fragmented per-worker heap arenas directly to the OS so resident memory settles back to baseline immediately.

### 6.4 Non-Blocking `UiAsyncWorker` & Autonomous AutoDJ Lookahead (`src/ui/ui_async_worker.*`, `src/autodj/planner.*`)
- **5 Latest-Wins Async Lanes**: Cover art thumbnails (`256px`), Metadata Editor cover previews, high-resolution Album Art Viewer decodes (`up to 1600px`), standard next-track decoder pre-opening, and AutoDJ Beam Search + Deck B pre-opening each run on generation-tagged background lanes so rapid track skipping or Music Squares dragging supersedes stale work without blocking the UI thread.
- **Targeted MIR Loading & O(1) Graph Snapshots**: When the AutoDJ Mix Pool is small (e.g., `Current Queue <= 64` tracks), `AutoDjPlanner::rebuild_graph_from_db()` loads MIR rows selectively by `track_id` rather than scanning the entire library's `autodj_analysis` / `autodj_cues` tables. `clone_for_async_planning()` shares the immutable `GraphSnapshot` via `std::shared_ptr` in $O(1)$ time so background Depth-3 Width-8 Beam Search runs completely lock-free relative to the UI.

### 6.5 Real-Time Audio Pipeline (`AudioEngine`, `AutoDjMixer`, `miniaudio`)
1. **Decoding & Continuity**: The DSP Mixing Worker (`AudioEngine::dsp_worker_loop`) burst-fills `master_ring_` up to latency-adapted `target_queued_frames_`. Outside AutoDJ, it executes sample-accurate **Gapless** frame splicing or equal-power **Queue Crossfade** via `queue_next_decoder_`. Inside AutoDJ (or manual crossfade / post-transition pitch glide), `AutoDjMixer::process_block()` locks Deck A and Deck B to the fractional master beat grid and executes templates `T1`–`T10`.
2. **Master Bus Chain**: Mixed stereo blocks pass through **Master Bus 0** (click-free 12 ms 1-pole ReplayGain normalization), **Master Bus 1** (version-stamped atomic 10-band biquad EQ + preamp), **Visualizer Tap** (`visualizer_ring_`, pushed only when `visualizer_active_` is true), **Master Bus 2** (logarithmic volume & constant-power pan), and **Master Bus 3** (22 ms S-curve Play/Pause/Stop micro-fade).
3. **Lock-Free RT Output**: `AudioEngine::ma_data_callback` pops pre-rendered stereo frames from `master_ring_` into the OS audio buffer with zero allocations, zero mutexes, and consumer-side atomic flush handling on seeks/loads.

### 6.6 Dynamic Subsystem Hibernation Matrix

| Subsystem / Buffer | Active Trigger | Hibernation Trigger | Resource Reclaimed |
| :--- | :--- | :--- | :--- |
| **`AutoDjMixer` Heavy DSP** (`RubberBand` $\times 2$, `Freeverb`, `DubEcho`, `Varispeed`, `2 s` Deck A history) | AutoDJ enabled, manual crossfade active, or transition scheduled | Standard playback (`!autodj && !xfade && !post_glide`) | Phase-vocoder FFT states, delay lines & history buffers freed (`0 KB` idle) |
| **Visualizer Ring & `FftAnalyzer` Compute** | Main window visible & un-minimized | Window minimized or hidden via Close-to-Tray | `visualizer_ring_` flushed; `0` SPSC pushes & `0` FFTW executions per second |
| **Linux `AeroGlassRenderer` Kawase FBOs** | Translucent theme with `kawase_blur = true` | Switching to any opaque theme or minimizing | Dual half-res OpenGL FBOs + shaders destroyed |
| **Waterfall Spectrogram Texture (`spectrogram_tex_`)** | `[Visualizations]` tab in `Spectrogram` mode | Leaving `[Visualizations]` or switching vis mode | GPU texture destroyed immediately |
| **Album Art Viewer (`viewer_art_tex_`) & Editor (`editor_art_tex_`)** | Viewer or Metadata Editor modal open | Closing the modal + immediate CPU `.swap()` post-upload | Up to `10 MB` (`1600×1600` RGBA) CPU RAM + GPU textures freed |
| **Multilingual Font Files (`.ttf` / `.ttc`)** | Application startup | OS virtual-memory demand paging (`mmap` / `MapViewOfFile`) | `0 MB` private heap (shared clean read-only OS file pages) |
| **Batch Scanner / MIR Worker Arenas & SQLite Cache** | Folder scan, `[Analyze MIR]`, or ReplayGain calculation | Batch completion (`release_cache_memory` + `release_unused_process_memory`) | Per-thread allocator arenas & excess SQLite pages returned to OS |
| **`RemoteTrackCache` Sparse LRU & TLS 1.3 Socket** | Active `xcm://` LAN stream on Deck A / Deck B / Queue Next | `8 s` prefetch idle (socket closed; chunks retained) or deck close/replace (`abort_io()`) | Persistent TLS socket released on idle; `<= 8 MB` bounded sparse chunk map freed on close |

### 6.7 Deterministic Teardown Sequence (`src/main.cpp`, `AppWindow::shutdown()`)
On exit (`Ctrl+Q`, menu/tray `Quit`, or `[X]` when Close-to-Tray is off), `window.shutdown()` runs **before** `audio.shutdown()` and `xcm_mpris_destroy()`: it detaches Win32 window subclassing / taskbar COM hooks first, stops background scanners and `UiAsyncWorker`, calls `audio_engine->detach_lan_service()` (aborting and joining all active `RemoteTrackCache` prefetch threads before `LanMeshService::shutdown()` tears down TLS/UDP sockets), flushes any dirty session/queue changes to `xcmusic.db`, and destroys GPU textures and the OS window; `audio.shutdown()` then joins the DSP worker thread and closes `miniaudio`; finally `xcm_mpris_destroy()` and `db.close()` complete with zero use-after-free or shutdown races.
