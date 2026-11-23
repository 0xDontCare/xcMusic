#pragma once

#include <SDL3/SDL.h>

struct wl_display;
struct wl_surface;
struct wl_registry;
struct wl_compositor;
struct wl_proxy;

namespace xcm {

/**
 * Optional Wayland Compositor Backdrop Blur controller (Phase 10).
 *
 * Uses SDL3's native Wayland pointers (SDL_PROP_WINDOW_WAYLAND_DISPLAY_POINTER and
 * SDL_PROP_WINDOW_WAYLAND_SURFACE_POINTER) to bind either:
 *   1. `ext_background_effect_manager_v1` (modern standard cross-compositor Wayland blur)
 *   2. `org_kde_kwin_blur_manager`        (KDE Plasma / KWin blur fallback)
 *
 * Safe no-op on X11, headless tests, or compositors that do not advertise either protocol
 * (in which case Aero Glass seamlessly falls back to the OpenGL 3.3 Core in-app Kawase pass).
 */
class WaylandBackdropBlur {
public:
    WaylandBackdropBlur() = default;
    ~WaylandBackdropBlur();

    WaylandBackdropBlur(const WaylandBackdropBlur&) = delete;
    WaylandBackdropBlur& operator=(const WaylandBackdropBlur&) = delete;

    bool init(SDL_Window* window);
    void update(bool enable_blur, int logical_w, int logical_h);
    void shutdown();

    bool is_wayland() const noexcept { return display_ != nullptr && surface_ != nullptr; }
    bool has_compositor_blur() const noexcept { return has_ext_blur() || kde_manager_ != nullptr; }
    const char* backend_name() const noexcept;

private:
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
};

} // namespace xcm
