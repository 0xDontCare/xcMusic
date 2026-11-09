# xcMusic — Session Progress & Handoff Log

> **Instructions for Agents**: Always read this file at the start of a session and update it before finishing a milestone or ending your turn.

---

## Current Project State
- **Current Phase**: Phase 2 Completed $\rightarrow$ Ready for **Phase 3 (Unified SQLite3 WAL Database, TagLib Scanner & Playlists)**.
- **Active Branch**: `develop` (branched from stable `main` baseline).
- **Build Status**: Compiles cleanly via `./scripts/build.sh` (CMake + Ninja); `./build/xcMusic --verify-init` passes all subsystem, Dual-Deck DSP, FFTW3f visualizer, and Dear ImGui layout checks.

---

## Session Log

### Session 3 — 2026-11-09: Phase 2 — Core Audio Engine, Dual-Deck Clock & 10-Band EQ DSP
- **Completed**:
  1. **Multi-Format Audio Decoder (`src/audio/decoder.hpp`, `src/audio/decoder.cpp`)**:
     - Implemented `TrackDecoder` supporting real audio files in **MP3, FLAC, WAV** (`miniaudio`), **Ogg Vorbis** (`libvorbisfile`), and **Opus** (`opusfile`), plus a deterministic stereo multi-oscillator synth fallback synced to `bpm` and `camelot_key` when playing built-in demo tracks whose paths do not exist on disk.
  2. **Master Bus & Dual-Deck DSP Primitives (`src/dsp/dsp_primitives.h`, `src/dsp/dsp_primitives.c`)**:
     - Completed C17 `xcm_spsc_clear`, 3-Band Linkwitz-Riley 4th-order (`24 dB/oct` at `200 Hz` and `3500 Hz`) stereo crossover processor (`xcm_lr4_process_stereo`), and logarithmic volume + constant-power stereo pan/balance processor (`xcm_apply_volume_pan_stereo`).
  3. **Real-Time FFTW3f Spectrum & Oscilloscope Analyzer (`src/dsp/fft_analyzer.hpp`, `src/dsp/fft_analyzer.cpp`)**:
     - Implemented `FftAnalyzer` consuming post-EQ stereo PCM frames from the lock-free visualizer `SPSC` ring buffer into a $N=2048$ Hann-windowed sliding buffer, executing `fftw3f` r2c DFT, mapping bins logarithmically to 64 bands (`28 Hz`–`18 kHz`) with $+3\text{ dB/oct}$ perceptual tilt, and exporting 256 time-domain samples for the stereo oscilloscope.
  4. **Dual-Deck Audio Engine & RT Callback (`src/audio/audio_engine.hpp`, `src/audio/audio_engine.cpp`)**:
     - Implemented `AudioEngine` managing `miniaudio` playback (`periodSizeInFrames = 512`, $\approx 11.6\text{ ms}$ latency at $44.1\text{ kHz}$), a lock-free `ma_data_callback`, and a background DSP Mixing Worker thread blending Deck A & Deck B (with equal-power Mid/High crossfading and $p=0.5$ LR4 Bass Swap) through the 10-band Graphic EQ and Volume/Pan stages.
  5. **UI Transport & Visualizer Wiring (`src/ui/ui_state.cpp`, `src/ui/theme.cpp`, `src/ui/app_window.cpp`)**:
     - Connected `Play`, `Pause`, `Stop`, `Prev`, `Next`, `Seek`, `Shuffle`, `Repeat`, `Volume`, `Pan/Bal`, 10-Band EQ sliders, Media Library / Queue double-click, and `[Browser / File Info]` file double-click directly to `AudioEngine`.
     - Wired the Top Deck and `[Visualizations]` tab to render real FFT spectrum bars and real time-domain waveform samples from `FftAnalyzer`.
  6. **UI Bugfixes (`src/ui/app_window.cpp`)**:
     - Fixed `Missing PopStyleColor()` assertion crash when toggling `Repeat` (to `Off`), `Shuffle`, EQ `Auto`, and `AutoDJ` buttons by capturing the pre-click boolean state before `ImGui::PushStyleColor` / `ImGui::PopStyleColor` and applying theme style changes at the start of `render_frame()`.
     - Fixed horizontal X-alignment shift on multi-line stacked widgets (`[Themes]` buttons, `[Options]` controls, `[AutoDJ]` transition template radio buttons, and `[Browser]` list) where `WindowPadding = (0, 0)` caused subsequent lines after `ImGui::SetCursorPos(ImVec2(x, y))` to revert to `X = 0.0f`.
  7. **Multilingual Unicode Font Stack & UTF-8 Metadata (`CMakeLists.txt`, `src/ui/theme.hpp`, `src/ui/theme.cpp`, `src/ui/ui_state.cpp`)**:
     - Enabled `IMGUI_USE_WCHAR32` (32-bit `ImWchar` codepoints up to `U+10FFFF`) alongside `IMGUI_ENABLE_FREETYPE` (Dear ImGui 1.93 dynamic on-demand glyph baking).
     - Implemented `configure_multilingual_fonts()` in `src/ui/theme.cpp`: loads a primary monospace font matching the pro-audio theme (`JetBrainsMono-Regular.otf` / `AdwaitaMono` / `SourceCodePro` / `FiraCode` / `LiberationMono`, or optional user override at `assets/fonts/primary.ttf`) and merges system fallback fonts (`NotoSansMono`, `DejaVuSans`, `NotoSansCJK-Regular.ttc`, `DroidSansFallbackFull`, Japanese, Arabic, Hebrew, Thai, Devanagari, Emoji) for seamless Latin, Extended Latin (`Č, Ć, Đ, Š, Ž`), Cyrillic, Greek, and CJK (Chinese/Japanese/Korean) rendering.
     - Updated `UiState::play_external_file()` to extract UTF-8 tags (`TagLib::String::to8Bit(true)`) when loading local audio files.

- **Immediate Next Steps for Next Session**:
  1. **Phase 3 (Unified SQLite3 WAL Database, TagLib Scanner & Playlists)**:
     - Implement multi-threaded directory scanning using `TagLib` and `xxHash64` (`filepath + mtime`) in `src/db/`, extract embedded cover art to OpenGL textures via `stb_image`, persist tracks/ratings/history/playlists to `xcmusic.db`, and add `.m3u` / `.m3u8` import/export.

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
