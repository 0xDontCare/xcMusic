#!/usr/bin/env bash
# =============================================================================
# xcMusic - Windows 7 SP1 x64 Cross-Compilation Build Script (MinGW-w64)
# Unified build layout: build/win64-debug/ and build/win64-release/
# =============================================================================
set -euo pipefail

PROJECT_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
CLEAN_FIRST=0
POSITIONAL=()

for arg in "$@"; do
    case "${arg}" in
        --clean)
            CLEAN_FIRST=1
            ;;
        clean)
            exec "${PROJECT_ROOT}/scripts/clean.sh" --win64
            ;;
        -h|--help)
            echo "Usage: ./scripts/build_win7.sh [Debug|Release] [ON|OFF (tests)] [--clean]"
            echo "       ./scripts/build_win7.sh clean"
            exit 0
            ;;
        *)
            POSITIONAL+=("${arg}")
            ;;
    esac
done

BUILD_TYPE="${POSITIONAL[0]:-Debug}"
BUILD_TYPE_LOWER="$(printf '%s' "${BUILD_TYPE}" | tr '[:upper:]' '[:lower:]')"
BUILD_DIR="${PROJECT_ROOT}/build/win64-${BUILD_TYPE_LOWER}"
MINGW_SYSROOT="/usr/x86_64-w64-mingw32/sys-root/mingw"
MINGW_BIN="${MINGW_SYSROOT}/bin"

if [ -n "${POSITIONAL[1]:-}" ]; then
    BUILD_TESTS="${POSITIONAL[1]}"
elif [ -n "${XCMUSIC_BUILD_TESTS:-}" ]; then
    BUILD_TESTS="${XCMUSIC_BUILD_TESTS}"
elif [ "${BUILD_TYPE}" = "Debug" ]; then
    BUILD_TESTS="ON"
else
    BUILD_TESTS="OFF"
fi

if [ "${CLEAN_FIRST}" -eq 1 ]; then
    rm -rf "${BUILD_DIR}"
fi

export PKG_CONFIG_EXECUTABLE="/usr/bin/mingw64-pkg-config"
export PKG_CONFIG_LIBDIR="${MINGW_SYSROOT}/lib/pkgconfig:${MINGW_SYSROOT}/share/pkgconfig"

cmake -S "${PROJECT_ROOT}" -B "${BUILD_DIR}" \
    -G Ninja \
    -DCMAKE_TOOLCHAIN_FILE="/usr/share/mingw/toolchain-mingw64.cmake" \
    -DPKG_CONFIG_EXECUTABLE="/usr/bin/mingw64-pkg-config" \
    -DCMAKE_BUILD_TYPE="${BUILD_TYPE}" \
    -DXCMUSIC_BUILD_TESTS="${BUILD_TESTS}"

ninja -C "${BUILD_DIR}"

# Stage runtime bundle into vm_share/stage/ when vm_share exists for instant Win7 VM testing
STAGE_DIR="${PROJECT_ROOT}/vm_share/stage"
if [ -d "${PROJECT_ROOT}/vm_share" ]; then
    mkdir -p "${STAGE_DIR}"
    rm -f "${STAGE_DIR}"/*.exe "${STAGE_DIR}"/*.dll
    cp -f "${BUILD_DIR}/xcMusic.exe" "${STAGE_DIR}/xcMusic.exe"
    if [ -f "${BUILD_DIR}/xcMusic-cli.exe" ]; then
        cp -f "${BUILD_DIR}/xcMusic-cli.exe" "${STAGE_DIR}/xcMusic-cli.exe"
    fi
    if [ -f "${BUILD_DIR}/xcMusic_tests.exe" ]; then
        cp -f "${BUILD_DIR}/xcMusic_tests.exe" "${STAGE_DIR}/xcMusic_tests.exe"
    fi

    # Collect transitive MinGW runtime DLLs via objdump -p
    python3 - "${STAGE_DIR}" "${MINGW_BIN}" <<'PY'
import os, re, shutil, subprocess, sys

stage_dir, mingw_bin = sys.argv[1], sys.argv[2]
queue = [os.path.join(stage_dir, f) for f in os.listdir(stage_dir) if f.lower().endswith(".exe")]
seen = set()

while queue:
    binary = queue.pop()
    out = subprocess.check_output(["objdump", "-p", binary], text=True)
    for m in re.finditer(r"DLL Name:\s+(\S+)", out):
        dll = m.group(1)
        key = dll.lower()
        if key in seen:
            continue
        seen.add(key)
        cand = os.path.join(mingw_bin, dll)
        if os.path.isfile(cand):
            dst = os.path.join(stage_dir, dll)
            shutil.copy2(cand, dst)
            queue.append(dst)
PY

    rm -rf "${STAGE_DIR}/themes" "${STAGE_DIR}/assets"
    cp -r "${PROJECT_ROOT}/themes" "${STAGE_DIR}/themes"
    cp -r "${PROJECT_ROOT}/assets" "${STAGE_DIR}/assets"
    cp -f "${PROJECT_ROOT}/LICENSE.md" "${STAGE_DIR}/LICENSE.md"
    if [ -f "${PROJECT_ROOT}/docs/manual.html" ]; then
        cp -f "${PROJECT_ROOT}/docs/manual.html" "${STAGE_DIR}/manual.html"
    fi
    chmod +x "${STAGE_DIR}"/*.exe "${STAGE_DIR}"/*.dll 2>/dev/null || true
    echo "[xcMusic] Staged Windows 7 bundle into ${STAGE_DIR}"
fi

echo "[xcMusic] Windows 7 x64 build complete: ${BUILD_DIR}/xcMusic.exe (${BUILD_TYPE}, tests=${BUILD_TESTS})"
