#!/usr/bin/env bash
# =============================================================================
# xcMusic — Portable Linux x86_64 Packaging & Verification Script (Phase 17)
#
# Assembles a self-contained dist/xcMusic-<version>-linux-x86_64.tar.gz bundle:
#   - Stripped Release xcMusic executable ($ORIGIN/lib DT_RPATH, zero test code)
#   - lib/: ldd-collected non-core runtime shared libraries (excluding base OS,
#           C/C++ runtime, GPU/OpenGL/EGL, Wayland/X11, systemd/D-Bus, and host
#           font/GLib ABI libraries)
#   - themes/*.theme, assets/, LICENSE, THIRD_PARTY_LICENSES.md, xcMusic.desktop,
#     run_xcmusic.sh, install_desktop.sh, README-PORTABLE.txt
#   - Automated post-package verification in a clean directory outside the repo
# =============================================================================
set -euo pipefail

PROJECT_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
VERSION_HDR="${PROJECT_ROOT}/src/core/version.hpp"
VERSION_STR="$(sed -n 's/^#define[[:space:]]\+XCMUSIC_VERSION_STRING[[:space:]]\+"\([^"]\+\)".*/\1/p' "${VERSION_HDR}")"
if [ -z "${VERSION_STR}" ]; then
    echo "[package] Failed to parse XCMUSIC_VERSION_STRING from ${VERSION_HDR}" >&2
    exit 1
fi

ARCH="$(uname -m)"
BUNDLE_NAME="xcMusic-${VERSION_STR}-linux-${ARCH}"
BUILD_DIR="${PROJECT_ROOT}/build/linux-release"
DIST_DIR="${PROJECT_ROOT}/dist"
WORK_TMP="$(mktemp -d /tmp/xcmusic_pkg_linux_XXXXXX)"
STAGE_DIR="${WORK_TMP}/${BUNDLE_NAME}"
TARBALL_PATH="${DIST_DIR}/${BUNDLE_NAME}.tar.gz"
SHA256_PATH="${TARBALL_PATH}.sha256"

cleanup_all() {
    rm -rf "${WORK_TMP}" "${VERIFY_ROOT:-}"
}
trap cleanup_all EXIT

mkdir -p "${DIST_DIR}"

echo "============================================================================="
echo "[package] Building portable Linux bundle: ${BUNDLE_NAME}"
echo "============================================================================="

# 1. Configure & build clean Release executable (XCMUSIC_BUILD_TESTS=OFF, $ORIGIN/lib RPATH)
cmake -S "${PROJECT_ROOT}" -B "${BUILD_DIR}" \
    -G Ninja \
    -DCMAKE_BUILD_TYPE=Release \
    -DXCMUSIC_BUILD_TESTS=OFF \
    -DCMAKE_EXPORT_COMPILE_COMMANDS=OFF

ninja -C "${BUILD_DIR}"

if [ -e "${BUILD_DIR}/xcMusic_tests" ]; then
    echo "[package] FAIL: xcMusic_tests should not be built in Release packaging mode." >&2
    exit 1
fi

# 2. Stage clean bundle via CMake install rules
rm -rf "${STAGE_DIR}"
mkdir -p "${STAGE_DIR}/lib"
cmake --install "${BUILD_DIR}" --prefix "${STAGE_DIR}"

chmod 0755 "${STAGE_DIR}/xcMusic" "${STAGE_DIR}/run_xcmusic.sh" "${STAGE_DIR}/install_desktop.sh"
if [ -f "${STAGE_DIR}/configure_firewall.sh" ]; then
    chmod 0755 "${STAGE_DIR}/configure_firewall.sh"
fi

# Strip debug & unneeded symbols from the Release executable
if command -v strip >/dev/null 2>&1; then
    strip --strip-unneeded "${STAGE_DIR}/xcMusic"
fi

# 3. Automated ldd collection of non-core runtime shared libraries into lib/
# Exclude ABI-bound base OS, glibc, C/C++ runtime (to match host Mesa DRI),
# OpenGL/EGL/GPU, Wayland/X11, systemd/D-Bus, audio daemons, and host font/GLib stack.
is_excluded_lib() {
    local soname="$1"
    case "${soname}" in
        linux-vdso.so*|ld-linux*.so*) return 0 ;;
        libc.so.*|libm.so.*|libdl.so.*|libpthread.so.*|librt.so.*|libresolv.so.*|libutil.so.*|libnsl.so.*|libcrypt.so.*|libanl.so.*) return 0 ;;
        libgcc_s.so.*|libstdc++.so.*) return 0 ;;
        libGL.so.*|libOpenGL.so.*|libEGL.so.*|libGLX.so.*|libGLdispatch.so.*|libGLESv2.so.*|libdrm.so.*|libgbm.so.*|libvulkan.so.*) return 0 ;;
        libwayland-*.so.*|libX11*.so.*|libxcb*.so.*|libxkbcommon*.so.*|libffi.so.*) return 0 ;;
        libsystemd.so.*|libdbus-1.so.*|libcap.so.*|libselinux.so.*|libgcrypt.so.*|libgpg-error.so.*|liblz4.so.*|libzstd.so.*) return 0 ;;
        libasound.so.*|libpipewire-*.so.*|libpulse*.so.*) return 0 ;;
        libfontconfig.so.*|libfreetype.so.*|libharfbuzz.so.*|libglib-2.0.so.*|libgraphite2.so.*|libpcre2-8.so.*|libxml2.so.*|libexpat.so.*|libz.so.*|libbz2.so.*|liblzma.so.*|libpng16.so.*|libbrotli*.so.*) return 0 ;;
        *) return 1 ;;
    esac
}

collect_deps_for_binary() {
    local target="$1"
    local line soname resolved
    while IFS= read -r line; do
        # Match: "  libfoo.so.1 => /lib64/libfoo.so.1 (0x...)"
        if [[ "${line}" =~ ^[[:space:]]*([^[:space:]]+)[[:space:]]*=\>[[:space:]]*([^[:space:]]+) ]]; then
            soname="${BASH_REMATCH[1]}"
            resolved="${BASH_REMATCH[2]}"
            if [ "${resolved}" = "not" ]; then
                echo "[package] FAIL: Unresolved dependency '${soname}' in ${target}" >&2
                exit 1
            fi
            if is_excluded_lib "${soname}"; then
                continue
            fi
            if [ ! -f "${STAGE_DIR}/lib/${soname}" ]; then
                cp -L "${resolved}" "${STAGE_DIR}/lib/${soname}"
                chmod 0755 "${STAGE_DIR}/lib/${soname}"
                echo "  + bundled ${soname} <- ${resolved}"
            fi
        fi
    done < <(ldd "${target}")
}

echo "[package] Collecting non-core runtime shared libraries into lib/..."
collect_deps_for_binary "${STAGE_DIR}/xcMusic"

# Transitive closure pass across bundled libraries until no new libraries are added
while true; do
    before_cnt="$(ls -1 "${STAGE_DIR}/lib" | wc -l)"
    for so_file in "${STAGE_DIR}/lib/"*.so*; do
        [ -f "${so_file}" ] || continue
        collect_deps_for_binary "${so_file}"
    done
    after_cnt="$(ls -1 "${STAGE_DIR}/lib" | wc -l)"
    if [ "${after_cnt}" -eq "${before_cnt}" ]; then
        break
    fi
done

# 4. Add concise README-PORTABLE.txt to bundle root
cat > "${STAGE_DIR}/README-PORTABLE.txt" <<EOF
xcMusic ${VERSION_STR} — Portable Linux (${ARCH}) Client Bundle
=======================================================================

Launch Modes:
  1. Portable mode (stores xcmusic.db inside this folder):
       ./run_xcmusic.sh
     or:
       ./xcMusic --portable

  2. Standard XDG desktop mode (stores xcmusic.db in ~/.local/share/xcMusic/):
       ./xcMusic
     or:
       ./run_xcmusic.sh --xdg

  3. Headless Live Radio Server mode (interactive terminal or systemd daemon):
       ./xcMusic --headless --broadcast --no-audio --radio-port 42880
     See bundled xcmusic-radio.service for a sample systemd user service unit.

Optional Desktop Menu & Icon Integration (user-space, no root required):
  ./install_desktop.sh             # Registers app launcher (XDG mode)
  ./install_desktop.sh --portable  # Registers app launcher (Portable mode)
  ./install_desktop.sh --uninstall # Removes launcher and icons

Optional LAN Federation & Live Radio Host Firewall Rule (Linux firewalld / ufw):
  ./configure_firewall.sh          # Opens 42870/udp (discovery) & 42871/tcp (LAN TLS)
  ./configure_firewall.sh --radio  # Also opens 42880/tcp (Live Radio / Companion API)
  ./configure_firewall.sh --status # Displays active firewalld/ufw port status
  ./configure_firewall.sh --remove # Removes xcMusic firewall rules

Custom Themes:
  Built-in themes live in ./themes/*.theme.
  Place personal overrides or new .theme files in ~/.config/xcMusic/themes/.

Diagnostics:
  ./xcMusic --version
  ./xcMusic --print-paths
  ./run_xcmusic.sh --print-paths

License: GNU AGPLv3+ (see LICENSE and THIRD_PARTY_LICENSES.md)
EOF

# 5. Create compressed portable tarball + SHA-256 checksum
mkdir -p "${DIST_DIR}"
rm -f "${TARBALL_PATH}" "${SHA256_PATH}"
tar -C "${WORK_TMP}" -czf "${TARBALL_PATH}" "${BUNDLE_NAME}"
(
    cd "${DIST_DIR}"
    sha256sum "${BUNDLE_NAME}.tar.gz" > "${BUNDLE_NAME}.tar.gz.sha256"
)
rm -rf "${STAGE_DIR}"

TAR_SIZE="$(du -h "${TARBALL_PATH}" | awk '{print $1}')"
echo "[package] Created ${TARBALL_PATH} (${TAR_SIZE})"

# =============================================================================
# 6. Automated Post-Package Verification (Clean Temp Directory Outside Repo)
# =============================================================================
echo "-----------------------------------------------------------------------------"
echo "[verify] Running automated post-package verification outside repo tree..."
VERIFY_ROOT="$(mktemp -d /tmp/xcmusic_pkg_verify_XXXXXX)"

tar -C "${VERIFY_ROOT}" -xzf "${TARBALL_PATH}"
EXTRACTED="${VERIFY_ROOT}/${BUNDLE_NAME}"

# 6a. Bundle layout & zero test binaries check
for req in xcMusic run_xcmusic.sh install_desktop.sh configure_firewall.sh xcmusic.xml xcmusic-radio.service xcMusic.desktop LICENSE THIRD_PARTY_LICENSES.md manual.html README-PORTABLE.txt \
           assets/icons/xcmusic.svg assets/icons/xcmusic.png \
           themes/classic_dark.theme themes/winamp_retro.theme themes/amber_crt.theme \
           themes/wireframe_light.theme themes/windows7_aero.theme; do
    if [ ! -e "${EXTRACTED}/${req}" ]; then
        echo "[verify] FAIL: Missing expected bundle file: ${req}" >&2
        exit 1
    fi
done
if [ -e "${EXTRACTED}/xcMusic_tests" ]; then
    echo "[verify] FAIL: xcMusic_tests must not exist in portable tarball." >&2
    exit 1
fi
echo "  [OK] Bundle layout verified (binary, 5 themes, icons, license, launcher, zero test binaries)"

# 6b. Verify ELF $ORIGIN/lib RPATH, stripped executable, and no leaked build paths
if command -v readelf >/dev/null 2>&1; then
    RPATH_LINE="$(readelf -d "${EXTRACTED}/xcMusic" | grep -E 'RPATH|RUNPATH' || true)"
    if [[ "${RPATH_LINE}" != *'$ORIGIN/lib'* ]]; then
        echo "[verify] FAIL: \$ORIGIN/lib RPATH missing from xcMusic (${RPATH_LINE})" >&2
        exit 1
    fi
    if [[ "${RPATH_LINE}" == *"${PROJECT_ROOT}"* ]]; then
        echo "[verify] FAIL: Build tree path leaked into RPATH (${RPATH_LINE})" >&2
        exit 1
    fi
    if readelf -S "${EXTRACTED}/xcMusic" | grep -q '\.debug_info'; then
        echo "[verify] FAIL: Release xcMusic binary still contains .debug_info sections." >&2
        exit 1
    fi
    if strings "${EXTRACTED}/xcMusic" | grep -Eq 'run_headless_verification|Dear ImGui Demo'; then
        echo "[verify] FAIL: Test or ImGui demo strings detected inside Release xcMusic binary." >&2
        exit 1
    fi
    echo "  [OK] ELF RPATH (\$ORIGIN/lib), stripped Release binary & zero test/demo code verified"
fi

# 6c. Verify zero unresolved ldd symbols (with LD_LIBRARY_PATH cleared to prove RPATH works standalone!)
LDD_OUT="$(env -u LD_LIBRARY_PATH ldd "${EXTRACTED}/xcMusic")"
if echo "${LDD_OUT}" | grep -q 'not found'; then
    echo "[verify] FAIL: Unresolved ldd symbols in packaged xcMusic:" >&2
    echo "${LDD_OUT}" >&2
    exit 1
fi
if echo "${LDD_OUT}" | grep -qi 'libFLAC'; then
    echo "[verify] FAIL: Unused libFLAC linkage detected in packaged xcMusic." >&2
    exit 1
fi
# Verify key bundled libs resolve strictly from ${EXTRACTED}/lib/
for must_bundle in libSDL3.so libtag.so librubberband.so libfftw3f.so libxxhash.so libopusfile.so libvorbisfile.so libogg.so; do
    if ! echo "${LDD_OUT}" | grep -F "${must_bundle}" | grep -qF "${EXTRACTED}/lib/"; then
        echo "[verify] FAIL: Expected ${must_bundle} to resolve from ${EXTRACTED}/lib/:" >&2
        echo "${LDD_OUT}" | grep -F "${must_bundle}" >&2 || true
        exit 1
    fi
done
# Verify no forbidden ABI-bound base/GPU/Wayland/systemd libraries were placed in lib/
for forbidden in libc.so libm.so libGL.so libOpenGL.so libEGL.so libwayland-client.so libsystemd.so libdbus-1.so libstdc++.so libFLAC.so; do
    if ls "${EXTRACTED}/lib/${forbidden}"* >/dev/null 2>&1; then
        echo "[verify] FAIL: ABI-bound system library ${forbidden} must not be bundled in lib/." >&2
        exit 1
    fi
done
# Verify zero unresolved symbols in every bundled library
for so_file in "${EXTRACTED}/lib/"*.so*; do
    [ -f "${so_file}" ] || continue
    if LD_LIBRARY_PATH="${EXTRACTED}/lib" ldd "${so_file}" | grep -q 'not found'; then
        echo "[verify] FAIL: Unresolved symbol in bundled library ${so_file}" >&2
        exit 1
    fi
done
echo "  [OK] Zero unresolved ldd symbols; all non-core libraries resolve via \$ORIGIN/lib"

# 6d. Run packaged binary from /tmp (outside BOTH repo tree and bundle dir!) verifying:
#     --version, relative themes/ discovery, --portable mode, and XDG mode
VERIFY_XDG="${VERIFY_ROOT}/xdg_data"
VERIFY_HOME="${VERIFY_ROOT}/home"
mkdir -p "${VERIFY_XDG}" "${VERIFY_HOME}"

VER_OUT="$(cd /tmp && env -u LD_LIBRARY_PATH "${EXTRACTED}/xcMusic" --version)"
if [[ "${VER_OUT}" != "xcMusic ${VERSION_STR} "* ]]; then
    echo "[verify] FAIL: Unexpected --version output: ${VER_OUT}" >&2
    exit 1
fi

PORTABLE_OUT="$(cd /tmp && env -u LD_LIBRARY_PATH HOME="${VERIFY_HOME}" XDG_DATA_HOME="${VERIFY_XDG}" "${EXTRACTED}/run_xcmusic.sh" --print-paths)"
if [[ "${PORTABLE_OUT}" != *"Database path  : ${EXTRACTED}/xcmusic.db (portable)"* ]] ||
   [[ "${PORTABLE_OUT}" != *"Bundled themes : ${EXTRACTED}/themes (5 file(s) loaded"* ]] ||
   [[ "${PORTABLE_OUT}" != *"License file   : ${EXTRACTED}/LICENSE"* ]]; then
    echo "[verify] FAIL: Portable launch / relative themes discovery check failed:" >&2
    echo "${PORTABLE_OUT}" >&2
    exit 1
fi

XDG_OUT="$(cd /tmp && env -u LD_LIBRARY_PATH HOME="${VERIFY_HOME}" XDG_DATA_HOME="${VERIFY_XDG}" "${EXTRACTED}/xcMusic" --print-paths)"
if [[ "${XDG_OUT}" != *"Database path  : ${VERIFY_XDG}/xcMusic/xcmusic.db (xdg)"* ]] ||
   [[ "${XDG_OUT}" != *"Bundled themes : ${EXTRACTED}/themes (5 file(s) loaded"* ]]; then
    echo "[verify] FAIL: XDG launch / relative themes discovery check failed:" >&2
    echo "${XDG_OUT}" >&2
    exit 1
fi
echo "  [OK] Relative themes/ (5/5), LICENSE, --portable, and XDG launch verified outside repo tree"

# 6e. Verify install_desktop.sh install & uninstall in sandboxed XDG_DATA_HOME
HOME="${VERIFY_HOME}" XDG_DATA_HOME="${VERIFY_XDG}" "${EXTRACTED}/install_desktop.sh" --portable >/dev/null
if [ ! -f "${VERIFY_XDG}/applications/xcmusic.desktop" ] ||
   [ ! -f "${VERIFY_XDG}/icons/hicolor/scalable/apps/xcmusic.svg" ] ||
   [ ! -f "${VERIFY_XDG}/icons/hicolor/256x256/apps/xcmusic.png" ] ||
   ! grep -qF -- "--portable" "${VERIFY_XDG}/applications/xcmusic.desktop"; then
    echo "[verify] FAIL: install_desktop.sh --portable did not install expected files." >&2
    exit 1
fi
if command -v desktop-file-validate >/dev/null 2>&1; then
    desktop-file-validate "${VERIFY_XDG}/applications/xcmusic.desktop"
fi
HOME="${VERIFY_HOME}" XDG_DATA_HOME="${VERIFY_XDG}" "${EXTRACTED}/install_desktop.sh" --uninstall >/dev/null
if [ -e "${VERIFY_XDG}/applications/xcmusic.desktop" ] ||
   [ -e "${VERIFY_XDG}/icons/hicolor/scalable/apps/xcmusic.svg" ]; then
    echo "[verify] FAIL: install_desktop.sh --uninstall left files behind." >&2
    exit 1
fi
echo "  [OK] install_desktop.sh install & uninstall verified"

echo "============================================================================="
echo "[package] SUCCESS: ${TARBALL_PATH} (${TAR_SIZE})"
cat "${SHA256_PATH}"
echo "============================================================================="
