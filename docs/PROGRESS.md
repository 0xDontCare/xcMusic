# xcMusic — Session Progress & Handoff Log

> **Instructions for Agents**: Always read this file at the start of a session and update it before finishing a milestone or ending your turn.

---

## Current Project State
- **Current Phase**: Phase 1 Completed $\rightarrow$ Ready for **Phase 2 (Core Audio Engine, Dual-Deck Clock & 10-Band EQ DSP)**.
- **Active Branch**: `develop` (branched from stable `main` baseline).
- **Build Status**: Compiles cleanly via `./scripts/build.sh` (CMake + Ninja); `./build/xcMusic --verify-init` passes all 6 subsystem & Dear ImGui multi-tab layout checks.

---

## Session Log

### Session 2 — 2026-11-08: Phase 1 — Wayland Window Shell & Full Prototype UI Layout
- **Completed**:
  1. **Custom Borderless Wayland Window (`src/ui/app_window.cpp`)**:
     - Added `SDL_WINDOW_BORDERLESS` with `SDL_SetWindowHitTest` (`AppWindow::hit_test_callback`) supporting native Wayland 8-way edge/corner resizing and `26px` titlebar dragging while keeping menus (`File | Play | Options | View | Help`) and window controls (`[_] [#] [X]`) interactive.
  2. **Top Deck (`155px` fixed height, 4-column grid `280px | 1fr | 220px | 300px`)**:
     - **2A Transport (`280px`)**: Interactive `Prev`, `Play`, `Pause`, `Stop`, `Next`, `Eject` buttons, `Volume` (`0..100%`) and `Pan/Bal` (`-1..+1`, double-click reset) sliders, `Seek Bar` scrubber, and `Shuffle`/`Repeat` toggles.
     - **2B Track Info & Visualizer (`1fr`)**: Smooth scrolling Track Title Marquee, clickable Digital Clock (`elapsed / total` vs `-remaining / total`), animated 28-band Spectrum Analyzer / Stereo Oscilloscope (click to cycle modes), and Stream Specs (`kbps`, `kHz`, `Stereo`, `BPM / Camelot Key`).
     - **2C Tabbed Panel (`220px`)**: `[EQ]` (On/Auto/Presets + Preamp & 10-band vertical biquad sliders), `[Options]` (PipeWire/PulseAudio/ALSA selector, latency slider, Gapless/ReplayGain toggles), and `[Themes]` (4 live color themes).
     - **2D Now Playing (`300px`)**: `135x135` 1:1 square Album Art box with animated vinyl disc graphic + metadata (`Artist`, `Album`, `Genre`, `Year`) and interactive 5-star `Rating`.
  3. **Main Workspace (`1fr` Left Tabbed Workspace + `300px` Right Docked Playlist Queue)**:
     - **`[Media Library]` Tab**: `200px` Left Tree Navigation + Right Content Area with live incremental Search bar, `42%` height dual `Artists (Count)` and `Albums (Year / Count)` filter panes, virtualized `ImGuiListClipper` Track Table, and bottom action/status bar.
     - **`[AutoDJ]` Tab**: Master AutoDJ online toggle, mix pool selector, MIR indexer status, Dual-Deck Live Telemetry (`Deck A` vs `Deck B` with BPM/ratio, Camelot key, vocal activity, and structural cue markers), Transition Template selector (`T1`–`T4`) with crossfade progress, and Depth-3 Width-8 Beam Search preview.
     - **`[Visualizations]` Tab**: Full-workspace 64-band FFT spectrum & stereo oscilloscope studio.
     - **`[Browser / File Info]` Tab**: Interactive `std::filesystem` directory browser + detailed Track & MIR descriptor inspector.
     - **Right Docked Playlist Queue (`300px`, collapsible)**: Active queue tracklist highlighting the current track (`> 2. Artist - Title <`), `[Collapse]`/`[>>]` toggle, and bottom `[+Add] [-Rem] [Sel] [Misc] [List Opts]` controls.
  4. **Theme Engine (`src/ui/theme.hpp`, `src/ui/theme.cpp`)**:
     - Implemented `Classic Dark`, `Winamp Retro`, `Amber CRT`, and `Wireframe Light` palettes plus custom dashed-border (`1px dashed`) drawing matching `_temp/UI_prototype.html`.

- **Immediate Next Steps for Next Session**:
  1. **Phase 2 (Core Audio Engine & Real-Time DSP)**:
     - Wire `miniaudio` playback device and multi-format audio decoder (`MP3`, `FLAC`, `WAV`, `Ogg Vorbis`, `Opus`) in `src/audio/audio_engine.cpp` so clicking `Play` / double-clicking files in the browser or library plays real audio through the 10-band EQ and feeds real FFT spectrum data (`fftw3f`) to the UI visualizer.

### Session 1 — 2026-11-08: Architecture, Environment Setup & Project Scaffolding
- **Completed**:
  1. Reviewed UI prototype ([`_temp/UI_prototype.html`](../_temp/UI_prototype.html), [`_temp/UI_prototype.png`](../_temp/UI_prototype.png)) and Classical DSP AutoDJ blueprint ([`_temp/AutoDJ_Spec.md`](../_temp/AutoDJ_Spec.md)).
  2. Agreed on technical stack:
     - **UI / Windowing**: `SDL3` (native Wayland backend) + `OpenGL 3.3 Core` + `Dear ImGui` (with `FreeType` font rendering).
     - **Audio & DSP**: `miniaudio` + custom C17 lock-free `SPSC` ring buffers, 10-band biquad EQ, LR4 crossovers, `librubberband`, and `fftw3f`.
     - **Persistence & Metadata**: Unified `SQLite3` WAL database (`xcmusic.db`) + `TagLib` + `xxHash64`.
     - **Desktop Integration**: `MPRIS2` D-Bus interface via `libsystemd` (`sd-bus`).
  3. Installed all Fedora 44 `-devel` packages and fetched `Dear ImGui` (docking), `miniaudio.h`, and `stb_image.h` into `third_party/` via `scripts/setup_deps.sh`.
  4. Created multi-session tracking and architectural documentation (`AGENTS.md`, `docs/ARCHITECTURE.md`, `docs/ROADMAP.md`, `docs/PROGRESS.md`).
  5. Scaffolded CMake build system (`CMakeLists.txt`), core C17/C++20 module headers & initial skeleton (`src/`), verified full compilation and linking, committed baseline to `main`, and switched to `develop`.

- **Immediate Next Steps for Next Session**:
  1. **Phase 1 (UI Layout)**: Expand `src/ui/` to render the full high-density Winamp/foobar2000-style layout from `_temp/UI_prototype.html` (Top Deck with Transport/Marquee/Visualizer/10-Band EQ/Album Art, Left Workspace with `[Media Library]`, `[AutoDJ]`, `[Visualizations]`, `[Browser / File Info]` tabs, and Right Docked Playlist Queue).
  2. **Phase 2 (Audio Engine & DSP)**: Implement single/dual-deck audio playback in `src/audio/` and the 10-band EQ + real-time FFT spectrum analyzer in `src/dsp/`.
