#include "ui/wayland_blur.hpp"

#include <SDL3/SDL.h>
#include <cstring>
#include <wayland-client.h>

namespace xcm {

namespace {

// -----------------------------------------------------------------------------
// Inline Wayland wire protocol definitions for:
//   1. ext-background-effect-v1 (wayland-protocols staging)
//   2. org_kde_kwin_blur        (plasma-wayland-protocols)
// Avoids external build-time XML scanner dependencies while remaining 100% ABI-exact.
// -----------------------------------------------------------------------------

// ext_background_effect_surface_v1:
//   request 0: destroy()
//   request 1: set_blur_region(?object<wl_region>)
const wl_interface* kExtSetBlurRegionTypes[1] = {
    &wl_region_interface
};
const wl_message kExtSurfaceRequests[2] = {
    {"destroy",         "",   nullptr},
    {"set_blur_region", "?o", kExtSetBlurRegionTypes}
};
const wl_interface kExtBackgroundEffectSurfaceV1Interface = {
    "ext_background_effect_surface_v1", 1,
    2, kExtSurfaceRequests,
    0, nullptr
};

// ext_background_effect_manager_v1:
//   request 0: destroy()
//   request 1: get_background_effect(new_id<ext_background_effect_surface_v1>, object<wl_surface>)
//   event   0: capabilities(uint)
const wl_interface* kExtGetBackgroundEffectTypes[2] = {
    &kExtBackgroundEffectSurfaceV1Interface,
    &wl_surface_interface
};
const wl_interface* kExtCapabilitiesTypes[1] = {
    nullptr
};
const wl_message kExtManagerRequests[2] = {
    {"destroy",               "",   nullptr},
    {"get_background_effect", "no", kExtGetBackgroundEffectTypes}
};
const wl_message kExtManagerEvents[1] = {
    {"capabilities", "u", kExtCapabilitiesTypes}
};
const wl_interface kExtBackgroundEffectManagerV1Interface = {
    "ext_background_effect_manager_v1", 1,
    2, kExtManagerRequests,
    1, kExtManagerEvents
};

// org_kde_kwin_blur:
//   request 0: commit()
//   request 1: set_region(?object<wl_region>)
//   request 2: release()
const wl_interface* kKdeSetRegionTypes[1] = {
    &wl_region_interface
};
const wl_message kKdeBlurRequests[3] = {
    {"commit",     "",   nullptr},
    {"set_region", "?o", kKdeSetRegionTypes},
    {"release",    "",   nullptr}
};
const wl_interface kKdeBlurInterface = {
    "org_kde_kwin_blur", 1,
    3, kKdeBlurRequests,
    0, nullptr
};

// org_kde_kwin_blur_manager:
//   request 0: create(new_id<org_kde_kwin_blur>, object<wl_surface>)
//   request 1: unset(object<wl_surface>)
const wl_interface* kKdeCreateTypes[2] = {
    &kKdeBlurInterface,
    &wl_surface_interface
};
const wl_interface* kKdeUnsetTypes[1] = {
    &wl_surface_interface
};
const wl_message kKdeBlurManagerRequests[2] = {
    {"create", "no", kKdeCreateTypes},
    {"unset",  "o",  kKdeUnsetTypes}
};
const wl_interface kKdeBlurManagerInterface = {
    "org_kde_kwin_blur_manager", 1,
    2, kKdeBlurManagerRequests,
    0, nullptr
};

constexpr uint32_t kExtCapabilityBlurBit = 1u;

struct ExtBgManagerListener {
    void (*capabilities)(void* data, wl_proxy* proxy, uint32_t flags);
};

} // namespace

WaylandBackdropBlur::~WaylandBackdropBlur() {
    shutdown();
}

void WaylandBackdropBlur::on_ext_capabilities(void* data, wl_proxy* /*proxy*/, uint32_t flags) {
    auto* self = static_cast<WaylandBackdropBlur*>(data);
    if (!self) return;
    self->ext_blur_capable_ = ((flags & kExtCapabilityBlurBit) != 0u);
    // Force region re-application on next update if capabilities changed
    self->last_applied_ = false;
}

void WaylandBackdropBlur::on_registry_global(void* data, wl_registry* reg,
                                             uint32_t name, const char* interface, uint32_t version) {
    auto* self = static_cast<WaylandBackdropBlur*>(data);
    if (!self || !interface) return;

    if (std::strcmp(interface, wl_compositor_interface.name) == 0 && !self->compositor_) {
        const uint32_t bind_ver = (version >= 4u) ? 4u : version;
        self->compositor_ = static_cast<wl_compositor*>(
            wl_registry_bind(reg, name, &wl_compositor_interface, bind_ver));
    } else if (std::strcmp(interface, kExtBackgroundEffectManagerV1Interface.name) == 0 && !self->ext_manager_) {
        self->ext_manager_ = static_cast<wl_proxy*>(
            wl_registry_bind(reg, name, &kExtBackgroundEffectManagerV1Interface, 1u));
        if (self->ext_manager_) {
            static const ExtBgManagerListener kListener = {&WaylandBackdropBlur::on_ext_capabilities};
            wl_proxy_add_listener(self->ext_manager_,
                                  reinterpret_cast<void (**)(void)>(const_cast<ExtBgManagerListener*>(&kListener)),
                                  self);
        }
    } else if (std::strcmp(interface, kKdeBlurManagerInterface.name) == 0 && !self->kde_manager_) {
        self->kde_manager_ = static_cast<wl_proxy*>(
            wl_registry_bind(reg, name, &kKdeBlurManagerInterface, 1u));
    }
}

void WaylandBackdropBlur::on_registry_global_remove(void* /*data*/, wl_registry* /*reg*/, uint32_t /*name*/) {
}

bool WaylandBackdropBlur::init(void* native_window) {
    shutdown();
    SDL_Window* window = static_cast<SDL_Window*>(native_window);
    if (!window) return false;

    const char* driver = SDL_GetCurrentVideoDriver();
    if (!driver || std::strcmp(driver, "wayland") != 0) {
        return false;
    }

    SDL_PropertiesID props = SDL_GetWindowProperties(window);
    if (props == 0) return false;

    display_ = static_cast<wl_display*>(
        SDL_GetPointerProperty(props, SDL_PROP_WINDOW_WAYLAND_DISPLAY_POINTER, nullptr));
    surface_ = static_cast<wl_surface*>(
        SDL_GetPointerProperty(props, SDL_PROP_WINDOW_WAYLAND_SURFACE_POINTER, nullptr));

    if (!display_ || !surface_) {
        display_ = nullptr;
        surface_ = nullptr;
        return false;
    }

    registry_ = wl_display_get_registry(display_);
    if (!registry_) {
        shutdown();
        return false;
    }

    static const wl_registry_listener kRegListener = {
        &WaylandBackdropBlur::on_registry_global,
        &WaylandBackdropBlur::on_registry_global_remove
    };
    wl_registry_add_listener(registry_, &kRegListener, this);

    // First roundtrip discovers globals; second receives initial ext_background_effect_manager_v1.capabilities
    wl_display_roundtrip(display_);
    if (ext_manager_) {
        wl_display_roundtrip(display_);
    }

    return true;
}

void WaylandBackdropBlur::update(bool enable_blur, int logical_w, int logical_h) {
    if (!display_ || !surface_) return;
    if (logical_w <= 0 || logical_h <= 0) return;

    if (last_applied_ && last_enabled_ == enable_blur && last_w_ == logical_w && last_h_ == logical_h) {
        return;
    }
    last_applied_ = true;
    last_enabled_ = enable_blur;
    last_w_       = logical_w;
    last_h_       = logical_h;

    if (enable_blur) {
        // Tell Wayland compositor surface is translucent (no opaque region)
        wl_surface_set_opaque_region(surface_, nullptr);

        if (has_ext_blur()) {
            if (!ext_surface_) {
                ext_surface_ = wl_proxy_marshal_flags(
                    ext_manager_, 1u /* get_background_effect */,
                    &kExtBackgroundEffectSurfaceV1Interface,
                    wl_proxy_get_version(ext_manager_), 0u, nullptr, surface_);
            }
            if (ext_surface_ && compositor_) {
                wl_region* region = wl_compositor_create_region(compositor_);
                if (region) {
                    wl_region_add(region, 0, 0, logical_w, logical_h);
                    wl_proxy_marshal_flags(ext_surface_, 1u /* set_blur_region */,
                                           nullptr, wl_proxy_get_version(ext_surface_), 0u, region);
                    wl_region_destroy(region);
                }
            }
        } else if (kde_manager_) {
            if (!kde_blur_) {
                kde_blur_ = wl_proxy_marshal_flags(
                    kde_manager_, 0u /* create */,
                    &kKdeBlurInterface,
                    wl_proxy_get_version(kde_manager_), 0u, nullptr, surface_);
            }
            if (kde_blur_) {
                wl_region* region = compositor_ ? wl_compositor_create_region(compositor_) : nullptr;
                if (region) {
                    wl_region_add(region, 0, 0, logical_w, logical_h);
                }
                wl_proxy_marshal_flags(kde_blur_, 1u /* set_region */,
                                       nullptr, wl_proxy_get_version(kde_blur_), 0u, region);
                wl_proxy_marshal_flags(kde_blur_, 0u /* commit */,
                                       nullptr, wl_proxy_get_version(kde_blur_), 0u);
                if (region) {
                    wl_region_destroy(region);
                }
            }
        }
    } else {
        // Clear compositor blur and mark surface opaque for solid non-Aero themes
        if (ext_surface_) {
            wl_proxy_marshal_flags(ext_surface_, 1u /* set_blur_region */,
                                   nullptr, wl_proxy_get_version(ext_surface_), 0u, nullptr);
            wl_proxy_marshal_flags(ext_surface_, 0u /* destroy */,
                                   nullptr, wl_proxy_get_version(ext_surface_), WL_MARSHAL_FLAG_DESTROY);
            ext_surface_ = nullptr;
        }
        if (kde_blur_) {
            wl_proxy_marshal_flags(kde_blur_, 2u /* release */,
                                   nullptr, wl_proxy_get_version(kde_blur_), WL_MARSHAL_FLAG_DESTROY);
            kde_blur_ = nullptr;
        }
        if (kde_manager_) {
            wl_proxy_marshal_flags(kde_manager_, 1u /* unset */,
                                   nullptr, wl_proxy_get_version(kde_manager_), 0u, surface_);
        }
        if (compositor_) {
            wl_region* opaque_reg = wl_compositor_create_region(compositor_);
            if (opaque_reg) {
                wl_region_add(opaque_reg, 0, 0, logical_w, logical_h);
                wl_surface_set_opaque_region(surface_, opaque_reg);
                wl_region_destroy(opaque_reg);
            }
        }
    }

    wl_display_flush(display_);
}

void WaylandBackdropBlur::shutdown() {
    if (ext_surface_) {
        wl_proxy_marshal_flags(ext_surface_, 0u /* destroy */,
                               nullptr, wl_proxy_get_version(ext_surface_), WL_MARSHAL_FLAG_DESTROY);
        ext_surface_ = nullptr;
    }
    if (ext_manager_) {
        wl_proxy_marshal_flags(ext_manager_, 0u /* destroy */,
                               nullptr, wl_proxy_get_version(ext_manager_), WL_MARSHAL_FLAG_DESTROY);
        ext_manager_ = nullptr;
    }
    if (kde_blur_) {
        wl_proxy_marshal_flags(kde_blur_, 2u /* release */,
                               nullptr, wl_proxy_get_version(kde_blur_), WL_MARSHAL_FLAG_DESTROY);
        kde_blur_ = nullptr;
    }
    if (kde_manager_) {
        wl_proxy_destroy(kde_manager_);
        kde_manager_ = nullptr;
    }
    if (compositor_) {
        wl_compositor_destroy(compositor_);
        compositor_ = nullptr;
    }
    if (registry_) {
        wl_registry_destroy(registry_);
        registry_ = nullptr;
    }
    display_          = nullptr;
    surface_          = nullptr;
    ext_blur_capable_ = false;
    last_applied_     = false;
    last_enabled_     = false;
    last_w_           = 0;
    last_h_           = 0;
}

bool WaylandBackdropBlur::has_compositor_blur() const noexcept {
    return has_ext_blur() || kde_manager_ != nullptr;
}

const char* WaylandBackdropBlur::backend_name() const noexcept {
    if (has_ext_blur()) return "ext-background-effect-v1";
    if (kde_manager_)   return "org-kde-kwin-blur";
    return "In-App Kawase GL";
}

} // namespace xcm
