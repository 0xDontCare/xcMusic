# xcMusic — Session Progress & Handoff Log

> **Instructions for Agents**: Always read this file at the start of a session and update it before finishing a milestone or ending your turn.

---

## Current Project State
- **Current Phase**: **Track N1 (`feat/lan-mesh`): LAN Library Federation & Hybrid Local/Streamed Mixing — Milestone `N1.1` Completed & Verified on Linux + Windows 7 SP1 (`7/7` CTest suites passing)**.
- **Active Branch**: `feat/lan-mesh` (branched off `develop` / `main` at `v1.0.1`).
- **Build Status**:
  - **Linux (`x86_64` Wayland)**: Zero compiler warnings in both `Debug` (`./scripts/build.sh Debug`, `7/7` CTest suites passing including `lan_mesh`) and `Release` (`./scripts/package_linux.sh`, `9.5 MB` portable `.tar.gz` verified outside repo tree).
  - **Windows 7 SP1+ (`x64` MinGW-w64 `_WIN32_WINNT=0x0601`)**: Zero compiler warnings in both `Debug` (`./scripts/build_win7.sh Debug`, `7/7` `xcMusic_tests.exe` suites passing natively inside the Windows 7 SP1 x64 QEMU/KVM VM) and `Release` (`./scripts/package_win7.sh`, `6.4 MB` portable `.zip` verified with 0 `SDL3`/OpenGL DLLs, 0 `BCryptGenRandom`/Win8+/UCRT PE imports, and 0 extra bundled DLLs).

---

## Session Log

### Session 29 — 2026-11-28: Track N1 (`feat/lan-mesh`) — Milestone `N1.1`: Static `mbedTLS 3.6 LTS`, Opt-In Per-Folder Sharing, UDP Discovery & 6-Digit PIN TOFU Pairing
- **Completed**:
  1. **Dual-OS Crypto Audit & Static `mbedTLS 3.6.2 LTS` Integration (`scripts/setup_deps.sh`, `CMakeLists.txt`, `src/net/mbedtls_xcm_config.h`, `src/net/mbedtls_win7_entropy.c`, `LICENSE.md`)**:
     - Audited `mingw64-openssl` (`3.2.4`), identifying its Windows 8+ `api-ms-win-core-path-l1-1-0.dll` import, and vendored static **`mbedTLS 3.6.2 LTS`** (`Apache-2.0`, credited in `LICENSE.md` and `About xcMusic`).
     - Configured `MBEDTLS_THREADING_C` + `MBEDTLS_THREADING_PTHREAD`, implemented Win7-native `CryptAcquireContextW` + `CryptGenRandom` (`advapi32.dll`) hardware entropy polling (`0` `bcrypt.dll` / `BCryptGenRandom` imports), and compiled `mbedtls_xcm` with `-O1 -fno-strict-aliasing` (avoiding a strict-aliasing union miscompilation in Fedora 44's pre-release `mingw64-gcc 16.2.1` inside PSA key-slot management).
  2. **Unified SQLite Schema & Per-Folder `"Share on LAN"` Opt-In (`src/db/database.*`, `src/ui/panels/modals.cpp`, `src/ui/ui_state*`)**:
     - Added idempotent `library_folders.share_on_lan` (`DEFAULT 0`), `lan_node_config` (persistent `node_uuid`, ECDSA P-256 PEM cert/key, SHA-256 DER fingerprint, `lan_enabled` default `Off`, ports, and monotonically bumped `catalog_revision`), and `network_peers` (paired peer endpoints, pinned `cert_fingerprint`, 256-bit `auth_token_hex`, sync revisions, and `muted` state).
     - Added per-folder `[x] Share on LAN` opt-in checkboxes in `Manage Media Library` and enforced the share boundary at both `count_shared_local_tracks()` and `/xcmusic/v1/stream/<id>` (`403 Forbidden` on unshared folders).
  3. **In-Tree TLS 1.3 HTTP/1.1 Byte-Range Transport, UDP Discovery & 6-Digit PIN Pairing (`src/net/`, `src/ui/panels/{media_library_panel,title_bar,modals}.cpp`)**:
     - Implemented `mini_json`, cross-platform `net_socket` (`poll()` / `WSAPoll()`, `getifaddrs()` / `GetAdaptersAddresses()`, multicast `239.255.88.67:42870` + subnet/loopback broadcast), `net_identity` (ECDSA P-256 self-signed X.509 v3 cert + HMAC-SHA256 mutual TOFU proofs), `http_tls` (multi-threaded HTTP/1.1 Keep-Alive + RFC 9110 `206 Partial Content` streaming Range server & client over TLS 1.3), and `LanMeshService` (`/hello`, `/pair/request`, `/pair/verify` with 3-attempt lockout, `/ping` EWMA RTT & reliability tracker, `/unpair`, and `/stream/<id>`).
     - Added `• Shared Libraries` (`LibraryNavNode::SharedLibraries`), `Options -> LAN Library Federation & Peers...`, and automatic Incoming 6-Digit PIN popup prompts.
  4. **Dual-OS Loopback Verification (`tests/test_lan_mesh.cpp`, `tests/test_ui_themes.cpp`)**:
     - Added the 7th CTest suite (`lan_mesh`) verifying `MiniJson`, `NetIdentity`, default-Off `share_on_lan` isolation, UDP beacon discovery, TLS 1.3 `/hello`, MITM cert-pin mismatch rejection, 3-strike wrong-PIN lockout, full 6-digit PIN mutual TOFU pairing, `/ping` RTT/reliability scoring, Keep-Alive HTTP `206` byte-range & suffix streaming (`403` on private folders, `416` on invalid ranges), offline transition, silent restart reconnection, and mutual unpairing across both Linux (`7/7` passing) and the live Windows 7 SP1 x64 QEMU VM (`7/7` passing).
- **Immediate Next Steps for Next Session**:
  1. Implement **Milestone `N1.2`** on `feat/lan-mesh`:
     - Revision-based `/xcmusic/v1/catalog/changes` delta sync (`remote_tracks`, `remote_autodj_analysis`, `remote_autodj_cues` + `waveform_blob` for owner-analyzed tracks, plus unshare tombstones) and `/xcmusic/v1/artwork/<id>`.
     - Multi-source `audio_hash` + `recording_key` deduplication (`Self > Reliable Online Peer > Lossless/Quality`), `COL_SOURCE = 28` (`"Local"`, `"Peer(s)"`, `"Both"`) + `"Play From Source -> ..."`, strict offline-peer exclusion from unified Search/Shuffle/AutoDJ, isolated local `remote_user_stats` + remote-aware History/Playlists/Queue, and Read-Only Metadata Inspector mode.
  2. Implement **Milestone `N1.3`** (`RemoteTrackCache` `256 KB` sparse chunked LRU + `TrackDecoder` callbacks + `UiAsyncWorker` AutoDJ Deck B `in_cue` pre-staging + hybrid local/LAN AutoDJ `T1`–`T10` verification).

### Session 28 — 2026-11-27: Release `v1.0.1` — Merge `feat/win7-port` into `develop` & `main`, Version Bump & Dual-OS Release Packaging
- **Completed**:
  1. **Branch Integration & `v1.0.1` Version Bump (`src/core/version.hpp`, `CMakeLists.txt`, `packaging/win7/xcmusic.{rc,manifest}`, `AGENTS.md`, `docs/*`)**:
     - Following real-hardware confirmation across both Linux and legacy Windows 7 systems, merged `feat/win7-port` (`--no-ff`) into `develop`.
     - Bumped application and resource metadata to **`v1.0.1`** (`1.0.1`, build date `2026-11-27`), and updated `AGENTS.md`, `docs/ROADMAP.md`, `docs/ARCHITECTURE.md`, and `docs/PROGRESS.md` to promote Windows 7 SP1+ x64 alongside Linux/Wayland on mainline `develop` and `main`.
  2. **Full Dual-OS Release Verification & Tagging (`dist/`, `main`)**:
     - Rebuilt and verified Linux `Debug` + `ctest -j6` (`6/6` passing), Windows 7 `Debug` (`0` warnings), `dist/xcMusic-v1.0.1-linux-x86_64.tar.gz` (`package_linux.sh`), and `dist/xcMusic-v1.0.1-win7-x64.zip` (`package_win7.sh`).
     - Merged `develop` $\rightarrow$ `main` (`--no-ff`), created annotated release tag **`v1.0.1`**, cleaned up the temporary `feat/win7-port` branch, and checked out `develop`.
- **Immediate Next Steps for Next Session**:
  1. Select and branch the next Parallel Long-Term Track off `develop`:
     - **Track N1 (`feat/lan-mesh`)**: LAN Library Federation (`/xcmusic/v1/*` HTTPS/TLS + mDNS/UDP peer discovery + PIN/TOFU pairing, `network_peers`/`remote_tracks` + compact MIR descriptor sync, and RT-safe `RemoteTrackCache` HTTP byte-range prefetching for hybrid local/LAN AutoDJ `T1`–`T10` mixing).
     - **Track N2 (`feat/wan-gateway`)**: Self-Hosted WAN Gateway (`xcMusic --gateway`, federated LAN catalog aggregation, on-the-fly Opus cellular transcoding, optional OpenSubsonic `/rest/*` compatibility layer, and native Android companion app).
  2. Or begin a UI facelift pass building on `_temp/UI_prototype.html`.

### Session 27 — 2026-11-27: Track W (`feat/win7-port`) — Native Win32 + Direct3D 9 / D3D11 WARP Backend, Memory & MIR RSS Optimization, Dynamic Subsystem Hibernation & Compact XGA UX
- **Completed**:
  1. **Native Win32 `HWND` + Direct3D 9 HAL / Direct3D 11 WARP Backend on Windows (`src/ui/app_window_win32.cpp`, `src/ui/imgui_dx11_win7.cpp`, `src/ui/app_window_sdl_gl.cpp`, `src/ui/app_window.*`, `CMakeLists.txt`, `scripts/package_win7.sh`)**:
     - Split `AppWindow` cleanly into shared cross-platform UI logic (`app_window.cpp`), a Linux `SDL3` + Wayland + OpenGL 3.3/2.1 backend (`app_window_sdl_gl.cpp`), and a zero-`SDL3`, zero-OpenGL native Windows 7+ backend (`app_window_win32.cpp` + `imgui_dx11_win7.cpp`), removing `<SDL3/SDL.h>` from `platform_desktop.hpp`, `platform_glass.hpp`, `wayland_blur.hpp`, `app_window.hpp`, and `modals.cpp`.
     - Implemented **Direct3D 9 Hardware (`D3DDEVTYPE_HAL`, `D3DPOOL_MANAGED` textures, `D3DERR_DEVICELOST` Ctrl+Alt+Del/UAC recovery)** as the primary Windows renderer for universal 2006–2012+ GPU support and minimal CPU/GPU strain, with automatic runtime-loaded built-in Windows 7 **`d3d11.dll` WARP** fallback (`vs_4_0_level_9_1` / `ps_4_0_level_9_1` precompiled DXBC blobs — zero `d3dcompiler_*.dll` dependency) for driverless `Standard VGA` systems and VMs.
     - Implemented borderless Win32 `CreateWindowExW` (`WM_NCCALCSIZE` Aero snap/shadow preservation, `WM_GETMINMAXINFO` `900×580` minimum size, `SPI_GETWORKAREA` startup bounds clamping, `WM_DROPFILES`, native async Win32 `GetOpenFileNameW` / `IFileOpenDialog` / `SHBrowseForFolderW` dialogs, and `MsgWaitForMultipleObjects` low-strain `~20 FPS` idle / `0 FPS` minimized pacing), shrinking `dist/xcMusic-v1.0.0-win7-x64.zip` from `7.1 MB` to `5.9 MB` (15 bundled MinGW DLLs, zero `SDL3.dll`, zero Mesa `opengl32.dll`).
  2. **Baseline RAM Parity (`~150 MB` $\rightarrow$ `32.68 MB`), Streaming MIR v5 & Post-Scan Heap Reclamation (`src/ui/theme.cpp`, `src/autodj/indexer.*`, `src/autodj/planner.cpp`, `src/db/`, `src/audio/replaygain_scanner.cpp`, `src/platform/platform_fs.*`)**:
     - Replaced heap-copied `.ttf`/`.ttc` font loading (`AddFontFromFileTTF` copying ~80–90 MB of CJK `.ttc` archives into private heap) with read-only OS memory-mapped views (`MappedFontCache`: `CreateFileMappingW`/`MapViewOfFile` on Win32, `mmap` on Linux with `FontDataOwnedByAtlas = false` — **0 MB private font heap**) and deduplicated Windows `%WINDIR%\Fonts` fallback scanning to 1 font per script family, reducing live Windows 7 Release RAM from **`~150 MB` down to `32.68 MB` Working Set (`21.68 MB` Private Commit)**.
     - Refactored `MirIndexer::analyze_single_file()` to stream `16384`-frame chunks directly into `44.1 kHz` planar `mid_pcm` / `side_pcm` vectors (with exact streaming linear resampling for `48 kHz` Opus/Vorbis, eliminating duplicate full-track `raw_lr` + `resampled_lr` stereo buffers), freed `mid_pcm`/`side_pcm` via `.swap()` immediately after cue extraction, capped concurrent full-song STFT workers to `<= 4`, bounded SQLite page cache to `4 MB` (`PRAGMA cache_size=-4096`), added targeted per-ID MIR loading in `AutoDjPlanner` for small queues (`<= 64`), and invoked `sqlite3_db_release_memory()` + OS heap compaction (`malloc_trim(0)` on Linux; `_heapmin()` + `HeapCompact` on Windows) after `LibraryScanner`, `MirIndexer`, and `ReplayGainScanner` batches (benchmarking `16 × 3.5 min = 56 min` stereo audio at **`314.4 MB` peak `VmHWM`** and **`17.8 MB` settled `VmRSS`**, just `+4.5 MB` over baseline at `97.7x RT/core`).
  3. **Dynamic Subsystem & GPU Texture Hibernation (`src/autodj/mixer.*`, `src/audio/audio_engine.*`, `src/ui/app_window*.cpp`)**:
     - Deferred `AutoDjMixer` heavy DSP allocations (`RubberBandStretcher` $\times 2$, `Freeverb`, `DubEcho`, `Varispeed`, `2 s` Deck A history buffer) until a transition is scheduled or triggered, and automatically hibernated them (`hibernate_heavy_dsp()`) whenever standard non-AutoDJ playback runs.
     - Gated `visualizer_ring_` SPSC pushes and `FftAnalyzer` FFTW computation behind `AudioEngine::set_visualizer_active(ui_visible)` (`0` pushes/FFTs when minimized or hidden to tray).
     - Added automatic GPU texture & FBO hibernation: Linux `AeroGlassRenderer` Kawase FBOs allocate lazily only on translucent Kawase themes; `spectrogram_tex_` frees when leaving `Spectrogram` mode; `editor_art_tex_` and `viewer_art_tex_` free immediately on modal close; and CPU RGBA pixel vectors (`up to 10 MB` `1600×1600`) `.swap()`-free right after GPU upload.
  4. **Compact XGA (`1024×768`) / WXGA (`1280×800`) Scaling, `"Help"` Hit-Test Fix, Button Centering & `1:1` Center-Cropped Cover Art (`src/ui/panels/*.cpp`, `src/ui/theme.*`, `tests/`)**:
     - Added `75%`, `85%`, and `90%` UI scale modes alongside automatic compact downscaling in `Auto (DPI / Resolution)` (`~0.75x–0.80x` at `1024×768`, `~0.85x–0.90x` at `1280×800`) and proportional Top Deck, EQ 11-slider, Library Tree, and Queue pane widths.
     - Fixed the unclickable top-bar `"Help"` button on lower resolutions by replacing the hardcoded `290px` drag threshold with dynamically measured `titlebar_drag_min_x_..titlebar_drag_max_x_` bounds (plus popup-open drag suppression) across both Win32 `WM_NCHITTEST` and Linux `SDL_SetWindowHitTest`.
     - Improved vertical/horizontal button label centering and prevented text clipping across toolbar, Transport, `[EQ] | [Options]`, `[Clear]`/`[Reset Sort]`/`[Rescan]`, `[Library Actions / Manage]`, and Queue buttons, and updated `draw_album_art_box()` to **center-crop** non-square cover art inside `1:1` preview boxes while keeping the click-to-open **Album Art Viewer** uncropped.
  5. **Documentation & `_temp/UI_prototype.html` Synchronization (`AGENTS.md`, `docs/ARCHITECTURE.md`, `docs/ROADMAP.md`, `_temp/UI_prototype.html`)**:
     - Updated `_temp/UI_prototype.html` to reflect the current production interface (`280px | 1fr | 220px | 400px` Top Deck, `[EQ] | [Options]`, 4 workspace tabs, relational `?` search bar, center-cropped `1:1` cover box, and parent-aligned queue dropdowns).
     - Updated `AGENTS.md`, `docs/ROADMAP.md`, and `docs/ARCHITECTURE.md`, adding **Section 6: End-to-End System Interoperation & Dynamic Resource Lifecycle** (complete sequence diagram, startup-to-shutdown walkthrough, and subsystem hibernation matrix).
- **Immediate Next Steps for Next Session**:
  1. Keep `feat/win7-port` ready for hands-on testing on both real legacy Windows 7 hardware (`dist/xcMusic-v1.0.0-win7-x64.zip`) and Linux (`dist/xcMusic-v1.0.0-linux-x86_64.tar.gz`); once the user signs off, merge `feat/win7-port` $\rightarrow$ `develop` (and optionally tag a dual-platform `v1.1.0` release on `main`).
  2. Begin future UI facelift design iterations on top of the updated `_temp/UI_prototype.html` or start parallel feature tracks (`Track N1: feat/lan-mesh` or `Track N2: feat/wan-gateway`).

### Session 26 — 2026-11-26: Track W (`feat/win7-port`) — Full Windows 7 SP1 x64 Port Implementation, Live VM Verification & Portable Packaging
- **Completed**:
  1. **Live Windows 7 SP1 x64 Automation Bridge & Toolchain Bootstrap (`tools/`, `scripts/`, `third_party/`)**:
     - Updated `scripts/setup_deps.sh` and `.gitignore` to vendor header-only `third_party/xxhash/xxhash.h` (`XXH_INLINE_ALL`) and static `third_party/rubberband/single/RubberBandSingle.cpp` (`rubberband_win` CMake target).
     - Implemented `tools/xcm_win7_agent.cpp` (installed into `%LOCALAPPDATA%\xcMusicAgent\xcm_win7_agent.exe` + `Startup` in the Windows 7 SP1 x64 QEMU VM `win7-sp1`), `tools/win7_set_res.cpp` (`1440×900×32` desktop mode), and host job/screenshot driver `scripts/win7_vm_run.py` over `<repo>/vm_share` (`Z:\`).
  2. **Milestone W1 — Platform Abstraction Layer, OpenGL 2.1 Fallback & Win32 Desktop Service (`src/platform/`, `src/core/`, `src/ui/`)**:
     - Added `src/platform/platform_fs.{hpp,cpp}` providing UTF-8 $\leftrightarrow$ UTF-16 conversion (`MultiByteToWideChar` / `WideCharToMultiByte`), `fs_from_utf8`, `fs_to_utf8`, `fopen_utf8` (`_wfopen`), `is_file_writable_utf8` (`_waccess`), case-insensitive Win32 `path_is_within_directory`, RFC-compliant Windows `file:///C:/...` URI formatting, logical drive & removable drive enumeration (`GetLogicalDrives` / `GetDriveTypeW`), `FOLDERID_Music` discovery, and temp cover-art cache path resolution.
     - Updated `src/core/app_paths.cpp` and `src/ui/theme_loader.cpp` for Windows (`GetModuleFileNameW`, `%LOCALAPPDATA%\xcMusic\xcmusic.db` via `SHGetKnownFolderPath(FOLDERID_LocalAppData)`, `%APPDATA%\xcMusic\themes` via `FOLDERID_RoamingAppData`, and `--portable` beside `xcMusic.exe`).
     - Implemented `src/platform/win32_desktop_service.cpp` + `src/platform/platform_desktop.hpp` fulfilling the `mpris_service.h` interface natively on Windows 7: `Shell_NotifyIconW` system tray icon + UTF-16 track tooltip + right-click context menu, `WM_APPCOMMAND` + `RegisterHotKey` (`VK_MEDIA_*`) media key dispatch, Windows 7 `ITaskbarList3` taskbar progress bar (`TBPF_NORMAL` / `TBPF_PAUSED`) + 3 Aero Peek thumbnail buttons (`Prev`, `Play/Pause`, `Next`), `SHOpenFolderAndSelectItems` (`Explore Item Folder`), and real Win32 message-loop verification (`xcm_mpris_verify_loopback`).
     - Upgraded `src/ui/app_window.{hpp,cpp}` and `src/ui/aero_glass.{hpp,cpp}` to support **OpenGL 3.3 Core (`#version 330 core`)** primary context creation with automatic **OpenGL 2.1 (`#version 120` + VBO quad + `GL_EXT_framebuffer_object`)** fallback (`XCMUSIC_FORCE_GL21=1` or drivers reporting `< 3.3`), and fixed `main.cpp` / `AppWindow::shutdown()` teardown ordering so `window.shutdown()` detaches Win32 subclassing prior to `xcm_mpris_destroy()`.
  3. **Milestone W2 — End-to-End UTF-16 Audio/TagLib/DB I/O, Windows Audio Backends & DWM Aero Glass (`src/audio/`, `src/db/`, `src/ui/`, `src/platform/win32_dwm_glass.cpp`)**:
     - Wired `miniaudio` Windows backend priorities (`WASAPI`, `DirectSound`, `WinMM`) in `src/audio/audio_engine.cpp` and `src/ui/panels/top_deck.cpp`.
     - Converted all file opens across `src/audio/decoder.cpp` (`ma_decoder_init_file_w`, `ov_open_callbacks`, `op_open_callbacks` with 64-bit `_fseeki64`/`_ftelli64` over `_wfopen`), `src/db/library_scanner.cpp` (`TagLib::FileRef(const wchar_t*)` + UTF-16 cover art reading), `src/db/database.cpp`, `src/ui/ui_state_*.cpp` (`.m3u8` import/export & directory walks), `src/ui/panels/{browser_panel,modals}.cpp` (including Windows `[C:\]` / `[Z:\]` drive buttons), and `src/main.cpp` (`CommandLineToArgvW` + `AttachConsole`).
     - Added Windows 7 font discovery in `src/ui/theme.cpp` (`%WINDIR%\Fonts`: `Consolas`, `Segoe UI` Latin/Cyrillic/Greek, `Meiryo` Japanese `.ttc`, `Microsoft YaHei` CJK `.ttc`, `Malgun Gothic` Korean, `Tahoma`).
     - Implemented `src/platform/win32_dwm_glass.cpp` (`PlatformBackdropBlur`) dynamically loading `dwmapi.dll` (`DwmIsCompositionEnabled` / `DwmEnableBlurBehindWindow`) for native Windows 7 DWM Aero Glass with automatic Kawase OpenGL fallback when DWM composition is disabled.
  4. **Milestone W3 — Windows Resources, Cross-Platform CMake, Portable Zip Packaging & Full Verification (`CMakeLists.txt`, `packaging/win7/`, `scripts/`, `tests/`)**:
     - Added `scripts/gen_win_icon.py`, multi-resolution `assets/icons/xcmusic.ico` (`16/32/48/256`), `packaging/win7/xcmusic.manifest` (Win7–Win11 `supportedOS` + `dpiAware`), and `packaging/win7/xcmusic.rc` (`IDI_ICON1` + `VS_VERSION_INFO`), compiled via `windres` (`-mwindows` GUI subsystem for `xcMusic.exe`, console subsystem for `xcMusic_tests.exe`).
     - Added Track W multi-script UTF-8/UTF-16 round-trip verification (Cyrillic, Japanese, Korean, Latin-Extended paths across TagLib, `TrackDecoder`, cover art, SQLite WAL, and `.m3u8`) in `tests/test_db_library.cpp` and live `WASAPI | DirectSound | WinMM` hardware backend cycling in `tests/test_audio_dsp.cpp`.
     - Implemented `scripts/build_win7.sh` and `scripts/package_win7.sh` assembling `dist/xcMusic-v1.0.0-win7-x64.zip` (`7.1 MB`) + `.sha256` with automated PE import auditing (17 PE binaries verified: 0 Win8+/UCRT imports, 0 unresolved DLLs, 0 test/demo symbols, 5 themes).
     - Verified all 4 build targets (`Linux Debug + CTest 6/6`, `Linux Portable Release .tar.gz`, `Win7 Debug + native Win7 VM CTest 6/6`, and `Win7 Portable Release .zip` including live `1440×900` Windows 7 desktop runs in both OpenGL 3.3 Core and OpenGL 2.1 `windows7_aero` modes with clean `WM_CLOSE` exit `0x00000000`).
- **Immediate Next Steps for Next Session**:
  1. Keep `feat/win7-port` available for user hands-on testing on Windows 7 SP1 x64 (`dist/xcMusic-v1.0.0-win7-x64.zip` or `C:\Users\xcmdev\xcMusic_portable\` inside `win7-sp1`); once the user signs off on stability, merge `feat/win7-port` $\rightarrow$ `develop` (and optionally tag a dual-platform `v1.1.0` release on `main`).
  2. Or begin one of the remaining parallel feature tracks off `develop` (`Track N1: feat/lan-mesh` or `Track N2: feat/wan-gateway`).

### Session 25 — 2026-11-26: Track W (`feat/win7-port`) — Readiness Audit, Toolchain & QEMU/KVM VM Specification
- **Completed**:
  1. **Branch Initialization & Workspace Staging (`.gitignore`, `vm_share/`)**:
     - Created dedicated feature branch `feat/win7-port` off `develop` (`v1.0.0`) so mainline `develop` and `main` remain untouched until the Windows 7 port is fully verified.
     - Created git-ignored `vm_share/{agent,jobs,results,stage,mesa}` inside the repository root for zero-copy QEMU SMB sharing (`\\10.0.2.4\qemu` $\rightarrow$ `Z:\`) with the Windows 7 SP1 x64 VM.
  2. **Host Toolchain & PE Import Audit (`/usr/x86_64-w64-mingw32/sys-root/mingw/`)**:
     - Verified installed Fedora 44 `mingw64-SDL3-3.4.20`, `mingw64-crt-13.0.0`, `mingw64-winpthreads-13.0.0`, `mingw64-libstdc++-16.2.1`, and `mingw64-libgcc-16.2.1` via `objdump -p`: all link `msvcrt.dll` (not UCRT) and contain zero Windows 8+/10+ static PE imports (`WaitOnAddress`, `GetSystemTimePreciseAsFileTime`, `CreateFile2`, etc.).
     - Specified missing Fedora host packages (`mingw64-gcc`, `mingw64-gcc-c++`, `mingw64-headers`, `mingw64-sqlite`, `mingw64-taglib`, `mingw64-libogg`, `mingw64-libvorbis`, `mingw64-opus`, `mingw64-opusfile`, `mingw64-freetype`, `mingw64-fftw`, plus QEMU/KVM `@virtualization` & `samba`).
  3. **Finalized Track W Design & Testing Decisions**:
     - **Hypervisor**: **QEMU / KVM (`virt-manager` on `qemu:///session`)** stored at `/home/extreme/_Data/VMs/win7-sp1-x64/`, paired with **Mesa3D `opengl32.dll` (`llvmpipe` x64)** to test both OpenGL 3.3 Core and OpenGL 2.1 (`MESA_GL_VERSION_OVERRIDE=2.1`) rendering paths.
     - **VM Automation**: Workspace shared folder (`<repo>/vm_share` $\rightarrow$ `Z:\`) + self-compiled Win32 Session-1 Startup Agent (`xcm_win7_agent.exe`) + `virsh -c qemu:///session` CLI for automated CTest runs, live GUI/audio/tray testing, and desktop screenshot capture inside Session 1.
     - **OpenGL Rendering**: OpenGL 3.3 Core (`#version 330 core`) primary with automatic OpenGL 2.1 (`#version 120`) fallback for older Win7 GPUs and VMs, plus runtime-loaded Win7 DWM Aero Glass (`DwmIsCompositionEnabled` / `DwmEnableBlurBehindWindow` with Kawase GL fallback).
     - **Dependencies**: Vendor header-only `xxhash.h` and static `RubberBand` in `third_party/`, link remaining libraries via Fedora `mingw64-*` packages, and bundle runtime `.dll`s cleanly in `scripts/package_win7.sh`.
- **Immediate Next Steps for Next Session** (once host `dnf` packages and Win7 QEMU VM are provisioned):
  1. Extend `scripts/setup_deps.sh` (or `scripts/setup_deps_win7.sh`) to fetch `third_party/xxhash/xxhash.h` and `third_party/rubberband/`, and add `scripts/build_win7.sh` (`mingw64-cmake` targeting `_WIN32_WINNT=0x0601` into `build-win64/`).
  2. Build and install `tools/xcm_win7_agent.cpp` (`Z:\agent\xcm_win7_agent.exe`) into the Windows 7 VM Startup folder and verify end-to-end automated execution + screenshot capture.
  3. Begin **Milestone W1**: extract `src/platform/` (`platform_paths`, `platform_fs` UTF-8 $\leftrightarrow$ UTF-16, `platform_desktop`, `platform_glass`, `platform_fonts`), add OpenGL 2.1 fallback support, and verify `SDL3` + OpenGL + `miniaudio` WASAPI startup inside the Windows 7 SP1 x64 VM.

### Session 24 — 2026-11-25: Phase 17 (`v1.0.0`) — Linux Portable Client Packaging & Production Release
- **Completed**:
  1. **CMake Portable `$ORIGIN/lib` RPATH, Install Rules & Version Bump (`CMakeLists.txt`, `src/core/version.hpp`, `.gitignore`)**:
     - Bumped version to `v1.0.0` (`1.0.0`, `2026-11-25`) and added `dist/` to `.gitignore`.
     - Configured `xcMusic` target with `BUILD_RPATH "$ORIGIN/lib"`, `INSTALL_RPATH "$ORIGIN/lib"`, `INSTALL_RPATH_USE_LINK_PATH FALSE`, and `-Wl,--disable-new-dtags` on Linux/ELF (`DT_RPATH` so bundled shared libraries and their transitive dependencies resolve cleanly from `./lib/` without requiring `patchelf`).
     - Added `CMakeLists.txt` `install(...)` rules staging `xcMusic`, `themes/*.theme`, `assets/`, `LICENSE.md`, `packaging/xcMusic.desktop`, `packaging/run_xcmusic.sh`, and `packaging/install_desktop.sh`.
  2. **Application Icons, Desktop Identity & Portable Path Discovery (`assets/icons/`, `src/ui/app_window.cpp`, `src/ui/theme_loader.cpp`, `src/ui/panels/modals.cpp`, `src/main.cpp`)**:
     - Created vector SVG icon `assets/icons/xcmusic.svg` (`256×256` viewBox) and rendered transparent RGBA PNG `assets/icons/xcmusic.png` (`256×256`).
     - Set SDL3 application metadata and Wayland `SDL_HINT_APP_ID = "xcmusic"` (matching `xcmusic.desktop`, `StartupWMClass=xcmusic`, and MPRIS2 `DesktopEntry="xcmusic"`) and applied `assets/icons/xcmusic.png` via `SDL_SetWindowIcon` in `AppWindow::init()`.
     - Updated `ThemeRegistry::bundled_themes_dir()` (`src/ui/theme_loader.cpp`) and `[Open Local LICENSE.md]` (`src/ui/panels/modals.cpp`) to resolve `<exe_dir>/...` first (then `<exe_dir>/../...`, then CWD) so portable/installed bundles are never shadowed by unrelated CWD directories.
     - Audited `About xcMusic` acknowledgements (confirmed zero `libFLAC`, all 14 active dependencies listed accurately) and added `--print-paths` CLI diagnostics to `src/main.cpp`.
  3. **Portable Packaging Templates & Automated Verification Script (`packaging/`, `scripts/package_linux.sh`)**:
     - Added Freedesktop desktop template `packaging/xcMusic.desktop`, portable launcher `packaging/run_xcmusic.sh` (sets `LD_LIBRARY_PATH` and defaults to `--portable` unless `--xdg` or `--db-path` is passed), and user-space `packaging/install_desktop.sh` (`--portable` / `--uninstall`, installing `xcmusic.desktop` + hicolor SVG/PNG icons under `$XDG_DATA_HOME`).
     - Implemented `scripts/package_linux.sh`: configures and builds a clean Release build (`XCMUSIC_BUILD_TESTS=OFF`), installs into staging, strips `xcMusic`, performs transitive `ldd` collection of non-core runtime `.so` libraries (`libSDL3`, `libsqlite3`, `libtag`, `librubberband`, `libfftw3`/`libfftw3f`, `libsamplerate`, `libxxhash`, `libopusfile`/`libopus`, `libvorbisfile`/`libvorbis`, `libogg`) while excluding ABI-bound base/C++/GPU/Wayland/X11/systemd/audio/font/GLib system libraries, packages `dist/xcMusic-v1.0.0-linux-x86_64.tar.gz` + `.sha256`, and runs full post-package verification in a clean `/tmp` directory outside the repository tree (`$ORIGIN/lib` RPATH, stripped binary, zero test/demo strings, zero unresolved `ldd` symbols with `LD_LIBRARY_PATH` unset, relative `themes/` 5/5 + `LICENSE.md` + `--portable` + XDG `--print-paths`, `install_desktop.sh` + `desktop-file-validate` + `--uninstall`).
  4. **Verification & `v1.0.0` Production Release (`docs/*`, `AGENTS.md`)**:
     - Verified zero compiler warnings across both `Debug` (`./scripts/build.sh Debug`, 6/6 CTest suites passing) and `Release` (`./scripts/package_linux.sh`, all post-package checks passing).
     - Updated `docs/ROADMAP.md`, `docs/PROGRESS.md`, `docs/ARCHITECTURE.md`, and `AGENTS.md`, committed on `develop`, merged `--no-ff` to `main`, tagged `v1.0.0`, and returned to `develop`.
- **Immediate Next Steps for Next Session**:
  - Choose and branch a Parallel Long-Term Development Track off `develop`:
    - **Track W (`feat/win7-port`)**: Windows 7 SP1 x64 native port (`src/platform/` abstraction, SDL3 Win7 compatibility gate, UTF-16 I/O, native DWM Aero Glass).
    - **Track N1 (`feat/lan-mesh`)**: LAN library federation (`/xcmusic/v1/*` HTTPS + mDNS/PIN/TOFU pairing, MIR sync, RT-safe HTTP Range prefetch cache for hybrid local/streamed AutoDJ).
    - **Track N2 (`feat/wan-gateway`)**: Self-hosted WAN gateway (`--gateway`, Opus transcoding, OpenSubsonic `/rest/*` compatibility) & native Android companion app.

### Session 23 — 2026-11-24: Phase 16 (`v0.9.0`) — Expanded Classical DSP AutoDJ Transition Engine (`T5`–`T10`)
- **Completed**:
  1. **MIR `v5` Stereo-Width & Percussive-Density Features with `v4` Compatibility (`src/autodj/autodj_types.h`, `src/autodj/indexer.cpp`, `src/db/database.{hpp,cpp}`, `src/ui/ui_state*`)**:
     - Added `kMinPlayableMirVersion = 4` alongside bumped `kCurrentMirVersion = 5`, preserving Phase 9's non-forcing upgrade policy: existing `v4` tracks remain playable in AutoDJ (`T1`–`T4` + `T6`–`T8`) without blocking while staying eligible for on-demand `[Analyze MIR]` upgrade to `v5` (`T5`, `T9`, `T10`).
     - Added per-cue `side_mid_ratio` ($\text{RMS}(S)/\text{RMS}(M)$ over each cue's phrase window) and `onset_density` (normalized `[0, 1]` percussive transient density using adaptive relative prominence + absolute flux floor + 70 ms refractory peak picking so sustained multi-tone pads score near zero while drum breaks score high) to `CuePoint` and `autodj_cues` (with automatic `ALTER TABLE` migrations).
  2. **New Classical DSP Transition Primitives (`src/dsp/dsp_primitives.{h,c}`, `src/autodj/mixer.{hpp,cpp}`)**:
     - Implemented `xcm_biquad_set_bandpass` (0 dB peak constant-skirt BPF) and frequency-clamped `xcm_biquad_set_lowpass_bw2`.
     - Implemented **`xcm_ms_carve_t`**: Stereo $L/R \leftrightarrow M/S$ matrix with 4th-order (24 dB/oct) sweeping Mid HPF (transparent passthrough at 20 Hz) and independent Mid/Side gain envelopes.
     - Implemented **`xcm_freeverb_t`**: 8 parallel LPF-damped combs + 4 series allpass filters per channel with exact sample-rate-calibrated RT60 decay (`3–5 s`), sweeping resonant HPF (`20 Hz -> 2 kHz`), and normalized M/S stereo width ramp.
     - Implemented **`xcm_varispeed_t`**: 4-point cubic Hermite (Catmull-Rom) variable-rate stereo buffer reader with per-sample rate/gain interpolation and sweeping LPF, paired with a rolling `2.0 s` Deck A history buffer inside `AutoDjMixer`.
     - Implemented **`MicroLoopRiser`**: Zero-crossing-snapped 1-beat slice with `3.5 ms` C1-continuous Hann crossfade wrap across dynamic subdivisions (`1 -> 1/2 -> 1/4 -> 1/8 -> 1/16` beat) and Hermite pitch-rise (`+0..+3.5` semitones).
     - Implemented **`xcm_transient_gate_t`**: `1–4 kHz` sidechain BPF + dual-timescale envelope follower isolating sharp percussive hits on Deck A to momentarily duck Deck A and open Deck B's VCA gate.
  3. **Refined `T1` & `T5`–`T10` Mixing Templates (`src/autodj/autodj_types.h`, `src/autodj/mixer.{hpp,cpp}`)**:
     - Refined **`T1` (`Phrase Blend + Bass Swap`)** with a razor-sharp phrase-downbeat raised-cosine low-end hand-off keeping Deck B's low band muted right up to the exact downbeat swap.
     - Implemented **`T5` (`M/S Center-Channel Carve`)**, **`T6` (`Wash-Out Reverb Drop`)**, **`T7` (`Vinyl Brake Cut`)**, **`T8` (`Backspin Cut`)**, **`T9` (`Micro-Loop Riser Roll`)**, and **`T10` (`Transient-Gated Chop`)** via `AutoDjMixer::compute_template_dsp_params` and `template_uses_stretcher` (`T4`/`T6`/`T7`/`T8` drop unstretched at native tempo; `T1`/`T2`/`T3`/`T5`/`T9`/`T10` phase-lock via RubberBand with clean post-promotion glide/drain).
  4. **Expanded Decision Matrix, Arousal/FX Gating & `[AutoDJ]` UI (`src/autodj/planner.{hpp,cpp}`, `src/ui/panels/autodj_panel.cpp`, `src/ui/ui_state_session.cpp`, `src/db/database.*`)**:
     - Upgraded `AutoDjPlanner::evaluate_cue_pair` across `T1`–`T10` using BPM delta, Camelot key distance, vocal activity, `side_mid_ratio`, `onset_density`, section roles, and track arousal, while gating `T5`/`T9`/`T10` to MIR `v5` tracks and gating `T7`–`T10` FX transitions both automatically by track arousal/energy and via the persisted `"Allow FX Transitions"` toggle (`player_session.autodj_allow_fx_transitions`).
     - Added the `[FX: ON]` / `[FX: OFF]` toggle, `v4 -> v5` upgrade indicator, musical template labels, and live Classical DSP activity badges/meters (M/S Carve, Reverb Wash + Width, Brake/Backspin speed, Micro-Loop `1/1..1/16` + pitch rise, Transient Gate) in `[AutoDJ]`.
  5. **Verification & `v0.9.0` Release (`tests/test_autodj.cpp`, `tests/test_ui_themes.cpp`, `src/core/version.hpp`, `CMakeLists.txt`, `docs/*`)**:
     - Added Phase 16 unit and live integration tests verifying MIR `v5` extraction + SQLite round-trip, `v4` backward compatibility + non-forced upgrade to `v5`, all 5 new Classical DSP primitives, refined `T1`, end-to-end live `AudioEngine`/`AutoDjMixer` promotion for all `T5`–`T10` templates, the complete `T1`–`T10` planner decision matrix, automatic calm-track arousal gating, `"Allow FX Transitions"` toggle + persistence, and headless ImGui rendering of all `T5`–`T10` UI indicators.
     - Bumped version to `v0.9.0`, verified zero-warning `Debug` (6/6 CTest suites passing) and `Release` (`XCMUSIC_BUILD_TESTS=OFF`) builds, merged `develop` $\rightarrow$ `main`, tagged `v0.9.0`, and switched back to `develop`.
- **Immediate Next Steps for Next Session**:
  1. Begin **Phase 17 (`v1.0.0`: Linux Portable Client Packaging & Production Release)** on `develop`:
     - Configure Release install & `$ORIGIN/lib` RPATH rules in `CMakeLists.txt`.
     - Implement `scripts/package_linux.sh` assembling `dist/xcMusic-<version>-linux-x86_64.tar.gz` (stripped Release binary, `ldd`-collected non-core runtime `.so` libraries excluding ABI-bound base/GPU/Wayland/systemd libs, `themes/*.theme`, `assets/`, `LICENSE.md`, `xcMusic.desktop`, `run_xcmusic.sh`, and `install_desktop.sh`) with automated post-package verification.
     - Audit `About xcMusic` acknowledgements (remove unused `libFLAC`), verify Debug/Release builds, `ctest`, and portable tarball execution outside the repo tree, bump to `v1.0.0`, merge `develop` $\rightarrow$ `main`, and tag `v1.0.0`.

### Session 22 — 2026-11-24: Phase 15 (`v0.8.1`) — Relational Numeric Search & High-Resolution Album Art Viewer
- **Completed**:
  1. **Relational Numerical Search Engine (`src/ui/ui_state.hpp`, `src/ui/ui_state_search.cpp`, `src/ui/panels/modals.cpp`)**:
     - Added `SearchCompareOp` (`Eq`, `Lt`, `Le`, `Gt`, `Ge`) to `SearchQueryClause` and upgraded `UiState::parse_search_query` / `matches_search_query` to support both direct operator forms (`?year<2017`, `?year<=2016`, `?bpm>=124`, `?rating>3`) and operator-after-equals forms (`?year=<2017`, `?bpm=>=124`, `?rating=>3`) with optional quoting (preserving literal `<` / `>` inside quoted text fields such as `?title="<3 Classic"`).
     - Enabled relational filtering across all 12 numerical track attributes with unit parsing: `year` / `date`, `track` / `tracknum` / `tracknumber`, `disc` / `discnum` / `discnumber`, `rating`, `bpm` (optional `bpm`), `length` / `duration` (`MM:SS`, `HH:MM:SS`, seconds/`s`/`m`/`h`), `bitrate` (`kbps`), `playcount` / `plays`, `filesize` / `size` (bytes, `KB`/`MB`/`GB` binary 1024-based), `samplerate` (`Hz`/`kHz`), `trackgain` / `track_gain` (`dB`), and `albumgain` / `album_gain` (`dB`).
     - Strictly excluded unset/missing metadata values (`0` for `year`/`track`/`disc`/`bpm`/`bitrate`/`samplerate`/`size`/`length` and absent ReplayGain) from `<` / `<=` comparisons while allowing legitimate `0` values on `rating` and `playcount`.
     - Updated `Help -> Search Query Reference...` (`render_search_help_modal`) with relational syntax, supported numeric fields, unit suffixes, unset-value exclusion behavior, and compound `&` range examples.
  2. **Quality Area-Averaged Downsampling & High-Resolution Album Art Viewer (`src/db/library_scanner.*`, `src/ui/ui_async_worker.*`, `src/ui/ui_state.*`, `src/ui/ui_state_core.cpp`, `src/ui/panels/top_deck.cpp`, `src/ui/panels/modals.cpp`, `src/ui/app_window.*`)**:
     - Replaced nearest-neighbor `256×256` resampling in `decode_rgba_and_downsample` with exact 2D fractional area-averaged box resampling and added `LibraryScanner::extract_cover_art(filepath, max_dim, CoverArtDecoded&, resolve_art_uri)` returning native dimensions (`original_width × original_height`) and artwork source (`CoverArtSource::Embedded` vs `CoverArtSource::Folder` + label).
     - Added a 5th latest-wins async decode lane (`enqueue_viewer_cover` up to `1600×1600`) to `UiAsyncWorker`, GPU texture upload/cleanup (`viewer_art_gl_tex_` / `update_viewer_art_texture()`), and `UiState::open_album_art_viewer()` / `close_album_art_viewer()`.
     - Made both the Top Deck `135×135` Album Art box and the Metadata Editor `File Properties & Artwork` cover preview clickable (with hand cursor, accent highlight border, zoom indicator, and native resolution/source tooltip) to launch the centered **Album Art Viewer** modal preserving aspect ratio (nested cleanly on top of Metadata Editor without closing unsaved edits), displaying track/artist/album caption, original resolution (`W × H px`), and artwork source, dismissible via click-outside, `Esc`, or `[Close]`.
  3. **Verification & `v0.8.1` Release (`tests/test_helpers.*`, `tests/test_db_library.cpp`, `tests/test_ui_themes.cpp`, `src/core/version.hpp`, `CMakeLists.txt`, `docs/*`)**:
     - Added `write_test_checkerboard_png` helper and Phase 15 verification tests covering all relational operators, both syntax forms, all 12 numeric fields and unit suffixes, unset-value exclusion, compound `&` range chaining, mathematical proof of 2D area-averaged downsampling (2000×1000 1px checkerboard -> ~128 gray 256×128 thumbnail), 1600×800 aspect-preserved high-res viewer decode with native 2000×1000 metadata, and headless Dear ImGui rendering of both Top Deck and nested Metadata Editor Album Art Viewer modals.
     - Bumped version to `v0.8.1`, verified zero-warning `Debug` (6/6 CTest suites passing) and `Release` (`XCMUSIC_BUILD_TESTS=OFF`) builds, merged `develop` $\rightarrow$ `main`, tagged `v0.8.1`, and switched back to `develop`.
- **Immediate Next Steps for Next Session**:
  1. Begin **Phase 16 (`v0.9.0`: Expanded Classical DSP AutoDJ Transition Engine `T5`–`T10`)** on `develop`:
     - Bump `kCurrentMirVersion` from `4` to `5` (preserving Phase 9 non-forcing `v4` compatibility) and extract per-cue `side_mid_ratio` and `onset_density` in `MirIndexer` + `autodj_cues`.
     - Implement new Classical DSP transition primitives (`xcm_ms_carve_t`, `xcm_freeverb_t`, 4-point Hermite variable-rate buffer reader, windowed micro-loop riser engine, and `xcm_transient_gate_t`), refine `T1` bass-swap hand-off, implement `T5`–`T10`, expand the `AutoDjPlanner` decision matrix with arousal/FX gating + persisted `"Allow FX Transitions"` toggle, and add full DSP/planner tests in `tests/test_autodj.cpp`.

### Session 21 — 2026-11-24: Phase 14 (`v0.8.0`) — Test Suite Extraction, Core Architecture Hardening & Codebase Optimization
- **Completed**:
  1. **Modular Test Suite Extraction & Build Hygiene (`CMakeLists.txt`, `src/main.cpp`, `tests/*`, `scripts/build.sh`, `scripts/setup_deps.sh`, `AGENTS.md`)**:
     - Split shared non-entrypoint sources into internal static library `xcmusic_core` linked by both `xcMusic` and optional `xcMusic_tests`.
     - Added `-DXCMUSIC_BUILD_TESTS=ON|OFF` (default `ON` in `Debug`, `OFF` in `Release`), registering 6 parallel-safe CTest suites under `tests/` (`db_library`, `audio_dsp`, `autodj`, `replaygain`, `ui_themes`, `mpris`) plus `--diagnose-library <folder>` in `tests/test_main.cpp`.
     - Completely removed all verification/test code (`run_headless_verification`, `write_test_wav_file`, `AppWindow::verify_headless_ui_pass`, `AppWindow::verify_full_table_autofit_headless`) from shipped `xcMusic` (using `friend struct AppWindowTestAccessor` for headless UI tests).
     - Slimmed `src/main.cpp` to a clean ~120-line production entrypoint supporting `-h`/`--help`, `-v`/`--version`, `--portable`, `--db-path <path>`, and optional audio file/folder CLI launch arguments.
     - Removed unused `imgui_demo.cpp` from `imgui` and dropped dead `libFLAC` (`flac`) linkage (FLAC decoding is provided by `miniaudio` `dr_flac`), adding optional `fontconfig` detection (`XCMUSIC_HAS_FONTCONFIG`).
  2. **Audio Engine & Real-Time Thread-Safety Hardening (`src/dsp/dsp_primitives.*`, `src/audio/audio_engine.*`, `src/ui/panels/top_deck.cpp`)**:
     - Fixed the `xcm_spsc_clear(&master_ring_)` SPSC ownership violation by adding atomic `flush_requested` (`xcm_spsc_request_flush` / `xcm_spsc_is_flush_pending`) drained strictly on the single consumer inside `xcm_spsc_pop()` (`ma_data_callback`), upgrading `read_pos` loads in `xcm_spsc_available_*` to `__ATOMIC_ACQUIRE`, and removing unused duplicate `deck_a_xo_` / `deck_b_xo_` fields.
     - Eliminated the UI/DSP data race on `master_eq_` by removing mutable `master_eq()` exposure and synchronizing EQ enable, preamp, and 10-band gains via lock-free atomics + version counter (`sync_master_eq_on_dsp_thread()`) at DSP block boundaries.
     - Wired Top Deck `[Options]` **Audio Backend** (`PipeWire`, `PulseAudio`, `ALSA Direct`) and **Buffer Latency** (`4..40 ms`) into `AudioEngine::start_device()` and live `AudioEngine::reconfigure_output()` (`ma_context_init` backend priority, `periodSizeInFrames`, dynamic ring-buffer headroom) while preserving playback position and active decoders.
  3. **UI State Modularization, Dirty Session Persistence, Non-Blocking I/O, XDG Paths & Fontconfig (`src/core/app_paths.*`, `src/ui/ui_async_worker.*`, `src/ui/ui_state_*.cpp`, `src/db/database.*`, `src/autodj/planner.*`, `src/ui/theme.cpp`)**:
     - Refactored monolithic ~5,000-line `src/ui/ui_state.cpp` into 6 cohesive modules: `ui_state_core.cpp`, `ui_state_search.cpp`, `ui_state_queue.cpp`, `ui_state_metadata.cpp`, `ui_state_autodj.cpp`, and `ui_state_session.cpp`.
     - Added separate `session_dirty_` / `queue_dirty_` tracking with `xxHash64` snapshots and selective `DatabaseManager::save_session_state(..., write_session_row, write_queue)` so idle 5-second autosaves perform zero SQLite writes and session-only changes skip rewriting `session_queue`.
     - Added `UiAsyncWorker` (4 latest-wins generation-tagged lanes) and O(1) `std::shared_ptr<const GraphSnapshot>` cloning in `AutoDjPlanner::clone_for_async_planning()` to offload cover art decoding, AutoDJ Beam Search + Deck B preloading, and standard next-track preloading off the UI render thread.
     - Implemented `resolve_database_path()` (`src/core/app_paths.*`) defaulting to `$XDG_DATA_HOME/xcMusic/xcmusic.db` (`~/.local/share/xcMusic/xcmusic.db`) with crash-safe, WAL-aware `sqlite3_backup` migration from legacy `./xcmusic.db` (preserving original), plus `--portable` alongside the executable.
     - Upgraded `configure_multilingual_fonts()` (`src/ui/theme.cpp`) to distro-agnostic Fontconfig (`FcCharSet` / monospace family + `.ttc` `FontNo` face-index support) with bundled `assets/fonts/` probe and multi-distro fallback paths.
  4. **Verification & `v0.8.0` Release**:
     - Added dedicated Phase 14 tests covering concurrent 3-thread SPSC flush stress, concurrent UI/DSP atomic EQ stress, backend/latency scaling, dirty-tracked 0-write idle autosave & selective queue writes, XDG/portable/WAL-safe legacy DB migration, O(1) planner snapshot + async AutoDJ Deck B preload, async cover art + next-track preload, and distro-agnostic Fontconfig Unicode glyph rendering.
     - Verified zero-warning `Debug` build with `ctest -j6` (6/6 passing) and clean `Release` build (`XCMUSIC_BUILD_TESTS=OFF`, no `xcMusic_tests`, no `libFLAC`, zero test/demo symbols in `xcMusic`).
     - Bumped version to `v0.8.0`, merged `develop` $\rightarrow$ `main`, tagged `v0.8.0`, and switched back to `develop`.
- **Immediate Next Steps for Next Session**:
  1. Begin **Phase 15 (`v0.8.1`: Relational Numeric Search & High-Resolution Album Art Viewer)** on `develop`:
     - Extend `ParsedSearchQuery`, `UiState::parse_search_query`, and `matches_search_query` (`src/ui/ui_state_search.cpp`) with relational operators (`=`, `<`, `<=`, `>`, `>=`) across all 12 numerical fields (`year`, `track`, `disc`, `rating`, `bpm`, `length`/`duration`, `bitrate`, `playcount`, `filesize`, `samplerate`, `trackgain`, `albumgain`), excluding unset values on `<`/`<=`, and update `Help -> Search Query Reference...`.
     - Upgrade cover-art downsampling to quality area/bilinear resampling and add the click-to-enlarge high-resolution **Album Art Viewer** modal (up to native / `1600×1600`) triggered from the Top Deck album art box and Metadata Editor artwork preview.

### Session 20 — 2026-11-24: Codebase Audit & Roadmap Planning (`v0.8.0` – `v1.0.0` + Parallel Tracks)
- **Completed**:
  1. **Full Codebase Architecture & Flaw Audit (~31.7k LOC across `v0.7.2`)**:
     - Identified concrete technical debt and optimization opportunities across the codebase: 2,725 lines of inline verification tests inside `src/main.cpp`; unused `imgui_demo.cpp` and dead `libFLAC` linkage in `CMakeLists.txt`; unwired Top Deck `[Options]` `audio_backend_idx` & `buffer_latency_ms` controls in `AudioEngine::start_device()`; cross-thread mutation data race on `master_eq_`; non-consumer `xcm_spsc_clear()` write to `read_pos` on `master_ring_`; unconditional 5-second `DELETE + re-INSERT` of `session_queue` in `UiState::tick()`; synchronous main-thread cover-art decode, Beam Search, and Deck B preloading; CWD-relative `"xcmusic.db"` open in `src/main.cpp`; Fedora-hardcoded font paths in `src/ui/theme.cpp`; `256×256` nearest-neighbor cover art downsampling; and ~5k-line monolithic `src/ui/ui_state.cpp`.
  2. **Roadmap & Architecture Planning (`docs/ROADMAP.md`, `docs/ARCHITECTURE.md`)**:
     - Planned **Phase 14 (`v0.8.0`)**: Separate `xcMusic_tests` / `CTest` executable (`-DXCMUSIC_BUILD_TESTS=ON|OFF`) via shared `xcmusic_core` target, build hygiene, AudioEngine backend/latency wiring, EQ & SPSC thread-safety fixes, `UiState` modularization, dirty session persistence, non-blocking cover/planner I/O, XDG DB path + `--portable`, and distro-agnostic fonts.
     - Planned **Phase 15 (`v0.8.1`)**: Relational numeric search queries (`=`, `<`, `<=`, `>`, `>=` in both `?year=<2017` and `?year<2017` forms across all 12 numeric track attributes, excluding unset `0`/`NULL` values on `<`/`<=`) + click-to-enlarge high-resolution **Album Art Viewer** modal.
     - Planned **Phase 16 (`v0.9.0`)**: MIR `v5` per-cue `side_mid_ratio` & `onset_density` features (with `v4` graceful fallback), refined `T1` Bass-Swap hand-off, and 6 new Classical DSP AutoDJ transitions (`T5` M/S Center-Channel Carving, `T6` Wash-Out / Freeverb Drop, `T7` Vinyl Brake Cut, `T8` Backspin Cut, `T9` Micro-Loop Riser Roll, `T10` Transient-Gated Rhythmic Chop) with automatic arousal/energy gating and a persisted `"Allow FX Transitions"` toggle.
     - Planned **Phase 17 (`v1.0.0`)**: Portable self-contained Linux `.tar.gz` packaging script (`scripts/package_linux.sh`, `$ORIGIN/lib` RPATH, `themes/`, desktop entry & portable launcher) and `v1.0.0` production release.
     - Documented three **Parallel Long-Term Development Tracks** on dedicated branches: **Track W** (`feat/win7-port` — Windows 7 SP1 x64 port with `src/platform/` abstraction, SDL3 Win7 compatibility gate, UTF-16 I/O, and native Win7 DWM Aero Glass), **Track N1** (`feat/lan-mesh` — LAN library federation, MIR sync, and RT-safe HTTP Range prefetch cache for hybrid local/streamed AutoDJ mixing), and **Track N2** (`feat/wan-gateway` — self-hosted WAN gateway with custom `/xcmusic/v1/*` API, Opus transcoding, OpenSubsonic compatibility layer, and native Android companion app).
- **Immediate Next Steps for Next Session**:
  1. Begin **Phase 14 (`v0.8.0`)** on `develop`:
     - Refactor `CMakeLists.txt` to introduce `xcmusic_core` + toggleable `xcMusic_tests` (`-DXCMUSIC_BUILD_TESTS=ON|OFF`) and extract all verification tests out of `src/main.cpp` into `tests/`.
     - Wire Audio Backend / Buffer Latency, fix `master_eq_` & `xcm_spsc_clear()` thread safety, split `src/ui/ui_state.cpp`, add dirty session persistence, offload blocking UI-thread I/O, and switch DB/font discovery to XDG + `--portable` / distro-agnostic paths.

### Session 19 — 2026-11-23: Patch `v0.7.2` — Per-Album Grouping for ReplayGain 2.0 Album Gain Calculation
- **Completed**:
  1. **Per-Album EBU R128 Grouping in `ReplayGainScanner` (`src/audio/replaygain_scanner.{hpp,cpp}`)**:
     - Added `ReplayGainScanItem` (`filepath`, `track_idx`, `album_group_id`, `is_target`) and `ReplayGainScanner::compute_albums_by_group` so a single background scan computes independent pooled EBU R128 Album Loudness & Album Peak results (`ReplayGainBatchResult::albums`) per distinct `album_group_id` without ever merging tracks from different albums.
  2. **Strict Per-Album Sibling Pooling & Multi-Album Metadata Editor Handling (`src/ui/ui_state.{hpp,cpp}`, `src/ui/panels/modals.cpp`)**:
     - Updated `UiState::metadata_editor_calculate_replaygain(AlbumOnly)` so every selected track is grouped strictly with tracks belonging to **its own album** (matching album + `album_artist`/artist, or identical directory for compilations missing `album_artist`). For tracked library tracks, unselected sibling tracks from each selected track's album are automatically included in that album's EBU R128 block pool so Album Loudness always reflects the complete album, while tracks lacking an album tag (`""` / `"Unknown Album"`) remain isolated in 1-track groups and are never merged.
     - Added per-album batch staging to `MetadataEditorState` (`batch_album_gains_pending`, `calculated_album_gains`, `calculated_album_peaks`), mirroring per-track batch gain handling: single-album selections populate `Album Gain:` directly, while multi-album selections show `<calculated per-album gains ready — click Save>` and persist each selected track's own album gain & peak cleanly on `Save to Database`, `Write to File`, or `Save Both` (never touching unselected sibling tracks).
  3. **Verification & `v0.7.2` Release (`src/main.cpp`, `src/core/version.hpp`, `CMakeLists.txt`, `docs/PROGRESS.md`)**:
     - Added verification tests in `--verify-init` proving partial multi-album selection (`alpha_02` from Album Alpha + `beta_01` from Album Beta) pulls in unselected siblings per album independently (`-8.00 dB` vs `+4.00 dB`), persists distinct per-album gains to DB & TagLib tags, leaves unselected siblings unmodified, and never pools `"Unknown Album"` tracks together.
     - Bumped version to `v0.7.2`, verified clean `Release` and `Debug` builds + `--verify-init`, merged `develop` into `main`, and tagged `v0.7.2`.
- **Immediate Next Steps for Next Session**:
  - Await new roadmap items / user notes for Phase 14+.

### Session 18 — 2026-11-23: Phase 13 (`v0.7.1`) — Standards-Compliant ReplayGain 2.0 (EBU R128 / ITU-R BS.1770-4) Scanner
- **Completed**:
  1. **Classical DSP Loudness & 4× True-Peak Scanner (`src/audio/replaygain_scanner.{hpp,cpp}`, `src/audio/decoder.cpp`)**:
     - Added native-sample-rate decoding support (`target_sample_rate == 0`) to `TrackDecoder` (`MiniaudioCodecBackend`, `VorbisCodecBackend`, `OpusCodecBackend`) so loudness & peak measurements operate on original unresampled PCM across FLAC, WAV, MP3, AIFF, Ogg Vorbis, and Ogg Opus.
     - Implemented standalone, zero-ML **ITU-R BS.1770-4 / EBU R128 / ReplayGain 2.0** analyzer (`ReplayGainScanner`) completely decoupled from AutoDJ MIR indexing:
       - Analytic bilinear-transformed **2-stage K-weighting biquads** (Stage 1 acoustic head high-shelf + Stage 2 RLB high-pass) dynamically parameterized for any sample rate (`8`–`384 kHz`, Direct Form II Transposed in `double` precision).
       - Overlapping **`400 ms` momentary gating blocks (`75%` overlap / `100 ms` hop)** with `-70.0 LKFS` absolute gating and `-10.0 LU` relative gating referenced to **`-18.0 LUFS`** (`gain_db = clamp(-18.0 - integrated_lufs, -30, +30)`), plus safe short-track (`< 400 ms`) and digital silence handling.
       - **4× oversampled polyphase FIR true-peak tracking** (BS.1770-4 Annex 2: 3 fractional phases × 12-tap Kaiser-windowed sinc with unity DC gain + end-of-stream flush) capturing inter-sample peaks (`dBTP`) alongside exact sample peaks.
       - **True EBU R128 Multi-Track Album Loudness** (`compute_album_from_tracks`) pooling all absolute-gated `400 ms` block energies across all album tracks simultaneously prior to Stage 2 `-10 LU` relative gating, paired with max album true peak.
       - Dedicated cancellable parallel background worker pool (`start_async_scan`, `stop`, `consume_completed`) with atomic progress counters (`tracks_completed / tracks_total`).
  2. **Standards-Compliant TagLib Persistence & Opus RFC 7845 `R128_*` Support (`src/db/library_scanner.{hpp,cpp}`)**:
     - Extended `TrackTagUpdate` with optional `track_peak` / `album_peak` fields and updated `LibraryScanner::write_tags_to_file` to write `REPLAYGAIN_TRACK_GAIN`, `REPLAYGAIN_ALBUM_GAIN`, `REPLAYGAIN_TRACK_PEAK`, and `REPLAYGAIN_ALBUM_PEAK` for FLAC/MP3/Vorbis/WAV/AIFF, while writing RFC 7845 Q7.8 `R128_TRACK_GAIN` / `R128_ALBUM_GAIN` (referenced to `-23 LUFS` via `round((gain_db - 5.0) * 256)`) and clearing `REPLAYGAIN_*` tags for Ogg Opus files.
  3. **Metadata Editor & `UiState` Integration (`src/ui/ui_state.{hpp,cpp}`, `src/ui/panels/modals.cpp`, `src/ui/app_window.cpp`)**:
     - Integrated `[Calculate Track Gain]` and `[Calculate Album Gain]` actions with a live progress bar, `[Cancel]` button, and measured `LUFS` / `dBTP` readout inside the Metadata Editor `Credits & DJ / ReplayGain` tab.
     - Supported both single-track (auto-pooling sibling library tracks of the same album for true multi-track Album Loudness) and multi-track batch selections (storing distinct per-track calculated gains & peaks alongside unified pooled album gain ready for `Save to Database`, `Write to File`, or `Save Both`, honoring all tracked vs untracked rules and disabling Save while scanning).
     - Verified immediate live loudness synchronization into `AudioEngine` (`sync_active_replaygain()`) and clean worker shutdown on modal close or application exit.
  4. **Verification & `v0.7.1` Release (`src/main.cpp`, `src/core/version.hpp`, `CMakeLists.txt`, `docs/*`)**:
     - Added Phase 13 verification checks to `--verify-init` covering EBU Tech 3341 997 Hz calibration at `44.1 / 48 / 96 kHz` (`-23 LUFS -> +5.0 dB`, `-18 LUFS -> 0.0 dB`), `-70 LKFS` & `-10 LU` dual-stage gating, digital silence safety, 4× true-peak `+3.0 dB` inter-sample peak detection, true multi-track pooled Album Loudness gating, end-to-end async Metadata Editor batch scan & `Save Both` with distinct per-track gains, immediate `AudioEngine` linear gain verification, TagLib `REPLAYGAIN_*` disk readback, untracked file save rules, and Opus `R128_*` Q7.8 round-trip encoding.
     - Bumped version to `v0.7.1`, verified clean `Release` and `Debug` builds + `--verify-init`, merged `develop` into `main`, and tagged `v0.7.1`.
- **Immediate Next Steps for Next Session**:
  - All planned phases through **Phase 13 (`v0.7.1`)** are complete; await new roadmap items / user feedback to plan Phase 14+.

### Session 17 — 2026-11-23: Phase 12 (`v0.7.0`) — UI Modularization, Complete Dropdown Alignment & External Custom Theme Engine
- **Completed**:
  1. **Complete Parent-Aligned Dropdown & Subdropdown Menus (`src/ui/widgets/popup_helpers.*`)**:
     - Implemented `compute_aligned_dropdown_pos` and `begin_aligned_dropdown` alongside `compute_aligned_submenu_pos` / `begin_aligned_submenu`, ensuring **every** dropdown and subdropdown menu (`File`, `Play`, `Options`, `View`, `Help`, `EQ Presets`, Active Queue `+Add`, `-Rem`, `Sel`, `Misc`, `List Opts`, and all nested submenus) opens flush-aligned with its trigger button or parent item, automatically flipping upward (`prefer_up = true` for bottom queue buttons) or leftward/right-aligned when viewport space is constrained.
  2. **Toolbar & Top Deck Cleanup (`src/ui/panels/title_bar.cpp`, `src/ui/panels/top_deck.cpp`, `src/ui/ui_state.*`, `src/db/database.*`)**:
     - Moved theme selection (all built-in + custom `.theme` entries, inline Aero Glass tint swatches & opacity slider, `Reload Themes`, and `Open Themes Folder`) into the parent-aligned `View -> Themes` submenu.
     - Removed `"Color Themes Panel"` from the toolbar `Options` menu, removed `TopDeckRightTab::ColorThemes` (with automatic session migration of legacy `top_deck_tab = 2` $\rightarrow$ `Equalizer`), and streamlined Top Deck Column 2C into two balanced 50/50 tabs: `[EQ]` and `[Options]`.
     - Persisted custom theme selections by string key in `player_session.active_theme_key` (with automatic `ALTER TABLE` migration).
  3. **UI Modularization (`src/ui/widgets/`, `src/ui/panels/`, `src/ui/app_window.cpp`, `CMakeLists.txt`)**:
     - Refactored the monolithic 6,143-line `src/ui/app_window.cpp` into clean, maintainable C++20 UI modules:
       - Shared widgets: `src/ui/widgets/popup_helpers.{hpp,cpp}` and `src/ui/widgets/table_helpers.{hpp,cpp}`
       - Dedicated panels: `src/ui/panels/title_bar.cpp`, `top_deck.cpp`, `media_library_panel.cpp`, `autodj_panel.cpp`, `visualizations_panel.cpp`, `browser_panel.cpp`, `playlist_queue_panel.cpp`, and `modals.cpp`
       - Slim `src/ui/app_window.cpp` (~620 lines) handling SDL3/Wayland/OpenGL lifecycle, native dialogs, GPU texture uploads, keyboard shortcuts, MPRIS2/tray polling, and headless UI verification.
  4. **External INI-Based Custom Theme Engine & Windows 7 Explorer-Style Aero Glass (`themes/*.theme`, `src/ui/theme_loader.*`, `src/ui/theme.*`, `src/ui/aero_glass.*`, `src/ui/panels/modals.cpp`)**:
     - Implemented zero-dependency INI `.theme` configuration loader (`ThemeRegistry`, `ThemeDefinition`, `parse_theme_ini`, `parse_hex_color`) supporting `[meta]`, `[palette]` (`#RRGGBB` / `#RRGGBBAA` plus custom 5-stop `spec_stop_0..4` spectrogram ramps), `[metrics]`, `[glass]` (`translucent_window`, `compositor_blur`, `kawase_blur`, `allow_tint_presets`, `tint_color`, `glass_opacity`, `ambient_cover_refraction`), and `[chrome]` (`double_bevel`, `glossy_headers`, `diagonal_streaks`, `text_halo`, custom bevel/halo colors).
     - Packaged all 5 built-in themes under `themes/` (`classic_dark.theme`, `winamp_retro.theme`, `amber_crt.theme`, `wireframe_light.theme`, `windows7_aero.theme`) with compiled-in safe defaults, and dynamically loaded user custom/override themes from `~/.config/xcMusic/themes/`.
     - Refined **`themes/windows7_aero.theme`** to match **Windows 7 File Explorer**: single-pass translucent frosted Aero glass strictly on chrome/accents (outer window frame, titlebar/menu strip, Top Deck shell, `[EQ]|[Options]` tab strip, Workspace Tab Strip, Queue Header) paired with crisp, mostly opaque **Light Explorer content panes** (`bg_content = #F7FBFFFA`, `bg_content_alt = #ECF4FCFA`, `bg_selection = #C4E5FFFF`, dark ink `text_primary = #132030FF`) and high-contrast dark studio display canvases (`bg_vis_canvas = #0E1B2BFF`) for visualizers and AutoDJ waveforms.
     - Extended `AeroGlassRenderer::render_backdrop_rgb` to tint arbitrary custom INI `[glass] tint_color` RGB values and added `Help -> Custom Theme Guide...` (`render_theme_help_modal`) documenting all 5 INI sections, search paths, `[Open User Themes Folder]` / `[Reload Themes Now]` actions, and a copyable starter `.theme` template.
  5. **Verification & `v0.7.0` Release (`src/main.cpp`, `src/core/version.hpp`, `CMakeLists.txt`, `docs/*`)**:
     - Added Phase 12 verification checks to `--verify-init` covering all 4 button-anchored dropdown alignment quadrants, bundled + dynamic user custom `.theme` INI parsing and 5-stop custom spectrogram interpolation, Windows 7 Explorer-style Aero translucency & luminance invariants, custom `active_theme_key` session persistence + legacy `top_deck_tab = 2` migration, and headless Dear ImGui rendering across all modular panels, themes, and modals (including `Custom Theme Guide...`).
     - Bumped version to `v0.7.0`, verified clean `Release` and `Debug` builds + `--verify-init`, merged `develop` into `main`, and tagged `v0.7.0`.
- **Immediate Next Steps for Next Session**:
  1. **Phase 13 (`v0.7.1` — Standards-Compliant ReplayGain 2.0 / EBU R128 / ITU-R BS.1770-4 Scanner)** on `develop`:
     - Implement standalone zero-ML ITU-R BS.1770-4 / EBU R128 loudness & true-peak scanner (`src/audio/replaygain_scanner.*`) with 2-stage sample-rate-adaptive K-weighting biquad filters, 400 ms / 75%-overlap gated blocks (`-70 LKFS` absolute, `-10 LU` relative, `-18.0 LUFS` reference), sample/4× true-peak tracking, and multi-track Album Loudness block pooling on a dedicated cancellable background worker pool.
     - Integrate `[Calculate Track Gain]` and `[Calculate Album Gain]` with live progress into the Metadata Editor `Credits & DJ / ReplayGain` tab for single and multi-track batch edits.

### Session 16 — 2026-11-23: Phase 11 (`v0.6.2`) — AutoDJ Music Squares Refinement & Playback Continuity
- **Completed**:
  1. **Music Squares Ergonomics, Zero-CPU Dragging & Progressive Waypoint Pathfinding (`src/autodj/planner.*`, `src/ui/ui_state.*`, `src/ui/app_window.cpp`, `src/db/database.*`)**:
     - Added explicit `MusicSquareBias::enabled` state (persisted in `player_session.music_square_enabled` with automatic `ALTER TABLE` migration) and an unmistakable `[ON]` / `[OFF]` toggle button in the Music Squares card header separating neutral harmonic/BPM mixing (`OFF`) from mood-guided pathfinding (`ON`).
     - Fixed **Bias Sharpness** slider jittering by binding `##BiasSharpness` cleanly to a `[5%..100%]` percentage format (`"Sharpness: %.0f%%"`, disabled when `OFF`) and decoupled interactive pad/slider dragging from synchronous Beam Search recomputations via debounced/release-deferred planning (`music_square_replan_pending` / `IsItemDeactivated`), eliminating main-thread CPU spikes while keeping the Gaussian affinity halo smooth at full frame rate.
     - Implemented **Progressive Waypoint Pathfinding** (`AutoDjPlanner::compute_progressive_waypoint`): when Music Squares is `ON` and the currently playing track sits outside the focused target zone radius (`R_zone = clamp(sigma, 0.18, 0.28)`), each Beam Search hop `d` evaluates candidates against smoothly interpolated intermediate waypoints over `2`–`4` transitions toward `(target_valence, target_arousal)` before continuously orbiting inside the absolute target circle once reached; visualized the active progressive waypoint trajectory directly on the Music Square pad.
  2. **AutoDJ Out-Cue Skip on `Next` (`src/autodj/mixer.*`, `src/audio/audio_engine.*`, `src/ui/ui_state.*`, `src/ui/app_window.cpp`)**:
     - Implemented `AutoDjMixer::skip_to_out_cue_and_engage` and `AudioEngine::skip_to_autodj_out_cue`, wired into `UiState::transport_next()` (covering Top Deck `Next`, `N` / `Ctrl+Right`, Tray, and MPRIS2 `Next`).
     - Pressing `Next` while AutoDJ is enabled now seeks Deck A cleanly to its scheduled `out_cue` (with a click-free 22 ms fade-in) and immediately engages the planned phase-locked `T1`–`T4` transition into Deck B instead of hard-cutting; pressing `Next` a second time during an active blend promotes Deck B right away.
  3. **Sample-Accurate Gapless Playback, Standard Queue Crossfade & EOF Continuity Audit (`src/audio/audio_engine.*`, `src/ui/ui_state.*`, `src/db/database.*`, `src/ui/app_window.cpp`)**:
     - Audited and permanently fixed end-of-track playback stalls by reordering `UiState::tick()` to process `consume_queue_next_promoted()`, `consume_autodj_transition_completed()`, and `consume_track_finished()` strictly **before** `audio_engine->set_playing(...)`, guarding `AudioEngine::set_playing(true)` against re-waking an already-exhausted EOF deck, and adding hardware ring-buffer EOF draining (`deck_a_eof_draining_`) so tail PCM is never truncated.
     - Implemented a dedicated Standard Queue Continuity pipeline (`queue_next_decoder_`, strictly isolated from AutoDJ `deck_b_`) with deterministic next-track pre-loading (`peek_next_queue_pos` / `sync_standard_next_track_preload`, keeping Shuffle and Repeat modes aligned):
       - **Sample-Accurate Gapless Playback** (`gapless_enabled_ && standard_crossfade_sec_ == 0`): detects exact mid-block or block-boundary Deck A EOF inside `render_dsp_block()`, immediately promotes `queue_next_decoder_` to Deck A, fills the remaining block frames seamlessly with 0 silent samples, and applies click-free 1-pole ReplayGain smoothing across the seam.
       - **Standard Queue Equal-Power Crossfade** (`0.0`–`12.0 s` slider in `[Options]`, persisted in `player_session.standard_crossfade_sec`, strictly disabled while AutoDJ is active): applies smooth per-sample $\cos/\sin$ equal-power Deck A $\rightarrow$ Deck B crossfading with independent per-deck ReplayGain scaling and seamless promotion at completion.
  4. **Verification & `v0.6.2` Release (`src/main.cpp`, `src/core/version.hpp`, `CMakeLists.txt`, `docs/*`)**:
     - Added comprehensive Phase 11 verification checks to `--verify-init` covering progressive 2–4 step Music Squares waypoint pathfinding & zone orbiting, debounced drag deferral, AutoDJ `Next` out-cue skip & second-press promotion, non-block-aligned (44100-frame) 0-sample gapless splicing with continuous RMS energy, equal-power standard crossfade & AutoDJ mutual exclusion, non-gapless EOF queue advancement, and `player_session` persistence of `music_square_enabled` and `standard_crossfade_sec`.
     - Bumped version to `v0.6.2`, verified clean `Release` and `Debug` builds + `--verify-init`, merged `develop` into `main`, and tagged `v0.6.2`.
- **Immediate Next Steps for Next Session**:
  1. **Phase 12 (`v0.7.0` — UI Modularization, Complete Dropdown Alignment & External Custom Theme Engine)** on `develop`:
     - Introduce a unified parent-anchored popup helper so every dropdown and subdropdown (`EQ Presets`, Active Queue `+Add`/`-Rem`/`Sel`/`Misc`/`List Opts`, top-bar menus, and nested submenus) opens flush-aligned with its parent trigger.
     - Move Themes into `View -> Themes`, remove `"Color Themes Panel"` from `Options`, and streamline Top Deck Col 2C to `[EQ]` and `[Options]`.
     - Refactor monolithic `src/ui/app_window.cpp` into focused modules under `src/ui/widgets/` and `src/ui/panels/`.
     - Implement an INI `.theme` loader (`themes/*.theme` + `~/.config/xcMusic/themes/`), refine `windows7_aero.theme` to Windows 7 Explorer-style accent glass + Light opaque content panes, and add `Help -> Custom Theme Guide...`.
  2. **Phase 13 (`v0.7.1`)**: Implement standalone ITU-R BS.1770-4 / EBU R128 ReplayGain 2.0 Track & Album loudness calculation in the Metadata Editor.

### Session 15 — 2026-11-23: Phase 10 (`v0.6.1`) — Visualization Studio Expansion & Windows 7 Aero Glass Theme
- **Completed**:
  1. **Mode Cleanup & Stereo/Beat DSP Tap (`src/dsp/fft_analyzer.*`, `src/audio/audio_engine.*`, `src/ui/ui_state.*`, `src/db/database.*`)**:
     - Removed `MiniVisMode::Both` (`Combined (Spectrum + Oscilloscope)`) from Top Deck and `[Visualizations]`, migrating any legacy saved `mini_vis_mode = 2` cleanly to `Spectrum`.
     - Decoupled Top Deck `MiniVisMode` (`Spectrum`, `Oscilloscope`) from `[Visualizations]` studio `FullVisMode` (`Spectrum`, `Oscilloscope`, `CircularBeat`, `Vectorscope`, `Spectrogram`, `VuPeakPhase`) and persisted `full_vis_mode`, `aero_tint_preset`, and `aero_glass_opacity` in `player_session` (with automatic `ALTER TABLE` migrations).
     - Extended `FftAnalyzer` with separate stereo ring/scope buffers (`scope_left[256]`, `scope_right[256]`) and `VisAudioTelemetry` (stereo `rms_left/right`, `peak_left/right`, normalized Pearson `phase_correlation` in `[-1, +1]`, `bass/mid/high_energy`, and half-wave rectified bass-flux `beat_onset`), wired through `AudioEngine::update_visualizer` into `UiState` with peak-hold meters, beat pulse smoothing, and a 192×64 rolling Waterfall Spectrogram history buffer.
  2. **6-Mode Classical DSP Visualization Studio (`src/ui/theme.*`, `src/ui/app_window.*`)**:
     - Implemented `draw_full_visualizer_studio` covering: (1) **64-Band FFT Spectrum** with dB graticule and log frequency axis, (2) **Dual-Trace Stereo Oscilloscope** with upward zero-crossing trigger lock, (3) **Circular Beat Visualizer** (64 radial FFT spokes pulsing on bass/beat transients + optional AutoDJ 4/4 beat-phase arc), (4) **Stereo Vectorscope / Goniometer** (`(R - L, L + R) / sqrt(2)` Lissajous trace with calibrated `M/S/+L/+R` reticle), (5) **Scrolling Waterfall Spectrogram** (GPU `192x64` RGBA texture upload via `update_spectrogram_texture()` + headless DrawList fallback + frequency/dB legends), and (6) **Dual Stereo VU / Peak Meter + Phase Correlation Bar** (`-48..0 dB` segmented meters with peak hold and `[-1, +1]` phase bar).
  3. **Windows 7 Aero Glass Theme, Wayland Backdrop Blur & OpenGL 3.3 Core Kawase Pipeline (`src/ui/wayland_blur.*`, `src/ui/aero_glass.*`, `src/ui/theme.*`, `src/ui/app_window.*`)**:
     - Enabled translucent Wayland/OpenGL framebuffer compositing (`SDL_WINDOW_TRANSPARENT` with safe fallback, `SDL_GL_ALPHA_SIZE = 8`, premultiplied-alpha Aero glass composite, and 100% opaque fallback clear when non-Aero themes are active).
     - Implemented `WaylandBackdropBlur` binding `ext_background_effect_manager_v1` (preferring modern cross-compositor blur when `capabilities` advertises blur) with `org_kde_kwin_blur_manager` fallback via `SDL_PROP_WINDOW_WAYLAND_*` pointers, setting/clearing `wl_surface_set_opaque_region` cleanly on theme switches.
     - Implemented `AeroGlassRenderer` in OpenGL 3.3 Core with ping-pong FBOs running a 4-iteration **Kawase frosted-glass blur** pass (optionally incorporating soft ambient cover-art refraction) plus a diagonal Aero specular reflection composite shader outputting Wayland-compatible premultiplied alpha.
     - Added `ThemeId::Windows7Aero` (`5. Windows 7 Aero (Glass)`) in `[Themes]` with 5 selectable Aero tint presets (`Sky`, `Frost`, `Cobalt`, `Graphite`, `Emerald`), live `Glass` opacity tuning (`25%..90%`), glossy pill rounding, double-bevel glass rims (`1px` bright inner highlight + `1px` dark outer rim), diagonal specular light streaks, glossy header reflection splits, and soft text-halo legibility (`draw_aero_halo_text`).
  4. **Verification & `v0.6.1` Release (`src/main.cpp`, `src/core/version.hpp`, `CMakeLists.txt`, `docs/*`)**:
     - Added Phase 10 verification checks to `--verify-init` covering stereo `FftAnalyzer` in-phase (`+1.0`), out-of-phase (`-1.0`), and hard-panned L/R metrics, legacy `MiniVisMode::Both` migration, decoupled `FullVisMode` + Aero session persistence, spectrogram/VU progression, Aero translucent vs opaque palette verification, headless `WaylandBackdropBlur` fallback, and full headless Dear ImGui rendering across all 5 themes and 6 studio visualization modes.
     - Bumped version to `v0.6.1`, verified clean `Release` and `Debug` builds + `--verify-init`, merged `develop` into `main`, and tagged `v0.6.1`.
- **Immediate Next Steps for Next Session**:
  1. **Phase 11 (`v0.6.2` — AutoDJ Music Squares Refinement & Playback Continuity)** on `develop`:
     - Fix Music Squares Bias Sharpness slider jitter, add an explicit On/Off toggle button, debounce/defer Beam Search updates during pad/slider drags to eliminate CPU spikes, and implement progressive waypoint pathfinding toward the focused circle.
     - Wire AutoDJ `Next` to seek/trigger the planned `out_cue` transition into Deck B instead of hard-cutting.
     - Audit and fix EOF queue playback stalls, implement true sample-accurate Deck A $\rightarrow$ Deck B gapless playback, and add configurable `0`–`12 s` standard queue crossfading (outside AutoDJ).
  2. **Phase 12 (`v0.7.0`)**: Align all remaining dropdowns, move Themes to `View -> Themes`, modularize `src/ui/app_window.cpp` into `src/ui/widgets/` + `src/ui/panels/`, extract INI `.theme` files + `Help -> Custom Theme Guide...`, and refine Windows 7 Aero to Explorer-style accent glass + Light opaque content panes.
  3. **Phase 13 (`v0.7.1`)**: Implement standalone ITU-R BS.1770-4 / EBU R128 ReplayGain 2.0 Track & Album loudness calculation in the Metadata Editor.

### Session 14 — 2026-11-23: Phase 9 (`v0.6.0`) — AutoDJ UI/UX Redesign, Pool Integrity & Music Squares Search Bias
- **Completed**:
  1. **Mix Pool Integrity & Subset MIR Readiness Gate (`src/db/database.*`, `src/autodj/planner.*`, `src/ui/ui_state.*`, `src/ui/app_window.cpp`)**:
     - Fixed `UiState::rebuild_autodj_planner_pool` and `AutoDjPlanner::rebuild_graph_from_db` so `Current Queue` and `Active Filter View` always enforce their exact subset filter (even with `0` or `1` tracked tracks) and never fall back silently to `Entire Library`; resynced immediately on session restore, queue edits, filter changes, and external/MPRIS AutoDJ toggles.
     - Removed synthetic fallback cue generation (`ensure_fallback_cues`) from `AutoDjPlanner`; strictly excluded untracked external files and tracks lacking completed, up-to-date MIR analysis (`status == 1 && mir_version >= kCurrentMirVersion && !cues.empty()`).
     - Removed forced automatic MIR re-analysis on `mir_version` bumps (`initialize_schema`), app startup (`init_defaults`), and library scans (`tick`); added per-track `mir_version` freshness tracking (`kCurrentMirVersion = 4`), `AutoDjPoolStatus`, and `DatabaseManager::load_mir_tracks_by_ids` / `MirIndexer::start_async_indexing_subset` so `[Analyze MIR]` targets the currently selected Mix Pool.
     - Gated AutoDJ enablement uniformly across the `[AutoDJ]` workspace button, `Options -> Enable AutoDJ Engine`, and MPRIS2/Tray (`XCM_MPRIS_CMD_TOGGLE_AUTODJ`) via `UiState::set_autodj_enabled` / `toggle_autodj_enabled`, blocking enablement (and automatically disengaging if the active pool becomes unready) until all tracked tracks in the selected Mix Pool subset are analyzed and up-to-date (`>= 2` valid tracked tracks).
  2. **Extended Classical MIR Features & Multi-Band Waveform Extraction (`src/autodj/indexer.*`, `src/db/database.*`)**:
     - Extended `autodj_analysis` (with automatic `ALTER TABLE` migrations) with `waveform_blob BLOB`, `arousal REAL`, and `valence REAL` while persisting per-track `mir_version = 4`.
     - Extracted a compact `160`-bin × 3-band (`Low`, `Mid`, `High`, `480` bytes) normalized RMS/peak audio waveform envelope (`waveform_rgb`) during Pass A STFT analysis.
     - Extracted Zero-ML continuous `arousal` and `valence` coordinates in `[0.0, 1.0]` (no hard clustering or discrete buckets) from loudness, rhythmic onset density, authoritative BPM, energy-weighted spectral centroid, 6-band octave spectral contrast, and Krumhansl-Kessler major-vs-minor correlation margin (`classify_krumhansl_camelot_key`).
  3. **Autonomous AutoDJ Interface Overhaul (`src/ui/app_window.cpp`)**:
     - Removed all manual override controls (`[Trigger Transition Now]`, `T1`–`T4` transition template radio buttons, and the interactive crossfade progress slider).
     - Replaced placeholder sine-wave graphics in Deck A / Deck B cue timelines with true MIR-extracted 3-band multi-band audio waveforms (`waveform_rgb`), dimmed behind Deck A's playhead, aligned with MIR beat-grid/downbeat ticks, structural cue markers, shaded active transition phrase windows, `T2` loop region highlight, and live playhead cursor.
     - Replaced raw DSP telemetry strings with unmodifiable live studio faders for **Tempo Multiplier** (`0.92x..1.08x`), **Pitch Glide** (`±100 ct`), and per-deck **3-Band LR4 Crossover Gains (`LOW`, `MID`, `HIGH`)**.
     - Removed internal Beam Search jargon (`D=3, W=8, tau=0.12`, `Tabu`, `Arc t=`, `J_edge`, `v0..v3`) and replaced it with a clean musical **Upcoming & Candidate Tracks** table (`Role`, `Track`, `BPM`, `Key Match`, `Transition`, `Mood`).
  4. **Music Squares 2D Absolute Fuzzy Bias Planner (`src/autodj/planner.*`, `src/db/database.*`, `src/ui/ui_state.*`, `src/ui/app_window.cpp`)**:
     - Replaced the unguided 10-track sinusoidal energy-arc model (`E_target(t)`) in `AutoDjPlanner` with `MusicSquareBias` (`Exciting` $\leftrightarrow$ `Calm` vertical arousal axis, `Passionate` $\leftrightarrow$ `Joyful` horizontal valence axis, and Gaussian kernel **Bias Sharpness** $\gamma(s) = 0.5 + 11.5\,s^2$).
     - Evaluated mood bias strictly as a smooth, bounded **absolute target zone** across the pool so selection never exhausts small mood quadrants, persisted `autodj_source_idx` and `MusicSquareBias` in `player_session`, and built an interactive 2D **Music Squares** pad plotting all analyzed pool tracks with live visual Gaussian affinity halos and a **Bias Sharpness** slider.
  5. **Verification & `v0.6.0` Release (`src/main.cpp`, `src/core/version.hpp`, `CMakeLists.txt`, `docs/*`)**:
     - Added comprehensive Phase 9 verification tests to `--verify-init` (preserving legacy `mir_version = 3` without auto-reanalysis, strict zero-fallback subset pools for `Current Queue` and `Active Filter View`, untracked exclusion, subset MIR indexing gate & automatic disengagement on pool shrink, multi-band `waveform_rgb` + continuous `arousal`/`valence` assertions, Music Squares steering + 12-step non-exhaustion across 4 quadrants, and session persistence).
     - Bumped version to `v0.6.0`, verified clean `Release` and `Debug` builds + `--verify-init`, merged `develop` into `main`, and tagged `v0.6.0`.
- **Immediate Next Steps for Next Session**:
  1. **Phase 10 (`v0.6.1` — Visualization Studio Expansion & Windows 7 Aero Glass Theme)** on `develop`:
     - Remove `Combined (Spectrum + Oscilloscope)` (`MiniVisMode::Both`), decouple Top Deck `MiniVisMode` from `[Visualizations]` `FullVisMode`, and extend `FftAnalyzer` with stereo Left/Right scope buffers (`scope_left[256]`, `scope_right[256]`) and sub-band beat energy telemetry.
     - Implement **Circular Beat Visualizer**, **Stereo Vectorscope (Goniometer)**, **Scrolling Waterfall Spectrogram**, and **Dual Stereo VU / Peak Meter + Phase Correlation Bar** in `[Visualizations]`.
     - Implement the **Windows 7 Aero Glass** theme with translucent Wayland/OpenGL framebuffer compositing, optional compositor backdrop blur (`ext_background_effect_v1` / `org_kde_kwin_blur`), and OpenGL 3.3 Core in-app Kawase frosted-glass blur.

### Session 13 — 2026-11-23: Patch `v0.5.1` — Submenu Alignment, Local Media Track Table Refinements & Search Query Reference
- **Completed**:
  1. **Parent-Aligned Subdropdown Menus (`src/ui/app_window.*`)**:
     - Implemented `compute_aligned_submenu_pos` and `begin_aligned_submenu` for all vertical submenus (`UI Scale`, `Add to SQLite Playlist`, `Add to Playlist`, `Set Rating`, `File Info & Path`, `Sort Queue`).
     - Submenus open flush to the right of the parent menu with their **first entry** aligned to the parent item when space permits, flip cleanly to the left when horizontal space is exhausted, and open upward with their **last entry** aligned to the parent item when vertical space below is insufficient.
  2. **Removed Ordinal `#` Column from Local Media Track Table (`src/ui/ui_state.*`, `src/ui/app_window.cpp`, `src/db/database.*`)**:
     - Removed `COL_ROW_INDEX` (`#`) from `TrackTableColId` (now 28 metadata/file columns, default `sort_column_idx = -1`) and added automatic `29 -> 28` column-layout migration in `UiState::load_session_from_db` so saved `v0.4.0`/`v0.5.0` layouts restore seamlessly.
     - Emitted full-row `ImGui::Selectable("##TrackRowSel", ...)` (`SpanAllColumns | AllowDoubleClick`) and unified `TrackRowCtx` on the first visible column of every row so selection, double-click, and right-click work reliably regardless of column hiding, reordering, or horizontal scrolling.
  3. **Full-Table Column Auto-Fit Resizing (`src/ui/app_window.cpp`)**:
     - Added `apply_full_table_autofit` + full-dataset column width measurement (`measure_track_table_column_width`, `measure_artist_table_column_width`, `measure_album_table_column_width`) across all three Local Media tables (`Artists`, `Albums`, `Tracks`).
     - Selecting `"Size column to fit"` / `"Size all columns to fit"` (or double-clicking a column divider) now measures the longest entry across the **entire** table dataset rather than only the `ImGuiListClipper`-visible viewport rows.
  4. **Search Query Reference Modal (`src/ui/ui_state.hpp`, `src/ui/app_window.*`)**:
     - Removed the hover tooltip from the Local Media Search input field.
     - Added `Help -> Search Query Reference...` opening `render_search_help_modal`, documenting free-text vs `?field="value"` syntax (`&` chaining, quoting/escaping) and all 18 structured query keywords/aliases with descriptions and examples.
  5. **Verification & `v0.5.1` Release (`src/main.cpp`, `src/core/version.hpp`, `CMakeLists.txt`, `docs/PROGRESS.md`)**:
     - Added `v0.5.1` verification checks to `--verify-init` covering all 4 submenu alignment quadrants (Right+Down, Left+Down, Right+Up, Left+Up), legacy `29 -> 28` column layout migration, `AppWindow::verify_full_table_autofit_headless()` proving off-screen row #99 drives full-table column resize past `ImGuiListClipper`, and `Search Query Reference` modal layout rendering.
     - Bumped version to `v0.5.1`, verified clean `Release` and `Debug` builds + `--verify-init`, merged `develop` into `main`, and tagged `v0.5.1`.
- **Immediate Next Steps for Next Session**:
  1. **Phase 9 (`v0.6.0` — AutoDJ UI/UX Redesign, Pool Integrity & Music Squares Search Bias)** on `develop`:
     - Fix `rebuild_autodj_planner_pool()` so `Current Queue` / `Active Filter View` with `< 2` tracks never silently fall back to `Entire Library`, enforce strict subset MIR readiness & `mir_version` freshness gating, and remove synthetic fallback cues from live AutoDJ playback.
     - Extract and persist compact normalized multi-band RMS waveform (`waveform_blob`) and Zero-ML continuous `arousal` / `valence` descriptors during MIR indexing.
     - Overhaul the `[AutoDJ]` workspace UI (remove manual transition override controls & Beam Search jargon, render real MIR waveforms with beat grids/cues/playhead, live read-only BPM/EQ visual faders, clean musical candidate table, and replace the sinusoidal energy arc with the **Music Squares** 2D bias model + Bias Sharpness slider).

### Session 12 — 2026-11-23: Phase 8 (`v0.5.0`) — Active Queue Expansion, Unified Track Context Menus & Marquee Fix
- **Completed**:
  1. **Multi-Selection, Untracked Queue Persistence & Cached Active Playback (`src/ui/ui_state.*`, `src/db/database.*`)**:
     - Added full `Ctrl+Click` / `Shift+Click` multi-selection for the Active Queue (`selected_queue_mask`, `select_queue_pos`, `queue_select_all`, `queue_select_none`, `queue_invert_selection`) alongside Media Library Track Table multi-selection (`selected_library_mask`, `library_select_all`).
     - Extended `session_queue` (with automatic `ALTER TABLE session_queue ADD COLUMN filepath` migration) and `DbSessionQueueItem` so untracked / ephemeral queue items (`in_library = false, track_id = 0`) are never inserted into `tracks`, strictly excluded from AutoDJ mix pools and DB-only metadata/rating writes, and persisted across restarts **by `filepath` only** with lazy in-player TagLib parsing on load.
     - Implemented cached active playback (`has_cached_active_track`, `cached_active_track`) whenever a playing or paused track is removed from the Active Queue (`Clear Playlist`, `Remove Selected`, `Crop Selection`, `Remove Missing Items`, or `Remove from Library`) so playback continues cleanly until EOF before stopping (and resumes cleanly if paused).
     - Synchronized `active_queue_pos` and `selected_queue_mask` across all queue insertions, removals, cropping, deduplication (`queue_remove_duplicates` reattaches active playback to the surviving first occurrence), and sorting (`ByTitle`, `ByFilename`, `ByPathAndFilename`, `Reverse`, `Randomize`).
     - Added DB-only track deletion (`DatabaseManager::delete_track` / `delete_tracks`) and `UiState::remove_tracks_from_library` (never deletes audio files on disk).
  2. **Expanded Active Queue Action Bar & Change Entry Path Modal (`src/ui/app_window.*`, `src/ui/ui_state.*`)**:
     - Implemented thread-safe native Wayland/portal dialogs (`SDL_ShowOpenFileDialog` / `SDL_ShowOpenFolderDialog`) behind the **`+Add`** dropdown (`Add File(s)...`, `Add Directory...`) and the Change Entry Path `[Browse...]` button.
     - Upgraded **`-Rem`** (`Remove Selected` / `Del`, `Crop Selection`, `Clear Playlist`, `Remove Missing Items`, `Remove Duplicate Entries`), **`Sel`** (`Select All` / `Ctrl+A`, `Select None`, `Invert Selection` / `Ctrl+I`), and **`Misc`** with two hover submenus (**File Info & Path**: `File info...`, `Change Entry Path...`; **Sort Queue**: `Sort by Title`, `Sort by Filename`, `Sort by Path and Filename`, `Reverse List`, `Randomize List`).
     - Built the `Change Entry Path` modal (`render_change_path_modal`) updating **only the local active queue entry** without writing to `xcmusic.db` and reloading displayed metadata when pointed to a new audio file.
     - Wired queue-focused keyboard shortcuts (`Del`, `Ctrl+A`, `Ctrl+I`) and updated the Keyboard Shortcuts reference modal.
  3. **Unified Track Right-Click Context Menu & File Manager Reveal (`src/ui/app_window.cpp`, `src/mpris/mpris_service.*`)**:
     - Implemented a single shared, separator-grouped `render_track_context_menu` across **Local Media**, **Active Queue**, **Playlists**, and **History**: Playback (`Play`, `Jump to File` in Queue), Queue & Library (`Enqueue`, `Add to Playlist`, `Send to AutoDJ Deck B` disabled for untracked items, `Remove from Library` in Local Media, `Remove Selection` / `Crop Selection` in Queue), Metadata (`Set Rating` respecting tracked-DB rules, `File Info...`), and Discovery & System (`Search Artist`, `Search Album`, `Explore Item Folder`).
     - Added `xcm_mpris_show_item_in_file_manager` (`org.freedesktop.FileManager1.ShowItems` via `sd-bus` with RFC 3986 percent-encoded `file://` URIs) plus `SDL_OpenURL` parent-directory fallback.
  4. **Top Deck Scrolling Marquee Fix (`src/ui/app_window.cpp`, `src/ui/ui_state.cpp`)**:
     - Replaced fixed 2-copy `text_sz.x` modulo scrolling with `stride = max(text_w, box_w)` edge-to-edge tiling and dedicated `marquee_scroll_sec` accumulation (advancing only while `Playing`), eliminating mid-box pop-in for short titles and freezing cleanly on pause.
  5. **Verification & `v0.5.0` Release (`src/main.cpp`, `src/core/version.hpp`, `CMakeLists.txt`, `docs/*`)**:
     - Added comprehensive Phase 8 verification coverage to `--verify-init` (legacy `session_queue` migration, multi-selection, untracked dir/file queuing + DB/AutoDJ/rating isolation + filepath-only persistence & lazy reload, all 5 queue sort modes keeping `active_queue_pos` & selection masks synced, dedup/missing removal, DB-free `Change Entry Path`, cached playing/paused removal until EOF, `Search Artist`/`Search Album`, and DB-only `Remove from Library`).
     - Bumped version to `v0.5.0`, verified clean `Release` and `Debug` builds + `--verify-init`, merged `develop` into `main`, and tagged `v0.5.0`.
- **Immediate Next Steps for Next Session**:
  1. **Phase 9 (`v0.6.0` — AutoDJ UI/UX Redesign, Pool Integrity & Music Squares Search Bias)** on `develop`:
     - Fix `rebuild_autodj_planner_pool()` so `Current Queue` / `Active Filter View` with `< 2` tracks never silently fall back to `Entire Library`, enforce strict subset MIR readiness & `mir_version` freshness gating, and remove synthetic fallback cues from live AutoDJ playback.
     - Extract and persist compact normalized multi-band RMS waveform (`waveform_blob`) and Zero-ML continuous `arousal` / `valence` descriptors during MIR indexing.
     - Overhaul the `[AutoDJ]` workspace UI (remove manual transition override controls & Beam Search jargon, render real MIR waveforms with beat grids/cues/playhead, live read-only BPM/EQ visual faders, clean musical candidate table, and replace the sinusoidal energy arc with the **Music Squares** 2D bias model + Bias Sharpness slider).

### Session 11 — 2026-11-23: Phase 7 (`v0.4.0`) — Extended Metadata Engine, Local Media Querying & Tag Editor
- **Completed**:
  1. **Unified SQLite Schema, TagLib `PropertyMap` Extraction & DB Metadata Overrides (`src/db/database.*`, `src/db/library_scanner.*`, `src/autodj/indexer.*`, `src/autodj/planner.cpp`)**:
     - Extended `tracks` table (with automatic `ALTER TABLE` migrations and timestamp backfill) with `album_artist`, `composer`, `publisher`, `comment`, `codec_type`, nullable `album_gain_db` / `track_gain_db`, `tag_bpm`, `date_added` (preserved across rescans), and `last_updated_at`.
     - Extracted extended metadata via `TagLib::PropertyMap` (`ALBUMARTIST`, `COMPOSER`, `LABEL`/`PUBLISHER`/`ORGANIZATION`, `COMMENT`, `DISCNUMBER`, `BPM`/`TBPM`, `INITIALKEY`/`KEY` with both Camelot and musical key parsing, `REPLAYGAIN_*` dB and RFC 7845 Opus `R128_*` Q7.8 gains) plus `codec_type` from magic-byte probing.
     - Implemented authoritative BPM precedence: populated `tag_bpm` (file tag or DB override) overrides MIR `nominal_bpm` across DB hydration, UI display, `MirIndexer` tempo/beat calibration, and `AutoDjPlanner`.
     - Added the `track_metadata_overrides` table with per-field `override_mask` bitmask so DB-only metadata edits take global priority across Media Library, Top Deck, Marquee, Queue, Play History, and MPRIS2 while surviving folder rescans.
     - Implemented `LibraryScanner::write_tags_to_file` using `TagLib::FileRef::save()` with explicit write-permission/read-only validation and `AudioEngine::suspend_file_if_open` / `resume_file_after_write` for glitch-free in-place editing of active tracks.
  2. **Playback ReplayGain Normalization (`src/audio/audio_engine.*`, `src/ui/ui_state.cpp`, `src/mpris/mpris_service.c`)**:
     - Wired the `[Options]` `ReplayGain` toggle (`replaygain_enabled`) in `AudioEngine` using lock-free atomics and a click-free $12\text{ ms}$ 1-pole smoother over `track_gain_db` / `album_gain_db` (interpolating smoothly across Dual-Deck transitions and promoting Deck B gain on handoff).
     - Extended `xcm_mpris_update_state` metadata diffing to include `genre`, `track_num`, and `bpm_int` so live tag edits immediately broadcast `PropertiesChanged` over MPRIS2 D-Bus.
  3. **Tabbed Metadata Editor Modal (`src/ui/ui_state.*`, `src/ui/app_window.*`)**:
     - Built the 3-tab `"Metadata Editor / File Info"` modal (`Basic Tags`, `Credits & DJ / ReplayGain`, `File Properties & Artwork` with dedicated OpenGL artwork preview) accessible from Queue `Misc -> File info...`, Queue item right-click, Local Media Track/Artist/Album context menus, and Browser Inspector.
     - Implemented **Save to Database** (strictly enabled for tracked library files only and disabled for untracked/external queue items), **Write to File**, **Save Both** (tracked files only), **Copy MIR `nominal_bpm` to `BPM` Tag**, **Clear DB Overrides**, and single + batch multi-track editing with read-only permission error feedback.
  4. **Local Media Multi-Column Tables, Persistent Layouts, Double-Click Queue & Structured Query Search (`src/ui/ui_state.*`, `src/ui/app_window.cpp`, `src/db/database.*`)**:
     - Upgraded `Artists` (`Artist`, `Albums`, `Tracks`, `Size`, `Length` in `MM:SS`) and `Albums` (`Album`, `Year`, `Tracks`, `Album Gain`, `Size`, `Length` in `MM:SS`) filter panes to sortable, reorderable, hideable multi-column `ImGuiTable`s with `"All Artists"` / `"All Albums"` pinned at top.
     - Expanded Local Media Track Table to all **29 columns** (`#`, `Track #`, `Disc`, `Title`, `Artist`, `Album`, `Genre`, `Year`, `Rating`, `BPM`, `Key`, `Bitrate`, `Play Count`, `Length`, `Played Last`, `Filename`, `Last Updated`, `File Time`, `Comment`, `File Size`, `Type`, `Album Artist`, `File Path`, `Album Gain`, `Track Gain`, `Publisher`, `Composer`, `Extension`, `Date Added`) with `uint64_t table_column_mask`, live column dragging/reordering (`ImGuiTableFlags_Reorderable`), right-click header customization menu across all 3 tables (removing the `[Columns]` toolbar button), and persistent column visibility, order, widths, and sort in `player_session`.
     - Updated Local Media Track Table double-click (`play_filtered_tracks_from_row`) to enqueue all currently filtered tracks and jump immediately to the double-clicked track.
     - Implemented the focused structured query engine (`parse_search_query` / `matches_search_query`) supporting `?artist="..."`, `?album="..."`, `?title="..."`, `?genre="..."`, `?year="..."`, `?composer="..."`, `?bpm="..."`, etc., combinable left-to-right with `&` (quote-aware for embedded `&`) with case-insensitive exact field matching alongside free-text search.
  5. **Verification & `v0.4.0` Release (`src/main.cpp`, `src/core/version.hpp`, `CMakeLists.txt`, `docs/*`)**:
     - Added comprehensive Phase 7 verification coverage to `--verify-init` (legacy `ALTER TABLE` migration, `PropertyMap` round-trip, `date_added` preservation, authoritative `tag_bpm`, ReplayGain linear scaling, DB override survival across rescans, batch editing, read-only rejection, untracked external file save-mode enforcement, structured `?field` queries with embedded `&`, pinned filter rows, and 64-bit layout persistence).
     - Bumped version to `v0.4.0`, verified clean `Release` and `Debug` builds + `--verify-init`, merged `develop` into `main`, and tagged `v0.4.0`.
- **Immediate Next Steps for Next Session**:
  1. **Phase 8 (`v0.5.0` — Active Queue Expansion, Unified Track Context Menus & Marquee Fix)** on `develop`:
     - Implement full `Ctrl+Click`/`Shift+Click` multi-selection for Active Queue (`selected_queue_mask`), persist untracked/external queue items in `session_queue` by `filepath` only, and cache currently playing/paused tracks if removed from the queue.
     - Expand Active Queue bottom action bar (`+ Add` native `SDL_ShowOpenFileDialog` / `SDL_ShowOpenFolderDialog`, `- Rem`, `Sel`, `Misc` hover submenus including `Change Entry Path...` and queue sorting).
     - Unify right-click track context menus across Local Media, Active Queue, Playlists, and History (`Search Artist`, `Search Album`, `Explore Item Folder`, `Remove from Library`) and fix the Top Deck scrolling marquee wrap/clipping behavior.

### Session 10 — 2026-11-23: Release `v0.3.0` Checkpoint & Merge to `main`
- **Completed**:
  1. **Version Bump (`src/core/version.hpp`, `docs/ROADMAP.md`, `docs/PROGRESS.md`)**:
     - Bumped `XCMUSIC_VERSION_*` to `v0.3.0` (`0.3.0`, build date `2026-11-23`).
     - Marked **Phase 6 (`v0.3.0`)** checkpoint complete in `docs/ROADMAP.md`, built cleanly in `Release` and `Debug` modes, and passed `./build/xcMusic --verify-init`.
     - Merged `develop` into `main` and created release tag `v0.3.0`.
- **Immediate Next Steps for Next Session**:
  1. **Phase 7 (`v0.4.0` — Extended Metadata Engine, Local Media Querying & Tag Editor)** on `develop`:
     - Extend SQLite `tracks` schema & `LibraryScanner` `TagLib::PropertyMap` extraction (`album_artist`, `composer`, `publisher`, `comment`, `codec_type`, ReplayGain gains, `tag_bpm`, `date_added`, `last_updated_at`) plus DB metadata overrides and authoritative `tag_bpm` precedence.
     - Wire `ReplayGain` playback normalization in `AudioEngine`.
     - Build the tabbed Metadata Editor modal (`Save to Database`, `Write to File`, `Save Both`, `Copy MIR nominal_bpm to BPM Tag`) and upgrade Local Media tables (`Artists`, `Albums`, 27+ reorderable `Tracks` columns, focused `?field="..."` query search).

### Session 9 — 2026-11-16 / 2026-11-18: AutoDJ MIR Accuracy, Beat-Phase Lock, Stutter-Free Post-Glide & `T1`–`T4` Balance
- **Completed**:
  1. **MIR Tempo, Subharmonic Disambiguation & High-Precision Multi-Bar Comb Refinement (`src/autodj/indexer.cpp`)**:
     - Normalized kick ($30\text{–}200\text{ Hz}$, 9 bins) and snare ($1.5\text{–}4\text{ kHz}$, 117 bins) ODF bands by bin count before weighting ($0.65$ kick $+ 0.35$ snare) so kick drum pulses are not drowned out by high-frequency synth/guitar syncopation.
     - Applied 3-tap Hann smoothing (`[0.25, 0.50, 0.25]`) to zero-mean ODF before autocorrelation and implemented 4/4 metrical bar comb scoring ($1\tau, 2\tau, 3\tau, 4\tau, \tau/2$) with $3/2$, $4/3$, and $6/5$ dotted-subharmonic disambiguation and $[88, 176]\text{ BPM}$ folding.
     - Added **High-Precision Long-Lag Multi-Bar Comb Refinement** ($m \in \{1, 2, 4, 8, 16, 32\}$ beats at $0.05\text{ BPM}$ resolution with studio integer/half-BPM snapping within $\pm 0.12\text{ BPM}$) to eliminate the $\pm 0.25\text{ BPM}$ coarse lag quantization error that caused drums to drift over 16-bar transitions.
     - Increased Ellis DP rigidity ($\lambda_{\text{dp}} = 24.0$) and regularized `beat_timestamps` against the global circular-mean onset phase $\theta^* \in [0, \tau_{\text{bpm}})$ ($80\%$ studio grid $+ 20\%$ local onset snap).
  2. **Parabolic-Interpolated Spectral Peak HPCP Chromagram (`src/autodj/indexer.cpp`)**:
     - Replaced raw linear FFT bin summing (which biased tracks toward $f_{\text{bin}} = 21.53\text{ Hz} \approx \text{F0}$ harmonics `F-A-C` = `7B`/`8A`) with local spectral peak picking, parabolic sub-bin frequency interpolation, $1/f$ spectral tilt equalization, and $(1 - \text{SFM}_M)^2$ tonal frame weighting.
  3. **Audible-Region Cue Selection & Balanced `T1`–`T4` Decision Matrix (`src/autodj/indexer.cpp`, `src/autodj/planner.cpp`)**:
     - Excluded silent pre-gaps and final fade-out tails (`RMS < 16%` of average beat energy) and reserved a minimum $\ge 12\text{-bar}$ / $\ge 22\text{ s}$ audible margin before the end of full-length tracks so transitions never start in silence or hit `EOF` mid-crossfade.
     - Constrained `In-Cues` to the first $20\%$ ($\le 42\text{ s}$) of incoming tracks and scaled `overlap_bars` at fast tempos ($\ge 138\text{ BPM}$: `16 bars` for `T1`–`T3`, `8 bars` for `T4`; $< 138\text{ BPM}$: `8 bars` for `T1`–`T3`, `4 bars` for `T4`).
     - Expanded `T3: Harmonic Pitch Bridge` circle-of-fifths transposition matching ($\Delta k \in \{4, 5, 7, 8\} \pmod{12}$ plus global Camelot key fallback) and balanced `T4: Dub Echo Freeze-Out`, `T2: Intro Beat-Loop Roll-In`, and `T1: Phrase Blend + Bass Swap` so all four templates occur naturally across sets.
  4. **Stutter-Free Transitions, Post-Glide Drain & Continuous Beat-Phase PLL Servo (`src/autodj/mixer.*`, `src/audio/audio_engine.*`, `src/db/database.cpp`)**:
     - Removed `OptionPitchHighConsistency` per-block resampler rebuilds, added a $0.06\%$ ratio deadband filter, and stopped bypassing `RubberBandStretcher` mid-stream when crossing $1.0\times$.
     - Implemented `AutoDjMixer::prime_stretcher` (`getPreferredStartPad()` + trimming `getStartDelay()` initial latency frames) and `engage_transition_phase_locked` (aligning Deck B's entry timestamp or `BeatLooper` cursor to Deck A's exact fractional bar phase $\Delta \Phi_A \in [0, 4)$, plus phase-continuous `T2` loop release at $p = 0.75$).
     - Implemented a **Continuous Beat-Phase PLL Servo** ($e_{\phi} = \text{wrap}(\Phi_A(t_A) - \Phi_B(t_B)) \in [-0.5, 0.5]$) around the nominal BPM ratio $R_{\text{base}} = \text{BPM}_A / \text{BPM}_B$, plus staggered high-band ($> 3.5\text{ kHz}$) hi-hat crossovers to keep drums locked and clear during `T1`–`T3`.
     - Added seamless post-transition `RubberBand` flushing (`process(..., 0, true)` + `post_glide_draining_`) when the 4-bar recovery glide reaches $1.0\times$, decoupled `AudioEngine::autodj_telemetry()` from `deck_mutex_` via `telemetry_mutex_`, opened Deck B files outside `deck_mutex_`, increased `master_ring_` target headroom from `2048` to `8192` frames (`~185 ms`), and bumped SQLite `mir_version` to `3`.

### Session 8 — 2026-11-15: Phase 6 — AutoDJ Real-Time Dual-Deck Mixing Engine
- **Completed**:
  1. **DSP Primitives for Variable-Q Sweeping HPF & Beat-Synced Dub Echo Freeze-Out (`src/dsp/dsp_primitives.h`, `src/dsp/dsp_primitives.c`)**:
     - Added `xcm_biquad_set_highpass_q` and `xcm_lr4_reset` to support smooth variable-$Q$ High-Pass Filter sweeps and clean per-deck 3-Band Linkwitz-Riley (`LR4`, $24\text{ dB/oct}$ at $200\text{ Hz}$ and $3500\text{ Hz}$) state resets.
     - Implemented `xcm_dub_echo_t` (`xcm_dub_echo_init`, `xcm_dub_echo_reset`, `xcm_dub_echo_free`, `xcm_dub_echo_process_stereo`) providing a fractional stereo circular delay line ($3/4$ beat tap) with an in-loop resonant 2nd-order High-Pass Filter ($60\text{ Hz} \to 1.2\text{ kHz}, Q=1.4$) and `tanhf` feedback soft-clipper.
  2. **Master Fractional Beat Clock, Click-Free `BeatLooper` & `AutoDjMixer` (`src/autodj/mixer.hpp`, `src/autodj/mixer.cpp`)**:
     - Implemented `BeatGridClock` evaluating fractional beat phase $\Phi(t)$, instantaneous beat period $\Delta t(k) = t_{\text{beat}}(k+1) - t_{\text{beat}}(k)$, and 4/4 downbeat-anchored bar phase (`0..3`).
     - Implemented `BeatLooper` (`capture_from_decoder`, `capture_from_stereo_buffer`, `read_loop_frames`) with stereo zero-crossing boundary snapping and a baked $5\text{ ms}$ ($220$-sample at $44.1\text{ kHz}$) raised-cosine micro-crossfade splice between the tail samples following $s_{\text{end}}$ and the loop head $s_{\text{start}}$.
     - Integrated `RubberBand::RubberBandStretcher` (`OptionProcessRealTime | OptionTransientsCrisp | OptionPhaseLaminar | OptionPitchHighConsistency`) synced to the instantaneous beat period ratio $R_{\text{time}}(k) = \Delta t_B(k) / \Delta t_A(k)$, plus a 4-bar ($16$-beat) post-transition recovery glide on Deck A after promotion (`±100 cents -> 0 cents` and `stretch -> 1.0x`).
     - Implemented all four automated transition recipes (`T1: Phrase Blend + Bass Swap`, `T2: Intro Beat-Loop Roll-In` with $800\text{ Hz} \to 20\text{ Hz}$ HPF sweep, `T3: Harmonic Pitch Bridge` with $\pm 100$ cents shift, and `T4: Dub Echo Freeze-Out` with dry mute at $p = 0.5$ and unstretched drop).
  3. **Seamless Dual-Deck Promotion & 50% Playback Window Pre-Fetcher (`src/audio/decoder.hpp`, `src/audio/audio_engine.*`, `src/ui/ui_state.*`, `src/ui/app_window.cpp`)**:
     - Enabled move semantics on `TrackDecoder` so when an automated transition reaches $p = 1.0$, `AudioEngine::render_dsp_block` promotes `deck_b_` directly into `deck_a_` (`deck_a_ = std::move(deck_b_)`) at its exact post-transition sample position without re-opening or re-seeking the file.
     - Wired the 50% playback window pre-fetcher in `UiState::tick` (`autodj_prefetch_triggered`) and live Dual-Deck telemetry (`AutoDjTelemetry`), 4/4 beat-phase LEDs, MIR beat-grid/downbeat tick visualizer, active `T2` loop region highlight, and live LR4 3-band gains into `AppWindow::render_autodj_tab`.
  4. **Headless Verification (`src/main.cpp`)**:
     - Added Phase 6 verification checks to `--verify-init` covering `BeatLooper` 220-sample splice continuity across wrap boundaries, `xcm_dub_echo_t` tail energy/saturation after dry mute, `T1`–`T4` envelopes, and live `T3` transition promotion + 4-bar post-glide in `AudioEngine`.

- **Immediate Next Steps for Next Session**:
  1. Merge `develop` into `main` for the `v0.3.0` milestone release checkpoint when ready, or proceed with user-requested enhancements/testing.

### Session 7 — 2026-11-15: Phase 5 — AutoDJ Offline MIR Indexer & Graph Pathfinder
- **Completed**:
  1. **SQLite WAL Persistence for MIR Analysis & Cues (`src/db/database.hpp`, `src/db/database.cpp`)**:
     - Added `MirTrackAnalysis` and `DatabaseManager` persistence methods (`load_pending_mir_tracks`, `save_mir_analysis`, `save_mir_analysis_batch`, `mark_mir_analysis_failed`, `reset_all_mir_status`, `load_mir_analysis`, `load_all_mir_analyses`) storing `TrackFeatures` (`bpm`, `camelot_key`, `energy_lufs`, `danceability`, packed `beats_blob` of `double[]` + `uint8_t[]`) in `autodj_analysis` and up to 16 `CuePoint` structs (`timestamp_sec`, `beat_index`, `section_type`, `vocal_activity`, `energy_rms`, `local_key`, packed `float[13]` `mfcc_blob`) in `autodj_cues`.
     - Updated `DatabaseManager::load_all_tracks` to hydrate `num_beats` and average `vocal_prob` directly from `autodj_analysis` and `autodj_cues`.
  2. **Milestone 5.1 — Classical DSP Offline MIR Indexer (`src/autodj/indexer.hpp`, `src/autodj/indexer.cpp`)**:
     - Implemented $44.1\text{ kHz}$ stereo linear resampler (`MirIndexer::resample_stereo_to_44k1`) and thread-local `fftw3f` Hann-windowed STFT ($N=2048, H=512$) separating Mid $M = (L+R)/2$ and Side $S = (L-R)/2$ channels.
     - Implemented two-band log-spectral flux Onset Detection Function ($B_{\text{low}} = [30, 200]\text{ Hz}$ kick + $B_{\text{high}} = [1500, 4000]\text{ Hz}$ snare with $w_{\text{low}} = 0.65, w_{\text{high}} = 0.35$), autocorrelation tempo estimator over $[65, 185]\text{ BPM}$ folded into $[85, 170]\text{ BPM}$, Ellis Dynamic Programming beat tracker ($\lambda = 120.0$), and 4-phase downbeat alignment ($\phi^* \in \{0, 1, 2, 3\}$).
     - Implemented 25-D beat-synchronous feature extraction ($12\text{-Chroma} \oplus 13\text{-MFCC}$ via 40-band Mel filterbank + DCT-II), Self-Similarity Matrix, and Foote's $64 \times 64$ radially Gaussian-tapered ($\sigma = 16\text{ beats}$) checkerboard novelty detector classifying up to 16 phrase-aligned structural cues (`SEC_INTRO`, `SEC_BODY`, `SEC_DROP`, `SEC_OUTRO`).
     - Implemented Classical Mid/Side power ratio ($R_{MS}$) + Spectral Flatness / Wiener entropy ($SFM_M$) Vocal Activity Detector in $B_v = [300, 3400]\text{ Hz}$, Krumhansl-Kessler 24-key Pearson correlation classifier mapped to Camelot wheel (`0..23`), and a multi-threaded background worker pool (`start_async_indexing`) achieving $\approx 416\times$ real-time per core in Release builds ($\approx 99\times$ in Debug).
  3. **Milestone 5.2 — Graph Pathfinder & Lookahead Beam Search (`src/autodj/planner.hpp`, `src/autodj/planner.cpp`)**:
     - Implemented pairwise cue transition cost function combining log-tempo distance $d_{\text{bpm}}$ ($\Delta_{\max} = 0.08$, $\infty$ beyond $\pm 8\%$), Camelot wheel torus harmonic distance $d_{\text{key}}$ (including $\pm 1$ semitone pitch bridge $\Delta k = \pm 7 \pmod{12}$ at cost $0.35$), vocal clash penalty $d_{\text{voc}} = (V_{\text{out}} \cdot V_{\text{in}})^2 \times 10.0$, inverse-variance weighted MFCC distance $d_{\text{timbre}}$, and 10-track sinusoidal energy wave $E_{\text{target}}(t) = 0.5 + 0.35 \sin(2\pi t / 10)$.
     - Implemented Session Tabu set (`played_tabu_` with automatic 25% oldest FIFO eviction at $\ge 90\%$ pool saturation) and Artist ($K_a = 4$, $+5.0$ penalty) / Album ($K_b = 3$, $+3.0$ penalty) cooldown ring buffers.
     - Implemented Depth-3, Width-8 Lookahead Beam Search ($\gamma = 0.8$) with dead-end penalty $P_{\text{deadend}}(v_D) = \max(0, 4 - \text{deg}_{\text{viable}}(v_D)) \times 2.5$ ($\text{Cost} < 1.5$), Boltzmann soft-min sampling ($\tau = 0.12$), and deterministic Transition Strategy Selector (`T1`–`T4`).
  4. **UI Integration & Verification (`src/ui/ui_state.*`, `src/ui/app_window.cpp`, `src/main.cpp`)**:
     - Wired `MirIndexer` and `AutoDjPlanner` into `UiState`, `[AutoDJ]` workspace tab (live MIR indexing progress bar, `[Re-Analyze All]`, real Deck A/B structural cue markers, real Depth-3 Beam Search trajectory preview, and `[Step / Commit Next Transition]`), and `[Browser / File Info]` inspector (extracted `CuePoint` table).
     - Added comprehensive Phase 5.1 & 5.2 verification tests in `src/main.cpp` (`--verify-init`), including a 500-song / 100-step zero-repeat Beam Search simulation.

- **Immediate Next Steps for Next Session**:
  1. **Phase 6 (AutoDJ Real-Time Dual-Deck Mixing Engine)**:
     - Implement per-deck 3-Band Linkwitz-Riley (`LR4`, $24\text{ dB/oct}$ at $200\text{ Hz}$ and $3500\text{ Hz}$) crossover filters and integrate `librubberband` real-time time-stretcher/pitch-shifter synced to the master fractional beat clock $\Phi(t)$.
     - Implement click-free Beat-Looper ($5\text{ ms}$ raised-cosine crossfade splice), beat-synced Dub Echo Freeze-Out delay + sweeping 2nd-order Butterworth HPF (`60 Hz` $\rightarrow$ `2.5 kHz`, $Q = 1.4$), and automated execution of transition templates `T1`–`T4` in `AudioEngine`.

### Session 6 — 2026-11-15: Phase 4.5 (Patch `v0.2.1`) — Player Refinements & Polish
- **Completed**:
  1. **Media Library Track Table & Cumulative Multi-Level Sorting (`src/db/database.*`, `src/db/library_scanner.*`, `src/ui/ui_state.*`, `src/ui/app_window.cpp`)**:
     - Added `disc_num` to `tracks` table in `xcmusic.db` (with automatic `ALTER TABLE` migration) and extracted `DISCNUMBER`/`DISC`/`TPOS` tags in `LibraryScanner::scan_single_file`.
     - Added `[Columns]` visibility popup and `table_column_mask` (persisted in `player_session`) allowing dynamic toggling of 12 data columns (`Track #`, `Disc #`, `Title`, `Artist`, `Album`, `Genre`, `Year`, `Rating`, `BPM / Key`, `Bitrate`, `Play Count`, `Length`).
     - Implemented cumulative `std::stable_sort` (`UiState::apply_column_sort` & `sort_history`) so clicking `Track #` followed by `Disc #` preserves the previous sorted order within each disc, plus a `[Reset Sort]` button.
  2. **Version Header, GNU AGPLv3+ License & "About xcMusic" Modal (`src/core/version.hpp`, `LICENSE.md`, `src/ui/app_window.cpp`)**:
     - Created `src/core/version.hpp` (`XCMUSIC_VERSION_STRING = "v0.2.1"`, `XCMUSIC_LICENSE_SPDX = "AGPL-3.0-or-later"`) and `LICENSE.md` in project root containing the full **GNU Affero General Public License v3.0 or later** and third-party compatibility table.
     - Updated `"About xcMusic"` modal to display `v0.2.1`, clickable `[View GNU AGPLv3 License Online]` / `[Open Local LICENSE.md]` buttons, and a 14-row external library acknowledgements table with clickable `[Open Repo]` links (`SDL_OpenURL`).
  3. **Help Dropdown — Keyboard Shortcuts Window (`src/ui/app_window.cpp`)**:
     - Added `"Keyboard Shortcuts..."` (`?`) to `Menu_Help` opening a dedicated reference modal listing all keyboard and mouse shortcuts.
  4. **Modular TrackDecoder & Magic-Byte Format Probing (`src/audio/decoder.hpp`, `src/audio/decoder.cpp`, `src/db/library_scanner.cpp`)**:
     - Removed the procedural `SynthDemo` fallback completely; opening an incompatible or corrupted file now fails cleanly, increments `scanner.files_rejected()` during library scans (preventing unplayable files from entering `xcmusic.db`), and opens an `"Unplayable Audio File"` error modal when triggered interactively.
     - Implemented `TrackDecoder::probe_magic_signature` inspecting actual file magic bytes (`ID3v2` + two-frame MPEG sync validation, `fLaC`, `RIFF/RF64....WAVE`, `FORM....AIFF/AIFC`, `OggS` + `\x01vorbis` / `OpusHead` / `\x7FFLAC`) instead of relying on file extension.
     - Refactored `TrackDecoder` around a modular `ICodecBackend` interface (`OpusCodecBackend`, `VorbisCodecBackend`, `MiniaudioCodecBackend`).
  5. **MPRIS2 Album Cover (`mpris:artUrl`) (`src/db/library_scanner.cpp`, `src/mpris/mpris_service.*`, `src/ui/app_window.cpp`)**:
     - Cached embedded album art to `$XDG_RUNTIME_DIR/xcmusic_cover_<uid>.jpg/.png` (or resolved folder cover art) as a `file://` URI and exported `mpris:artUrl` and `xesam:discNumber` in the MPRIS2 `Metadata` dictionary.
  6. **Playback Refinements — Micro Fades, Shuffle History & Deferred Seek (`src/audio/audio_engine.*`, `src/ui/ui_state.*`, `src/ui/app_window.cpp`)**:
     - Added $\approx 22\text{ ms}$ S-curve fade-in / fade-out envelope (`fade_gain_`, `target_playing_`, `pending_stop_reset_`) on `Play`, `Pause`, and `Stop` in `AudioEngine::render_dsp_block`.
     - Added `shuffle_history` and `shuffle_history_cursor` in `UiState` so `Prev` steps backward through previously played shuffled tracks and `Next` steps forward before drawing a new random track.
     - Updated `##SeekBar` so dragging previews the target timestamp on the Digital Clock (`[SEEKING]`) while audio continues playing normally, committing `transport_seek` only on mouse release.
  7. **DPI / Resolution UI Scaling & Wider Top Deck "Now Playing" (`src/ui/theme.*`, `src/ui/app_window.*`)**:
     - Added automatic DPI/resolution scaling (`compute_effective_ui_scale` using `SDL_GetWindowDisplayScale` and viewport dimensions) plus manual override (`Auto`, `100%`, `125%`, `150%`, `175%`, `200%` in `Menu_View -> UI Scale` and `[Options]`), scaling `ImGuiStyle::FontScaleMain` and panel geometry proportionally.
     - Widened Top Deck Column 2D (`Album Art & Now Playing Info`) by `+100px` leftward (`300px` $\rightarrow$ `400px` base width), shrinking Column 2B (`Spectrum Analyzer & Track Marquee`).

- **Immediate Next Steps for Next Session**:
  1. **Phase 5 (AutoDJ Offline MIR Indexer & Graph Pathfinder)**:
     - Implement Milestone 5.1 (`src/autodj/indexer`) and Milestone 5.2 (`src/autodj/planner`).

### Session 5 — 2026-11-10: Phase 4 — MPRIS2 D-Bus (`sd-bus`), StatusNotifierItem System Tray & Close-to-Tray
- **Completed**:
  1. **MPRIS2 D-Bus Service (`src/mpris/mpris_service.h`, `src/mpris/mpris_service.c`)**:
     - Implemented full `org.mpris.MediaPlayer2` and `org.mpris.MediaPlayer2.Player` vtables on `/org/mpris/MediaPlayer2` (`org.mpris.MediaPlayer2.xcMusic`) over `libsystemd` (`sd-bus`).
     - Added non-blocking polling (`xcm_mpris_poll`), command queue (`Play`, `Pause`, `PlayPause`, `Stop`, `Next`, `Previous`, `Seek`, `SetPosition`, `OpenUri`, `Volume`, `LoopStatus`, `Shuffle`, `Raise`, `Quit`), `Seeked` signal emission (`xcm_mpris_emit_seeked`), and live `PropertiesChanged` signal broadcasting (`xcm_mpris_update_state`).
  2. **Wayland System Tray (`org.kde.StatusNotifierItem` + `com.canonical.dbusmenu`)**:
     - Implemented native D-Bus `StatusNotifierItem` on `/StatusNotifierItem` and `com.canonical.dbusmenu` on `/MenuBar` registered with `org.kde.StatusNotifierWatcher`.
     - Generated a procedural $32 \times 32$ ARGB32 vinyl/spindle tray icon (`generate_tray_icon_argb32`) whose accent ring color dynamically reflects state (Electric Cyan when playing, Neon Emerald when AutoDJ is active, Warm Amber when paused).
     - Wired **Left-Click** (`Activate`) to restore/focus the main window, **Middle-Click** (`SecondaryActivate`) to toggle Play/Pause, **Mouse Scroll** (`Scroll`) to adjust volume ($\pm 5\%$), and **Right-Click** (`com.canonical.dbusmenu`) to present a native context menu (`Now Playing` status header, `Restore / Focus xcMusic Window`, `Play / Pause`, `Stop`, `Next Track`, `Previous Track`, `AutoDJ Mixing Engine` checkmark toggle, and `Quit xcMusic`).
  3. **Toggleable "Close to Tray" Minimization Logic (`src/db/database.cpp`, `src/ui/ui_state.cpp`, `src/ui/app_window.cpp`)**:
     - Added `close_to_tray` to `UiState` and persisted it in `player_session` inside `xcmusic.db` (with automatic schema migration for existing DBs), exposed via the `[Options]` panel (`Close [X] to System Tray`) and the top `Options` menu.
     - Updated `[X]` and `SDL_EVENT_WINDOW_CLOSE_REQUESTED` handling (`AppWindow::request_window_close_or_tray`) to hide the `SDL_Window` (`SDL_HideWindow`) and suspend OpenGL/ImGui rendering while keeping the main loop, `AudioEngine`, AutoDJ engine, and `MPRIS2`/Tray D-Bus services running until restored or quit (`Ctrl+Q` / Tray `Quit`).
  4. **Roadmap Update for Patch `v0.2.1`**:
     - Added **Phase 4.5 (`v0.2.1` — Player Refinements & Polish)** to `docs/ROADMAP.md` and `docs/ARCHITECTURE.md` covering all 7 refinement categories.

- **Immediate Next Steps for Next Session**:
  1. **Phase 4.5 (Patch `v0.2.1` — Player Refinements & Polish)**:
     - Implement toggleable columns, `disc_num` metadata, additional sortable columns, and cumulative `std::stable_sort` + `[Reset Sort]` in the Media Library Track Table.
     - Update `About xcMusic` with live version string (`v0.2.1`), clickable third-party library acknowledgements, and `LICENSE.md` (`AGPL-3.0-or-later`).
     - Add `Keyboard Shortcuts...` modal window to the `Help` dropdown menu.
     - Refactor `TrackDecoder` to remove the synthesized fallback, validate audio formats by magic bytes/signatures, and use a modular codec-probing backend interface.
     - Add `mpris:artUrl` album cover export to the MPRIS2 `Metadata` dictionary.
     - Add smooth Play/Pause/Stop micro-fades ($\approx 20\text{ ms}$), Shuffle history stack for `Prev`/`Next`, and deferred Seek Bar scrubbing (commit seek on mouse release, preview on Digital Clock).
     - Add DPI / resolution UI scaling and widen Top Deck Column 2D (`Now Playing & Album Art`) leftward (shrinking Column 2B `Spectrum Analyzer & Marquee`).
  2. **Phase 5 (AutoDJ Offline MIR Indexer & Graph Pathfinder)**:
     - Implement Milestone 5.1 (`src/autodj/indexer`) and Milestone 5.2 (`src/autodj/planner`).

### Session 4 — 2026-11-09: Phase 3 — Unified SQLite3 WAL Database, Multi-Threaded TagLib Scanner & Playlists
- **Completed**:
  1. **Unified SQLite3 WAL `DatabaseManager` (`src/db/database.hpp`, `src/db/database.cpp`)**:
     - Implemented thread-safe CRUD operations over `xcmusic.db` (`WAL` journal mode + `foreign_keys = ON`) for watched folders (`library_folders`), tracks (`tracks` + `autodj_analysis` left join), play history (`play_history`), and internal playlists (`playlists`, `playlist_items`).
     - Added transactional batch upserting (`upsert_tracks_batch`) preserving user ratings and play counts across rescans, missing-file pruning (`prune_missing_tracks`), 5-star rating persistence (`update_track_rating`), and `.m3u` / `.m3u8` playlist import & export (`import_m3u8`, `export_m3u8`).
  2. **Multi-Threaded `LibraryScanner` & Cover Art Extractor (`src/db/library_scanner.hpp`, `src/db/library_scanner.cpp`)**:
     - Implemented parallel directory walker and `TagLib` worker thread pool computing `xxHash64(canonical_path + mtime)` (`track_id`) and `xxHash32` (`artist_hash`, `album_hash`), extracting UTF-8 tags (`title`, `artist`, `album`, `genre`, `year`, `track`, `BPM`, `INITIALKEY`/`KEY`, and stream properties), and reporting atomic progress counters for live UI feedback.
     - Implemented `extract_cover_art_rgba` using TagLib 2.0 `complexProperties("PICTURE")` + folder `cover.jpg`/`folder.jpg` fallback decoded via `stb_image.h` and uploaded to an OpenGL 2D texture in `AppWindow::update_cover_art_texture()`.
  3. **Removed Hardcoded Placeholder Tracks & Wired Media Library UI (`src/ui/ui_state.hpp`, `src/ui/ui_state.cpp`, `src/ui/app_window.cpp`)**:
     - Removed all 18 dummy tracks; `UiState` now loads real persisted tracks, watched folders (defaulting to `~/Music` on first run), playlists, and play history from `xcmusic.db`.
     - Connected all 4 Library Navigation views (`Local Media`, `Playlists`, `Devices / Portables`, `History`), added Track Table column sorting (`ImGuiTableFlags_Sortable`), right-click track context menus (Play, Enqueue, Add to Playlist, Set Rating, Send to AutoDJ), and a full `Manage Media Library` modal with folder management and live scan progress bar.
  4. **Comfort & UX Polish Features (`src/db/database.hpp`, `src/db/database.cpp`, `src/ui/ui_state.hpp`, `src/ui/ui_state.cpp`, `src/ui/app_window.cpp`)**:
     - **Filter Pane Multi-Selection (`Ctrl+Click` / `Shift+Click`) & Context Menus**: Implemented `selected_artist_mask` and `selected_album_mask` in `UiState` supporting individual toggle (`Ctrl+Click`) and range selection (`Shift+Click`) across both the `Artists` and `Albums` filter panes, plus right-click context menus (`Play Now`, `Enqueue at End`, `Send to AutoDJ Deck B`, `Add to SQLite Playlist`) and double-click playback on filter entries.
     - **Persistent Player Session State (`player_session` & `session_queue` tables)**: Added `DbSessionState` and `save_session_state` / `load_session_state` to `DatabaseManager` and `UiState`, persisting volume, stereo balance, seek position (`elapsed_sec`), active queue tracks and cursor position, repeat/shuffle modes, 10-band EQ gains + preamp + enabled/preset, active color theme, and workspace/top-deck tab selections across restarts.
     - **Equalizer & Preamp Double-Click Reset**: Fixed double-click reset on the Preamp (`##Pre`), 10-band EQ (`##B`), and stereo balance (`##PanSlider`) sliders by calling `ImGui::ClearActiveID()` alongside resetting the gain/balance to `0.0f` so `ImGui::VSliderFloat` / `ImGui::SliderFloat` does not overwrite the reset value while the mouse button remains held on the second click.
     - **Top Bar Dropdown Menus (`File | Play | Options | View | Help`)**: Positioned all 5 top-bar popups directly below the `26px` titlebar (`ImVec2(btn_min[m].x, p_min.y + 26.0f)`) so they never obscure the top bar buttons, and added automatic hover-switching between menus when any top-bar dropdown is open.
     - **Unified Play/Pause Button & Keyboard Shortcuts (`src/ui/ui_state.cpp`, `src/ui/app_window.cpp`)**:
       - Unified `Play` and `Pause` into a single toggle button (`Play` / `Pause`) in Top Deck 2A and the `Play` menu (`UiState::transport_play_pause_toggle`).
       - Implemented `AppWindow::handle_keyboard_shortcuts` supporting `Space` (Play/Pause toggle), `S` (Stop), `P` / `Ctrl+Left` (Previous track), `N` / `Ctrl+Right` (Next track), `Left` / `Right` (Seek $\pm 5\text{ s}$), `Ctrl+Up` / `Ctrl+Down` (Volume $\pm 5\%$), `M` (Shuffle), `R` (Repeat mode), `E` / `Ctrl+O` (Open Browser/Eject), `Ctrl+L` (Manage Library Folders), `F1`–`F4` (Switch workspace tabs), `F5` (Rescan library), `Tab` (Collapse/Expand playlist queue), and `Ctrl+Q` (Quit).
     - **Roadmap Update for System Tray / Background Minimization**: Expanded Phase 4 in `docs/ROADMAP.md` and `docs/ARCHITECTURE.md` to include a toggleable "Close to Tray" setting (`SDL_Tray` / `StatusNotifierItem` over `sd-bus`) keeping playback alive when `[X]` is clicked, with left-click window restore and right-click playback context menu.
     - **First Stable Release Checkpoint on `main`**: Merged verified `develop` branch into `main` for the first stable release milestone.

- **Immediate Next Steps for Next Session**:
  1. **Phase 4 (Desktop Integration — MPRIS2 D-Bus via `sd-bus` & System Tray "Close to Tray")**:
     - Complete `src/mpris/mpris_service.h` and `src/mpris/mpris_service.c` implementing `org.mpris.MediaPlayer2` and `org.mpris.MediaPlayer2.Player` over the user session D-Bus (`sd-bus`).
     - Implement the toggleable "Close to Tray" minimization logic and system tray icon (`SDL3` `SDL_Tray` / `StatusNotifierItem` over `sd-bus`) with left-click window restore and right-click playback control menu.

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
