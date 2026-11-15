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

## Phase 4.5: Patch `v0.2.1` — Player Refinements & Polish (`_temp/notes.txt`)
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
- [ ] **Milestone 5.1 — Offline MIR Indexer (`src/autodj/indexer`)**:
  - [ ] $44.1\text{ kHz}$ float PCM resampler + Hann-windowed STFT ($N=2048, H=512$) via `fftw3f`.
  - [ ] Sub-band log-spectral flux ODF, autocorrelation tempo estimator ($65\text{–}185\text{ BPM}$), Ellis DP beat tracker, and 4-phase downbeat alignment.
  - [ ] Beat-synchronous Chroma + MFCC feature extraction, Self-Similarity Matrix (SSM), and Foote's $64\times 64$ checkerboard novelty cue detector (`SEC_INTRO`, `SEC_BODY`, `SEC_DROP`, `SEC_OUTRO`).
  - [ ] Classical Mid/Side + Wiener entropy Vocal Activity Detector (`vocal_activity` $\in [0,1]$).
  - [ ] Krumhansl-Kessler 24-key harmonic profiler mapped to Camelot wheel (`0..23`).
  - [ ] Persist results to `autodj_analysis` and `autodj_cues` at $\ge 20\times$ real-time per core.
- [ ] **Milestone 5.2 — Graph Pathfinder (`src/autodj/planner`)**:
  - [ ] Pairwise cue transition cost function ($d_{\text{bpm}}, d_{\text{key}}, d_{\text{voc}}, d_{\text{timbre}}, d_{\text{energy}}$ with 10-track sinusoidal energy arc).
  - [ ] Session Tabu set ($90\%$ saturation FIFO eviction) and Artist ($K_a=4$) / Album ($K_b=3$) cooldown ring buffers.
  - [ ] Depth-3, Width-8 Lookahead Beam Search with dead-end penalty and Boltzmann soft-min selection ($\tau = 0.12$).

---

## Phase 6: AutoDJ Real-Time Dual-Deck Mixing Engine
- [ ] Implement per-deck 3-Band Linkwitz-Riley (LR4, $24\text{ dB/oct}$ at $200\text{ Hz}$ and $3500\text{ Hz}$) crossover filters.
- [ ] Integrate `librubberband` real-time time-stretcher and pitch-shifter synced to master fractional beat clock.
- [ ] Implement click-free Beat-Looper ($5\text{ ms}$ raised-cosine splice) and beat-synced Dub Echo Freeze-Out delay + sweeping HPF.
- [ ] Implement automated transition templates (`T1: Phrase Blend + Bass Swap`, `T2: Intro Beat-Loop Roll-In`, `T3: Harmonic Pitch Bridge`, `T4: Dub Echo Freeze-Out`).
- [ ] Wire live Dual-Deck telemetry, beat-grid visualizer, and Beam Search preview into the `[AutoDJ]` workspace tab.
