#!/usr/bin/env bash
# =============================================================================
# xcMusic — Portable Linux Development Environment & Dependency Setup Script
#
# Supports Fedora/RHEL (dnf), Debian/Ubuntu (apt), and Arch Linux (pacman).
#
# Usage:
#   ./scripts/setup_deps.sh                     Native Linux deps + third_party/ (default)
#   ./scripts/setup_deps.sh --linux             Native Linux desktop build & test deps
#   ./scripts/setup_deps.sh --win7              Windows 7 x64 MinGW-w64 cross-compile deps
#   ./scripts/setup_deps.sh --android           JDK 21, adb & Android CLI SDK (API 35)
#   ./scripts/setup_deps.sh --all               All targets (Linux + Win7 + Android)
#   ./scripts/setup_deps.sh --third-party-only  Skip OS packages; fetch third_party/ only
#   ./scripts/setup_deps.sh --no-emulator       With --android: skip AVD/emulator download
#   ./scripts/setup_deps.sh --avd-dir <path>    With --android: override ANDROID_AVD_HOME
#   ./scripts/setup_deps.sh --dry-run           Print planned commands without executing
# =============================================================================
set -euo pipefail

PROJECT_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
THIRD_PARTY_DIR="${PROJECT_ROOT}/third_party"

DO_LINUX=0
DO_WIN7=0
DO_ANDROID=0
THIRD_PARTY_ONLY=0
NO_EMULATOR=0
AVD_DIR_OVERRIDE=""
DRY_RUN=0

print_usage() {
    cat <<'EOF'
Usage: ./scripts/setup_deps.sh [options]

Targets (defaults to --linux if none specified):
  --linux               Install native Linux C17/C++20 build & runtime dev libraries
  --win7                Install MinGW-w64 cross-compilation toolchain & Win64 libraries
  --android             Install JDK 21 / adb and bootstrap Android CLI SDK API 35
  --all                 Enable --linux, --win7, and --android

Modifiers:
  --third-party-only    Skip system package installation; fetch vendored third_party/ only
  --no-system-packages  Alias for --third-party-only
  --no-emulator         With --android: install Android build SDK without emulator image
  --avd-dir <path>      With --android: store AVD under <path> instead of ~/.android/avd
  --dry-run             Show detected distro and commands without making changes
  -h, --help            Show this help message
EOF
}

while [ $# -gt 0 ]; do
    case "$1" in
        --linux) DO_LINUX=1; shift ;;
        --win7) DO_WIN7=1; shift ;;
        --android) DO_ANDROID=1; shift ;;
        --all) DO_LINUX=1; DO_WIN7=1; DO_ANDROID=1; shift ;;
        --third-party-only|--no-system-packages) THIRD_PARTY_ONLY=1; shift ;;
        --no-emulator) NO_EMULATOR=1; shift ;;
        --avd-dir)
            AVD_DIR_OVERRIDE="${2:?Missing directory path for --avd-dir}"
            shift 2
            ;;
        --dry-run) DRY_RUN=1; shift ;;
        -h|--help) print_usage; exit 0 ;;
        *)
            echo "[xcMusic] Unknown option: $1" >&2
            print_usage >&2
            exit 2
            ;;
    esac
done

if [ "${DO_LINUX}" -eq 0 ] && [ "${DO_WIN7}" -eq 0 ] && [ "${DO_ANDROID}" -eq 0 ]; then
    DO_LINUX=1
fi

run_cmd() {
    if [ "${DRY_RUN}" -eq 1 ]; then
        printf '[dry-run] '
        printf '%q ' "$@"
        printf '\n'
    else
        "$@"
    fi
}

SUDO=""
if [ "$(id -u)" -ne 0 ] && command -v sudo >/dev/null 2>&1; then
    SUDO="sudo"
fi

detect_distro_family() {
    local id="" id_like=""
    if [ -r /etc/os-release ]; then
        # shellcheck disable=SC1091
        . /etc/os-release
        id="${ID:-}"
        id_like="${ID_LIKE:-}"
    fi
    case " ${id} ${id_like} " in
        *" fedora "*|*" rhel "*|*" centos "*|*" rocky "*|*" alma "*)
            if command -v dnf >/dev/null 2>&1; then echo "fedora"; return 0; fi
            ;;
        *" debian "*|*" ubuntu "*|*" linuxmint "*|*" pop "*)
            if command -v apt-get >/dev/null 2>&1; then echo "debian"; return 0; fi
            ;;
        *" arch "*|*" manjaro "*|*" endeavouros "*|*" cachyos "*)
            if command -v pacman >/dev/null 2>&1; then echo "arch"; return 0; fi
            ;;
    esac
    if command -v dnf >/dev/null 2>&1; then echo "fedora"; return 0; fi
    if command -v apt-get >/dev/null 2>&1; then echo "debian"; return 0; fi
    if command -v pacman >/dev/null 2>&1; then echo "arch"; return 0; fi
    echo "unknown"
}

find_existing_jdk_17_or_21() {
    if [ -n "${JAVA_HOME:-}" ] && [ -x "${JAVA_HOME}/bin/javac" ]; then
        echo "${JAVA_HOME}"
        return 0
    fi
    for cand in \
        /usr/lib/jvm/java-21-temurin-jdk \
        /usr/lib/jvm/temurin-21-jdk \
        /usr/lib/jvm/temurin-21-jdk-amd64 \
        /usr/lib/jvm/java-21-openjdk \
        /usr/lib/jvm/java-21-openjdk-amd64 \
        /usr/lib/jvm/java-17-temurin-jdk \
        /usr/lib/jvm/java-17-openjdk \
        /usr/lib/jvm/java-17-openjdk-amd64 \
        /usr/lib/jvm/java-21* \
        /usr/lib/jvm/java-17*; do
        if [ -d "${cand}" ] && [ -x "${cand}/bin/javac" ]; then
            echo "${cand}"
            return 0
        fi
    done
    return 1
}

DISTRO="$(detect_distro_family)"
echo "[xcMusic] Detected Linux distro family: ${DISTRO}"

# =============================================================================
# 1. Native Linux Build & Runtime Development Packages
# =============================================================================
install_linux_packages() {
    case "${DISTRO}" in
        fedora)
            echo "[xcMusic] Installing Fedora native Linux build & dev packages..."
            run_cmd ${SUDO} dnf install -y \
                gcc gcc-c++ cmake ninja-build pkgconf-pkg-config \
                git curl tar bzip2 unzip zip python3 binutils desktop-file-utils \
                SDL3-devel \
                wayland-devel \
                mesa-libGL-devel \
                mesa-libEGL-devel \
                pipewire-devel \
                pulseaudio-libs-devel \
                alsa-lib-devel \
                sqlite-devel \
                taglib-devel \
                libogg-devel \
                libvorbis-devel \
                opus-devel \
                opusfile-devel \
                freetype-devel \
                fontconfig-devel \
                rubberband-devel \
                fftw-devel \
                xxhash-devel \
                systemd-devel
            ;;
        debian)
            echo "[xcMusic] Installing Debian/Ubuntu native Linux build & dev packages..."
            local pkgs=(
                build-essential cmake ninja-build pkg-config
                git curl tar bzip2 unzip zip python3 binutils desktop-file-utils
                libwayland-dev
                libgl-dev
                libegl-dev
                libpipewire-0.3-dev
                libpulse-dev
                libasound2-dev
                libsqlite3-dev
                libtag-dev
                libogg-dev
                libvorbis-dev
                libopus-dev
                libopusfile-dev
                libfreetype-dev
                libfontconfig-dev
                librubberband-dev
                libfftw3-dev
                libxxhash-dev
                libsystemd-dev
            )
            local missing_sdl3=0
            if apt-cache show libsdl3-dev >/dev/null 2>&1; then
                pkgs+=(libsdl3-dev)
            else
                missing_sdl3=1
            fi
            run_cmd ${SUDO} apt-get update
            run_cmd ${SUDO} apt-get install -y "${pkgs[@]}"
            if [ "${missing_sdl3}" -eq 1 ]; then
                cat <<'EOF'
[xcMusic] NOTE: `libsdl3-dev` is not yet in your apt repositories (e.g., Ubuntu 24.04 LTS).
          Install SDL3 >= 3.2 from source into /usr/local before running ./scripts/build.sh:
            git clone --depth 1 --branch release-3.2.x https://github.com/libsdl-org/SDL.git /tmp/SDL3
            cmake -S /tmp/SDL3 -B /tmp/SDL3/build -G Ninja -DCMAKE_BUILD_TYPE=Release
            cmake --build /tmp/SDL3/build && sudo cmake --install /tmp/SDL3/build && sudo ldconfig
EOF
            fi
            ;;
        arch)
            echo "[xcMusic] Installing Arch Linux native Linux build & dev packages..."
            run_cmd ${SUDO} pacman -S --needed --noconfirm \
                base-devel cmake ninja pkgconf \
                git curl tar bzip2 unzip zip python binutils desktop-file-utils \
                sdl3 \
                wayland \
                mesa \
                pipewire \
                libpulse \
                alsa-lib \
                sqlite \
                taglib \
                libogg \
                libvorbis \
                opus \
                opusfile \
                freetype2 \
                fontconfig \
                rubberband \
                fftw \
                xxhash \
                systemd-libs
            ;;
        *)
            echo "[xcMusic] Unsupported package manager. Install build tools (gcc/g++, cmake, ninja, pkg-config)" >&2
            echo "          and dev headers for SDL3, Wayland, OpenGL/EGL, PipeWire/Pulse/ALSA, SQLite3, TagLib," >&2
            echo "          libogg/libvorbis/libopus/opusfile, FreeType2, Fontconfig, RubberBand, FFTW3f, xxHash," >&2
            echo "          and libsystemd manually, then re-run with --third-party-only." >&2
            return 1
            ;;
    esac
}

# =============================================================================
# 2. Windows 7 SP1+ x64 Cross-Compilation Packages (MinGW-w64)
# =============================================================================
install_win7_packages() {
    case "${DISTRO}" in
        fedora)
            echo "[xcMusic] Installing Fedora MinGW-w64 cross-compilation packages for Windows 7 SP1+ x64..."
            run_cmd ${SUDO} dnf install -y \
                cmake ninja-build python3 zip binutils \
                mingw64-gcc \
                mingw64-gcc-c++ \
                mingw64-headers \
                mingw64-crt \
                mingw64-winpthreads \
                mingw64-pkg-config \
                mingw64-filesystem \
                mingw64-sqlite \
                mingw64-taglib \
                mingw64-libogg \
                mingw64-libvorbis \
                mingw64-opus \
                mingw64-opusfile \
                mingw64-freetype \
                mingw64-fftw
            ;;
        debian)
            echo "[xcMusic] Installing base MinGW-w64 toolchain on Debian/Ubuntu..."
            run_cmd ${SUDO} apt-get update
            run_cmd ${SUDO} apt-get install -y mingw-w64 cmake ninja-build python3 zip binutils
            cat <<'EOF'
[xcMusic] NOTE: Debian/Ubuntu do not ship prebuilt mingw64 libraries for SQLite3, TagLib,
          Vorbis, Opusfile, FreeType2, and FFTW3f. To cross-compile Win7 binaries on Debian/Ubuntu,
          either point XCMUSIC_MINGW_SYSROOT and XCMUSIC_MINGW_TOOLCHAIN at a populated MinGW-w64
          sysroot (e.g., from MSYS2/vcpkg) or run ./scripts/build_win7.sh inside a Fedora container.
EOF
            ;;
        arch)
            echo "[xcMusic] Installing base MinGW-w64 toolchain on Arch Linux..."
            run_cmd ${SUDO} pacman -S --needed --noconfirm mingw-w64-gcc cmake ninja python zip binutils
            cat <<'EOF'
[xcMusic] NOTE: Stock Arch repos only include the base mingw-w64 compiler. Install the remaining
          mingw-w64-* libraries (sqlite, taglib, libogg, libvorbis, opus, opusfile, freetype2, fftw)
          from the AUR (and set XCMUSIC_MINGW_SYSROOT / XCMUSIC_MINGW_TOOLCHAIN), or run
          ./scripts/build_win7.sh inside a Fedora container.
EOF
            ;;
        *)
            echo "[xcMusic] Please install a MinGW-w64 x86_64 cross-toolchain and Win64 dev sysroot." >&2
            return 1
            ;;
    esac
}

# =============================================================================
# 3. Android Companion Host Packages (JDK 21 + adb) & CLI SDK Bootstrap
# =============================================================================
install_android_packages() {
    local existing_jdk=""
    if existing_jdk="$(find_existing_jdk_17_or_21)"; then
        echo "[xcMusic] Found existing compatible JDK: ${existing_jdk}"
    fi

    case "${DISTRO}" in
        fedora)
            local fedora_android_pkgs=(android-tools curl unzip)
            if [ -z "${existing_jdk}" ]; then
                if dnf list --available java-21-openjdk-devel >/dev/null 2>&1; then
                    fedora_android_pkgs+=(java-21-openjdk-devel)
                elif dnf list --available temurin-21-jdk >/dev/null 2>&1; then
                    fedora_android_pkgs+=(temurin-21-jdk)
                else
                    cat <<'EOF'
[xcMusic] NOTE: Neither `java-21-openjdk-devel` nor `temurin-21-jdk` is in your enabled Fedora repos.
          Android Gradle Plugin 8.x requires JDK 17 or JDK 21 (not JDK 25+).
          Install Eclipse Temurin JDK 21 from Adoptium (https://adoptium.net/installation/linux/),
          then re-run: ./scripts/setup_deps.sh --android
EOF
                fi
            fi
            run_cmd ${SUDO} dnf install -y "${fedora_android_pkgs[@]}"
            ;;
        debian)
            local deb_android_pkgs=(adb curl unzip)
            if [ -z "${existing_jdk}" ]; then
                deb_android_pkgs+=(openjdk-21-jdk)
            fi
            run_cmd ${SUDO} apt-get update
            run_cmd ${SUDO} apt-get install -y "${deb_android_pkgs[@]}"
            ;;
        arch)
            local arch_android_pkgs=(android-tools curl unzip)
            if [ -z "${existing_jdk}" ]; then
                arch_android_pkgs+=(jdk21-openjdk)
            fi
            run_cmd ${SUDO} pacman -S --needed --noconfirm "${arch_android_pkgs[@]}"
            ;;
        *)
            echo "[xcMusic] Ensure JDK 21 (or 17), adb, curl, and unzip are installed." >&2
            ;;
    esac

    local sdk_args=()
    if [ "${NO_EMULATOR}" -eq 1 ]; then
        sdk_args+=(--no-emulator)
    fi
    if [ -n "${AVD_DIR_OVERRIDE}" ]; then
        sdk_args+=(--avd-dir "${AVD_DIR_OVERRIDE}")
    fi

    if [ "${DRY_RUN}" -eq 1 ]; then
        run_cmd "${PROJECT_ROOT}/scripts/setup_android_sdk.sh" "${sdk_args[@]}"
    elif find_existing_jdk_17_or_21 >/dev/null 2>&1; then
        "${PROJECT_ROOT}/scripts/setup_android_sdk.sh" "${sdk_args[@]}"
    else
        echo "[xcMusic] Skipping Android SDK bootstrap until JDK 21 (or 17) is installed." >&2
        return 1
    fi
}

# =============================================================================
# 4. Vendored Third-Party Sources (third_party/)
# =============================================================================
fetch_third_party() {
    echo "[xcMusic] Checking vendored third-party libraries in ${THIRD_PARTY_DIR}..."
    run_cmd mkdir -p "${THIRD_PARTY_DIR}/miniaudio" \
                     "${THIRD_PARTY_DIR}/stb" \
                     "${THIRD_PARTY_DIR}/xxhash"

    if [ ! -d "${THIRD_PARTY_DIR}/imgui/.git" ]; then
        echo "[xcMusic] Cloning Dear ImGui (docking branch)..."
        run_cmd git clone --depth 1 --branch docking https://github.com/ocornut/imgui.git "${THIRD_PARTY_DIR}/imgui"
    else
        echo "[xcMusic] Dear ImGui already present in third_party/imgui."
    fi

    if [ ! -f "${THIRD_PARTY_DIR}/miniaudio/miniaudio.h" ]; then
        echo "[xcMusic] Downloading miniaudio.h..."
        run_cmd curl -fsSL https://raw.githubusercontent.com/mackron/miniaudio/master/miniaudio.h \
            -o "${THIRD_PARTY_DIR}/miniaudio/miniaudio.h"
    else
        echo "[xcMusic] miniaudio.h already present."
    fi

    if [ ! -f "${THIRD_PARTY_DIR}/stb/stb_image.h" ]; then
        echo "[xcMusic] Downloading stb_image.h..."
        run_cmd curl -fsSL https://raw.githubusercontent.com/nothings/stb/master/stb_image.h \
            -o "${THIRD_PARTY_DIR}/stb/stb_image.h"
    else
        echo "[xcMusic] stb_image.h already present."
    fi

    if [ ! -f "${THIRD_PARTY_DIR}/xxhash/xxhash.h" ]; then
        if [ -f "/usr/include/xxhash.h" ]; then
            echo "[xcMusic] Copying system xxhash.h into third_party/xxhash..."
            run_cmd cp /usr/include/xxhash.h "${THIRD_PARTY_DIR}/xxhash/xxhash.h"
        else
            echo "[xcMusic] Downloading xxhash.h..."
            run_cmd curl -fsSL https://raw.githubusercontent.com/Cyan4973/xxHash/dev/xxhash.h \
                -o "${THIRD_PARTY_DIR}/xxhash/xxhash.h"
        fi
    else
        echo "[xcMusic] xxhash.h already present."
    fi

    if [ ! -f "${THIRD_PARTY_DIR}/rubberband/single/RubberBandSingle.cpp" ]; then
        echo "[xcMusic] Cloning RubberBand into third_party/rubberband (used for MinGW cross-builds)..."
        run_cmd git clone --depth 1 https://github.com/breakfastquay/rubberband.git "${THIRD_PARTY_DIR}/rubberband"
    else
        echo "[xcMusic] RubberBand already present in third_party/rubberband."
    fi

    if [ ! -f "${THIRD_PARTY_DIR}/mbedtls/include/mbedtls/ssl.h" ]; then
        echo "[xcMusic] Downloading mbedTLS 3.6.2 LTS release archive into third_party/mbedtls..."
        local mbedtls_archive="/tmp/mbedtls-3.6.2.tar.bz2"
        run_cmd curl -fsSL https://github.com/Mbed-TLS/mbedtls/releases/download/mbedtls-3.6.2/mbedtls-3.6.2.tar.bz2 \
            -o "${mbedtls_archive}"
        run_cmd mkdir -p "${THIRD_PARTY_DIR}/mbedtls"
        run_cmd tar -xjf "${mbedtls_archive}" --strip-components=1 -C "${THIRD_PARTY_DIR}/mbedtls"
        run_cmd rm -f "${mbedtls_archive}"
    else
        echo "[xcMusic] mbedTLS already present in third_party/mbedtls."
    fi
}

if [ "${THIRD_PARTY_ONLY}" -eq 0 ]; then
    if [ "${DO_LINUX}" -eq 1 ]; then
        install_linux_packages
    fi
    if [ "${DO_WIN7}" -eq 1 ]; then
        install_win7_packages
    fi
    if [ "${DO_ANDROID}" -eq 1 ]; then
        install_android_packages
    fi
fi

if [ "${DO_LINUX}" -eq 1 ] || [ "${DO_WIN7}" -eq 1 ] || [ "${THIRD_PARTY_ONLY}" -eq 1 ]; then
    fetch_third_party
fi

echo "[xcMusic] Environment and dependencies are ready."
