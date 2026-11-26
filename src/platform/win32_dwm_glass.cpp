#include "platform/platform_glass.hpp"

#ifdef _WIN32

#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif
#ifndef WINVER
#define WINVER 0x0601
#endif
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <dwmapi.h>

namespace xcm {

namespace {

using PFN_DwmIsCompositionEnabled   = HRESULT(WINAPI*)(BOOL*);
using PFN_DwmEnableBlurBehindWindow = HRESULT(WINAPI*)(HWND, const DWM_BLURBEHIND*);

template <typename FnPtr>
FnPtr load_dwm_proc(HMODULE mod, const char* symbol) noexcept {
    if (!mod || !symbol) return nullptr;
    FARPROC raw = GetProcAddress(mod, symbol);
    FnPtr out = nullptr;
    static_assert(sizeof(out) == sizeof(raw));
    __builtin_memcpy(&out, &raw, sizeof(out));
    return out;
}

} // namespace

PlatformBackdropBlur::~PlatformBackdropBlur() {
    shutdown();
}

bool PlatformBackdropBlur::init(SDL_Window* window) {
    shutdown();
    if (!window) return false;

    SDL_PropertiesID props = SDL_GetWindowProperties(window);
    if (props == 0) return false;

    hwnd_ = SDL_GetPointerProperty(props, SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr);
    if (!hwnd_) return false;

    dwmapi_mod_ = static_cast<void*>(LoadLibraryW(L"dwmapi.dll"));
    return dwmapi_mod_ != nullptr;
}

void PlatformBackdropBlur::update(bool enable_blur, int logical_w, int logical_h) {
    if (!hwnd_ || !dwmapi_mod_ || logical_w <= 0 || logical_h <= 0) {
        dwm_blur_active_ = false;
        return;
    }

    HMODULE mod = static_cast<HMODULE>(dwmapi_mod_);
    auto fn_is_comp = load_dwm_proc<PFN_DwmIsCompositionEnabled>(mod, "DwmIsCompositionEnabled");
    auto fn_blur    = load_dwm_proc<PFN_DwmEnableBlurBehindWindow>(mod, "DwmEnableBlurBehindWindow");
    if (!fn_is_comp || !fn_blur) {
        dwm_blur_active_ = false;
        return;
    }

    BOOL comp_on = FALSE;
    const bool dwm_available = (SUCCEEDED(fn_is_comp(&comp_on)) && comp_on != FALSE);
    const bool want_dwm_blur = (enable_blur && dwm_available);

    if (last_applied_ && last_enabled_ == want_dwm_blur &&
        last_w_ == logical_w && last_h_ == logical_h) {
        return;
    }
    last_applied_ = true;
    last_enabled_ = want_dwm_blur;
    last_w_       = logical_w;
    last_h_       = logical_h;

    HWND hwnd = static_cast<HWND>(hwnd_);
    if (want_dwm_blur) {
        RECT rc{};
        if (!GetClientRect(hwnd, &rc) || rc.right <= rc.left || rc.bottom <= rc.top) {
            rc.left   = 0;
            rc.top    = 0;
            rc.right  = logical_w;
            rc.bottom = logical_h;
        }
        HRGN rgn = CreateRectRgn(rc.left, rc.top, rc.right, rc.bottom);
        DWM_BLURBEHIND bb{};
        bb.dwFlags                = DWM_BB_ENABLE | (rgn ? DWM_BB_BLURREGION : 0);
        bb.fEnable                = TRUE;
        bb.hRgnBlur               = rgn;
        bb.fTransitionOnMaximized = TRUE;
        dwm_blur_active_          = SUCCEEDED(fn_blur(hwnd, &bb));
        if (rgn) {
            DeleteObject(rgn);
        }
    } else {
        DWM_BLURBEHIND bb{};
        bb.dwFlags       = DWM_BB_ENABLE;
        bb.fEnable       = FALSE;
        bb.hRgnBlur      = nullptr;
        fn_blur(hwnd, &bb);
        dwm_blur_active_ = false;
    }
}

void PlatformBackdropBlur::shutdown() {
    if (hwnd_ && dwmapi_mod_ && dwm_blur_active_) {
        HMODULE mod = static_cast<HMODULE>(dwmapi_mod_);
        if (auto fn_blur = load_dwm_proc<PFN_DwmEnableBlurBehindWindow>(mod, "DwmEnableBlurBehindWindow")) {
            DWM_BLURBEHIND bb{};
            bb.dwFlags = DWM_BB_ENABLE;
            bb.fEnable = FALSE;
            fn_blur(static_cast<HWND>(hwnd_), &bb);
        }
    }
    if (dwmapi_mod_) {
        FreeLibrary(static_cast<HMODULE>(dwmapi_mod_));
        dwmapi_mod_ = nullptr;
    }
    hwnd_            = nullptr;
    dwm_blur_active_ = false;
    last_applied_    = false;
    last_enabled_    = false;
    last_w_          = 0;
    last_h_          = 0;
}

bool PlatformBackdropBlur::has_compositor_blur() const noexcept {
    return dwm_blur_active_;
}

const char* PlatformBackdropBlur::backend_name() const noexcept {
    return dwm_blur_active_ ? "Win7 DWM Aero Glass" : "In-App Kawase GL";
}

} // namespace xcm

#endif // _WIN32
