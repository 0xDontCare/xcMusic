#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>
#include <cstdlib>

int main(int argc, char* argv[]) {
    int want_w = (argc > 1) ? std::atoi(argv[1]) : 1440;
    int want_h = (argc > 2) ? std::atoi(argv[2]) : 900;

    DEVMODEW best{};
    bool found = false;
    for (DWORD i = 0;; ++i) {
        DEVMODEW dm{};
        dm.dmSize = sizeof(dm);
        if (!EnumDisplaySettingsW(nullptr, i, &dm)) break;
        if (static_cast<int>(dm.dmPelsWidth) == want_w &&
            static_cast<int>(dm.dmPelsHeight) == want_h &&
            dm.dmBitsPerPel >= 24) {
            best = dm;
            found = true;
            if (dm.dmBitsPerPel == 32) break;
        }
    }

    if (!found) {
        // Fallback: try closest >= 1280x800 VESA mode
        const int fallbacks[][2] = {{1600, 900}, {1280, 1024}, {1280, 960}, {1280, 800}, {1024, 768}};
        for (const auto& fb : fallbacks) {
            for (DWORD i = 0;; ++i) {
                DEVMODEW dm{};
                dm.dmSize = sizeof(dm);
                if (!EnumDisplaySettingsW(nullptr, i, &dm)) break;
                if (static_cast<int>(dm.dmPelsWidth) == fb[0] &&
                    static_cast<int>(dm.dmPelsHeight) == fb[1] &&
                    dm.dmBitsPerPel >= 24) {
                    best = dm;
                    found = true;
                    break;
                }
            }
            if (found) break;
        }
    }

    if (!found) {
        std::printf("No matching high-res VESA mode advertised; keeping %dx%d\n",
                    GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN));
        return 0;
    }

    best.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT | DM_BITSPERPEL;
    LONG rc = ChangeDisplaySettingsW(&best, CDS_UPDATEREGISTRY);
    std::printf("ChangeDisplaySettingsW(%lux%lux%lu) -> rc=%ld, active=%dx%d\n",
                static_cast<unsigned long>(best.dmPelsWidth),
                static_cast<unsigned long>(best.dmPelsHeight),
                static_cast<unsigned long>(best.dmBitsPerPel),
                static_cast<long>(rc),
                GetSystemMetrics(SM_CXSCREEN),
                GetSystemMetrics(SM_CYSCREEN));
    return 0;
}
