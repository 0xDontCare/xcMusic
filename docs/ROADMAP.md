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
- [x] Wire Transport Controls (`Play`, `Pause`, `Stop`, `Prev`, `Next`, `Seek`, `Shuffle`, `Repeat`) to active Queue.

---

## Phase 3: Unified SQLite3 WAL Database, TagLib Scanner & Playlists
- [ ] Implement `DatabaseManager` (`xcmusic.db` in WAL mode) creating all core & AutoDJ tables.
- [ ] Implement multi-threaded `LibraryScanner` using `TagLib` and `xxHash64` (`filepath + mtime`) with embedded album art extraction (`stb_image` $\rightarrow$ OpenGL texture).
- [ ] Connect Media Library UI (`Local Media`, `Artists` filter pane, `Albums` filter pane, incremental Search, Track Table sorting, 5-star Rating updates, Play History tracking) to SQLite queries.
- [ ] Implement Playlist management (SQLite internal playlists + `.m3u` / `.m3u8` import/export).

---

## Phase 4: MPRIS2 D-Bus Integration (`sd-bus`)
- [ ] Implement `org.mpris.MediaPlayer2` and `org.mpris.MediaPlayer2.Player` interfaces using `libsystemd` (`sd-bus`).
- [ ] Support remote commands (`Play`, `Pause`, `PlayPause`, `Stop`, `Next`, `Previous`, `Seek`, `SetPosition`) and property broadcasts (`PlaybackStatus`, `Metadata`, `Volume`, `LoopStatus`, `Shuffle`).
- [ ] Verify integration with `playerctl` and desktop Wayland media controls.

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
