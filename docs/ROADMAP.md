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
- [x] **Patch `v0.7.2` Checkpoint**: Enforce strict per-album EBU R128 grouping & sibling pooling across multi-album and partial-album ReplayGain selections; merge `develop` $\rightarrow$ `main` and tag `v0.7.2`.

---

## Phase 14 (`v0.8.0`): Test Suite Extraction, Core Architecture Hardening & Codebase Optimization
- [x] **1. Modular Test Suite Extraction & Build Hygiene (`tests/`, `CMakeLists.txt`, `src/main.cpp`, `scripts/build.sh`, `AGENTS.md`)**:
  - [x] Split shared application code into an internal static library target (`xcmusic_core`) linked by both `xcMusic` and the test binary so source files compile once.
  - [x] Add CMake option `-DXCMUSIC_BUILD_TESTS=ON|OFF` (default `ON` in `Debug`, `OFF` in `Release`/packaging) building a standalone `xcMusic_tests` executable registered with `CTest`, completely removing verification test code (`run_headless_verification`, `write_test_wav_file`, headless UI verification methods) from the shipped `xcMusic` executable.
  - [x] Decompose the verification suite into focused test modules under `tests/` (`test_main.cpp`, `test_helpers.*`, `test_db_library.cpp`, `test_audio_dsp.cpp`, `test_autodj.cpp`, `test_replaygain.cpp`, `test_ui_themes.cpp`, `test_mpris.cpp`).
  - [x] Slim `src/main.cpp` to a clean application entry point supporting CLI flags (`--portable`, `--db-path <path>`, optional file/folder launch args); move `--diagnose-library` into a dedicated dev/diagnostic target or gated test tool.
  - [x] Remove unused `imgui_demo.cpp` from the `imgui` static target and drop unused `libFLAC` (`flac`) linkage from `CMakeLists.txt` (FLAC decoding is handled internally by `miniaudio` `dr_flac`).
- [x] **2. Audio Engine & Real-Time Thread-Safety Fixes (`src/audio/audio_engine.*`, `src/dsp/dsp_primitives.*`, `src/ui/panels/top_deck.cpp`)**:
  - [x] Wire Top Deck `[Options]` **Audio Backend** (`PipeWire`, `PulseAudio`, `ALSA Direct`) and **Buffer Latency** (`4..40 ms`) into `AudioEngine::start_device()` / live device reconfiguration (configuring `ma_context_init` backend priority and computed `periodSizeInFrames` + dynamic ring-buffer headroom) instead of ignoring persisted settings.
  - [x] Eliminate the UI-thread / DSP-worker data race on `master_eq_` by synchronizing EQ enable, preamp, and 10-band gains via lock-free atomic parameters / versioned snapshot applied cleanly at DSP block boundaries.
  - [x] Fix `xcm_spsc_clear(&master_ring_)` SPSC ownership violation (currently writing `read_pos` from non-consumer threads while the `miniaudio` RT callback pops) by switching to an atomic `flush_requested_` flag drained safely on the consumer side; remove unused duplicate `deck_a_xo_` / `deck_b_xo_` instances from `AudioEngine`.
- [x] **3. UI State Modularization, Dirty Session Persistence & Non-Blocking I/O (`src/ui/`, `src/db/database.*`, `src/ui/theme.cpp`)**:
  - [x] Refactor the ~5,000-line `src/ui/ui_state.cpp` into cohesive modules (`ui_state_core.cpp`, `ui_state_search.cpp`, `ui_state_queue.cpp`, `ui_state_metadata.cpp`, `ui_state_autodj.cpp`, `ui_state_session.cpp`).
  - [x] Track separate `session_dirty_` and `queue_dirty_` flags so periodic autosave never runs unconditional `DELETE FROM session_queue` + full queue re-INSERTs every 5 seconds while idle or unchanged.
  - [x] Offload synchronous main-thread disk/compute stalls — cover art extraction (`extract_cover_art_rgba`), AutoDJ Beam Search planning, and Deck B / standard next-track preloading — onto background worker tasks so UI rendering remains hitch-free.
  - [x] Resolve the default database path to `$XDG_DATA_HOME/xcMusic/xcmusic.db` (`~/.local/share/xcMusic/xcmusic.db`) with safe legacy `./xcmusic.db` migration and explicit `--portable` mode (storing `xcmusic.db` alongside the executable).
  - [x] Replace Fedora-hardcoded `/usr/share/fonts/...` paths in `configure_multilingual_fonts()` with distro-agnostic font discovery (`fontconfig` / multi-distro fallback paths + optional bundled permissive monospace font in `assets/fonts/`).
- [x] **Release `v0.8.0` Checkpoint**: Bump `version.hpp` to `v0.8.0`, update `AGENTS.md` build/test instructions for `ctest` / `xcMusic_tests`, verify clean `Debug` (all `ctest` tests passing) and `Release` (`XCMUSIC_BUILD_TESTS=OFF`) builds, merge `develop` $\rightarrow$ `main`, and tag `v0.8.0`.

---

## Phase 15 (`v0.8.1`): Relational Numeric Search & High-Resolution Album Art Viewer
- [x] **1. Relational Numerical Search Engine (`src/ui/ui_state_search.cpp`, `src/ui/panels/modals.cpp`, `tests/test_db_library.cpp`)**:
  - [x] Extend `ParsedSearchQuery` and `UiState::parse_search_query` / `matches_search_query` with relational comparison operators (`=`, `<`, `<=`, `>`, `>=`), accepting both operator-after-equals (`?year=<2017`, `?bpm=>=124`, `?rating=>3`) and direct operator forms (`?year<2017`, `?year<=2016`, `?bpm>=124`) with optional quoting.
  - [x] Enable relational filtering across **all numerical track attributes**: `year` / `date`, `track` / `tracknum` / `tracknumber`, `disc` / `discnum` / `discnumber`, `rating`, `bpm`, plus newly exposed `length` / `duration` (seconds or `MM:SS`), `bitrate` (kbps), `playcount` / `plays`, `filesize` / `size` (bytes or `KB`/`MB`), `samplerate` (Hz), `trackgain` / `track_gain` (dB), and `albumgain` / `album_gain` (dB).
  - [x] Exclude unset/missing numeric values (`0` for `year`/`track`/`disc`/`bpm`/`bitrate`/`samplerate` or absent ReplayGain) from `<` / `<=` comparisons so queries such as `?year=<2017` never match untagged tracks.
  - [x] Verify `&` chaining for compound numeric ranges (e.g., `?year=>=2010&year=<2020&bpm>=120&bpm<=132&rating>=4`) and update `Help -> Search Query Reference...` with relational syntax, supported fields, units, and examples.
- [x] **2. Click-to-Enlarge High-Resolution Album Art Viewer (`src/db/library_scanner.*`, `src/ui/panels/top_deck.cpp`, `src/ui/panels/modals.cpp`, `src/ui/app_window.*`)**:
  - [x] Upgrade `decode_rgba_and_downsample` from nearest-neighbor `256×256` to quality area/bilinear resampling, and provide a high-resolution decode path (up to native / `1600×1600` max dimension) for the full-size artwork viewer texture.
  - [x] Make the Top Deck playing track's `135×135` Album Art box clickable (with hover highlight/tooltip) to open a centered **Album Art Viewer** modal displaying the enlarged artwork preserving aspect ratio, track/album/artist caption, original resolution (`W × H px`), and artwork source (`Embedded` vs `Folder`), closable via click-outside, `Esc`, or `[Close]`.
  - [x] Reuse the same click-to-enlarge viewer trigger on the Metadata Editor `File Properties & Artwork` cover preview when cover art is available.
- [x] **Release `v0.8.1` Checkpoint**: Add unit tests for all relational operators, unit suffixes, unset-value exclusion, and headless Album Art Viewer modal rendering; bump `version.hpp` to `v0.8.1`, merge `develop` $\rightarrow$ `main`, and tag `v0.8.1`.

---

## Phase 16 (`v0.9.0`): Expanded Classical DSP AutoDJ Transition Engine (`T5`–`T10`)
- [x] **1. MIR v5 Stereo-Width & Percussive-Density Features (`src/autodj/autodj_types.h`, `src/autodj/indexer.*`, `src/db/database.*`)**:
  - [x] Bump `kCurrentMirVersion` from `4` to `5` while preserving Phase 9's non-forcing upgrade policy (`v4` tracks remain playable with `T1`–`T4` + `T6`–`T8`; `[Analyze MIR]` upgrades selected Mix Pool tracks to `v5`).
  - [x] Extract and persist per-cue `side_mid_ratio` ($\text{RMS}(S)/\text{RMS}(M)$ stereo width ratio) and `onset_density` (normalized percussive/transient density in `[0, 1]`) in `CuePoint` and `autodj_cues` (with automatic `ALTER TABLE` migration and safe defaults).
- [x] **2. New Classical DSP Transition Primitives (`src/dsp/dsp_primitives.*`, `src/autodj/mixer.*`)**:
  - [x] **Mid-Side Matrix & Mid HPF (`xcm_ms_carve_t`)**: Stereo $L/R \leftrightarrow M/S$ matrix with sweeping high-pass filter on the Mid channel and independent Mid/Side gain envelopes.
  - [x] **Schroeder / Freeverb Stereo Reverb & Stereo Widener (`xcm_freeverb_t`)**: Deterministic stereo reverb (parallel comb + series allpass banks, `3–5 s` tunable decay) paired with a sweeping resonant HPF (`20 Hz -> 2 kHz`) and stereo width ramp.
  - [x] **Variable-Rate 4-Point Hermite Resampling Buffer Reader**: Captures a `0.5–1.5 s` Deck A transition buffer for smooth variable-rate deceleration (`1.0x -> 0.0x` + LPF sweep) and reverse spin (`-1.0x -> -4.0x` + rapid fade-out).
  - [x] **Windowed Micro-Loop Riser Engine**: Zero-crossing-snapped 1-beat slice with `2–5 ms` Hann crossfade window, exponential loop-length halving (`1 -> 1/2 -> 1/4 -> 1/8 -> 1/16` beat), subtle pitch-rise (`+1..+4` semitones), and HPF sweep.
  - [x] **Sidechain Transient Envelope Follower & VCA Gate (`xcm_transient_gate_t`)**: `1–4 kHz` band-pass filter + fast-attack/release envelope follower on Deck A ducking Deck A and gating Deck B rhythmically on percussive hits.
- [x] **3. Transition Strategy Refinement & `T5`–`T10` Templates (`src/autodj/autodj_types.h`, `src/autodj/mixer.*`)**:
  - [x] Refine **`T1` (`Phrase Blend + Bass Swap`)** with sharper phrase-downbeat low-end hand-off (incoming low band muted prior to exact downbeat swap).
  - [x] Implement **`T5`: Mid-Side (M/S) Center-Channel Carving** (`TRANS_T5_MS_CENTER_CARVE`) for vocal Track A outro $\rightarrow$ wide-stereo Track B intro.
  - [x] Implement **`T6`: Wash-Out / Reverb-Tail Drop** (`TRANS_T6_WASHOUT_REVERB_DROP`) for large BPM deltas (`> 6%`) or high-impact Track B downbeat intros.
  - [x] Implement **`T7`: Vinyl Brake Cut** (`TRANS_T7_VINYL_BRAKE_CUT`) for dramatic tempo/genre shifts (`> 10%`) via quadratic turntable deceleration (`1.0x -> 0.0x`).
  - [x] Implement **`T8`: Backspin Cut** (`TRANS_T8_BACKSPIN_CUT`) for high-energy peak-to-drop cuts via reverse spin acceleration (`-1.0x -> -4.0x`) straight into Track B's first kick.
  - [x] Implement **`T9`: Micro-Loop Buildup ("Riser" Roll)** (`TRANS_T9_MICRO_LOOP_RISER`) for percussive Track A outros $\rightarrow$ strong Track B drops with short intros.
  - [x] Implement **`T10`: Transient-Gated Crossfade ("Rhythmic Chop")** (`TRANS_T10_TRANSIENT_CHOP`) for tight BPM matches (`0–3%`) with high rhythmic contrast between minimal Track A and busy Track B.
- [x] **4. Expanded Decision Matrix, Arousal/FX Gating & `[AutoDJ]` UI (`src/autodj/planner.*`, `src/ui/panels/autodj_panel.cpp`, `src/db/database.*`)**:
  - [x] Upgrade `AutoDjPlanner::evaluate_cue_pair` decision matrix to choose deterministically across `T1`–`T10` using BPM delta, Camelot distance, vocal activity, `side_mid_ratio`, `onset_density`, section roles, and track arousal.
  - [x] Automatically gate high-energy FX transitions (`T7`, `T8`, `T9`, `T10`) by track energy/arousal so calm/ambient sets stay smooth, and add a persisted **"Allow FX Transitions"** toggle (`autodj_allow_fx_transitions` in `player_session`) in the `[AutoDJ]` panel.
  - [x] Display clean musical template labels and live DSP activity indicators (Reverb Wash, M/S Carve, Brake/Backspin speed, Micro-Loop subdivision `1/1..1/16`, Transient Gate level) in `[AutoDJ]`.
- [x] **Release `v0.9.0` Checkpoint**: Add comprehensive DSP & planner verification tests for `T5`–`T10`, MIR `v5` extraction, `v4` compatibility, and FX toggle gating in `tests/test_autodj.cpp`; bump `version.hpp` to `v0.9.0`, merge `develop` $\rightarrow$ `main`, and tag `v0.9.0`.

---

## Phase 17 (`v1.0.0`): Linux Portable Client Packaging & Production Release
- [x] **1. Portable Linux Deployment Script (`scripts/package_linux.sh`, `CMakeLists.txt`, `packaging/`)**:
  - [x] Configure Release install/RPATH rules (`$ORIGIN/lib`, `XCMUSIC_BUILD_TESTS=OFF`) in `CMakeLists.txt`.
  - [x] Implement `scripts/package_linux.sh` to assemble a self-contained `dist/xcMusic-<version>-linux-x86_64.tar.gz` bundle containing:
    - Stripped Release `xcMusic` executable (zero test code).
    - `lib/`: Automated `ldd` collection of non-core runtime shared libraries (`libSDL3`, `libtag`, `librubberband`, `libfftw3f`, `libxxhash`, `libopusfile`, `libopus`, `libvorbisfile`, `libvorbis`, `libogg`, etc.), excluding ABI-bound base/GPU system libraries (`libc`, `libm`, `libGL`, `libEGL`, `libwayland-*`, `libsystemd`, `libdbus-1`).
    - `themes/*.theme`, `assets/` (application icon + optional bundled permissive fallback font), `LICENSE.md`, `xcMusic.desktop` template, `run_xcmusic.sh` portable launcher, and optional `install_desktop.sh` helper.
  - [x] Add automated post-package verification checks inside `package_linux.sh` verifying zero unresolved `ldd` symbols, relative `themes/` discovery outside the repo tree, and clean `--portable` + XDG launch.
- [x] **2. `v1.0.0` Final Polish & Release Checkpoint**:
  - [x] Audit `About xcMusic` acknowledgements (removing unused `libFLAC`), verify zero compiler warnings in Debug & Release, pass full `ctest` suite, verify packaged tarball on a clean directory/environment, bump `version.hpp` to `v1.0.0`, merge `develop` $\rightarrow$ `main`, and tag `v1.0.0`.

---

## Phase 18 (`v1.1.1`): Performance Hardening, Tag-Calibrated MIR, UI/Theme Polish, Build Hygiene & User Manual
- [x] **1. LAN Idle CPU Optimization & Resource Audit (`src/net/`, `src/db/`, `src/audio/`, `src/ui/`)**:
  - [x] Eliminate per-frame and 3-second full-table `count_shared_local_tracks()` SQLite scans (`SELECT filepath FROM tracks` + UTF-16 path normalization) and per-frame `GetAdaptersAddresses()` / `getifaddrs()` NIC enumeration by caching shared-track counts (invalidated on library/folder changes) and throttling interface snapshots (`15 s` TTL).
  - [x] Fix `HttpsServer::worker_threads` thread reaping (`WorkerSlot` atomic completion tracking reaped on accept loop & shutdown so completed `/ping` and streaming threads release OS handles/stacks promptly).
  - [x] Reduce idle LAN background CPU wakeups on Windows 7 SP1 and Linux (stop re-running `udp_join_multicast_all_interfaces()` every `3 s`, adapt idle beacon cadence `3 s -> 10 s`, relax steady-state online heartbeat to `15 s`, use `500 ms` TCP accept / `1000 ms` self-wakeable UDP poll with `< 1 ms` loopback `"WAKE"` shutdown, and stabilize concurrent SPSC flush stress tests).
- [x] **2. Tag-Authoritative MIR Extraction & Calibration References (`src/db/library_scanner.*`, `src/db/database.*`, `src/autodj/indexer.*`)**:
  - [x] Expand `LibraryScanner` and `MirIndexer` to honor existing standard non-engine-specific file tags alongside `BPM`/`TBPM` and `REPLAYGAIN_*`/`R128_*` — persisting `tracks.tag_camelot_key` (`INITIALKEY` / `KEY` / `TKEY` parsed across Camelot, OpenKey `1m..12d`, Musical, and Unicode `♯`/`♭` formats) and `tracks.tag_mood` (`MOOD`/`TMOO`).
  - [x] Treat authoritative file tags as ground truth for their corresponding MIR fields and run Two-Pass deterministic reference calibration (`MirCalibrationContext`: library tagged-BPM tempo prior & fold window, Pass A -> Pass B Krumhansl major/minor correlation bias, and ReplayGain LUFS-vs-RMS loudness offset) to improve DSP accuracy on untagged tracks.
- [x] **3. Themes, Light/Aero Visualizer Cohesion, De-Jargoned LAN UI & Interactive HTML Template (`themes/`, `src/ui/`, `_temp/UI_prototype.html`)**:
  - [x] Fix dark/black visualizer canvas backgrounds under light and Explorer Aero themes (`themes/wireframe_light.theme`, `themes/windows7_aero.theme`, `src/ui/theme_loader.cpp`, `src/ui/theme.cpp`, `src/ui/panels/{top_deck,autodj_panel}.cpp`) with light/frosted canvas backgrounds, luminance-aware text/gridlines, light-floor spectrogram ramps, and light VU meter troughs.
  - [x] Simplify wording in `• Shared Libraries` (`src/ui/panels/{media_library_panel,title_bar,modals}.cpp`), replacing protocol/cryptographic jargon with plain everyday labels while moving port/SHA-256/sync diagnostics into tooltips and a collapsible `Advanced Network Settings` drawer.
  - [x] Update `_temp/UI_prototype.html` into a zero-JavaScript pure HTML/CSS interactive template (`<input type="radio">` / `:checked`) where every workspace tab (`Media Library` + 5 sidebar views, `AutoDJ`, `Visualizations` 6 modes, `Browser / File Info`) and Top Deck `[EQ]`/`[Options]` tab opens and mirrors the current production layout.
- [x] **4. Unified Build Directory Layout & Clean Workflow (`scripts/`, `CMakeLists.txt`, `.gitignore`, `AGENTS.md`)**:
  - [x] Consolidate top-level `build/`, `build-release/`, `build-win64/`, and `build-win64-release/` into one unified `build/` root (`build/linux-debug/`, `build/linux-release/`, `build/win64-debug/`, `build/win64-release/`), updating build/packaging scripts, `compile_commands.json` symlink, and `AGENTS.md`.
  - [x] Add clean directives (`scripts/clean.sh` with `--linux`, `--win64`, `--dist`, `--vm`, `--all` + `--clean` / `clean` support in `scripts/build.sh` and `scripts/build_win7.sh`) and stage Linux packaging cleanly in `/tmp`.
- [x] **5. Self-Contained Local HTML User Manual (`docs/manual.html`, `src/ui/app_window.*`, `src/ui/panels/title_bar.cpp`, `CMakeLists.txt`, `scripts/package_*.sh`)**:
  - [x] Write a user-friendly, minimally styled, zero-external-dependency local HTML manual (`docs/manual.html`) documenting every UI panel, shortcut, relational `?` search query, ReplayGain 2.0, AutoDJ `T1`–`T10` & Music Squares, custom `.theme` INI creation, and Local Network Sharing.
  - [x] Bundle `manual.html` inside both portable Linux `.tar.gz` and Windows 7 `.zip` packages and wire `Help -> User Manual (HTML)...` (`Shift+F1`) to open it directly in the system's default web browser (`xdg-open` / `ShellExecuteW`).
- [x] **Release `v1.1.1` Checkpoint**: Verify zero compiler warnings and `7/7` CTest suites passing on Linux & Windows 7 SP1 (confirming baseline idle CPU with LAN sharing enabled), rebuild both portable bundles, bump version to `v1.1.1`, merge `develop` $\rightarrow$ `main`, and tag `v1.1.1`.

---

## Phase 19 (`v1.2.0`): Query Engine Expansion, AutoDJ Peer MIR Fallback & Single-Instance Startup
- [x] **1. Structured Query Engine — Attribute-Scoped OR (`|`), `?mir` Filter & Syntax Docs (`src/ui/ui_state_search.cpp`, `src/ui/ui_state.hpp`, `src/ui/panels/modals.cpp`, `docs/manual.html`, `tests/test_db_library.cpp`)**:
  - [x] Add attribute-scoped OR (`|`) value chaining within a single query clause across both text and numeric fields (e.g., `?artist="Daft Punk"|"Kavinsky"`, `?codec=FLAC|Opus`, `?year=2001|2005`, and per-branch numeric relational ranges such as `?year<1990|>=2020`), while treating `|` inside quoted strings as literal text.
  - [x] Strictly disallow cross-attribute OR expressions (e.g., `?artist="Daft Punk"|year>=2001`): detect unquoted `field=val` / `field<op>val` tokens following `|` and invalidate the clause (matching `0` tracks) while continuing to accept quoted literals containing operators (e.g., `?title="A=B"|"C>D"`).
  - [x] Add the `?mir` query attribute supporting boolean matching (`?mir=true` / `?mir=false` plus aliases `yes`/`no`/`1`/`0`, where `true` matches tracks with playable MIR $\ge$ `v4` including peer MIR fallback) alongside optional granular values combinable with `|` (`v5`, `v4`/`stale`, `failed`, `local`, `peer`, e.g. `?mir=false|stale`).
  - [x] Expand query syntax documentation in `docs/manual.html`, the in-app `Help -> Search Query Reference...` modal, and `docs/ARCHITECTURE.md` with clear grammar rules, examples (`&`, `|`, quoting/escaping, numeric units, unset-value exclusion, `?mir`), and explicit invalid-syntax callouts.
- [x] **2. AutoDJ Dynamic Peer MIR Fallback (`src/ui/ui_state_core.cpp`, `src/ui/ui_state_autodj.cpp`, `src/autodj/planner.cpp`, `src/db/database.*`, `tests/test_autodj.cpp`, `tests/test_lan_mesh.cpp`)**:
  - [x] When a local library track lacks playable local MIR (or only has `v4` while a peer provides `v5`), dynamically fall back at runtime to synced `remote_autodj_analysis` / `remote_autodj_cues` from paired peers matched strictly by identical **`audio_hash`** (guaranteeing millisecond-accurate beat timestamps and cue offsets with zero encoder-delay or intro-padding drift).
  - [x] Prefer online unmuted peers when selecting the fallback source, while remaining usable from cached synced peer MIR in `xcmusic.db` when the peer is offline (since the audio file plays from local disk), with zero blob duplication into local `autodj_analysis` / `autodj_cues`.
  - [x] Unblock AutoDJ Mix Pool readiness immediately for peer-MIR-covered local tracks, skip redundant `[Analyze MIR]` work on local tracks already covered by fresh `v5` peer MIR (while `Force Re-analyze` computes native local MIR), preserve local authoritative `tag_bpm` / `tag_camelot_key` / DB metadata overrides on top of borrowed peer MIR, and expose local vs. peer MIR provenance to `?mir=local` / `?mir=peer`.
- [x] **3. Single-Instance Startup Enforcement & CLI Argument Forwarding (`src/platform/single_instance.*`, `src/main.cpp`, `src/ui/app_window*`, `tests/test_mpris.cpp`)**:
  - [x] Enforce a single running `xcMusic` instance per machine/user via OS-native locking and local IPC (Linux: Unix domain socket + lockfile in `$XDG_RUNTIME_DIR/xcMusic/`; Windows 7+: named `CreateMutexW` + Named Pipe `\\.\pipe\xcMusic_IPC_s<session>_<id>`).
  - [x] When a second instance is launched, restore and focus the existing instance's window (including un-hiding from Close-to-Tray), forward any command-line audio files or folders over IPC to enqueue and play cleanly, and exit `0`; ensure info-only flags (`-h`/`--help`, `-v`/`--version`, `--print-paths`) bypass the instance lock.
- [x] **Release `v1.2.0` Checkpoint**: Add unit & integration tests covering `|` parsing/validation, `?mir` filters, strict `audio_hash` peer MIR fallback (online/offline/override/`[Analyze MIR]` rules), and single-instance lock + IPC forwarding; bump version to `v1.2.0`, rebuild portable bundles, merge `develop` $\rightarrow$ `main`, and tag `v1.2.0`.

---

## Phase 19.5 (`v1.2.1`): Explicit Search Commit / Debounce & Structured Query Error Diagnostics
- [x] **1. Deferred Search Execution (`src/ui/ui_state.hpp`, `src/ui/ui_state_search.cpp`, `src/ui/panels/media_library_panel.cpp`)**:
  - [x] Decouple the editable search input buffer (`search_input`) from the committed active query (`search_query`) so typing does not trigger full-library filter/sort rebuilds on every keystroke (reducing CPU/UI load on large libraries and legacy hardware).
  - [x] Execute search on explicit **`Enter`** or **`[Search]`** button click (highlighted when unsent draft edits exist; `Esc` reverts unsent edits; `[Clear]` and context-menu `Search Artist`/`Search Album` commit immediately).
- [x] **2. Structured Query Syntax Error Reporting (`src/ui/ui_state.hpp`, `src/ui/ui_state_search.cpp`, `src/ui/panels/media_library_panel.cpp`, `tests/test_db_library.cpp`)**:
  - [x] Extend `ParsedSearchQuery` with rich diagnostics (`has_error`, `error_message`, `error_pos`, `error_len`) reporting exact failure locations and reasons (unknown attribute name, missing operator, unterminated quote, trailing text after quote, disallowed cross-attribute `|`, relational operator on text field, empty/dangling `|`, invalid numeric value/unit, or unrecognized `?mir`/`?source`/`?key` value).
  - [x] Display concise inline syntax error feedback in the Local Media search strip (error border highlight + exact column/reason bar with `[? Syntax]` quick-help button) while preserving the user's draft text for immediate correction.
- [x] **Release `v1.2.1` Checkpoint**: Add unit tests for deferred commit state and exact error positions/messages; bump version to `v1.2.1`, rebuild portable bundles, merge `develop` $\rightarrow$ `main`, and tag `v1.2.1`.

---

## Long-Term Parallel Development Tracks (Dedicated Feature Branches)

The following tracks run on **independent parallel branches** branched off `develop` (post-Phase 14) so mainline Linux stability is never disrupted.

### Track W (`v1.0.1`, Merged from `feat/win7-port`): Windows 7 SP1 x64 Native Port & Dual-OS Optimization
- [x] **Milestone W1 — Platform Abstraction Layer & Native Win32 / Direct3D 9 Windowing (`src/platform/`, `src/ui/`)**:
  - [x] Extract Linux/POSIX specifics behind clean `SDL3`-free `src/platform/` interfaces: `platform_paths` (XDG vs `%APPDATA%`/`%LOCALAPPDATA%`, executable path), `platform_desktop` (MPRIS2/SNI/FileManager1 vs Win32 `Shell_NotifyIconW` tray, `WM_APPCOMMAND`/global media hotkeys, `ITaskbarList3` thumbnail buttons, `SHOpenFolderAndSelectItems`), `platform_glass` (Wayland blur vs Win7 native DWM `DwmEnableBlurBehindWindow`), and `platform_fs` (UTF-8 $\leftrightarrow$ UTF-16, logical drives, OS heap compaction).
  - [x] Implement dedicated dual-OS windowing/rendering backends (`app_window_sdl_gl.cpp` on Linux/Wayland with `SDL3` + OpenGL 3.3 Core / 2.1 fallback; `app_window_win32.cpp` + `imgui_dx11_win7.cpp` on Windows 7+ with native Win32 `HWND`, **Direct3D 9 HAL** primary hardware renderer, runtime-loaded Windows 7 **Direct3D 11 WARP** fallback for driverless VMs, native Win32 file/folder dialogs, and zero `SDL3` / OpenGL dependency on Windows).
  - [x] Support legacy compact resolutions (`1024×768` XGA / `1280×800` WXGA) via sub-100% UI scale modes (`75%`, `85%`, `90%` + automatic compact scaling), dynamic titlebar drag-exclusion hit-testing, center-cropped `1:1` album art previews, OS memory-mapped font loading (`0 MB` private font heap), streaming MIR Mid/Side decoding, and dynamic subsystem/GPU texture hibernation.
- [x] **Milestone W2 — UTF-16 File I/O, Windows Audio/DSP & Native DWM Aero Glass**:
  - [x] Build/vendor x64 Windows dependencies (`SQLite3`, `TagLib`, `libvorbis`/`opusfile`, `FreeType2`, static `RubberBand`, `FFTW3f`, header-only `xxHash`) and wire `miniaudio` WASAPI / DirectSound / WinMM backend selector.
  - [x] Wrap all file opens in UTF-8 $\leftrightarrow$ UTF-16 (`_wfopen` / `TagLib::FileRef(const wchar_t*)` / `ov_open_callbacks` / `op_open_callbacks` / `ma_decoder_init_file_w`) since Windows 7 does not support UTF-8 process manifests.
  - [x] Connect `windows7_aero.theme` to authentic Win7 DWM Aero Glass (`DwmIsCompositionEnabled` / `DwmEnableBlurBehindWindow` via runtime-loaded `dwmapi.dll` with zero-FBO Aero gradient fallback when DWM composition is disabled).
- [x] **Milestone W3 — Windows 7 Portable Packaging & `v1.0.1` Release (`scripts/package_win7.sh`)**:
  - [x] Produce a self-contained `xcMusic-<version>-win7-x64.zip` release verified on Windows 7 SP1 x64 across audio playback (`WASAPI`/`DirectSound`/`WinMM`), ReplayGain 2.0, AutoDJ `T1`–`T10`, multi-script UTF-16 I/O, Win32 tray/`ITaskbarList3`, compact `1024×768` XGA layout, and native Win32 + Direct3D rendering; merge `feat/win7-port` $\rightarrow$ `develop` $\rightarrow$ `main` and tag **`v1.0.1`**.

### Track N1 (`v1.1.0`, Merged from `feat/lan-mesh`): LAN Library Federation & Hybrid Local/Streamed Mixing
- [x] **Milestone N1.1 — TLS 1.3 Foundation (`mbedTLS`), Opt-In Per-Folder Sharing, Discovery & PIN/TOFU Pairing (`src/net/`, `third_party/mbedtls`)**:
  - [x] Vendor static `mbedTLS 3.6 LTS` (`Apache-2.0`, zero Win8+ PE imports on Windows 7 SP1 `_WIN32_WINNT=0x0601`) in `scripts/setup_deps.sh` + `CMakeLists.txt`, and credit `mbedTLS` in `LICENSE.md` and `About xcMusic`.
  - [x] Implement opt-in LAN Federation (`lan_enabled` default `Off`) + granular per-folder `"Share on LAN"` checkboxes (`library_folders.share_on_lan` default `0` in `[Manage Library Folders]`).
  - [x] Implement `NetIdentity`, multi-NIC UDP multicast/broadcast/unicast-echo discovery (`239.255.88.67:42870`) + manual `IP:Port` fallback + Linux `firewalld` detection & one-click Polkit allowance (`lan_firewall`) + heartbeat RTT/reliability monitor, in-tree C++20 HTTP/1.1 Keep-Alive & Byte-Range (`206 Partial Content`) transport over TLS 1.3 (`poll()` / `WSAPoll()`), `network_peers` SQLite table, and 6-digit PIN mutual TOFU TLS certificate pairing UI.
- [x] **Milestone N1.2 — Incremental Catalog/Owner-MIR Sync, `"Source"` Column, Isolated Stats & Offline Isolation (`src/db/`, `src/net/`, `src/ui/`, `tests/test_lan_mesh.cpp`)**:
  - [x] Implement revision-based `/xcmusic/v1/catalog/changes` delta sync (serving only `share_on_lan = 1` folders with unshare tombstones, ReplayGain, and **owner-analyzed** compact MIR v5 `remote_autodj_analysis` / `remote_autodj_cues` / `waveform_blob` rows; unanalyzed remote tracks remain standard-playback-only) and `/xcmusic/v1/artwork/<id>`.
  - [x] Implement `audio_hash` + `recording_key` multi-source deduplication (`Self > Most Reliable Online Peer > Lossless/Quality tie-breaker`), right-click `"Play From Source -> ..."` override, uncollapsed per-peer views under `Shared Libraries`, and a dedicated Track Table **`Source`** column (`COL_SOURCE`: `"Local"`, `"Peer(s)"`, `"Both"`).
  - [x] Enforce strict offline peer non-interference (persisting `remote_tracks` across restarts for instant delta resync while excluding offline-only tracks from unified `Local Media`, `?` search, Shuffle, and AutoDJ Beam Search, and dimming/skipping offline queue/playlist entries cleanly).
  - [x] Isolate personal listening stats (`Play Count`, `Played Last`, `History`, `Star Ratings`) strictly to the local machine (`remote_user_stats` + remote-aware `play_history` / `playlist_items` / `session_queue`), and enforce local-only tag editing (opening `"Peer(s)"` tracks in Read-Only Metadata Inspector + `1600px` Album Art Viewer mode).
- [x] **Milestone N1.3 — RT-Safe `RemoteTrackCache` & Seamless Hybrid Playback / AutoDJ `T1`–`T10` (`src/audio/`, `src/autodj/`, `src/ui/`, `tests/test_lan_mesh.cpp`)**:
  - [x] Implement a background HTTP `206` Keep-Alive byte-range prefetcher & bounded LRU `256 KB` sparse chunk cache (`RemoteTrackCache`) feeding `TrackDecoder` (`FLAC`/`WAV`/`MP3`/`AIFF`/`Vorbis`/`Opus`), guaranteeing `ma_data_callback` and `AudioEngine` DSP mixing never block on network sockets (including `[BUFFERING]` gating & instant `abort_io()` teardown).
  - [x] Wire `UiAsyncWorker` lookahead `in_cue` (+ `T2` BeatLooper window) pre-staging for remote Deck B / Standard Next tracks, automatic multi-source failover (`Peer -> Alternative Peer / Local Disk` across initial load, mid-stream Deck A drop, async next preload, and AutoDJ Deck B), and a dual-instance TLS 1.3 loopback CTest suite (`tests/test_lan_mesh.cpp`) verified on both Linux and live Windows 7 SP1 x64.

### Track L1 (`feat/advanced-library`): Media Library Overhaul, Multi-Release Deduplication & Cross-System Migration
- [ ] **Milestone L1.1 — Many-to-Many Relational Library Schema & Multi-Release Recording Deduplication (`src/db/`, `src/ui/`)**:
  - [ ] Evolve the unified SQLite schema with idempotent migrations introducing normalized many-to-many relations (`recordings`, `artists`, `albums`, `track_artists`, `track_albums`, `track_genres`) so a single audio file/recording can link cleanly to multiple separate artists, albums/compilations/singles, and genres without duplicating media files.
  - [ ] Detect identical local recordings across distinct album releases (combining tag-header-invariant `audio_hash`, duration/acoustic verification, and recording identity) while preserving per-release track numbers, disc numbers, artwork, and album groupings in `[Media Library]`, `?` search, and AutoDJ.
- [ ] **Milestone L1.2 — Opt-In `"Advanced Library Management"` & Safe Destructive Disk Operations (`src/db/`, `src/platform/`, `src/ui/`)**:
  - [ ] Add an explicit opt-in **`Advanced Library Management`** setting (disabled by default) in `[Options]` / Library Management granting permission to **move, rename, delete superseded/duplicate files, and create/reorganize subdirectories** inside managed local library folders.
  - [ ] Enforce a mandatory **Destructive Changes Preview & Confirmation Dialog** before applying any filesystem mutation, explicitly listing every affected file path (moves, renames, folder creations, and deletions with clear impact warnings and optional quarantine/trash protection).
- [ ] **Milestone L1.3 — Cross-System Database & Full Library Migration (`src/db/`, `src/platform/`, `src/ui/`)**:
  - [ ] Implement cross-platform library and database migration tools supporting root-folder path remapping (Linux POSIX $\leftrightarrow$ Windows drive/UNC paths) and portable collection export/import (migrating `xcmusic.db` metadata overrides, MIR v5 analyses, ReplayGain values, playlists, ratings, play history, and relative audio files cleanly between systems).

### Track N2 (`v1.3.0` + `companion-v1.0.0`, Merged from `feat/live-radio`): Live Internet Radio Broadcast, Headless Terminal Mode & Android Companion App
- [x] **Milestone N2.1 — Live Ogg/Opus Radio Broadcaster, Null Audio Sink & Authenticated Control API (`src/net/radio_*`, `src/net/qr_code.*`, `src/audio/`, `src/db/`, `src/ui/`)**:
  - [x] Add a lock-free **Pre-EQ** master-bus broadcast tap (`post-AutoDJ`, `post-ReplayGain`, `pre-Master-EQ`, `pre-local-volume`, `pre-local-mute`) feeding a dedicated **Ogg/Opus** live encoder thread (`96`–`192 kbps` at `48 kHz` stereo via already-linked `libopus`/`libogg`, 4-point cubic Hermite resampler, zero new heavy dependencies) mirroring active host playback seamlessly across standard Queue, Playlists, LAN peer tracks, and AutoDJ `T1`–`T10`, with chained Ogg track metadata, per-listener page/granule patching for clean mid-stream joins, and live Server-Sent Events (SSE) Now Playing updates.
  - [x] Add a click-free **`Mute Local Speakers`** toggle and a drift-free `1×` wall-clock **Null Audio Sink** inside `AudioEngine` so headless/soundcard-less servers run real-time playback, Gapless, Crossfade, and AutoDJ mixing at exact `1×` real-time speed.
  - [x] Serve the Radio & Companion API on a dedicated configurable port (default `42880`, strictly isolated from private LAN Mesh port `42871`), supporting both **Reverse-Proxy HTTP** mode (Caddy/Nginx/Cloudflare Tunnel/Tailscale) and optional direct **`mbedTLS` HTTPS** mode (custom PEM cert or QR-pinned self-signed cert), a host toggle between **Public Stream** (open listening, default) and **Private Stream** (auth required to listen), and a minimal built-in **Web Listener** HTML page at `/` (live Now Playing, cover art, and `<audio>` player).
  - [x] Implement host-side user account & device binding management (`radio_config`, `radio_users`, `radio_pairing_tokens`, `radio_sessions` with SHA-256 hashed revocable bearer tokens in `xcmusic.db`): create named users on the host (Desktop `• Live Radio` view & headless CLI), generate single-use 10-minute pairing codes + zero-dependency ISO/IEC 18004 scannable **QR codes** (rendered in Dear ImGui and Unicode/ASCII in terminal), and manage per-user permissions (`Can Control` for playback/queue/AutoDJ/Music Squares and opt-in `Can Download` off by default for local + online LAN peer tracks).
  - [x] Enforce **strict read-only library boundaries** across all `/radio/v1/*` Companion API endpoints: allow federated library/structured-`?`-search/playlist browsing, cover art, authenticated playback/queue/AutoDJ/Music Squares remote control, and opt-in local + online LAN peer proxied track downloads (`200`/`206` Range) while unconditionally returning `403` on metadata/tag/override edits, rating writes, file/library deletions, watched-folder edits, and host network/firewall mutations.
- [x] **Milestone N2.2 — Cross-Platform Headless Terminal / CMD Server Mode (`src/main.cpp`, `src/ui/headless_tui.*`, `src/platform/single_instance.*`, `tools/xcmusic_cli_win.cpp`)**:
  - [x] Add headless launch flags (`--headless`, `--broadcast`, `--radio-port <port>`, `--public-url <url>`, `--no-audio`, `--non-interactive`) skipping all GUI/SDL3/OpenGL/D3D9 window initialization and falling back automatically to the Null Audio Sink when no audio device is available or `--no-audio` is specified.
  - [x] Build a zero-dependency live ANSI (Linux) / Win32 Console API (Windows 7+) interactive terminal dashboard displaying Now Playing, progress bar, Playback/AutoDJ/Music Squares state, active queue summary, connected LAN peers, Live Radio URL & active listener count, and event log, with automatic non-interactive daemon fallback when `stdin` is not a TTY (e.g., `systemd`, with bundled `xcmusic-radio.service`).
  - [x] Wire single-key terminal controls (`Space` Play/Pause, `S` Stop, `N`/`P` Next/Prev, `M`/`R` Shuffle/Repeat, `A` AutoDJ toggle, `B` Start/Stop Broadcast, `L` Mute/Unmute Local Speakers, `I`/`F5` Rescan Library, `U` Create User & show pairing token + Unicode/ASCII QR, `K` List/Revoke Users, `Q` Graceful Shutdown), ship thin Windows console-subsystem launcher (`xcMusic-cli.exe`), refuse duplicate headless coexistence (`BusyHeadless`/`BusyGui`), and implement seamless **Headless → GUI** runtime state transfer & takeover over local IPC.
- [x] **Milestone N2.3 — Streamlined Native Android Companion App (`clients/android/`)**:
  - [x] Build a lightweight 100% FOSS native Android client (`Kotlin` + `Jetpack Compose` + `Material 3` + `Media3/ExoPlayer` + `OkHttp` + `CameraX` + `ZXing` QR scanner, zero Google Play Services / zero ML Kit) under `clients/android/` avoiding reimplementation of the desktop audio/MIR/AutoDJ engine.
  - [x] Support multi-server saved profiles (Android Keystore AES-256-GCM encrypted tokens), direct token-code entry, deep-link (`xcmusic-radio://pair`) and QR-code binding across HTTP LAN, CA HTTPS, and strict 64-hex DER SHA-256 TOFU self-signed HTTPS, background live Ogg/Opus radio playback with lock-screen `MediaSession` metadata and cache-busted live rejoin, clearly separated Phone Audio vs. Host PC Remote Controls, read-only federated library/structured-`?`-search/playlist browsing, interactive playback & queue remote control, remote AutoDJ & 2D Music Squares control with live SSE Now Playing sync, and opt-in track downloads to public `Music/xcMusic/<Artist>/<Album>/` via `MediaStore` for offline playback in external local players.

---

## Version & Milestone Summary

| Version / Track | Phase | Primary Focus | Branch |
| :--- | :--- | :--- | :--- |
| **`v0.7.2`** *(Released)* | Phases 0–13 + Patch | Core Wayland Player, AutoDJ `T1`–`T4`, Music Squares, 6-Mode Vis, Custom INI Themes & Aero, ReplayGain 2.0 | `main` |
| **`v0.8.0`** *(Released)* | Phase 14 | Standalone `xcMusic_tests` / `CTest`, Audio Backend/Latency Wiring, EQ & SPSC Thread Safety, `UiState` Split, XDG DB & Font Hygiene | `main` |
| **`v0.8.1`** *(Released)* | Phase 15 | Relational Numeric Search (`<`, `<=`, `>`, `>=` across all numeric fields) & Click-to-Enlarge High-Res Album Art Viewer | `main` |
| **`v0.9.0`** *(Released)* | Phase 16 | AutoDJ MIR `v5` (`side_mid_ratio`, `onset_density`) & Expanded Classical DSP Strategies (`T5`–`T10`) + Mood/FX Gating | `main` |
| **`v1.0.0`** *(Released)* | Phase 17 | Self-Contained Portable Linux `.tar.gz` Packaging Script (`$ORIGIN/lib`, `themes/`, Desktop Launcher) & Production Release | `main` |
| **`v1.0.1`** *(Released)* | Track W + Patch | Windows 7 SP1+ x64 Native Port (`Win32` + `D3D9 HAL`/`D3D11 WARP`, DWM Aero, UTF-16, `5.9 MB` Zip), `mmap` Fonts, Streaming MIR, Hibernation & XGA Scaling | `main` |
| **`v1.1.0`** *(Released)* | Track N1 | LAN Library Federation (TLS 1.3 `mbedTLS`, PIN TOFU Pairing, Delta Catalog/MIR v5 Sync, `COL_SOURCE`, RT-Safe `RemoteTrackCache` & Hybrid AutoDJ `T1`–`T10`) | `main` |
| **`v1.1.1`** *(Released)* | Phase 18 | LAN Idle CPU Fix & Resource Audit, Tag-Calibrated MIR (Key/RG/Mood), Light/Aero Vis Polish, Unified `build/` + Clean Scripts & Local HTML Manual | `main` |
| **`v1.2.0`** *(Released)* | Phase 19 | Query Engine Attribute-Scoped OR (`\|`) & `?mir` Filter + Docs, AutoDJ Strict `audio_hash` Peer MIR Fallback, and Single-Instance Startup + IPC Forwarding | `main` |
| **`v1.2.1`** *(Released)* | Phase 19.5 | Explicit Search Commit (`[Search]` / `Enter` / `Esc` Revert) & Exact-Offset Structured `?` Query Syntax Diagnostics | `main` |
| **`v1.3.0`** / **`companion-v1.0.0`** *(Released)* | Track N2 | Live Ogg/Opus Internet Radio Broadcast (Radio API `v1.1`, `?continuous=1`), Null Audio Sink, Host User/QR Auth, Headless Terminal/CMD Mode & Native Android Companion (`v1.0.0`) | `main` |
| **Track L1** | Parallel | Media Library Overhaul (Many-to-Many Artists/Albums, Multi-Release Deduplication, Opt-In Advanced Library Management & Cross-System Migration) | `feat/advanced-library` |
