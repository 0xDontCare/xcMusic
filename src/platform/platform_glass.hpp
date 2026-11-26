#pragma once

#include <SDL3/SDL.h>

#ifndef _WIN32
struct wl_display;
struct wl_surface;
struct wl_registry;
struct wl_compositor;
struct wl_proxy;
#endif

namespace xcm {

/**
 * Cross-platform OS Compositor Backdrop Blur controller:
 *  - Linux (Wayland): binds `ext_background_effect_manager_v1` or `org_kde_kwin_blur_manager`.
 *  - Windows 7 SP1:   enables native Desktop Window Manager (DWM) Aero Glass via
 *                     `DwmIsCompositionEnabled` + `DwmEnableBlurBehindWindow` (`dwmapi.dll`).
 *
 * Safe no-op on X11, Windows 7 Basic/Classic theme (`DwmIsCompositionEnabled == FALSE`),
 * or headless test passes, falling back cleanly to the OpenGL Kawase frosted-glass pass.
 */
class PlatformBackdropBlur {
public:
    PlatformBackdropBlur() = default;
    ~PlatformBackdropBlur();

    PlatformBackdropBlur(const PlatformBackdropBlur&) = delete;
    PlatformBackdropBlur& operator=(const PlatformBackdropBlur&) = delete;

    bool init(SDL_Window* window);
    void update(bool enable_blur, int logical_w, int logical_h);
    void shutdown();

    bool has_compositor_blur() const noexcept;
    const char* backend_name() const noexcept;

#ifndef _WIN32
    bool is_wayland() const noexcept { return display_ != nullptr && surface_ != nullptr; }
#else
    bool is_wayland() const noexcept { return false; }
#endif

private:
#ifdef _WIN32
    void* hwnd_              = nullptr;
    void* dwmapi_mod_        = nullptr;
    bool  dwm_blur_active_   = false;
    bool  last_applied_      = false;
    bool  last_enabled_      = false;
    int   last_w_            = 0;
    int   last_h_            = 0;
#else
    bool has_ext_blur() const noexcept { return ext_manager_ != nullptr && ext_blur_capable_; }

    static void on_registry_global(void* data, wl_registry* reg,
                                   uint32_t name, const char* interface, uint32_t version);
    static void on_registry_global_remove(void* data, wl_registry* reg, uint32_t name);
    static void on_ext_capabilities(void* data, wl_proxy* proxy, uint32_t flags);

    wl_display*    display_          = nullptr;
    wl_surface*    surface_          = nullptr;
    wl_registry*   registry_         = nullptr;
    wl_compositor* compositor_       = nullptr;

    wl_proxy*      ext_manager_      = nullptr;
    wl_proxy*      ext_surface_      = nullptr;
    bool           ext_blur_capable_ = false;

    wl_proxy*      kde_manager_      = nullptr;
    wl_proxy*      kde_blur_         = nullptr;

    bool           last_applied_     = false;
    bool           last_enabled_     = false;
    int            last_w_           = 0;
    int            last_h_           = 0;
#endif
};

using WaylandBackdropBlur = PlatformBackdropBlur;

} // namespace xcm
