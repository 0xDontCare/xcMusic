#!/usr/bin/env bash
# =============================================================================
# xcMusic — Android Companion Signed Release APK Packaging Script (Milestone N2.3)
#
# Builds an R8-shrunk Release APK signed with a local gitignored release keystore
# (~/.config/xcMusic/android-release.jks, auto-generated on first run via keytool
# or overridden via XCMUSIC_ANDROID_KEYSTORE* env vars) and publishes:
#   dist/xcMusic-companion-<version>-android.apk
#   dist/xcMusic-companion-<version>-android.apk.sha256
# =============================================================================
set -euo pipefail

PROJECT_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
ANDROID_DIR="${PROJECT_ROOT}/clients/android"
DIST_DIR="${PROJECT_ROOT}/dist"
VERSION_PROPS="${ANDROID_DIR}/version.properties"
RAW_VER="$(sed -n 's/^COMPANION_VERSION_NAME=//p' "${VERSION_PROPS}" | tr -d '\r' | head -n 1)"
if [ -z "${RAW_VER}" ]; then
    echo "[package-android] Failed to parse COMPANION_VERSION_NAME from ${VERSION_PROPS}" >&2
    exit 1
fi
VERSION_STR="v${RAW_VER#v}"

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

JAVA_HOME="$(find_jdk)"
export JAVA_HOME
export PATH="${JAVA_HOME}/bin:${PATH}"
export ANDROID_HOME="${ANDROID_HOME:-$HOME/Android/Sdk}"
export ANDROID_SDK_ROOT="${ANDROID_HOME}"

KEYSTORE_PATH="${XCMUSIC_ANDROID_KEYSTORE:-$HOME/.config/xcMusic/android-release.jks}"
KEY_ALIAS="${XCMUSIC_ANDROID_KEY_ALIAS:-xcmusic-release}"
STORE_PASS="${XCMUSIC_ANDROID_STORE_PASS:-xcmusic-local-release}"
KEY_PASS="${XCMUSIC_ANDROID_KEY_PASS:-${STORE_PASS}}"

if [ ! -f "${KEYSTORE_PATH}" ]; then
    mkdir -p "$(dirname "${KEYSTORE_PATH}")"
    chmod 700 "$(dirname "${KEYSTORE_PATH}")"
    echo "[package-android] Generating local release signing keystore at ${KEYSTORE_PATH}..."
    "${JAVA_HOME}/bin/keytool" -genkeypair -v \
        -keystore "${KEYSTORE_PATH}" \
        -alias "${KEY_ALIAS}" \
        -keyalg RSA -keysize 2048 -validity 10000 \
        -storepass "${STORE_PASS}" \
        -keypass "${KEY_PASS}" \
        -dname "CN=xcMusic Companion, OU=Local Build, O=xcMusic, C=US"
    chmod 600 "${KEYSTORE_PATH}"
fi

export XCMUSIC_ANDROID_KEYSTORE="${KEYSTORE_PATH}"
export XCMUSIC_ANDROID_KEY_ALIAS="${KEY_ALIAS}"
export XCMUSIC_ANDROID_STORE_PASS="${STORE_PASS}"
export XCMUSIC_ANDROID_KEY_PASS="${KEY_PASS}"

echo "============================================================================="
echo "[package-android] Building signed Release APK: xcMusic-companion-${VERSION_STR}-android.apk"
echo "============================================================================="

cd "${ANDROID_DIR}"
./gradlew --no-daemon :app:testDebugUnitTest :app:assembleRelease

BUILT_APK="${ANDROID_DIR}/app/build/outputs/apk/release/app-release.apk"
if [ ! -f "${BUILT_APK}" ]; then
    echo "[package-android] ERROR: Expected signed Release APK at ${BUILT_APK}" >&2
    exit 1
fi

APKSIGNER="${ANDROID_HOME}/build-tools/35.0.0/apksigner"
if [ -x "${APKSIGNER}" ]; then
    "${APKSIGNER}" verify --print-certs "${BUILT_APK}"
fi

mkdir -p "${DIST_DIR}"
OUT_NAME="xcMusic-companion-${VERSION_STR}-android.apk"
OUT_APK="${DIST_DIR}/${OUT_NAME}"
cp -f "${BUILT_APK}" "${OUT_APK}"
(
    cd "${DIST_DIR}"
    sha256sum "${OUT_NAME}" > "${OUT_NAME}.sha256"
)

APK_SIZE="$(du -h "${OUT_APK}" | awk '{print $1}')"
echo "============================================================================="
echo "[package-android] SUCCESS: ${OUT_APK} (${APK_SIZE})"
cat "${OUT_APK}.sha256"
echo "============================================================================="
