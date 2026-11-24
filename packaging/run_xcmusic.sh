#!/usr/bin/env bash
# =============================================================================
# xcMusic — Portable Linux Launcher
#
# Defaults to portable mode (--portable, storing xcmusic.db next to the binary).
# Pass --xdg to launch with standard XDG data storage (~/.local/share/xcMusic),
# or pass --db-path <path> for an explicit database location.
# =============================================================================
set -euo pipefail

APP_DIR="$(cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")" && pwd)"

if [ -d "${APP_DIR}/lib" ]; then
    export LD_LIBRARY_PATH="${APP_DIR}/lib${LD_LIBRARY_PATH:+:${LD_LIBRARY_PATH}}"
fi

USE_PORTABLE=1
ARGS=()
for arg in "$@"; do
    case "${arg}" in
        --xdg)
            USE_PORTABLE=0
            ;;
        --portable)
            USE_PORTABLE=1
            ;;
        --db-path|--db-path=*)
            USE_PORTABLE=0
            ARGS+=("${arg}")
            ;;
        *)
            ARGS+=("${arg}")
            ;;
    esac
done

if [ "${USE_PORTABLE}" -eq 1 ]; then
    exec "${APP_DIR}/xcMusic" --portable "${ARGS[@]}"
else
    exec "${APP_DIR}/xcMusic" "${ARGS[@]}"
fi
