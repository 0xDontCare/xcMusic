#pragma once

#include "mpris/mpris_service.h"

namespace xcm {

/**
 * Attaches/detaches the main platform window handle (`HWND` on Windows, `SDL_Window*` on Linux)
 * to platform desktop integration:
 *  - Windows 7+: hooks `WM_APPCOMMAND`, `ITaskbarList3` taskbar progress &
 *                Aero Peek thumbnail transport buttons (`Prev`, `Play/Pause`, `Next`).
 *  - Linux:      safe no-op (MPRIS2 + StatusNotifierItem run over sd-bus).
 */
#ifdef _WIN32
void desktop_attach_main_window(xcm_mpris_service_t* svc, void* native_hwnd);
void desktop_detach_main_window(xcm_mpris_service_t* svc);
#else
inline void desktop_attach_main_window(xcm_mpris_service_t* /*svc*/, void* /*native_window*/) noexcept {}
inline void desktop_detach_main_window(xcm_mpris_service_t* /*svc*/) noexcept {}
#endif

} // namespace xcm
