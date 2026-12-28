#!/usr/bin/env bash
# =============================================================================
# xcMusic — Android Companion App CLI Build & Unit Test Script (Milestone N2.3)
#
# Usage:
#   ./scripts/build_android.sh [Debug|Release] [--clean] [--no-tests]
# =============================================================================
set -euo pipefail

PROJECT_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
ANDROID_DIR="${PROJECT_ROOT}/clients/android"

BUILD_TYPE="Debug"
DO_CLEAN=0
RUN_TESTS=1

for arg in "$@"; do
    case "${arg}" in
        Debug|debug)     BUILD_TYPE="Debug" ;;
        Release|release) BUILD_TYPE="Release" ;;
        --clean|clean)   DO_CLEAN=1 ;;
        --no-tests)      RUN_TESTS=0 ;;
        -h|--help)
            echo "Usage: $0 [Debug|Release] [--clean] [--no-tests]"
            exit 0
            ;;
        *)
            echo "[android-build] Unknown argument: ${arg}" >&2
            exit 2
            ;;
    esac
done

find_jdk() {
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

if ! JAVA_HOME="$(find_jdk)"; then
    echo "[android-build] ERROR: JDK 21 (or 17) with javac not found." >&2
    exit 1
fi
export JAVA_HOME
export PATH="${JAVA_HOME}/bin:${PATH}"

export ANDROID_HOME="${ANDROID_HOME:-$HOME/Android/Sdk}"
export ANDROID_SDK_ROOT="${ANDROID_HOME}"
if [ ! -d "${ANDROID_HOME}/platforms/android-35" ]; then
    echo "[android-build] ERROR: Android SDK API 35 not found at ${ANDROID_HOME}." >&2
    echo "  Run ./scripts/setup_android_sdk.sh first." >&2
    exit 1
fi

cd "${ANDROID_DIR}"

TASKS=()
if [ "${DO_CLEAN}" -eq 1 ]; then
    TASKS+=("clean")
fi
if [ "${BUILD_TYPE}" = "Release" ]; then
    TASKS+=(":app:assembleRelease")
else
    if [ "${RUN_TESTS}" -eq 1 ]; then
        TASKS+=(":app:testDebugUnitTest")
    fi
    TASKS+=(":app:assembleDebug")
fi

echo "[android-build] Building xcMusic Companion (${BUILD_TYPE}) with JAVA_HOME=${JAVA_HOME}..."
./gradlew --no-daemon "${TASKS[@]}"

if [ "${BUILD_TYPE}" = "Release" ]; then
    APK_PATH="${ANDROID_DIR}/app/build/outputs/apk/release/app-release.apk"
    if [ ! -f "${APK_PATH}" ]; then
        APK_PATH="${ANDROID_DIR}/app/build/outputs/apk/release/app-release-unsigned.apk"
    fi
else
    APK_PATH="${ANDROID_DIR}/app/build/outputs/apk/debug/app-debug.apk"
fi
echo "[android-build] Build complete: ${APK_PATH}"
