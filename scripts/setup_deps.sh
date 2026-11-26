#!/usr/bin/env bash
# =============================================================================
# xcMusic - Environment & Dependency Setup Script (Fedora x86_64)
# =============================================================================
set -euo pipefail

PROJECT_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
THIRD_PARTY_DIR="${PROJECT_ROOT}/third_party"

echo "[xcMusic] Installing Fedora system development packages..."
sudo dnf install -y \
    SDL3-devel \
    wayland-devel \
    mesa-libGL-devel \
    mesa-libEGL-devel \
    pipewire-devel \
    pulseaudio-libs-devel \
    alsa-lib-devel \
    sqlite-devel \
    taglib-devel \
    libvorbis-devel \
    opusfile-devel \
    freetype-devel \
    fontconfig-devel \
    rubberband-devel \
    fftw-devel \
    xxhash-devel \
    systemd-devel \
    pkgconf-pkg-config

mkdir -p "${THIRD_PARTY_DIR}/miniaudio"
mkdir -p "${THIRD_PARTY_DIR}/stb"
mkdir -p "${THIRD_PARTY_DIR}/xxhash"

if [ ! -d "${THIRD_PARTY_DIR}/imgui/.git" ]; then
    echo "[xcMusic] Cloning Dear ImGui (docking branch)..."
    git clone --depth 1 --branch docking https://github.com/ocornut/imgui.git "${THIRD_PARTY_DIR}/imgui"
else
    echo "[xcMusic] Dear ImGui already present in third_party/imgui."
fi

if [ ! -f "${THIRD_PARTY_DIR}/miniaudio/miniaudio.h" ]; then
    echo "[xcMusic] Downloading miniaudio.h..."
    curl -fsSL https://raw.githubusercontent.com/mackron/miniaudio/master/miniaudio.h \
        -o "${THIRD_PARTY_DIR}/miniaudio/miniaudio.h"
else
    echo "[xcMusic] miniaudio.h already present."
fi

if [ ! -f "${THIRD_PARTY_DIR}/stb/stb_image.h" ]; then
    echo "[xcMusic] Downloading stb_image.h..."
    curl -fsSL https://raw.githubusercontent.com/nothings/stb/master/stb_image.h \
        -o "${THIRD_PARTY_DIR}/stb/stb_image.h"
else
    echo "[xcMusic] stb_image.h already present."
fi

if [ ! -f "${THIRD_PARTY_DIR}/xxhash/xxhash.h" ]; then
    if [ -f "/usr/include/xxhash.h" ]; then
        echo "[xcMusic] Copying system xxhash.h into third_party/xxhash..."
        cp /usr/include/xxhash.h "${THIRD_PARTY_DIR}/xxhash/xxhash.h"
    else
        echo "[xcMusic] Downloading xxhash.h..."
        curl -fsSL https://raw.githubusercontent.com/Cyan4973/xxHash/dev/xxhash.h \
            -o "${THIRD_PARTY_DIR}/xxhash/xxhash.h"
    fi
else
    echo "[xcMusic] xxhash.h already present."
fi

if [ ! -f "${THIRD_PARTY_DIR}/rubberband/single/RubberBandSingle.cpp" ]; then
    echo "[xcMusic] Cloning RubberBand into third_party/rubberband (used for MinGW cross-builds)..."
    git clone --depth 1 https://github.com/breakfastquay/rubberband.git "${THIRD_PARTY_DIR}/rubberband"
else
    echo "[xcMusic] RubberBand already present in third_party/rubberband."
fi

echo "[xcMusic] Environment and dependencies are ready."
