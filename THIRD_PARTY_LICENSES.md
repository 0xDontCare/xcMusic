# xcMusic — Copyright & Third-Party Open-Source Notices

Copyright (C) 2026 0xDontCare

`xcMusic` (including the desktop player, headless server, and Android Companion app) is free software licensed under the **GNU Affero General Public License v3.0 or later (`AGPL-3.0-or-later`)**. See [`LICENSE`](LICENSE) for the complete, verbatim license text.

---

## 1. Desktop Application (`Linux` & `Windows 7 SP1+ x64`)

All third-party libraries linked against or vendored by `xcMusic` are open-source and compatible with `AGPL-3.0-or-later`:

| Library | Role | License | Upstream Repository |
| :--- | :--- | :--- | :--- |
| **SDL3** *(Linux)* | Native Wayland windowing & OpenGL 3.3/2.1 context | `Zlib` | https://github.com/libsdl-org/SDL |
| **Dear ImGui** *(docking)* | Immediate-mode graphical user interface | `MIT` | https://github.com/ocornut/imgui |
| **miniaudio** | Cross-platform audio I/O + `dr_flac` / `dr_mp3` / `dr_wav` decoders | `MIT-0` / `Unlicense` | https://github.com/mackron/miniaudio |
| **SQLite3** | Unified WAL media library, session & AutoDJ database | `Public Domain` | https://github.com/sqlite/sqlite |
| **TagLib** | Audio metadata & embedded cover art reading/writing | `LGPL-2.1-or-later` / `MPL-1.1` | https://github.com/taglib/taglib |
| **libvorbis & libogg** | Ogg container framing & Ogg Vorbis decoding | `BSD-3-Clause` | https://gitlab.xiph.org/xiph/vorbis |
| **opusfile & libopus** | Ogg Opus decoding & 48 kHz live radio encoding | `BSD-3-Clause` | https://gitlab.xiph.org/xiph/opusfile |
| **Mbed TLS (`3.6 LTS`)** | Static TLS 1.2/1.3, X.509 pinning & PSA crypto | `Apache-2.0` | https://github.com/Mbed-TLS/mbedtls |
| **FreeType 2** | Multilingual Unicode font rasterization | `FTL` / `GPL-2.0-or-later` | https://gitlab.freedesktop.org/freetype/freetype |
| **Fontconfig** *(Linux)* | Distro-agnostic system font discovery | `MIT` | https://gitlab.freedesktop.org/fontconfig/fontconfig |
| **Rubber Band Library** | Real-time time-stretching & pitch-shifting DSP | `GPL-2.0-or-later` (compat via GPLv3 §13) | https://github.com/breakfastquay/rubberband |
| **FFTW3 (`fftw3f`)** | Fast Fourier Transform for spectrum & MIR STFT | `GPL-2.0-or-later` (compat via GPLv3 §13) | https://github.com/FFTW/fftw3 |
| **xxHash (`libxxhash`)** | Deterministic 64-bit `track_id` & audio payload hashing | `BSD-2-Clause` | https://github.com/Cyan4973/xxHash |
| **systemd (`sd-bus`)** *(Linux)* | MPRIS2 D-Bus & StatusNotifierItem tray integration | `LGPL-2.1-or-later` | https://github.com/systemd/systemd |
| **PipeWire** *(Linux)* | Native Linux low-latency audio routing | `MIT` | https://gitlab.freedesktop.org/pipewire/pipewire |
| **PulseAudio** *(Linux)* | Optional Linux audio backend | `LGPL-2.1-or-later` | https://gitlab.freedesktop.org/pulseaudio/pulseaudio |
| **ALSA (`alsa-lib`)** *(Linux)* | Optional direct Linux audio backend | `LGPL-2.1-or-later` | https://github.com/alsa-project/alsa-lib |
| **stb_image** | Cover art PNG / JPEG decoding | `MIT` / `Unlicense` | https://github.com/nothings/stb |

---

## 2. Android Companion App (`clients/android/`)

`xcMusic Companion` is built with 100% open-source libraries (zero Google Play Services and zero proprietary SDKs):

| Library | Role | License | Upstream Repository |
| :--- | :--- | :--- | :--- |
| **Kotlin & Kotlinx Coroutines** | Language runtime & structured concurrency | `Apache-2.0` | https://github.com/JetBrains/kotlin |
| **AndroidX Core / Lifecycle / Activity** | Android platform & lifecycle bindings | `Apache-2.0` | https://github.com/androidx/androidx |
| **Jetpack Compose & Material 3** | Declarative Android UI & Material icons | `Apache-2.0` | https://github.com/androidx/androidx |
| **AndroidX Media3 (`ExoPlayer`, `MediaSession`, `OkHttpDataSource`)** | Foreground live Ogg/Opus playback & lockscreen media controls | `Apache-2.0` | https://github.com/androidx/media |
| **OkHttp & OkHttp SSE** | HTTP/HTTPS REST client, Server-Sent Events & custom TLS pinning | `Apache-2.0` | https://github.com/square/okhttp |
| **AndroidX CameraX** | Camera preview & frame analysis for QR pairing | `Apache-2.0` | https://github.com/androidx/androidx |
| **ZXing (`core`)** | Pure-Java QR code decoding | `Apache-2.0` | https://github.com/zxing/zxing |
| **Gradle Wrapper** | Reproducible command-line Android build bootstrap | `Apache-2.0` | https://github.com/gradle/gradle |
| **JUnit 4 & OkHttp MockWebServer** *(test only)* | JVM unit tests & ephemeral TLS/HTTP test harness | `EPL-1.0` / `Apache-2.0` | https://github.com/junit-team/junit4 |
