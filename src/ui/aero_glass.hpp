#pragma once

#include <cstdint>

namespace xcm {

struct AeroTintColor {
    const char* name;
    float r;
    float g;
    float b;
};

/**
 * Returns one of the 5 built-in Windows 7 Aero glass tint presets:
 *   0 = Sky, 1 = Frost, 2 = Cobalt, 3 = Graphite, 4 = Emerald.
 */
AeroTintColor get_aero_tint_preset(int preset_idx) noexcept;

/**
 * OpenGL 3.3 Core In-App Frosted-Glass Kawase Blur & Aero Specular Sheen Renderer (Phase 10).
 *
 * Uses ping-pong FBOs and a 4-iteration Kawase blur pass plus a Windows 7 Aero diagonal
 * specular reflection composite shader outputting Wayland-compatible premultiplied alpha.
 * Safe no-op in headless verification builds when no OpenGL context exists.
 */
class AeroGlassRenderer {
public:
    AeroGlassRenderer() = default;
    ~AeroGlassRenderer();

    AeroGlassRenderer(const AeroGlassRenderer&) = delete;
    AeroGlassRenderer& operator=(const AeroGlassRenderer&) = delete;

    bool init();
    void shutdown();

    /**
     * Runs the Kawase frosted-glass blur FBO pass and draws the translucent premultiplied-alpha
     * Aero glass + diagonal specular sheen layer to the active framebuffer (size fb_w x fb_h).
     */
    void render_backdrop(int fb_w,
                         int fb_h,
                         int tint_preset,
                         float glass_opacity,
                         bool has_compositor_blur,
                         unsigned int cover_art_tex,
                         float anim_time_sec);

    /**
     * Generalized RGB tint overload used by external custom `.theme` INI configurations.
     */
    void render_backdrop_rgb(int fb_w,
                             int fb_h,
                             float tint_r,
                             float tint_g,
                             float tint_b,
                             float glass_opacity,
                             bool has_compositor_blur,
                             unsigned int cover_art_tex,
                             bool ambient_cover_refraction,
                             float anim_time_sec);

    bool         is_ready() const noexcept { return ready_; }
    unsigned int frosted_texture_id() const noexcept { return kawase_tex_[0]; }

private:
    bool load_gl_functions();
    bool build_shaders();
    bool ensure_fbos(int half_w, int half_h);
    void destroy_fbos();

    bool         ready_         = false;
    unsigned int vao_           = 0;
    unsigned int backdrop_prog_ = 0;
    unsigned int kawase_prog_   = 0;
    unsigned int comp_prog_     = 0;

    unsigned int kawase_fbo_[2] = {0, 0};
    unsigned int kawase_tex_[2] = {0, 0};
    int          fbo_w_         = 0;
    int          fbo_h_         = 0;

    // Uniform locations
    int u_bg_tint_         = -1;
    int u_bg_time_         = -1;
    int u_bg_has_cover_    = -1;
    int u_bg_cover_tex_    = -1;

    int u_kw_tex_          = -1;
    int u_kw_texel_        = -1;
    int u_kw_offset_       = -1;

    int u_cp_tex_          = -1;
    int u_cp_tint_         = -1;
    int u_cp_opacity_      = -1;
    int u_cp_comp_blur_    = -1;
    int u_cp_resolution_   = -1;
};

} // namespace xcm
