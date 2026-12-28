#!/usr/bin/env bash
# =============================================================================
# xcMusic — Android CLI SDK & KVM AVD Bootstrap Script (Milestone N2.3)
#
# Installs official Android cmdline-tools, Platform API 35, Build-Tools 35.0.0,
# platform-tools, and (by default) the lightweight pure-AOSP x86_64 API 35
# KVM emulator AVD (`xcmusic_api35`).
#
# Usage:
#   ./scripts/setup_android_sdk.sh                         Full SDK + KVM AVD
#   ./scripts/setup_android_sdk.sh --no-emulator           Build SDK only (~600 MB)
#   ./scripts/setup_android_sdk.sh --avd-dir <path>        Override ANDROID_AVD_HOME
# =============================================================================
set -euo pipefail

INSTALL_EMULATOR=1
AVD_DIR_OVERRIDE=""
while [ $# -gt 0 ]; do
    case "$1" in
        --no-emulator) INSTALL_EMULATOR=0; shift ;;
        --avd-dir)
            AVD_DIR_OVERRIDE="${2:?Missing directory path for --avd-dir}"
            shift 2
            ;;
        -h|--help)
            echo "Usage: $0 [--no-emulator] [--avd-dir <path>]"
            exit 0
            ;;
        *)
            echo "[android-setup] Unknown option: $1" >&2
            exit 2
            ;;
    esac
done

# 1. Locate JDK 21 (or JDK 17) — Android Gradle Plugin 8.x requires JDK 17/21 (not JDK 25)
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
    echo "[android-setup] ERROR: JDK 21 (or 17) with javac not found under /usr/lib/jvm." >&2
    echo "  Install temurin-21-jdk or java-21-openjdk-devel first." >&2
    exit 1
fi
export JAVA_HOME
export PATH="${JAVA_HOME}/bin:${PATH}"
echo "[android-setup] Using JAVA_HOME=${JAVA_HOME} ($("${JAVA_HOME}/bin/javac" -version 2>&1))"

export ANDROID_HOME="${ANDROID_HOME:-$HOME/Android/Sdk}"
export ANDROID_SDK_ROOT="${ANDROID_HOME}"
if [ -n "${AVD_DIR_OVERRIDE}" ]; then
    export ANDROID_AVD_HOME="${AVD_DIR_OVERRIDE}"
else
    export ANDROID_AVD_HOME="${ANDROID_AVD_HOME:-$HOME/.android/avd}"
fi

mkdir -p "${ANDROID_HOME}/cmdline-tools"

# 2. Download official Google Android Command-Line Tools if missing
SDKMANAGER="${ANDROID_HOME}/cmdline-tools/latest/bin/sdkmanager"
AVDMANAGER="${ANDROID_HOME}/cmdline-tools/latest/bin/avdmanager"
if [ ! -x "${SDKMANAGER}" ]; then
    CMDLINE_ZIP_URL="https://dl.google.com/android/repository/commandlinetools-linux-11076708_latest.zip"
    TMP_DIR="$(mktemp -d /tmp/xcm_android_cmdline_XXXXXX)"
    trap 'rm -rf "${TMP_DIR}"' EXIT
    echo "[android-setup] Downloading Android cmdline-tools..."
    curl -fL --retry 3 "${CMDLINE_ZIP_URL}" -o "${TMP_DIR}/cmdline-tools.zip"
    unzip -q "${TMP_DIR}/cmdline-tools.zip" -d "${TMP_DIR}/unzipped"
    rm -rf "${ANDROID_HOME}/cmdline-tools/latest"
    mv "${TMP_DIR}/unzipped/cmdline-tools" "${ANDROID_HOME}/cmdline-tools/latest"
    rm -rf "${TMP_DIR}"
    trap - EXIT
fi

export PATH="${ANDROID_HOME}/cmdline-tools/latest/bin:${ANDROID_HOME}/platform-tools:${ANDROID_HOME}/emulator:${PATH}"

# 3. Accept licenses & install SDK packages
echo "[android-setup] Accepting Android SDK licenses..."
set +o pipefail
yes | "${SDKMANAGER}" --sdk_root="${ANDROID_HOME}" --licenses >/dev/null
set -o pipefail

PACKAGES=(
    "platform-tools"
    "platforms;android-35"
    "build-tools;35.0.0"
)
if [ "${INSTALL_EMULATOR}" -eq 1 ]; then
    PACKAGES+=(
        "emulator"
        "system-images;android-35;default;x86_64"
    )
fi

echo "[android-setup] Installing Android SDK components: ${PACKAGES[*]}"
"${SDKMANAGER}" --sdk_root="${ANDROID_HOME}" "${PACKAGES[@]}"

# 4. Create lightweight pure-AOSP KVM AVD inside ANDROID_AVD_HOME
if [ "${INSTALL_EMULATOR}" -eq 1 ]; then
    mkdir -p "${ANDROID_AVD_HOME}"
    AVD_NAME="xcmusic_api35"
    AVD_DIR="${ANDROID_AVD_HOME}/${AVD_NAME}.avd"
    if [ ! -d "${AVD_DIR}" ]; then
        echo "[android-setup] Creating KVM Android 15 AVD '${AVD_NAME}' in ${ANDROID_AVD_HOME}..."
        echo "no" | "${AVDMANAGER}" create avd \
            --name "${AVD_NAME}" \
            --package "system-images;android-35;default;x86_64" \
            --path "${AVD_DIR}" \
            --force
    fi

    # Tune AVD config for crisp 1080x2400 phone layout, fast KVM boot & audio playback
    CFG_INI="${AVD_DIR}/config.ini"
    if [ -f "${CFG_INI}" ]; then
        set_kv() {
            local k="$1" v="$2"
            if grep -q "^${k}=" "${CFG_INI}"; then
                sed -i "s|^${k}=.*|${k}=${v}|" "${CFG_INI}"
            else
                echo "${k}=${v}" >> "${CFG_INI}"
            fi
        }
        set_kv "hw.ramSize" "2048"
        set_kv "hw.cpu.ncore" "4"
        set_kv "hw.keyboard" "yes"
        set_kv "hw.lcd.width" "1080"
        set_kv "hw.lcd.height" "2400"
        set_kv "hw.lcd.density" "420"
        set_kv "hw.gpu.enabled" "yes"
        set_kv "hw.audioInput" "no"
        set_kv "hw.audioOutput" "yes"
        set_kv "disk.dataPartition.size" "2048M"
    fi
    echo "[android-setup] AVD ready: ${AVD_DIR}"
fi

echo "============================================================================="
echo "[android-setup] Android SDK ready!"
echo "  JAVA_HOME        : ${JAVA_HOME}"
echo "  ANDROID_HOME     : ${ANDROID_HOME}"
echo "  ANDROID_AVD_HOME : ${ANDROID_AVD_HOME}"
echo "============================================================================="
