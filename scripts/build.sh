#!/usr/bin/env bash
# =============================================================================
# xcMusic - Native Linux Build Helper Script
# Unified build layout: build/linux-debug/ and build/linux-release/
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
            exec "${PROJECT_ROOT}/scripts/clean.sh" --linux
            ;;
        -h|--help)
            echo "Usage: ./scripts/build.sh [Debug|Release] [ON|OFF (tests)] [--clean]"
            echo "       ./scripts/build.sh clean"
            exit 0
            ;;
        *)
            POSITIONAL+=("${arg}")
            ;;
    esac
done

BUILD_TYPE="${POSITIONAL[0]:-Debug}"
BUILD_TYPE_LOWER="$(printf '%s' "${BUILD_TYPE}" | tr '[:upper:]' '[:lower:]')"
BUILD_DIR="${PROJECT_ROOT}/build/linux-${BUILD_TYPE_LOWER}"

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

cmake -S "${PROJECT_ROOT}" -B "${BUILD_DIR}" \
    -G Ninja \
    -DCMAKE_BUILD_TYPE="${BUILD_TYPE}" \
    -DCMAKE_EXPORT_COMPILE_COMMANDS=ON \
    -DXCMUSIC_BUILD_TESTS="${BUILD_TESTS}"

ninja -C "${BUILD_DIR}"

if [ -f "${BUILD_DIR}/compile_commands.json" ]; then
    ln -sf "${BUILD_DIR}/compile_commands.json" "${PROJECT_ROOT}/compile_commands.json"
fi

echo "[xcMusic] Build complete: ${BUILD_DIR}/xcMusic (${BUILD_TYPE}, tests=${BUILD_TESTS})"
if [ "${BUILD_TESTS}" = "ON" ]; then
    echo "[xcMusic] Run verification suites: ctest --test-dir ${BUILD_DIR} --output-on-failure"
fi
