# xcMusic

![C17 / C++20](https://img.shields.io/badge/C17%20%2F%20C%2B%2B20-00599C?style=flat&logo=cplusplus&logoColor=white)
![Kotlin / Jetpack Compose](https://img.shields.io/badge/Kotlin%20%2F%20Compose-7F52FF?style=flat&logo=kotlin&logoColor=white)
![Dear ImGui](https://img.shields.io/badge/UI-Dear%20ImGui-2D6CDF?style=flat)
![SQLite3 WAL](https://img.shields.io/badge/DB-SQLite3%20WAL-003B57?style=flat&logo=sqlite&logoColor=white)
![mbedTLS 3.6 LTS](https://img.shields.io/badge/TLS%201.3-mbedTLS%203.6%20LTS-0A7E66?style=flat)
![Linux Wayland](https://img.shields.io/badge/Linux-Wayland%20x86__64-FCC624?style=flat&logo=linux&logoColor=black)
![Windows 7 SP1+](https://img.shields.io/badge/Windows-7%20SP1%2B%20x64-0078D6?style=flat)
![Android 8.0+](https://img.shields.io/badge/Android-8.0%2B%20%28100%25%20FOSS%29-3DDC84?style=flat&logo=android&logoColor=black)
[![Desktop v1.3.0](https://img.shields.io/badge/Desktop-v1.3.0-00A896?style=flat)](docs/ROADMAP.md)
[![Companion v1.0.0](https://img.shields.io/badge/Companion-v1.0.0-00A896?style=flat)](clients/android)
[![License: AGPL-3.0-or-later](https://img.shields.io/badge/License-AGPL--3.0--or--later-blue?style=flat)](LICENSE)

**High-density cross-platform desktop music player (`Linux / Wayland` and `Windows 7 SP1+ x64`), deterministic Classical DSP Autonomous DJ Engine (`AutoDJ`), encrypted LAN library federation, Live Ogg/Opus radio broadcaster, and native Android Companion app.**

### Why xcMusic?

`xcMusic` started out of practical need: no single player combined a compact pro-audio desktop library, deterministic beat-matched/harmonic AutoDJ mixing, ReplayGain 2.0, encrypted LAN library sharing, headless live radio broadcasting, and a lightweight phone remote/listener in one self-contained tool. Achieving a comparable setup with existing software would require chaining together multiple separate players, media servers, transcoders, and bridges, adding configuration overhead and friction without guaranteeing a better everyday experience.

### Platform Support & Forking

Active targets are **Linux (`x86_64`, Wayland)**, **Windows (`x64`, Windows 7 SP1 and newer)**, and **Android (`8.0+` / API 26+, 100% FOSS)**. There are currently no plans to support Apple platforms (**macOS** or **iOS**), as I do not have access to the Apple hardware and developer accounts required to build, sign, and test for them.

`xcMusic` is free software under the GNU AGPL v3.0 or later. If you want to add new features, backends, or platform ports, you are welcome to fork the repository and build on it as you see fit.

---

## Key Capabilities

### Real-Time Audio & DSP Pipeline
- **Lock-free playback architecture:** Real-time audio callback runs on `miniaudio` with zero allocations, zero mutexes, and lock-free SPSC ring buffers (`PipeWire` / `PulseAudio` / `ALSA Direct` on Linux; `WASAPI` / `DirectSound` / `WinMM` on Windows, configurable `4–40 ms` latency).
- **Format decoding & continuity:** Magic-byte codec probing for **FLAC**, **WAV**, **AIFF**, **MP3**, **Ogg Vorbis**, and **Ogg Opus**; sample-accurate **Gapless Playback** and configurable `0–12 s` equal-power standard queue crossfade.
- **Master bus DSP:** Atomic 10-band graphic biquad equalizer (`31 Hz–16 kHz`) with presets, logarithmic volume, constant-power pan, and **ReplayGain 2.0 (EBU R128 / ITU-R BS.1770-4)** loudness normalization with built-in `4×` oversampled true-peak and per-album scanner.
- **Visualization Studio:** Six real-time scopes (64-band Spectrum, Dual-Trace Stereo Oscilloscope, Circular Beat Ring, Stereo Vectorscope / Goniometer, Scrolling Waterfall Spectrogram, and Dual Stereo VU / Phase Correlation Meter), automatically suspended at `0 FPS` when minimized or hidden to tray.

### Classical DSP Autonomous DJ (`AutoDJ`) — Zero ML
- **Offline MIR v5 analysis:** Deterministic signal processing via `fftw3f` STFT (`44.1 kHz`, $N=2048, H=512$) extracting Ellis DP beat grids, downbeat phases, Foote checkerboard SSM structural cue points, Mid/Side vocal activity, Krumhansl-Kessler Camelot keys, stereo width (`side_mid_ratio`), percussive `onset_density`, 3-band waveforms, and continuous `arousal`/`valence` coordinates, calibrated against existing `BPM`, `INITIALKEY`, `REPLAYGAIN`, and `MOOD` tags.
- **Lookahead graph pathfinding & Music Squares:** Depth-3, Width-8 Beam Search with session Tabu tracking, artist/album cooldown buffers, and a toggleable **Music Squares** 2D mood pad (`Calm ↔ Exciting`, `Passionate ↔ Joyful`) using progressive stepping-stone waypoints.
- **10 real-time transition templates (`T1`–`T10`):** Dual-deck `librubberband` phase-vocoder sync, 3-band Linkwitz-Riley (LR4) crossovers with downbeat bass swap (`T1`), beat-looper roll-in (`T2`), harmonic pitch bridge (`T3`), beat-synced dub echo freeze-out (`T4`), Mid/Side center carving (`T5`), stereo Freeverb wash-out drop (`T6`), 4-point Hermite vinyl brake (`T7`) & backspin (`T8`), micro-loop riser roll (`T9`), and sidechain transient-gated chop (`T10`), with arousal/FX gating.

### Media Library, Metadata & Structured Search
- **Unified SQLite3 WAL database (`xcmusic.db`):** Multi-threaded TagLib scanner, 29-column virtualized track table, playlists (`.m3u`/`.m3u8`), play history, dirty-tracked session persistence, non-destructive DB metadata overrides or TagLib file writeback, and click-to-enlarge `1600 px` Album Art Viewer.
- **Structured `?` query engine:** Supports free-text search or structured `?` clauses combining `&` (AND), attribute-scoped `|` (OR), quoted literals, numeric relational comparisons (`=`, `<`, `<=`, `>`, `>=`) with units (`MB`, `kHz`, `MM:SS`, `dB`), `?source` and `?mir` status filters, deferred execution (`Enter`/`[Search]`/`Esc`), and inline exact-offset syntax error diagnostics.

### Encrypted LAN Library Federation
- **Opt-in peer sharing:** Per-folder sharing over static `mbedTLS 3.6 LTS` TLS 1.3 with 6-digit PIN mutual TOFU certificate pinning, multi-NIC UDP discovery, and Linux `firewalld` Polkit setup helper.
- **Unified playback & hybrid AutoDJ:** Incremental catalog and owner-analyzed MIR v5 sync, `audio_hash` multi-source deduplication (`Local` / `Peer(s)` / `Both`), dynamic `audio_hash` peer MIR fallback for local files, local-only personal ratings/play counts, non-blocking `RemoteTrackCache` HTTP `206` Range streaming, and automatic mid-stream failover.

### Live Ogg/Opus Internet Radio, Headless Server & Android Companion
- **Pre-EQ Live Radio broadcaster:** Encodes the post-AutoDJ / post-ReplayGain / pre-EQ master bus to **RFC 7845 Ogg/Opus** (`48 kHz`, `96–192 kbps`), serving both standard chained `/stream.ogg` and unchained `/stream.ogg?continuous=1`, SSE Now Playing updates, and a built-in zero-dependency HTML5 Web Listener on isolated port `42880` (Reverse-Proxy HTTP or direct `mbedTLS` HTTPS).
- **Host-managed QR pairing & read-only boundary:** Named companion accounts with single-use 8-character / ISO QR pairing codes, SHA-256 hashed revocable bearer tokens, granular `Can Control` and opt-in `Can Download` permissions, and unconditional `403` protection against remote metadata, rating, file, or host network mutations.
- **Cross-platform `--headless` mode:** Runs without GUI/GPU initialization on Linux servers (ANSI interactive dashboard or non-TTY `systemd` daemon via bundled `xcmusic-radio.service`) and Windows 7+ command prompts (via `xcMusic-cli.exe`), using a `1×` software-clocked Null Audio Sink (`--no-audio`) and IPC **Headless → GUI** state handoff when the desktop window is opened.
- **Native Android Companion (`clients/android/`):** Android 8.0+ (API 26+) FOSS app with multi-server Android Keystore AES-256-GCM profiles, strict DER SHA-256 self-signed TLS pinning, Media3 foreground live radio playback & lock-screen controls, read-only federated library/search, drag-to-reorder queue & bulk actions, AutoDJ / Music Squares remote control, and opt-in `MediaStore` downloads.

### Native Platforms & Custom Themes
- **Linux (`x86_64` Wayland):** Native `SDL3` Wayland + OpenGL 3.3 Core (automatic OpenGL 2.1 fallback), `sd-bus` MPRIS2 + `StatusNotifierItem` tray, Wayland backdrop blur + Kawase FBO glass, and Fontconfig + `mmap` fonts.
- **Windows (`x86_64` Windows 7 SP1+):** Zero-`SDL3` native Win32 `HWND` + Direct3D 9 HAL (automatic runtime-loaded Direct3D 11 WARP fallback), runtime-loaded DWM Aero Glass, Win32 tray + `ITaskbarList3` taskbar progress/thumbnail controls, `MapViewOfFile` fonts (`0 MB` private font heap), and full UTF-16 file I/O (`0` Win8+/UCRT PE imports).
- **External `.theme` INI skins:** Five built-in themes (`Classic Dark`, `Winamp Retro`, `Amber CRT`, `Wireframe Light`, `Windows 7 Aero`) plus user-editable `.theme` files under `~/.config/xcMusic/themes/` or `%APPDATA%\xcMusic\themes\`.

---

## Development Methodology & Generative Tooling Disclosure

This project was developed using **Google Antigravity** (agentic generative development tooling) for code implementation, refactoring, test suite authoring, and iterative troubleshooting.

My role as the project author (**0xDontCare**) focused on:
- Defining the product scope, feature requirements, UX layout, and technical constraints (including the deterministic zero-ML AutoDJ specification, Windows 7 SP1 compatibility target, TLS/TOFU security boundaries, and Companion API isolation).
- Directing architectural trade-offs and milestone planning across desktop, cross-compilation, networking, and mobile tracks.
- Reviewing codebase updates, architecture docs, license compliance, and release artifacts.
- Performing hands-on User Acceptance Testing (UAT) and defect reporting across Fedora Linux, Windows 7 SP1 x64, and physical Android hardware.

[`AGENTS.md`](AGENTS.md), [`docs/ROADMAP.md`](docs/ROADMAP.md), and [`docs/PROGRESS.md`](docs/PROGRESS.md) are retained in this repository as a record of the specification-driven workflow and development history.

---

## Development Environment & Building from Source (Linux)

All build, cross-compilation, Android, and packaging scripts are designed to run on Linux workstations.

### 1. Clone & Bootstrap Dependencies

```bash
git clone https://github.com/0xDontCare/xcMusic.git
cd xcMusic

# Native Linux desktop build & test dependencies + vendored third_party/ sources
# Auto-detects Fedora/RHEL (dnf), Debian/Ubuntu (apt), and Arch Linux (pacman)
./scripts/setup_deps.sh
```

`scripts/setup_deps.sh` supports modular targets and modifiers:

| Flag | Purpose |
| :--- | :--- |
| `--linux` *(default)* | C17/C++20 toolchain (`gcc`/`g++`, `cmake`, `ninja`, `pkg-config`), native Linux dev libraries, and `third_party/` fetch |
| `--win7` | `MinGW-w64` x64 cross-compilation toolchain & Win64 libraries (full automated install on Fedora; sysroot notes on Debian/Arch) |
| `--android` | Host JDK 21 + `adb` and Android CLI SDK API 35 bootstrap (`scripts/setup_android_sdk.sh`) |
| `--all` | Enables `--linux`, `--win7`, and `--android` together |
| `--third-party-only` | Skips OS package installation and fetches only vendored `third_party/` sources (`Dear ImGui`, `miniaudio`, `stb_image`, `xxHash`, `RubberBand`, `mbedTLS 3.6.2 LTS`) |
| `--no-emulator` | With `--android`: installs the CLI build SDK (~600 MB) without downloading the x86_64 KVM emulator image |
| `--avd-dir <path>` | With `--android`: stores the Android AVD under `<path>` instead of `$HOME/.android/avd` |
| `--dry-run` | Prints detected distro and planned commands without modifying the system |

### 2. Build & Test Native Linux Desktop (`x86_64`)

```bash
# Debug build (includes standalone xcMusic_tests executable)
./scripts/build.sh Debug

# Run all 8 modular CTest verification suites
ctest --test-dir build/linux-debug --output-on-failure -j6

# Release build (XCMUSIC_BUILD_TESTS=OFF, zero test code)
./scripts/build.sh Release

# Build & verify self-contained portable Linux tarball in dist/
./scripts/package_linux.sh
```

### 3. Cross-Compile & Package Windows 7 SP1+ (`x64` via MinGW-w64)

```bash
./scripts/setup_deps.sh --win7
./scripts/build_win7.sh Debug        # Outputs build/win64-debug/xcMusic.exe + xcMusic-cli.exe + xcMusic_tests.exe
./scripts/package_win7.sh            # Builds, PE-audits (0 Win8+/UCRT imports) & zips dist/xcMusic-<ver>-win7-x64.zip
```

Custom MinGW sysroots can override the Fedora defaults via `XCMUSIC_MINGW_SYSROOT`, `XCMUSIC_MINGW_TOOLCHAIN`, and `XCMUSIC_MINGW_PKG_CONFIG`.

### 4. Build, Test & Package Native Android Companion (`clients/android/`)

```bash
./scripts/setup_deps.sh --android    # Or ./scripts/setup_android_sdk.sh [--no-emulator] [--avd-dir <path>]
./scripts/build_android.sh Debug     # Runs 14 JVM unit tests + builds app-debug.apk
./scripts/package_android.sh         # Builds R8-shrunk, signed & apksigner-verified APK in dist/
./scripts/android_emu_test.sh --gui  # Optional: boots KVM Android 15 AVD & installs APK
```

`package_android.sh` signs Release APKs using a local gitignored keystore (`~/.config/xcMusic/android-release.jks`, generated automatically on first run) or custom `XCMUSIC_ANDROID_KEYSTORE*` environment variables.

### 5. Clean Build Artifacts

```bash
./scripts/clean.sh                   # Removes build/ trees and compile_commands.json
./scripts/clean.sh --all             # Also clears dist/ packages and temporary Win7 VM staging
```

---

## CLI & Headless Quick Reference

```bash
# Standard desktop launch (XDG database in ~/.local/share/xcMusic/xcmusic.db)
./build/linux-release/xcMusic

# Portable mode (stores xcmusic.db beside the executable)
./build/linux-release/xcMusic --portable

# Print resolved runtime paths (DB, themes, LICENSE)
./build/linux-release/xcMusic --print-paths

# Headless Live Radio Server (soundcard-less Null Audio Sink, interactive TUI or systemd daemon)
./build/linux-release/xcMusic --headless --broadcast --no-audio --radio-port 42880 --public-url https://radio.example.com
```

---

## Documentation

- [**System Architecture (`docs/ARCHITECTURE.md`)**](docs/ARCHITECTURE.md) — Threading model, SQLite WAL schema, DSP pipeline, LAN/Radio protocols, and dynamic subsystem hibernation.
- [**AutoDJ Specification (`docs/AUTODJ_SPEC.md`)**](docs/AUTODJ_SPEC.md) — Mathematical and signal-processing specification for MIR indexing, Beam Search, and baseline transitions.
- [**User Manual (`docs/manual.html`)**](docs/manual.html) — Self-contained local HTML guide covering UI controls, `?` search grammar, ReplayGain 2.0, AutoDJ, LAN sharing, Live Radio, and custom `.theme` files (also bundled in release archives).
- [**Development Roadmap (`docs/ROADMAP.md`)**](docs/ROADMAP.md) — Completed phases (`v0.1.0`–`v1.3.0`) and planned parallel tracks (including Track L1 multi-release library overhaul).
- [**Session Progress Log (`docs/PROGRESS.md`)**](docs/PROGRESS.md) & [**Agent Guide (`AGENTS.md`)**](AGENTS.md) — Development workflow rules and session-by-session milestone log.
- [**Third-Party Licenses (`THIRD_PARTY_LICENSES.md`)**](THIRD_PARTY_LICENSES.md) — Full attribution and license compatibility tables for desktop and Android dependencies.

---

## License

Copyright (C) 2026 **0xDontCare**

This program is free software: you can redistribute it and/or modify it under the terms of the **GNU Affero General Public License** as published by the Free Software Foundation, either version 3 of the License, or (at your option) any later version. See [`LICENSE`](LICENSE) for the full verbatim license text and [`THIRD_PARTY_LICENSES.md`](THIRD_PARTY_LICENSES.md) for third-party open-source attributions.
