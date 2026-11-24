#!/usr/bin/env bash
# =============================================================================
# xcMusic — User-Space Desktop Integration Helper (No root required)
#
# Usage:
#   ./install_desktop.sh             Install .desktop launcher (XDG DB mode) & icons
#   ./install_desktop.sh --portable  Install .desktop launcher using --portable mode
#   ./install_desktop.sh --uninstall Remove installed .desktop launcher & icons
# =============================================================================
set -euo pipefail

APP_DIR="$(cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")" && pwd)"
DATA_HOME="${XDG_DATA_HOME:-${HOME}/.local/share}"
APPS_DIR="${DATA_HOME}/applications"
ICON_SVG_DIR="${DATA_HOME}/icons/hicolor/scalable/apps"
ICON_PNG_DIR="${DATA_HOME}/icons/hicolor/256x256/apps"
DESKTOP_DEST="${APPS_DIR}/xcmusic.desktop"

MODE="install"
PORTABLE_FLAG=""

for arg in "$@"; do
    case "${arg}" in
        --portable)
            PORTABLE_FLAG=" --portable"
            ;;
        --uninstall)
            MODE="uninstall"
            ;;
        -h|--help)
            echo "Usage: $0 [--portable | --uninstall]"
            exit 0
            ;;
        *)
            echo "[xcMusic] Unknown option: ${arg}" >&2
            exit 2
            ;;
    esac
done

if [ "${MODE}" = "uninstall" ]; then
    rm -f "${DESKTOP_DEST}" \
          "${ICON_SVG_DIR}/xcmusic.svg" \
          "${ICON_PNG_DIR}/xcmusic.png"
    if command -v update-desktop-database >/dev/null 2>&1; then
        update-desktop-database "${APPS_DIR}" >/dev/null 2>&1 || true
    fi
    echo "[xcMusic] Desktop entry and icons removed from ${DATA_HOME}."
    exit 0
fi

if [ ! -x "${APP_DIR}/xcMusic" ]; then
    echo "[xcMusic] Error: executable not found at ${APP_DIR}/xcMusic" >&2
    exit 1
fi
if [ ! -f "${APP_DIR}/xcMusic.desktop" ]; then
    echo "[xcMusic] Error: template not found at ${APP_DIR}/xcMusic.desktop" >&2
    exit 1
fi

mkdir -p "${APPS_DIR}" "${ICON_SVG_DIR}" "${ICON_PNG_DIR}"

ICON_KEY="xcmusic"
if [ -f "${APP_DIR}/assets/icons/xcmusic.svg" ]; then
    cp -f "${APP_DIR}/assets/icons/xcmusic.svg" "${ICON_SVG_DIR}/xcmusic.svg"
fi
if [ -f "${APP_DIR}/assets/icons/xcmusic.png" ]; then
    cp -f "${APP_DIR}/assets/icons/xcmusic.png" "${ICON_PNG_DIR}/xcmusic.png"
fi
if [ ! -f "${ICON_SVG_DIR}/xcmusic.svg" ] && [ ! -f "${ICON_PNG_DIR}/xcmusic.png" ]; then
    ICON_KEY="audio-x-generic"
fi

EXEC_CMD="\"${APP_DIR}/xcMusic\"${PORTABLE_FLAG}"
{
    while IFS= read -r line || [ -n "${line}" ]; do
        line="${line//@EXEC_PATH@/${EXEC_CMD}}"
        line="${line//@ICON_PATH@/${ICON_KEY}}"
        printf '%s\n' "${line}"
    done < "${APP_DIR}/xcMusic.desktop"
} > "${DESKTOP_DEST}"
chmod 0644 "${DESKTOP_DEST}"

if command -v update-desktop-database >/dev/null 2>&1; then
    update-desktop-database "${APPS_DIR}" >/dev/null 2>&1 || true
fi
if command -v gtk-update-icon-cache >/dev/null 2>&1; then
    gtk-update-icon-cache -q -t "${DATA_HOME}/icons/hicolor" >/dev/null 2>&1 || true
fi

echo "[xcMusic] Installed desktop launcher: ${DESKTOP_DEST}"
echo "[xcMusic] Exec: ${EXEC_CMD} %U"
