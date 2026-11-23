# xcMusic — Development Roadmap & Milestones

This file tracks all implementation phases and milestones for **xcMusic**. Agents should mark items `[x]` as they are completed and verified.

---

## Phase 0: Environment, Build System & Architecture Baseline
- [x] Inspect UI prototype (`_temp/UI_prototype.html`, `_temp/UI_prototype.png`) and AutoDJ specification (`_temp/AutoDJ_Spec.md`).
- [x] Install Fedora 44 `-devel` packages (`SDL3`, `Wayland`, `OpenGL/EGL`, `PipeWire`, `PulseAudio`, `ALSA`, `SQLite3`, `TagLib`, `Vorbis`, `Opus`, `FLAC`, `FreeType2`, `RubberBand`, `FFTW3f`, `xxHash`, `systemd/sd-bus`).
- [x] Fetch vendored libraries into `third_party/` (`Dear ImGui`, `miniaudio.h`, `stb_image.h`) via `scripts/setup_deps.sh`.
- [x] Create multi-session agent documentation (`AGENTS.md`, `docs/ARCHITECTURE.md`, `docs/ROADMAP.md`, `docs/PROGRESS.md`).
- [x] Initialize Git repository with `main` (stable) and `develop` (active integration) branches.
- [x] Scaffold initial compilable CMake + C17/C++20 project skeleton verifying all libraries link and Wayland window + subsystems initialize cleanly.

---

## Phase 1: Wayland Window Shell & Full Prototype UI Layout
- [x] Implement borderless / custom-decorated `SDL3` Wayland window with hit-testing for titlebar dragging, edge resizing, minimize, maximize/restore, and close (`26px` top bar).
- [x] Implement Top Deck (`155px` height, 4-column layout: Transport/Vol/Pan/Seek `280px`, Marquee/Clock/Visualizer/Specs `1fr`, `[EQ]/[Options]/[Color Themes]` `220px`, Album Art + Now Playing `300px`).
- [x] Implement Main Workspace split (`1fr` Left Tabbed Workspace + `300px` collapsible Right Playlist Queue).
- [x] Implement `[Media Library]` internal layout (Left Tree Navigation `200px`, Search bar, Dual Artist/Album filter panes, Virtualized Track Table with `ImGuiListClipper`, Library Status Bar).
- [x] Implement `[AutoDJ]`, `[Visualizations]`, and `[Browser / File Info]` workspace tabs.
- [x] Implement Color Theme system (Classic Dark, Winamp Retro, Amber CRT, High-Contrast Light).

---

## Phase 2: Core Audio Engine, Dual-Deck Clock & 10-Band EQ DSP
- [x] Implement C17 lock-free `SPSC` ring buffers (Audio Output & Visualizer Tap).
- [x] Implement `miniaudio` playback device wrapper (`< 15 ms` latency) and multi-format audio decoder (MP3, FLAC, WAV, Ogg Vorbis, Opus).
- [x] Implement Master Bus DSP in C17:
  - [x] Preamp gain stage (`-12 dB` to `+12 dB`) + Logarithmic Volume & Constant-Power Pan/Balance.
  - [x] 10-Band Cascaded Biquad Peaking Equalizer (`31Hz`..`16kHz`) with presets.
  - [x] Real-time FFT (`fftw3f`) Spectrum Analyzer & Oscilloscope data feed for Top Deck & `[Visualizations]` tab.
- [x] Wire Transport Controls (`Prev`, unified `Play/Pause`, `Stop`, `Next`, `Seek`, `Shuffle`, `Repeat`) and keyboard shortcuts (`Space`, `S`, `P`/`Ctrl+Left`, `N`/`Ctrl+Right`, `Left`/`Right`, `Ctrl+Up`/`Ctrl+Down`, `M`, `R`, `F1`–`F5`, `Tab`, `Ctrl+O`, `Ctrl+L`, `Ctrl+Q`) to active Queue.

---

## Phase 3: Unified SQLite3 WAL Database, TagLib Scanner & Playlists
- [x] Implement `DatabaseManager` (`xcmusic.db` in WAL mode) creating all core, session persistence (`player_session`, `session_queue`), & AutoDJ tables.
- [x] Implement multi-threaded `LibraryScanner` using `TagLib` and `xxHash64` (`filepath + mtime`) with embedded album art extraction (`stb_image` $\rightarrow$ OpenGL texture).
- [x] Connect Media Library UI (`Local Media`, `Artists` filter pane, `Albums` filter pane with `Ctrl+Click` / `Shift+Click` multi-selection & context menus, incremental Search, Track Table sorting, 5-star Rating updates, Play History tracking) to SQLite queries.
- [x] Implement Playlist management (SQLite internal playlists + `.m3u` / `.m3u8` import/export) and persistent session state restoration across restarts.

---

## Phase 4: Desktop Integration — MPRIS2 D-Bus (`sd-bus`) & System Tray ("Close to Tray")
- [x] **MPRIS2 D-Bus Service (`src/mpris/`)**:
  - [x] Implement `org.mpris.MediaPlayer2` and `org.mpris.MediaPlayer2.Player` interfaces using `libsystemd` (`sd-bus`).
  - [x] Support remote commands (`Play`, `Pause`, `PlayPause`, `Stop`, `Next`, `Previous`, `Seek`, `SetPosition`, `Raise`, `Quit`) and property broadcasts (`PlaybackStatus`, `Metadata`, `Volume`, `LoopStatus`, `Shuffle`).
  - [x] Verify integration with `playerctl` / D-Bus client round-trip and desktop Wayland media controls.
- [x] **System Tray & Background Minimization ("Close to Tray")**:
  - [x] Add a persistent toggleable setting (`close_to_tray`) in the `[Options]` panel and `Options` top menu (persisted in `player_session` table in `xcmusic.db`).
  - [x] When `close_to_tray` is enabled and `[X]` (or window close request) is triggered, hide the SDL3 Wayland window (`SDL_HideWindow`) while keeping the main loop, `AudioEngine`, DSP worker, AutoDJ engine, and `MPRIS2` D-Bus service alive in the background (throttling UI OpenGL rendering while hidden to save CPU/GPU).
  - [x] Implement System Tray icon (`org.kde.StatusNotifierItem` + `com.canonical.dbusmenu` over `sd-bus`) supporting:
    - **Left-Click / Activate**: Restore and focus the main `xcMusic` window (`SDL_ShowWindow` + `SDL_RaiseWindow`).
    - **Middle-Click / Scroll**: Toggle `Play / Pause` on middle-click and adjust volume ($\pm 5\%$) on scroll wheel.
    - **Right-Click Context Menu**: Display current track status (`Artist - Title`), `Restore / Focus Window`, `Play / Pause`, `Stop`, `Next Track`, `Previous Track`, `AutoDJ Mixing Engine` toggle, and `Quit xcMusic` (full exit).

---

## Phase 4.5: Patch `v0.2.1` — Player Refinements & Polish
- [x] **1. Media Library Track Table & Multi-Level Sorting**:
  - [x] Enable toggleable columns (`[Columns]` popup + column visibility bitmask persisted in `player_session`).
  - [x] Add `disc_num` column to `tracks` table in `xcmusic.db` (with automatic schema migration) and extract `DISCNUMBER` via `TagLib` in `LibraryScanner`.
  - [x] Expose additional sortable columns (`Track #`, `Disc #`, `Title`, `Artist`, `Album`, `Genre`, `Year`, `Rating`, `BPM / Key`, `Bitrate`, `Play Count`, `Length`).
  - [x] Preserve previous sorted order when clicking the next sorting column (`std::stable_sort` / cumulative sort history so sorting by `Track #` then `Disc #` yields tracks ordered by `Track #` within each `Disc #`) + add a `[Reset Sort]` option.
- [x] **2. "About xcMusic" Window & Project Licensing**:
  - [x] Centralize version constant (`XCMUSIC_VERSION_STRING = "v0.2.1"`) and display it in the `About xcMusic` window and title/MPRIS metadata.
  - [x] Add an acknowledgements list for external libraries (`SDL3`, `Dear ImGui`, `miniaudio`, `SQLite3`, `TagLib`, `libvorbis`/`libogg`, `opusfile`, `libFLAC`, `FreeType2`, `RubberBand`, `FFTW3`, `xxHash`, `systemd sd-bus`, `stb_image`) with clickable links (`SDL_OpenURL`) to their repositories.
  - [x] Add `LICENSE.md` (**GNU AGPLv3**, `AGPL-3.0-or-later`) in the project root and include license details in the `About xcMusic` modal.
- [x] **3. Help Dropdown — Keyboard Shortcuts Window**:
  - [x] Add `"Keyboard Shortcuts..."` to the `Help` top-bar dropdown menu opening a dedicated window listing all keyboard and mouse shortcuts.
- [x] **4. Track Decoder & Format Probing**:
  - [x] Remove the procedural synthesized audio fallback (`SynthDemo`) when an incompatible or unreadable file is passed; reject unplayable files during library scanning and show a clear user notification/status message when playback fails.
  - [x] Validate audio files by magic signature / header bytes (`ID3` / MPEG sync, `fLaC`, `RIFF....WAVE`, `OggS` + `vorbis` vs `OpusHead`, `FORM....AIFF`) rather than relying solely on file extension.
  - [x] Refactor `TrackDecoder` into a modular codec-probing backend architecture (`ICodecBackend`) for easy addition of future codecs.
- [x] **5. MPRIS2 D-Bus Album Cover**:
  - [x] Export/cache current track's album cover (`file://...`) and include `mpris:artUrl` in the `org.mpris.MediaPlayer2.Player` `Metadata` dictionary.
- [x] **6. Playback Engine Refinements**:
  - [x] Add smooth micro fade-in / fade-out ($\approx 22\text{ ms}$ S-curve gain ramp) on `Play`, `Pause`, and `Stop` transitions in `AudioEngine`.
  - [x] Implement Shuffle playback history so `Prev` replays previously visited shuffled tracks in exact reverse order and `Next` advances cleanly.
  - [x] Implement deferred seeking on the Seek Bar (`##SeekBar`): continue normal audio playback while dragging the slider (updating only the Digital Clock preview position) and commit the seek only on mouse release (`ImGui::IsItemDeactivatedAfterEdit()`).
- [x] **7. UI Scaling & Top Deck Proportions**:
  - [x] Implement proper DPI / resolution scaling (`SDL_GetWindowDisplayScale` / resolution-aware UI scale factor persisted in `player_session`) so fonts and panel dimensions scale cleanly beyond `1080p` (`1440p`, `4K`, HiDPI Wayland fractional scale).
  - [x] Widen Top Deck Column 2D (`Album Art & Now Playing Info`) leftward (`+100px` base width, `300px` $\rightarrow$ `400px`), shrinking Column 2B (`Spectrum Analyzer & Track Marquee`) to give Now Playing metadata more breathing room.

---

## Phase 5: AutoDJ Offline MIR Indexer & Graph Pathfinder
- [x] **Milestone 5.1 — Offline MIR Indexer (`src/autodj/indexer`)**:
  - [x] $44.1\text{ kHz}$ float PCM resampler + Hann-windowed STFT ($N=2048, H=512$) via `fftw3f`.
  - [x] Sub-band log-spectral flux ODF, autocorrelation tempo estimator ($65\text{–}185\text{ BPM}$), Ellis DP beat tracker, and 4-phase downbeat alignment.
  - [x] Beat-synchronous Chroma + MFCC feature extraction, Self-Similarity Matrix (SSM), and Foote's $64\times 64$ checkerboard novelty cue detector (`SEC_INTRO`, `SEC_BODY`, `SEC_DROP`, `SEC_OUTRO`).
  - [x] Classical Mid/Side + Wiener entropy Vocal Activity Detector (`vocal_activity` $\in [0,1]$).
  - [x] Krumhansl-Kessler 24-key harmonic profiler mapped to Camelot wheel (`0..23`).
  - [x] Persist results to `autodj_analysis` and `autodj_cues` at $\ge 20\times$ real-time per core.
- [x] **Milestone 5.2 — Graph Pathfinder (`src/autodj/planner`)**:
  - [x] Pairwise cue transition cost function ($d_{\text{bpm}}, d_{\text{key}}, d_{\text{voc}}, d_{\text{timbre}}, d_{\text{energy}}$ with 10-track sinusoidal energy arc).
  - [x] Session Tabu set ($90\%$ saturation FIFO eviction) and Artist ($K_a=4$) / Album ($K_b=3$) cooldown ring buffers.
  - [x] Depth-3, Width-8 Lookahead Beam Search with dead-end penalty and Boltzmann soft-min selection ($\tau = 0.12$).

---

## Phase 6 (`v0.3.0`): AutoDJ Real-Time Dual-Deck Mixing Engine
- [x] Implement per-deck 3-Band Linkwitz-Riley (LR4, $24\text{ dB/oct}$ at $200\text{ Hz}$ and $3500\text{ Hz}$) crossover filters.
- [x] Integrate `librubberband` real-time time-stretcher and pitch-shifter synced to master fractional beat clock.
- [x] Implement click-free Beat-Looper ($5\text{ ms}$ raised-cosine splice) and beat-synced Dub Echo Freeze-Out delay + sweeping HPF.
- [x] Implement automated transition templates (`T1: Phrase Blend + Bass Swap`, `T2: Intro Beat-Loop Roll-In`, `T3: Harmonic Pitch Bridge`, `T4: Dub Echo Freeze-Out`).
- [x] Wire live Dual-Deck telemetry, beat-grid visualizer, and Beam Search preview into the `[AutoDJ]` workspace tab.
- [x] **Release `v0.3.0` Checkpoint**: Bump `version.hpp` to `v0.3.0`, verify clean build + `--verify-init`, and merge `develop` $\rightarrow$ `main`.

---

## Phase 7 (`v0.4.0`): Extended Metadata Engine, Local Media Querying & Tag Editor
- [x] **1. Unified SQLite Schema, Tag Extraction & Metadata Overrides (`src/db/database.*`, `src/db/library_scanner.*`)**:
  - [x] Extend `tracks` table (via `ALTER TABLE` migrations) with `album_artist`, `composer`, `publisher`, `comment`, `codec_type`, `album_gain_db`, `track_gain_db`, `tag_bpm` (explicit tag/edited BPM), `date_added` (preserved across rescans), and `last_updated_at`.
  - [x] Extract extended tags via `TagLib::PropertyMap` (`ALBUMARTIST`, `COMPOSER`, `PUBLISHER`/`LABEL`/`ORGANIZATION`, `COMMENT`, `BPM`, `INITIALKEY`/`KEY`, `REPLAYGAIN_*` / `R128_*`) and determine `codec_type` from magic-byte probing.
  - [x] Implement authoritative BPM precedence: when a track carries a populated `BPM` tag (`tag_bpm`), prefer it over MIR-estimated `nominal_bpm` for display/AutoDJ (and optionally calibrate/constrain MIR tempo estimation with it).
  - [x] Add a DB metadata override layer (`track_metadata_overrides` table or per-field override bitmask) for tracked library files so database-only metadata edits take priority globally across the player (Media Library, Top Deck, Marquee, Queue, MPRIS2) and are preserved across folder rescans.
- [x] **2. Playback ReplayGain Normalization (`src/audio/audio_engine.*`)**:
  - [x] Wire the existing `[Options]` `ReplayGain` toggle (`replaygain_enabled`) in `AudioEngine` so tracked `track_gain_db` / `album_gain_db` values actively adjust playback gain cleanly.
- [x] **3. Tabbed Metadata Editor Modal (`src/ui/`)**:
  - [x] Build a multi-tab Metadata Editor modal (`Basic Tags`, `Credits & DJ / ReplayGain`, `File Properties & Artwork`) accessible from Queue `Misc -> File info...` and the track right-click context menu.
  - [x] Support three save modes: **Save to Database** (enabled **exclusively for tracked library files** and disabled for untracked/external queue items), **Write to File** (writes tags permanently via `TagLib::FileRef::save()`, updates `mtime`/`file_size` and active stream/UI/MPRIS2 state), and **Save Both** (tracked files only).
  - [x] Add an explicit Metadata Editor action to **Copy MIR `nominal_bpm` to `BPM` Tag** when a file lacks a populated `BPM` tag, plus single-track and batch multi-track editing with read-only permission error handling.
- [x] **4. Local Media Tables, Column Customization & Focused Query Search (`src/ui/app_window.cpp`, `src/ui/ui_state.*`)**:
  - [x] Upgrade `Artists` and `Albums` filter panes to sortable, reorderable multi-column `ImGuiTable`s (`"All Artists"` / `"All Albums"` pinned at top):
    - `Artists`: `Artist`, `Albums` (count), `Tracks` (count), `Size`, `Length` (`MM:SS` format).
    - `Albums`: `Album`, `Year`, `Tracks` (count), `Album Gain`, `Size`, `Length`.
  - [x] Expand Track Table columns to support all 27+ metadata/file attributes (`Artist`, `Album`, `Track #`, `Disc`, `Title`, `Length`, `Genre`, `Rating`, `Play Count`, `Played Last`, `Year`, `Filename`, `Last Updated`, `File Time`, `Comment`, `File Size`, `Bitrate`, `Type`, `Album Artist`, `File Path`, `Album Gain`, `Track Gain`, `Publisher`, `Composer`, `Extension`, `BPM`, `Date Added`, plus `#` and `Key`), upgrading `table_column_mask` from `uint32_t` to `uint64_t`.
  - [x] Enable live column dragging/swapping (`ImGuiTableFlags_Reorderable`) with persistent column order and widths in `player_session`; remove the `[Columns]` toolbar button and open a right-click column-customization menu on any column header across all three tables (`Artists`, `Albums`, `Tracks`).
  - [x] Update Local Media Track Table double-click to enqueue all currently filtered tracks visible in the table and jump immediately to playing the double-clicked track.
  - [x] Upgrade the Local Media search bar with a focused structured query engine supporting field filters such as `?artist="<name>"`, `?album="<name>"` (plus additional metadata fields like `?title="..."`, `?genre="..."`, `?year="..."`, `?composer="..."`, `?bpm="..."`), combinable with `&` (`?artist="<name>"&album="<name>"`), evaluated left-to-right with case-insensitive exact field matching alongside standard free-text search.
  - [x] **Release `v0.4.0` Checkpoint**: Bump `version.hpp` to `v0.4.0`, verify clean build + `--verify-init`, and merge `develop` $\rightarrow$ `main`.

---

## Phase 8 (`v0.5.0`): Active Queue Expansion, Unified Track Context Menus & Marquee Fix
- [x] **1. Multi-Selection, Persistent Untracked Queue Items & Cached Active Playback (`src/ui/ui_state.*`, `src/db/database.*`)**:
  - [x] Implement `Ctrl+Click` / `Shift+Click` multi-selection for both the **Active Queue** (`selected_queue_mask`) and **Media Library Track Table** (`selected_library_mask`).
  - [x] Support untracked / ephemeral queue items (`in_library = false`) for files/folders added outside `watched_folders`: never inserted into `xcmusic.db` `tracks`, strictly disallowed from AutoDJ mix pools and DB-only metadata writes, and persisted across restarts in `session_queue` **by `filepath` only** (lazily parsing metadata in-player on startup/load).
  - [x] Keep an active playing/paused track **cached** in the player if removed from the queue (via `Clear Playlist`, `Remove Selected`, or `Crop Selection`) so playback continues cleanly until EOF before stopping.
  - [x] Keep `active_queue_pos` and selection masks synchronized across queue insertions, removals, cropping, deduplication, and sorting.
- [x] **2. Active Queue Action Bar Expansion (`src/ui/app_window.cpp`)**:
  - [x] **`+ Add` Dropdown**: `Add File(s)...` and `Add Directory...` using native Wayland/portal dialogs (`SDL_ShowOpenFileDialog` / `SDL_ShowOpenFolderDialog`) independent of Media Library, enforcing tracked-path DB & AutoDJ exclusion rules.
  - [x] **`- Rem` Dropdown**: `Remove Selected` (also `Delete` key when Queue is focused), `Crop Selection`, `Clear Playlist`, `Remove Missing Items`, and `Remove Duplicate Entries`.
  - [x] **`Sel` Dropdown**: `Select All` (also `Ctrl+A` when Queue is focused), `Select None`, and `Invert Selection` (also `Ctrl+I` when Queue is focused).
  - [x] **`Misc` Dropdown (Two Hover Submenus)**:
    - *File Info & Path*: `File info...` (opens Metadata Editor) and `Change Entry Path...` (modal showing current path + new path input; updates **only the local active queue entry** without writing to the DB, reloading displayed metadata if pointed to a new track).
    - *Sort Queue*: `Sort by Title`, `Sort by Filename`, `Sort by Path and Filename`, plus `Reverse List` and `Randomize List`.
- [x] **3. Unified Track Right-Click Context Menu (`src/ui/app_window.cpp`)**:
  - [x] Implement a shared, separator-grouped right-click context menu across Local Media, Active Queue, Playlists, and History:
    - *Playback*: `Play` (replaces active queue with selection and plays from first entry), plus `Jump to File` when opened in Queue.
    - *Queue & Library*: `Enqueue` / `Add to Playlist` / `Send to AutoDJ Deck B` (disabled for untracked items) / `Remove from Library` (Local Media — deletes from DB only); `Remove Selection` / `Crop Selection` (Queue).
    - *Metadata*: `Set Rating` (`0..5` stars, respecting tracked-DB rules) and `File Info...` (Metadata Editor).
    - *Discovery & System*: `Search Artist` and `Search Album` (populates focused `?artist="..."` / `?album="..."` query in Local Media and switches to Local Media tab), plus `Explore Item Folder` (opens default file manager at track location via `org.freedesktop.FileManager1` / `SDL_OpenURL`).
- [x] **4. Top Deck Scrolling Marquee Fix (`src/ui/app_window.cpp`)**:
  - [x] Fix scrolling track title marquee in `render_top_deck_center` so titles travel cleanly across the full marquee box width (and wrap/tile seamlessly when shorter than the container) without popping into existence inside empty space.
- [x] **Release `v0.5.0` Checkpoint**: Bump `version.hpp` to `v0.5.0`, verify clean build + `--verify-init`, and merge `develop` $\rightarrow$ `main`.

---

## Phase 9 (`v0.6.0`): AutoDJ UI/UX Redesign, Pool Integrity & Music Squares Search Bias
- [x] **1. Mix Pool Integrity & Subset MIR Readiness Gate (`src/autodj/planner.*`, `src/db/database.cpp`, `src/ui/ui_state.*`)**:
  - [x] Fix `rebuild_autodj_planner_pool()` so `Current Queue` and `Active Filter View` with `< 2` tracks never fall back silently to `Entire Library`; resync the pool immediately on session restore, queue edits, filter changes, and external/MPRIS AutoDJ toggles.
  - [x] Strictly exclude untracked tracks and unanalyzed/outdated tracks from AutoDJ pools, removing synthetic fallback cue usage in live playback.
  - [x] Stop forcing automatic MIR re-analysis on `mir_version` bumps or library scans; track per-track `mir_version` freshness and allow AutoDJ enablement whenever **all tracks in the currently selected Mix Pool subset** are analyzed and up-to-date (`>= 2` valid tracked tracks), blocking enablement otherwise (in UI, `Options` menu, and MPRIS2/Tray) until `[Analyze MIR]` completes for that pool.
- [x] **2. Extended Classical MIR Features & Waveform Extraction (`src/autodj/indexer.*`, `src/db/database.*`)**:
  - [x] Extract and persist a compact normalized multi-band RMS/energy waveform envelope (`waveform_blob` in `autodj_analysis`) during MIR indexing.
  - [x] Extract and persist additional Zero-ML acoustic/harmonic descriptors needed for fuzzy biased search (continuous `arousal` / `valence` coordinates derived from loudness, rhythmic onset density, `tag_bpm`/`nominal_bpm`, spectral centroid/brightness, spectral contrast, and Krumhansl major-vs-minor correlation margin — with no hard clustering or discrete buckets formed during preprocessing).
- [x] **3. Autonomous AutoDJ Interface Overhaul (`src/ui/app_window.cpp`)**:
  - [x] Remove `[Trigger Transition Now]`, `T1`–`T4` transition template radio buttons, and the interactive crossfade progress slider (`set_autodj_manual_override` UI controls).
  - [x] Replace the placeholder sine-wave graphic in Deck A / Deck B cue timelines with the true MIR-extracted audio energy waveform aligned to beat-grid ticks, cue points, active phrase windows, `T2` loop region, and live playhead.
  - [x] Visualize live **BPM Multiplier / Pitch Glide** and per-deck **3-Band LR4 Crossover Gains (`Low`, `Mid`, `High`)** as unmodifiable visual sliders/faders instead of raw telemetry strings.
  - [x] Remove internal Beam Search parameters/jargon (`D=3, W=8, tau=0.12`, `Tabu`, `Arc t=`, `J_edge`, `v0..v3`) and present **Upcoming & Candidate Tracks** in a clean musical table (Artist/Title, BPM, Camelot match, Transition style, Energy/Mood).
- [x] **4. Music Squares Planner Replacement (`src/autodj/planner.*`, `src/ui/app_window.cpp`)**:
  - [x] Replace the unguided 10-track sinusoidal energy-arc model (`E_target(t)`) in `AutoDjPlanner` with a **Music Squares** 2D bias model (`Exciting` $\leftrightarrow$ `Calm` vertical axis, `Passionate` $\leftrightarrow$ `Joyful` horizontal axis).
  - [x] Treat the selected Music Square position as a fuzzy **absolute target zone** across the pool (never relative to the current track, avoiding premature pool exhaustion).
  - [x] Add a **Bias Sharpness** slider (analogous to Gaussian kernel $\gamma$) controlling how sharply tracks outside the selected zone are penalized relative to harmonic/BPM compatibility.
- [x] **Release `v0.6.0` Checkpoint**: Bump `version.hpp` to `v0.6.0`, verify clean build + `--verify-init`, and merge `develop` $\rightarrow$ `main`.

---

## Phase 10 (`v0.6.1`): Visualization Studio Expansion & Windows 7 Aero Glass Theme
- [x] **1. Mode Cleanup & Stereo/Beat DSP Tap (`src/dsp/fft_analyzer.*`, `src/ui/ui_state.*`, `src/ui/theme.cpp`)**:
  - [x] Remove the `Combined (Spectrum + Oscilloscope)` (`MiniVisMode::Both`) option from Top Deck and `[Visualizations]`.
  - [x] Decouple Top Deck mini-visualizer modes (`MiniVisMode`) from `[Visualizations]` studio modes (`FullVisMode`) and extend `FftAnalyzer` to expose real stereo Left/Right scope buffers (`scope_left[256]`, `scope_right[256]`) and sub-band beat/onset energy telemetry.
- [x] **2. New Classical DSP Visualizations (`src/ui/app_window.cpp`, `src/ui/theme.cpp`)**:
  - [x] **Circular Beat Visualizer**: Radial 64-band FFT ring pulsing dynamically on bass/beat transients and optional AutoDJ beat phase.
  - [x] **Stereo Vectorscope (Goniometer)**: Real-time Lissajous `(L - R, L + R)` phase/stereo-width scope using stereo PCM from `FftAnalyzer`.
  - [x] **Scrolling Waterfall Spectrogram**: Time-frequency heatmap rolling buffer across the 64 logarithmic FFT bands.
  - [x] **Dual Stereo VU / Peak Meter + Phase Correlation Bar**: Classic segmented stereo level meters with peak hold and `[-1, +1]` phase correlation indicator.
- [x] **3. Windows 7 Aero Glass Theme (`src/ui/app_window.cpp`, `src/ui/theme.*`, `src/ui/ui_state.*`)**:
  - [x] Enable true translucent Wayland/OpenGL framebuffer compositing (`SDL_WINDOW_TRANSPARENT`, `SDL_GL_ALPHA_SIZE = 8`, premultiplied-alpha `glClearColor` + opaque fallback when non-Aero themes are active) so desktop/background windows show cleanly behind glass surfaces.
  - [x] Integrate optional Wayland compositor backdrop blur (`ext_background_effect_v1` / `org_kde_kwin_blur` via `SDL_PROP_WINDOW_WAYLAND_*` pointers when advertised by the compositor), plus an OpenGL 3.3 Core in-app frosted-glass blur / specular sheen pass (`Kawase` blur FBO for internal glass panes/popups) so glass surfaces remain cohesive on compositors without native client-blur protocols.
  - [x] Add `ThemeId::Windows7Aero` (`5. Windows 7 Aero (Glass)` in `[Themes]` with glass tint/opacity tuning) featuring Aero double-bevel glass rims (`1px` bright inner highlight + `1px` dark outer rim), diagonal specular light streaks, glossy pill buttons/headers, and soft text-halo legibility over bright or dark wallpapers.
- [x] **Release `v0.6.1` Checkpoint**: Bump `version.hpp` to `v0.6.1`, verify clean build + `--verify-init`, and merge `develop` $\rightarrow$ `main`.

---

## Phase 11 (`v0.6.2`): AutoDJ Music Squares Refinement & Playback Continuity
- [x] **1. Music Squares Ergonomics, Performance & Progressive Waypoint Pathfinding (`src/autodj/planner.*`, `src/ui/ui_state.*`, `src/ui/app_window.cpp`, `src/db/database.*`)**:
  - [x] Fix **Bias Sharpness** slider jittering during dragging and decouple interactive UI drag updates from expensive Beam Search recomputations.
  - [x] Add an explicit **Music Squares On/Off toggle** button (persisted in `player_session`) clearly distinguishing neutral harmonic/BPM mixing (`Off`) from mood-guided selection (`On`).
  - [x] Eliminate main-thread CPU load spikes while dragging the target circle across the Music Square by debouncing/deferring planner recomputation until drag release (or throttled background planning) while keeping the visual Gaussian halo responsive at full frame rate.
  - [x] Implement **Progressive Waypoint Pathfinding** when Music Squares is `On`: smoothly step intermediate lookahead mood waypoints from the currently playing track's `(valence, arousal)` toward the selected target circle over ~2–4 transitions, then hover/orbit continuously inside the focused zone once reached without prematurely exhausting the pool.
- [x] **2. AutoDJ Out-Cue Skip on Next Track (`src/audio/audio_engine.*`, `src/autodj/mixer.*`, `src/ui/ui_state.*`)**:
  - [x] When AutoDJ is enabled and `Next` is invoked (Top Deck button, `N` / `Ctrl+Right`, or MPRIS2/Tray `Next`), seek Deck A cleanly to just before the scheduled `out_cue` (or arm/trigger the planned `T1`–`T4` transition into Deck B) instead of performing a hard cut.
- [x] **3. Sample-Accurate Gapless Playback & Standard Queue Crossfade (`src/audio/audio_engine.*`, `src/ui/ui_state.*`, `src/db/database.*`, `src/ui/app_window.cpp`)**:
  - [x] Audit and fix end-of-track playback stalls where playback stops after the active track despite remaining tracks in the Active Queue (eliminate `track_finished_` / `playing_` / `target_playing_` race conditions).
  - [x] Implement true **sample-accurate Gapless Playback** in `AudioEngine` when `gapless_playback` is enabled outside AutoDJ: pre-buffer the next queue track on Deck B before Deck A reaches EOF and seamlessly splice remaining block frames from Deck B with zero silence gap and automatic Deck B $\rightarrow$ Deck A promotion.
  - [x] Add a user-configurable **Queue Crossfade** setting (`0`–`12` seconds in `[Options]`, persisted in `player_session`, active exclusively outside AutoDJ mode) applying smooth equal-power Deck A $\rightarrow$ Deck B crossfading across track boundaries.
- [x] **Release `v0.6.2` Checkpoint**: Bump `version.hpp` to `v0.6.2`, verify clean build + `--verify-init`, and merge `develop` $\rightarrow$ `main`.

---

## Phase 12 (`v0.7.0`): UI Modularization, Complete Dropdown Alignment & External Custom Theme Engine
- [x] **1. Complete Parent-Aligned Dropdown & Subdropdown Menus (`src/ui/widgets/`, `src/ui/app_window.cpp`)**:
  - [x] Introduce a unified parent-anchored popup placement helper so **every** dropdown and subdropdown menu across the application (`EQ Presets`, Active Queue `+Add`, `-Rem`, `Sel`, `Misc`, `List Opts`, top-bar menus, and all nested submenus) opens flush-aligned with its parent button or menu item, flipping upward or leftward when viewport space is constrained.
- [x] **2. Toolbar & Top Deck Cleanup (`src/ui/app_window.*`, `src/ui/ui_state.*`)**:
  - [x] Move theme selection (including Aero tint/opacity tuning, `Reload Themes`, and `Open Themes Folder`) into a `View -> Themes` aligned submenu in the top menu bar.
  - [x] Remove `"Color Themes Panel"` from the toolbar `Options` menu and streamline Top Deck Column 2C into two balanced tabs: `[EQ]` and `[Options]`.
- [x] **3. UI Modularization (`src/ui/widgets/`, `src/ui/panels/`, `CMakeLists.txt`)**:
  - [x] Refactor monolithic `src/ui/app_window.cpp` into focused, maintainable C++20 UI modules: shared popup/table widgets (`src/ui/widgets/popup_helpers.*`, `table_helpers.*`) and dedicated panel modules (`title_bar.*`, `top_deck.*`, `media_library_panel.*`, `autodj_panel.*`, `visualizations_panel.*`, `browser_panel.*`, `playlist_queue_panel.*`, `modals.*`).
- [x] **4. External INI-Based Custom Theme Engine & Windows 7 Explorer-Style Aero Glass (`themes/*.theme`, `src/ui/theme_loader.*`, `src/ui/theme.*`, `src/ui/aero_glass.*`)**:
  - [x] Implement a zero-dependency INI `.theme` configuration loader (`[meta]`, `[palette]`, `[metrics]`, `[glass]`, `[chrome]`) preserving all core theme capabilities (palette colors, rounding/spacing metrics, translucent compositing, Wayland compositor blur, Kawase frosted glass sheen, double-bevel rims, glossy headers, diagonal streaks, text halo, and spectrogram color ramps) around the shared window template.
  - [x] Package all 5 built-in themes as `.theme` files under `themes/` (with compiled-in safe defaults) and dynamically load user custom themes from `~/.config/xcMusic/themes/`.
  - [x] Refine **`windows7_aero.theme`** to match **Windows 7 File Explorer**: apply translucent Aero glass strictly to chrome/accents (outer frame, titlebar/menu strip, Top Deck chrome, tab strips, glossy highlights) while using crisp, mostly opaque **Light Explorer content panes** (clean white/ice-gray tables and queue lists with dark ink text and glossy sky-blue selection highlights).
  - [x] Add `Help -> Custom Theme Guide...` modal documenting the `.theme` INI format, search paths, all glass/chrome properties, and a ready-to-edit template example.
- [x] **Release `v0.7.0` Checkpoint**: Bump `version.hpp` to `v0.7.0`, verify clean build + `--verify-init`, and merge `develop` $\rightarrow$ `main`.

---

## Phase 13 (`v0.7.1`): Standards-Compliant ReplayGain 2.0 (EBU R128 / ITU-R BS.1770-4) Scanner
- [x] **1. Classical DSP Loudness & True-Peak Scanner (`src/audio/replaygain_scanner.*`)**:
  - [x] Implement a standalone, zero-ML **ITU-R BS.1770-4 / EBU R128 / ReplayGain 2.0** loudness analyzer completely decoupled from AutoDJ MIR indexing:
    - 2-stage K-weighting biquad filter (high-shelf acoustic head filter + RLB high-pass filter) dynamically parameterized for any audio sample rate.
    - Overlapping `400 ms` momentary loudness blocks (`75%` overlap / `100 ms` hop) with `-70 LKFS` absolute gating and `-10 LU` relative gating referenced to `-18.0 LUFS` (`gain_db = -18.0 - integrated_lufs`).
    - Sample / `4×` oversampled true-peak tracking (`track_peak` / `album_peak`) and true EBU R128 multi-track **Album Loudness** aggregation pooling gated blocks across all album tracks simultaneously.
  - [x] Run loudness calculation on a dedicated cancellable background worker pool with atomic progress counters (`tracks_completed / tracks_total`), completely independent from AutoDJ MIR analysis.
- [x] **2. Metadata Editor Integration (`src/ui/ui_state.*`, `src/ui/panels/modals.*`, `src/db/library_scanner.*`, `src/db/database.*`)**:
  - [x] Add `[Calculate Track Gain]` and `[Calculate Album Gain]` actions (with live progress bar) inside the Metadata Editor `Credits & DJ / ReplayGain` tab for single and multi-track batch selections, populating `Track Gain (dB)` and `Album Gain (dB)` ready for `Save to Database`, `Write to File`, or `Save Both` (honoring all tracked vs untracked file rules).
  - [x] Verify immediate loudness sync in `AudioEngine` and standards-compliant `REPLAYGAIN_TRACK_GAIN` / `REPLAYGAIN_ALBUM_GAIN` (and Opus `R128_*`) tag persistence via TagLib.
- [x] **Release `v0.7.1` Checkpoint**: Bump `version.hpp` to `v0.7.1`, verify clean build + `--verify-init`, and merge `develop` $\rightarrow$ `main`.
