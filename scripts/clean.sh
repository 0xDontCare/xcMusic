#!/usr/bin/env bash
# =============================================================================
# xcMusic - Build & Artifact Clean Utility
# =============================================================================
set -euo pipefail

PROJECT_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"

CLEAN_LINUX=0
CLEAN_WIN64=0
CLEAN_BUILD_ALL=0
CLEAN_DIST=0
CLEAN_VM=0

print_usage() {
    cat <<'EOF'
Usage: ./scripts/clean.sh [options]

Without options, removes all CMake/Ninja build trees under build/ (and any legacy build-* dirs)
plus the root compile_commands.json symlink.

Options:
  --linux     Clean only Linux build directories (build/linux-*)
  --win64     Clean only Windows 7 x64 build directories (build/win64-*)
  --dist      Also remove packaged archives under dist/
  --vm        Also clear temporary Win7 VM staging & job logs (vm_share/stage, jobs, results)
  --all       Clean all build trees, dist/ packages, and temporary VM staging/logs
  -h, --help  Show this help message
EOF
}

if [ $# -eq 0 ]; then
    CLEAN_BUILD_ALL=1
else
    for arg in "$@"; do
        case "${arg}" in
            --linux) CLEAN_LINUX=1 ;;
            --win64) CLEAN_WIN64=1 ;;
            --dist)  CLEAN_DIST=1 ;;
            --vm)    CLEAN_VM=1 ;;
            --all)
                CLEAN_BUILD_ALL=1
                CLEAN_DIST=1
                CLEAN_VM=1
                ;;
            -h|--help)
                print_usage
                exit 0
                ;;
            *)
                echo "[clean] Unknown option: ${arg}" >&2
                print_usage >&2
                exit 2
                ;;
        esac
    done
fi

if [ "${CLEAN_BUILD_ALL}" -eq 1 ]; then
    rm -rf "${PROJECT_ROOT}/build" \
           "${PROJECT_ROOT}/build-release" \
           "${PROJECT_ROOT}/build-win64" \
           "${PROJECT_ROOT}/build-win64-release"
    rm -f  "${PROJECT_ROOT}/compile_commands.json"
    echo "[clean] Removed all build directories and compile_commands.json."
else
    if [ "${CLEAN_LINUX}" -eq 1 ]; then
        rm -rf "${PROJECT_ROOT}/build/linux-debug" \
               "${PROJECT_ROOT}/build/linux-release" \
               "${PROJECT_ROOT}/build-release"
        rm -f  "${PROJECT_ROOT}/compile_commands.json"
        echo "[clean] Removed Linux build directories."
    fi
    if [ "${CLEAN_WIN64}" -eq 1 ]; then
        rm -rf "${PROJECT_ROOT}/build/win64-debug" \
               "${PROJECT_ROOT}/build/win64-release" \
               "${PROJECT_ROOT}/build-win64" \
               "${PROJECT_ROOT}/build-win64-release"
        echo "[clean] Removed Windows 7 x64 build directories."
    fi
fi

if [ "${CLEAN_DIST}" -eq 1 ]; then
    rm -rf "${PROJECT_ROOT}/dist"
    echo "[clean] Removed dist/ release packages."
fi

if [ "${CLEAN_VM}" -eq 1 ]; then
    rm -rf "${PROJECT_ROOT}/vm_share/stage" \
           "${PROJECT_ROOT}/vm_share/jobs" \
           "${PROJECT_ROOT}/vm_share/results"
    echo "[clean] Cleared temporary vm_share/{stage,jobs,results}."
fi
