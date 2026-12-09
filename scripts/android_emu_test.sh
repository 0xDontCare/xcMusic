#!/usr/bin/env bash
# =============================================================================
# xcMusic — Android Emulator Launch & Verification Helper (Milestone N2.3)
#
# Launches the KVM-accelerated `xcmusic_api35` AVD from ANDROID_AVD_HOME
# (/home/extreme/_Data/ProgramData/VMs/android-avd), installs the APK via adb,
# optionally opens it with a pairing deep link, and captures a screenshot.
#
# Usage:
#   ./scripts/android_emu_test.sh [--gui] [--apk <path>] [--pair-uri <uri>] [--screenshot <png>]
# =============================================================================
set -euo pipefail

PROJECT_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
export ANDROID_HOME="${ANDROID_HOME:-$HOME/Android/Sdk}"
export ANDROID_SDK_ROOT="${ANDROID_HOME}"
if [ -z "${ANDROID_AVD_HOME:-}" ]; then
    if [ -d "/home/extreme/_Data/ProgramData/VMs/android-avd" ]; then
        export ANDROID_AVD_HOME="/home/extreme/_Data/ProgramData/VMs/android-avd"
    else
        export ANDROID_AVD_HOME="$HOME/.android/avd"
    fi
fi

ADB="${ANDROID_HOME}/platform-tools/adb"
if [ ! -x "${ADB}" ]; then
    ADB="$(command -v adb)"
fi
EMULATOR="${ANDROID_HOME}/emulator/emulator"
AVD_NAME="${XCMUSIC_AVD_NAME:-xcmusic_api35}"

GUI_MODE=0
APK_PATH="${PROJECT_ROOT}/clients/android/app/build/outputs/apk/debug/app-debug.apk"
PAIR_URI=""
SCREENSHOT_OUT=""
KEEP_ALIVE=0

while [ $# -gt 0 ]; do
    case "$1" in
        --gui)            GUI_MODE=1; shift ;;
        --keep-alive)     KEEP_ALIVE=1; shift ;;
        --apk)            APK_PATH="${2:?Missing APK path}"; shift 2 ;;
        --pair-uri)       PAIR_URI="${2:?Missing pair URI}"; shift 2 ;;
        --screenshot)     SCREENSHOT_OUT="${2:?Missing PNG path}"; shift 2 ;;
        -h|--help)
            echo "Usage: $0 [--gui] [--keep-alive] [--apk <apk>] [--pair-uri <uri>] [--screenshot <png>]"
            exit 0
            ;;
        *)
            echo "[android-emu] Unknown option: $1" >&2
            exit 2
            ;;
    esac
done

EMU_PID=""
STARTED_BY_SCRIPT=0
cleanup() {
    if [ "${STARTED_BY_SCRIPT}" -eq 1 ] && [ "${KEEP_ALIVE}" -eq 0 ] && [ -n "${EMU_PID}" ]; then
        echo "[android-emu] Shutting down emulator (pid=${EMU_PID})..."
        "${ADB}" -s "${SERIAL:-emulator-5554}" emu kill >/dev/null 2>&1 || true
        sleep 2
        kill "${EMU_PID}" >/dev/null 2>&1 || true
    fi
}
trap cleanup EXIT

# Reuse an already-booted emulator if present; otherwise launch xcmusic_api35
SERIAL="$("${ADB}" devices | awk '/^emulator-[0-9]+[[:space:]]+device$/{print $1; exit}')"
if [ -z "${SERIAL}" ]; then
    EMU_ARGS=(-avd "${AVD_NAME}" -no-boot-anim -no-snapshot -gpu host -feature -Vulkan)
    if [ "${GUI_MODE}" -eq 0 ]; then
        EMU_ARGS+=(-no-window -no-audio)
    fi
    echo "[android-emu] Starting AVD '${AVD_NAME}' from ${ANDROID_AVD_HOME}..."
    "${EMULATOR}" "${EMU_ARGS[@]}" >/tmp/xcm_android_emu.log 2>&1 &
    EMU_PID=$!
    STARTED_BY_SCRIPT=1

    # Wait for device to appear and complete Android boot
    for _ in $(seq 1 90); do
        SERIAL="$("${ADB}" devices | awk '/^emulator-[0-9]+[[:space:]]+device$/{print $1; exit}' || true)"
        if [ -n "${SERIAL}" ]; then
            BOOT="$("${ADB}" -s "${SERIAL}" shell getprop sys.boot_completed 2>/dev/null | tr -d '\r' || true)"
            if [ "${BOOT}" = "1" ]; then
                break
            fi
        fi
        sleep 2
    done
    if [ -z "${SERIAL}" ]; then
        echo "[android-emu] ERROR: Emulator failed to boot. Log tail:" >&2
        tail -n 30 /tmp/xcm_android_emu.log >&2 || true
        exit 1
    fi
    echo "[android-emu] Emulator booted: ${SERIAL}"
fi

# Unlock screen and keep awake
"${ADB}" -s "${SERIAL}" shell wm dismiss-keyguard >/dev/null 2>&1 || true
"${ADB}" -s "${SERIAL}" shell svc power stayon true >/dev/null 2>&1 || true

if [ -f "${APK_PATH}" ]; then
    echo "[android-emu] Installing ${APK_PATH}..."
    "${ADB}" -s "${SERIAL}" install -r -g "${APK_PATH}"
fi

PKG_NAME="com.xcmusic.companion"
if [[ "${APK_PATH}" == *debug* ]]; then
    PKG_NAME="com.xcmusic.companion.debug"
fi
AAPT2="${ANDROID_HOME}/build-tools/35.0.0/aapt2"
if [ -x "${AAPT2}" ] && [ -f "${APK_PATH}" ]; then
    DETECTED_PKG="$("${AAPT2}" dump packagename "${APK_PATH}" 2>/dev/null | tr -d '\r' || true)"
    if [ -n "${DETECTED_PKG}" ]; then
        PKG_NAME="${DETECTED_PKG}"
    fi
fi

if [ -n "${PAIR_URI}" ]; then
    echo "[android-emu] Launching xcMusic Companion (${PKG_NAME}) with pairing URI..."
    "${ADB}" -s "${SERIAL}" shell "am start -a android.intent.action.VIEW -d '${PAIR_URI}' '${PKG_NAME}/com.xcmusic.companion.MainActivity'"
else
    echo "[android-emu] Launching xcMusic Companion (${PKG_NAME})..."
    "${ADB}" -s "${SERIAL}" shell am start -n "${PKG_NAME}/com.xcmusic.companion.MainActivity"
fi

sleep 4

if [ -n "${SCREENSHOT_OUT}" ]; then
    mkdir -p "$(dirname "${SCREENSHOT_OUT}")"
    "${ADB}" -s "${SERIAL}" exec-out screencap -p > "${SCREENSHOT_OUT}"
    echo "[android-emu] Screenshot saved: ${SCREENSHOT_OUT}"
fi
