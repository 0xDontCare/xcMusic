#!/usr/bin/env bash
# =============================================================================
# xcMusic - Build Helper Script
# =============================================================================
set -euo pipefail

PROJECT_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_TYPE="${1:-Debug}"
BUILD_DIR="${PROJECT_ROOT}/build"

if [ -n "${2:-}" ]; then
    BUILD_TESTS="${2}"
elif [ -n "${XCMUSIC_BUILD_TESTS:-}" ]; then
    BUILD_TESTS="${XCMUSIC_BUILD_TESTS}"
elif [ "${BUILD_TYPE}" = "Debug" ]; then
    BUILD_TESTS="ON"
else
    BUILD_TESTS="OFF"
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
