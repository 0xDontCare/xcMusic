# AGENTS.md — AI Agent & Multi-Session Guide for `xcMusic`

This file provides essential context, architectural rules, build commands, and session handoff protocols for AI coding agents working on **xcMusic**.

---

## 1. Mandatory First Steps for Every Session

At the start of any new session or subagent task:
1. **Read [`docs/PROGRESS.md`](docs/PROGRESS.md)** to see the current active branch, completed milestones, in-progress tasks, and immediate next steps.
2. **Read [`docs/ROADMAP.md`](docs/ROADMAP.md)** and **[`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md)** before modifying core subsystems or database schemas.
3. **Reference specifications in `_temp/`**:
   - [`_temp/UI_prototype.html`](_temp/UI_prototype.html) & [`_temp/UI_prototype.png`](_temp/UI_prototype.png): Reference layout and proportions for the main window and panels.
   - [`_temp/AutoDJ_Spec.md`](_temp/AutoDJ_Spec.md): Complete mathematical and systems blueprint for the Classical DSP Autonomous DJ Engine (`AutoDJ`).
   - **Volatile scratch notes (`_temp/notes.txt`)**: `_temp/notes.txt` is a volatile user scratchpad that is periodically overwritten once ideas are transferred into formal project documentation. **Never reference `_temp/notes.txt` in `docs/ROADMAP.md`, `docs/ARCHITECTURE.md`, `docs/PROGRESS.md`, or any other permanent documentation files.**
4. **Check `git status` and `git branch`** to ensure work is happening on `develop` or an appropriate `feat/*` branch (never commit untested/WIP code directly to `main`).

---

## 2. Project Summary & Tech Stack

- **Target Platforms (`main` / `develop`)**:
  - **Linux (`x86_64` Wayland)**: `SDL3` native Wayland backend + OpenGL 3.3 Core / EGL (with automatic OpenGL 2.1 fallback), `PipeWire` / `PulseAudio` / `ALSA Direct`, `sd-bus` MPRIS2 + `StatusNotifierItem` tray, Wayland backdrop blur + Kawase FBO glass, and Fontconfig + `mmap` fonts.
  - **Windows (`x86_64` Windows 7 SP1+)**: Cross-compiled from Fedora Linux via `MinGW-w64` (`_WIN32_WINNT=0x0601`, native Win32 `HWND` + **Direct3D 9 HAL** primary renderer with runtime-loaded Windows 7 **Direct3D 11 WARP** fallback and zero `SDL3` / OpenGL dependency on Windows, `WASAPI`/`DirectSound`/`WinMM`, runtime-loaded DWM Aero Glass, Win32 Tray/`ITaskbarList3`/native dialogs, `MapViewOfFile` memory-mapped fonts, and UTF-16 file I/O).
- **Languages**: **C17** (low-level audio callbacks, lock-free ring buffers, biquad filters, DSP primitives, `sd-bus` MPRIS2) and **C++20** (application state, SQLite3 database layer, TagLib scanner, AutoDJ Beam Search planner, platform abstraction layer, Dear ImGui UI).
- **Build System**: **CMake** ($\ge 3.25$) + **Ninja**, assisted by helper scripts in `scripts/`.
- **Key Dependencies**:
  - **System (`pkg-config` / `mingw64-pkg-config`)**: `sdl3` *(Linux)*, `wayland-client` *(Linux)*, `opengl`, `egl` *(Linux)*, `d3d9` *(Win64)*, `libpipewire-0.3`/`libpulse`/`alsa` *(Linux)*, `sqlite3`, `taglib`, `vorbisfile`, `opusfile`, `freetype2`, `fontconfig` *(Linux)*, `rubberband` *(system on Linux, vendored static on Win64)*, `fftw3f`, `libxxhash` *(system on Linux, vendored header-only on Win64)*, `libsystemd` (`sd-bus`, *Linux*).
  - **Vendored (`third_party/`, fetched via `scripts/setup_deps.sh`)**: `Dear ImGui` (docking branch + `imgui_freetype`, `imgui_impl_sdl3`/`opengl3` on Linux, `imgui_impl_win32`/`dx9`/`dx11` on Win64, without `imgui_demo.cpp`), `miniaudio.h` (including `dr_flac`/`dr_mp3`/`dr_wav`), `stb_image.h`, `mbedTLS 3.6 LTS` (`mbedtls_xcm` static TLS 1.3 + X.509 + PSA Crypto), `xxhash.h` *(used on Win64)*, `rubberband` *(used on Win64)*.

---

## 3. Repository Layout

```text
xcMusic/
├── AGENTS.md                 # This guide (entry point for all agents)
├── CMakeLists.txt            # Root CMake build (xcmusic_core, xcMusic, optional xcMusic_tests/CTest)
├── _temp/                    # Original design specs (UI prototype HTML/PNG & AutoDJ_Spec.md)
├── assets/
│   └── icons/                # Application icons (xcmusic.svg, xcmusic.png, xcmusic.ico)
├── docs/
│   ├── ARCHITECTURE.md       # Threading model, SQLite WAL schema, DSP, UI & E2E system lifecycle
│   ├── ROADMAP.md            # Phased milestones and verification checklist
│   ├── PROGRESS.md           # Session-by-session log and active task tracker
│   └── manual.html           # Self-contained local HTML user manual (bundled in releases)
├── packaging/                # Linux desktop template + win7/ icon/manifest resource (.rc, .manifest)
├── scripts/
│   ├── setup_deps.sh         # Installs Fedora -devel packages & fetches third_party libs
│   ├── build.sh              # Builds Linux xcMusic (+ tests in Debug) under build/linux-{debug,release}/
│   ├── build_win7.sh         # Cross-compiles Win7 x64 xcMusic.exe under build/win64-{debug,release}/
│   ├── setup_android_sdk.sh  # Bootstraps Android CLI SDK API 35 + KVM AVD (xcmusic_api35)
│   ├── build_android.sh      # Builds Android Companion APK + runs JVM unit tests (Temurin JDK 21)
│   ├── package_android.sh    # Builds, R8-shrinks, signs & verifies dist/xcMusic-companion-<ver>-android.apk
│   ├── android_emu_test.sh   # Launches KVM Android 15 emulator, installs APK & captures screenshot
│   ├── clean.sh              # Cleans build/ trees (--linux, --win64, --dist, --vm, --all)
│   ├── package_linux.sh      # Builds & verifies self-contained dist/xcMusic-<ver>-linux-x86_64.tar.gz
│   ├── package_win7.sh       # Builds & verifies self-contained dist/xcMusic-<ver>-win7-x64.zip
│   └── win7_vm_run.py        # Submits automated CLI/GUI/screenshot jobs to the Windows 7 SP1 QEMU VM
├── clients/
│   └── android/              # Native Android Companion app (Kotlin, Jetpack Compose, Media3, CameraX+ZXing)
├── tools/                    # Win7 VM Session-1 agent + thin Windows console launcher (xcmusic_cli_win.cpp)
├── third_party/              # Downloaded header/source libs (ignored by git)
├── themes/                   # Built-in INI .theme files (Classic Dark, Winamp, CRT, Wireframe, Win7 Aero)
├── tests/                    # Standalone verification test runner (xcMusic_tests, CTest suites)
│   ├── test_main.cpp         # Suite dispatcher + --diagnose-library <folder>
│   ├── test_helpers.{hpp,cpp}# Synthetic WAV/PNG generators & TempDirGuard
│   ├── test_db_library.cpp   # SQLite WAL, TagLib, Metadata/Search, Queue, Dirty Session, XDG/UTF-16 Paths
│   ├── test_audio_dsp.cpp    # AudioEngine, Gapless/Crossfade, FFT, SPSC Flush & Atomic EQ Stress
│   ├── test_autodj.cpp       # MIR Indexer v5, Beam Search, T1-T10 DSP/Planner, Arousal/FX Gating
│   ├── test_replaygain.cpp   # BS.1770-4 / EBU R128, 4x True-Peak, Per-Album Pooling, Opus R128
│   ├── test_ui_themes.cpp    # Popup Alignment, Auto-Fit, INI Themes, Fontconfig/WinFonts, Async UI Offload
│   ├── test_mpris.cpp        # MPRIS2 D-Bus / Win32 Tray+Taskbar+Hotkeys & Close-to-Tray
│   ├── test_lan_mesh.cpp     # Dual-Node TLS 1.3 LAN Mesh, UDP Discovery, 6-Digit PIN TOFU & HTTP 206 Range
│   └── test_live_radio.cpp   # Live Ogg/Opus Broadcaster, QR/Companion API, Headless Mode & Handoff
└── src/
    ├── main.cpp              # Slim CLI & application entry point (--portable, --db-path, --print-paths)
    ├── core/                 # App version metadata & XDG/AppData/portable database path resolution
    ├── platform/             # Cross-platform UTF-8/UTF-16 FS, Win32 Tray/ITaskbarList3, Win7 DWM Glass
    ├── net/                  # Static mbedTLS 3.6 TLS 1.3 HTTP/1.1 Range transport, UDP discovery & LAN mesh
    ├── audio/                # miniaudio device I/O, multi-format decoder, Dual-Deck engine, ReplayGain 2.0
    ├── dsp/                  # C17 lock-free SPSC ring buffer, 10-band EQ, LR4 crossover, FFT tap, T5-T10 DSP
    ├── autodj/               # Offline MIR indexer v5 (STFT/ODF/SSM/Key), Beam Search planner, T1-T10 mixer
    ├── db/                   # Unified SQLite3 WAL database, TagLib scanner, playlists, history
    ├── mpris/                # MPRIS2 D-Bus integration via libsystemd (sd-bus, Linux)
    └── ui/                   # Linux SDL3/GL & Win32/D3D9(+WARP) backends, modular UiState, panels
```

---

## 4. Build & Verification Commands

- **Bootstrap dependencies (if `third_party/` is empty)**:
  ```bash
  ./scripts/setup_deps.sh
  ```
- **Build project (Debug by default with `XCMUSIC_BUILD_TESTS=ON`, unified under `build/<target>/`)**:
  ```bash
  ./scripts/build.sh
  # Or Release build (XCMUSIC_BUILD_TESTS=OFF by default, zero test code in xcMusic):
  ./scripts/build.sh Release
  # Clean build directories (or pass --clean to build.sh / build_win7.sh):
  ./scripts/clean.sh
  ```
- **Run modular verification test suites (Debug or `-DXCMUSIC_BUILD_TESTS=ON`)**:
  ```bash
  ctest --test-dir build/linux-debug --output-on-failure -j6
  # Or invoke individual suites / MIR diagnostics directly:
  ./build/linux-debug/xcMusic_tests --suite audio_dsp
  ./build/linux-debug/xcMusic_tests --diagnose-library /path/to/music
  ```
- **Build & verify self-contained portable Linux tarball (`dist/xcMusic-<version>-linux-x86_64.tar.gz`)**:
  ```bash
  ./scripts/package_linux.sh
  ```
- **Cross-compile & package Windows 7 SP1+ x64 build (`dist/xcMusic-<version>-win7-x64.zip`)**:
  ```bash
  ./scripts/build_win7.sh Debug
  python3 scripts/win7_vm_run.py --cmd 'Z:\stage\xcMusic_tests.exe' --workdir 'Z:\stage'
  ./scripts/package_win7.sh
  ```
- **Build, test & package Native Android Companion APK (`dist/xcMusic-companion-<version>-android.apk`)**:
  ```bash
  ./scripts/setup_android_sdk.sh       # One-time SDK API 35 + KVM AVD bootstrap
  ./scripts/build_android.sh Debug     # Runs 13 JVM unit tests + builds app-debug.apk
  ./scripts/package_android.sh         # Builds R8-shrunk, signed & verified Release APK
  ./scripts/android_emu_test.sh --gui  # Installs & launches APK in KVM Android 15 AVD
  ```
- **Direct CMake / Ninja commands**:
  ```bash
  cmake -S . -B build/linux-debug -G Ninja -DCMAKE_BUILD_TYPE=Debug -DXCMUSIC_BUILD_TESTS=ON -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
  ninja -C build/linux-debug
  ```

---

## 5. Git Branching Strategy

- **`main`**: Stable baseline, MVP checkpoints, and verified release builds only. Must always compile cleanly.
- **`develop`**: Primary integration branch for ongoing development. Once a versioned roadmap phase reaches its desired outcome and stability on `develop` (building cleanly in both `Debug` and `Release` and passing `ctest --test-dir build --output-on-failure`), merge it into `main` and tag the release.
- **`feat/<topic>`** (optional for multi-step features): Branched off `develop` and merged back into `develop` once verified.

---

## 6. Architectural & Coding Constraints

1. **Real-Time Audio Thread Safety**:
   - The `miniaudio` audio callback must **never** allocate memory (`malloc`/`new`), lock mutexes, or perform disk/SQLite I/O.
   - Communication between the DSP worker / UI thread and the audio callback must use atomic variables (`std::atomic` / C11 `_Atomic`) or lock-free Single-Producer Single-Consumer (`SPSC`) ring buffers.
2. **Zero-ML Constraint for AutoDJ**:
   - Per `_temp/AutoDJ_Spec.md`, all MIR feature extraction (beat tracking, structural segmentation, vocal activity detection, Krumhansl key profiling, stereo-width / onset density) and transitions (`T1`–`T10`) must be 100% deterministic classical DSP and graph algorithms.
3. **Unified SQLite WAL Database**:
   - Keep library metadata (`tracks`, `playlists`, `play_history`) and AutoDJ descriptors (`autodj_analysis`, `autodj_cues`) inside a single SQLite database (`xcmusic.db`) with `PRAGMA journal_mode=WAL;` and `PRAGMA foreign_keys=ON;`.
   - `track_id` is the 64-bit `xxHash64` of canonical `filepath` + `mtime` (stored as `INTEGER PRIMARY KEY`).

---

## 7. Session Handoff Protocol

Before completing a task or ending a session, every agent **must**:
1. Ensure the project compiles cleanly with `./scripts/build.sh`.
2. Update [`docs/PROGRESS.md`](docs/PROGRESS.md) with:
   - What was implemented or fixed.
   - Current git branch and commit status.
   - Concrete next steps for the following session.
3. Check off any completed items in [`docs/ROADMAP.md`](docs/ROADMAP.md).
