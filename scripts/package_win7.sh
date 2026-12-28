#!/usr/bin/env bash
# =============================================================================
# xcMusic - Portable Windows 7 SP1 x64 Release Packaging & Verification Script
# Produces: dist/xcMusic-<version>-win7-x64.zip + .sha256
# =============================================================================
set -euo pipefail

PROJECT_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
MINGW_SYSROOT="${XCMUSIC_MINGW_SYSROOT:-/usr/x86_64-w64-mingw32/sys-root/mingw}"
MINGW_BIN="${MINGW_SYSROOT}/bin"
MINGW_TOOLCHAIN="${XCMUSIC_MINGW_TOOLCHAIN:-/usr/share/mingw/toolchain-mingw64.cmake}"
MINGW_PKG_CONFIG="${XCMUSIC_MINGW_PKG_CONFIG:-/usr/bin/mingw64-pkg-config}"

if [ ! -f "${MINGW_TOOLCHAIN}" ] || [ ! -d "${MINGW_SYSROOT}" ]; then
    echo "[package_win7] ERROR: MinGW-w64 cross-compile sysroot/toolchain not found." >&2
    echo "  Run ./scripts/setup_deps.sh --win7 (or set XCMUSIC_MINGW_SYSROOT & XCMUSIC_MINGW_TOOLCHAIN)." >&2
    exit 1
fi

VERSION_STR="$(grep -E '#define XCMUSIC_VERSION_STRING' "${PROJECT_ROOT}/src/core/version.hpp" | sed -E 's/.*"([^"]+)".*/\1/')"
if [ -z "${VERSION_STR}" ]; then
    echo "[package_win7] ERROR: Could not extract XCMUSIC_VERSION_STRING from src/core/version.hpp" >&2
    exit 1
fi

PKG_NAME="xcMusic-${VERSION_STR}-win7-x64"
BUILD_REL_DIR="${PROJECT_ROOT}/build/win64-release"
DIST_DIR="${PROJECT_ROOT}/dist"
WORK_TMP="$(mktemp -d /tmp/xcmusic_pkg_win7_XXXXXX)"
STAGE_ROOT="${WORK_TMP}/${PKG_NAME}"

cleanup() {
    rm -rf "${WORK_TMP}"
}
trap cleanup EXIT

echo "[package_win7] 1/5 Configuring & building clean Windows 7 x64 Release binary (${VERSION_STR})..."
rm -rf "${BUILD_REL_DIR}"
export PKG_CONFIG_EXECUTABLE="${MINGW_PKG_CONFIG}"
export PKG_CONFIG_LIBDIR="${MINGW_SYSROOT}/lib/pkgconfig:${MINGW_SYSROOT}/share/pkgconfig"

cmake -S "${PROJECT_ROOT}" -B "${BUILD_REL_DIR}" \
    -G Ninja \
    -DCMAKE_TOOLCHAIN_FILE="${MINGW_TOOLCHAIN}" \
    -DPKG_CONFIG_EXECUTABLE="${MINGW_PKG_CONFIG}" \
    -DCMAKE_BUILD_TYPE=Release \
    -DXCMUSIC_BUILD_TESTS=OFF

ninja -C "${BUILD_REL_DIR}"

if [ -f "${BUILD_REL_DIR}/xcMusic_tests.exe" ]; then
    echo "[package_win7] ERROR: xcMusic_tests.exe must NOT be built in Release packaging!" >&2
    exit 1
fi

echo "[package_win7] 2/5 Installing & stripping Release artifacts..."
mkdir -p "${STAGE_ROOT}"
cmake --install "${BUILD_REL_DIR}" --prefix "${STAGE_ROOT}"
x86_64-w64-mingw32-strip --strip-unneeded "${STAGE_ROOT}/xcMusic.exe"
if [ -f "${STAGE_ROOT}/xcMusic-cli.exe" ]; then
    x86_64-w64-mingw32-strip --strip-unneeded "${STAGE_ROOT}/xcMusic-cli.exe"
fi

# Remove developer vector/build-only icon source if desired? Keep assets/ intact (icons/xcmusic.png + xcmusic.ico).
cat > "${STAGE_ROOT}/run_xcmusic_portable.bat" <<'EOF'
@echo off
setlocal
start "" "%~dp0xcMusic.exe" --portable %*
EOF
sed -i 's/\r$//; s/$/\r/' "${STAGE_ROOT}/run_xcmusic_portable.bat"

echo "[package_win7] 3/5 Collecting transitive MinGW runtime DLLs..."
python3 - "${STAGE_ROOT}" "${MINGW_BIN}" <<'PY'
import os, re, shutil, subprocess, sys

stage_dir, mingw_bin = sys.argv[1], sys.argv[2]
queue = [os.path.join(stage_dir, f) for f in ("xcMusic.exe", "xcMusic-cli.exe") if os.path.isfile(os.path.join(stage_dir, f))]
seen = set()
copied = []

while queue:
    binary = queue.pop()
    out = subprocess.check_output(["objdump", "-p", binary], text=True)
    for m in re.finditer(r"DLL Name:\s+(\S+)", out):
        dll = m.group(1)
        key = dll.lower()
        if key in seen:
            continue
        seen.add(key)
        cand = os.path.join(mingw_bin, dll)
        if os.path.isfile(cand):
            dst = os.path.join(stage_dir, dll)
            shutil.copy2(cand, dst)
            subprocess.check_call(["x86_64-w64-mingw32-strip", "--strip-unneeded", dst])
            copied.append(dll)
            queue.append(dst)

print(f"  Bundled {len(copied)} runtime DLL(s): {', '.join(sorted(copied))}")
PY

echo "[package_win7] 4/5 Auditing PE imports for strict Windows 7 SP1 x64 compatibility & zero test symbols..."
python3 - "${STAGE_ROOT}" <<'PY'
import glob, os, re, subprocess, sys

stage_dir = sys.argv[1]
win8_plus_forbidden = {
    "GetSystemTimePreciseAsFileTime", "WaitOnAddress", "WakeByAddressSingle", "WakeByAddressAll",
    "CreateFile2", "CopyFile2", "GetOverlappedResultEx", "VirtualAllocFromApp", "VirtualAlloc2",
    "PrefetchVirtualMemory", "DiscardVirtualMemory", "SetProcessMitigationPolicy",
    "GetCurrentPackageId", "GetCurrentPackageFullName", "GetDpiForWindow", "GetDpiForSystem",
    "SetProcessDpiAwarenessContext", "AdjustWindowRectExForDpi", "EventSetInformation",
    "BCryptGenRandom", "ProcessPrng"
}
allowed_system_dlls = {
    "advapi32.dll", "comctl32.dll", "comdlg32.dll", "d3d9.dll", "dwmapi.dll",
    "gdi32.dll", "imm32.dll", "iphlpapi.dll", "kernel32.dll", "msvcrt.dll",
    "ole32.dll", "oleaut32.dll", "setupapi.dll", "shell32.dll", "shlwapi.dll",
    "user32.dll", "version.dll", "winmm.dll", "ws2_32.dll"
}

bundled = {os.path.basename(p).lower() for p in glob.glob(os.path.join(stage_dir, "*.dll"))}
if "sdl3.dll" in bundled:
    raise SystemExit("[FAIL] SDL3.dll must NOT be bundled on native Win32/Direct3D Windows builds!")
pe_files = [os.path.join(stage_dir, f) for f in ("xcMusic.exe", "xcMusic-cli.exe") if os.path.isfile(os.path.join(stage_dir, f))] + sorted(glob.glob(os.path.join(stage_dir, "*.dll")))
if not os.path.isfile(os.path.join(stage_dir, "xcMusic-cli.exe")):
    raise SystemExit("[FAIL] Missing xcMusic-cli.exe console launcher in package")

for pe in pe_files:
    out = subprocess.check_output(["objdump", "-p", pe], text=True)
    cur_dll = None
    for line in out.splitlines():
        m = re.search(r"DLL Name:\s+(\S+)", line)
        if m:
            cur_dll = m.group(1)
            dl = cur_dll.lower()
            if dl.startswith("api-ms-win-"):
                raise SystemExit(f"[FAIL] {os.path.basename(pe)} imports forbidden Win8+/UCRT apiset {cur_dll}")
            if dl not in bundled and dl not in allowed_system_dlls:
                raise SystemExit(f"[FAIL] {os.path.basename(pe)} has unbundled non-Win7 DLL dependency: {cur_dll}")
        elif cur_dll:
            m2 = re.match(r"^\s+[0-9a-fA-F]+\s+\S+\s+[0-9a-fA-F]+\s+(\S+)", line)
            if m2 and m2.group(1) in win8_plus_forbidden:
                raise SystemExit(f"[FAIL] {os.path.basename(pe)} imports Win8+ symbol {cur_dll}!{m2.group(1)}")

# Verify zero test/demo strings in stripped xcMusic.exe
with open(os.path.join(stage_dir, "xcMusic.exe"), "rb") as f:
    exe_bytes = f.read()
for forbidden_str in (b"run_suite_db_library", b"AppWindowTestAccessor", b"Dear ImGui Demo"):
    if forbidden_str in exe_bytes:
        raise SystemExit(f"[FAIL] Found forbidden test/demo symbol in Release xcMusic.exe: {forbidden_str!r}")

# Verify 5 built-in themes + LICENSE + THIRD_PARTY_LICENSES.md + icon assets
themes = glob.glob(os.path.join(stage_dir, "themes", "*.theme"))
if len(themes) < 5:
    raise SystemExit(f"[FAIL] Expected >= 5 bundled themes, found {len(themes)}")
if not os.path.isfile(os.path.join(stage_dir, "LICENSE")):
    raise SystemExit("[FAIL] Missing LICENSE in package")
if not os.path.isfile(os.path.join(stage_dir, "THIRD_PARTY_LICENSES.md")):
    raise SystemExit("[FAIL] Missing THIRD_PARTY_LICENSES.md in package")
if not os.path.isfile(os.path.join(stage_dir, "manual.html")):
    raise SystemExit("[FAIL] Missing manual.html in package")
if not os.path.isfile(os.path.join(stage_dir, "assets", "icons", "xcmusic.ico")):
    raise SystemExit("[FAIL] Missing assets/icons/xcmusic.ico in package")

print(f"  Verified {len(pe_files)} PE binaries: 0 Win8+/UCRT imports, 0 unresolved DLLs, {len(themes)} themes.")
PY

echo "[package_win7] 5/5 Creating portable zip archive in ${DIST_DIR}..."
mkdir -p "${DIST_DIR}"
ZIP_PATH="${DIST_DIR}/${PKG_NAME}.zip"
SHA_PATH="${ZIP_PATH}.sha256"
rm -f "${ZIP_PATH}" "${SHA_PATH}"

(
    cd "${WORK_TMP}"
    zip -rq -9 "${ZIP_PATH}" "${PKG_NAME}"
)
(
    cd "${DIST_DIR}"
    sha256sum "${PKG_NAME}.zip" > "${SHA_PATH}"
)

echo "[package_win7] SUCCESS: ${ZIP_PATH} ($(du -h "${ZIP_PATH}" | cut -f1))"
cat "${SHA_PATH}"
