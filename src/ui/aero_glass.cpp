#include "ui/aero_glass.hpp"

#ifndef _WIN32
#include <SDL3/SDL.h>
#include <SDL3/SDL_opengl.h>
#include <SDL3/SDL_opengl_glext.h>
#endif

#include <algorithm>
#include <cstdio>

namespace xcm {

AeroTintColor get_aero_tint_preset(int preset_idx) noexcept {
    static constexpr AeroTintColor kPresets[5] = {
        {"Sky",      0.22f, 0.56f, 0.84f}, // Classic Windows 7 Sky Aero
        {"Frost",    0.66f, 0.78f, 0.88f}, // Bright Crystal Frost
        {"Cobalt",   0.12f, 0.34f, 0.68f}, // Deep Vista/7 Cobalt Glass
        {"Graphite", 0.24f, 0.29f, 0.36f}, // Smoked Graphite Glass
        {"Emerald",  0.14f, 0.54f, 0.46f}  // Seafoam Emerald Glass
    };
    return kPresets[std::clamp(preset_idx, 0, 4)];
}

#ifdef _WIN32

AeroGlassRenderer::~AeroGlassRenderer() = default;
bool AeroGlassRenderer::init(bool use_gl21_fallback) {
    gl21_mode_ = use_gl21_fallback;
    ready_     = false;
    return false;
}
void AeroGlassRenderer::shutdown() { ready_ = false; }
void AeroGlassRenderer::render_backdrop(int, int, int, float, bool, unsigned int, float) {}
void AeroGlassRenderer::render_backdrop_rgb(int, int, float, float, float, float, bool, unsigned int, bool, float) {}
bool AeroGlassRenderer::load_gl_functions(bool) { return false; }
bool AeroGlassRenderer::build_shaders(bool) { return false; }
bool AeroGlassRenderer::ensure_fbos(int, int) { return false; }
void AeroGlassRenderer::destroy_fbos() {}

#else // !_WIN32

namespace {

struct AeroGlFns {
    bool loaded_core = false;
    bool loaded_gl21 = false;
    PFNGLGENFRAMEBUFFERSPROC             GenFramebuffers             = nullptr;
    PFNGLDELETEFRAMEBUFFERSPROC          DeleteFramebuffers          = nullptr;
    PFNGLBINDFRAMEBUFFERPROC             BindFramebuffer             = nullptr;
    PFNGLFRAMEBUFFERTEXTURE2DPROC        FramebufferTexture2D        = nullptr;
    PFNGLCHECKFRAMEBUFFERSTATUSPROC      CheckFramebufferStatus      = nullptr;
    PFNGLCREATESHADERPROC                CreateShader                = nullptr;
    PFNGLSHADERSOURCEPROC                ShaderSource                = nullptr;
    PFNGLCOMPILESHADERPROC               CompileShader               = nullptr;
    PFNGLGETSHADERIVPROC                 GetShaderiv                 = nullptr;
    PFNGLDELETESHADERPROC                DeleteShader                = nullptr;
    PFNGLCREATEPROGRAMPROC               CreateProgram               = nullptr;
    PFNGLATTACHSHADERPROC                AttachShader                = nullptr;
    PFNGLLINKPROGRAMPROC                 LinkProgram                 = nullptr;
    PFNGLBINDATTRIBLOCATIONPROC          BindAttribLocation          = nullptr;
    PFNGLGETPROGRAMIVPROC                GetProgramiv                = nullptr;
    PFNGLDELETEPROGRAMPROC               DeleteProgram               = nullptr;
    PFNGLUSEPROGRAMPROC                  UseProgram                  = nullptr;
    PFNGLGETUNIFORMLOCATIONPROC          GetUniformLocation          = nullptr;
    PFNGLUNIFORM1IPROC                   Uniform1i                   = nullptr;
    PFNGLUNIFORM1FPROC                   Uniform1f                   = nullptr;
    PFNGLUNIFORM2FPROC                   Uniform2f                   = nullptr;
    PFNGLUNIFORM3FPROC                   Uniform3f                   = nullptr;
    PFNGLGENVERTEXARRAYSPROC             GenVertexArrays             = nullptr;
    PFNGLDELETEVERTEXARRAYSPROC          DeleteVertexArrays          = nullptr;
    PFNGLBINDVERTEXARRAYPROC             BindVertexArray             = nullptr;
    PFNGLGENBUFFERSPROC                  GenBuffers                  = nullptr;
    PFNGLDELETEBUFFERSPROC               DeleteBuffers               = nullptr;
    PFNGLBINDBUFFERPROC                  BindBuffer                  = nullptr;
    PFNGLBUFFERDATAPROC                  BufferData                  = nullptr;
    PFNGLENABLEVERTEXATTRIBARRAYPROC     EnableVertexAttribArray     = nullptr;
    PFNGLDISABLEVERTEXATTRIBARRAYPROC    DisableVertexAttribArray    = nullptr;
    PFNGLVERTEXATTRIBPOINTERPROC         VertexAttribPointer         = nullptr;
    PFNGLACTIVETEXTUREPROC               ActiveTexture               = nullptr;
    PFNGLBLENDFUNCSEPARATEPROC           BlendFuncSeparate           = nullptr;
};

AeroGlFns g_gl{};

template <typename FnPtr>
bool load_proc(FnPtr& dst, const char* name, const char* alt_ext_name = nullptr) {
    SDL_FunctionPointer p = SDL_GL_GetProcAddress(name);
    if (!p && alt_ext_name) {
        p = SDL_GL_GetProcAddress(alt_ext_name);
    }
    if (!p) return false;
    dst = reinterpret_cast<FnPtr>(p);
    return true;
}

// =============================================================================
// OpenGL 3.3 Core Shaders (#version 330 core)
// =============================================================================
static const char* kFullscreenVert330 = R"GLSL(
#version 330 core
out vec2 vUV;
void main() {
    vec2 pos = vec2((gl_VertexID == 1) ? 3.0 : -1.0,
                    (gl_VertexID == 2) ? 3.0 : -1.0);
    vUV = pos * 0.5 + 0.5;
    gl_Position = vec4(pos, 0.0, 1.0);
}
)GLSL";

static const char* kBackdropFrag330 = R"GLSL(
#version 330 core
in vec2 vUV;
out vec4 FragColor;

uniform vec3      uTint;
uniform float     uTime;
uniform float     uHasCover;
uniform sampler2D uCoverTex;

void main() {
    vec2 uv = vUV;
    float vertical = smoothstep(0.0, 1.0, uv.y);
    vec3 sky_top   = mix(uTint, vec3(0.82, 0.92, 1.0), 0.36);
    vec3 sky_bot   = uTint * 0.42;
    vec3 base_col  = mix(sky_bot, sky_top, vertical);

    float wave1 = 0.5 + 0.5 * sin(uv.x * 4.2 + uv.y * 2.1 + uTime * 0.12);
    float wave2 = 0.5 + 0.5 * cos(uv.x * 2.6 - uv.y * 3.8 - uTime * 0.08);
    base_col += vec3(0.08, 0.12, 0.16) * (wave1 * 0.6 + wave2 * 0.4);

    if (uHasCover > 0.5) {
        vec2 cuv = vec2(uv.x, 1.0 - uv.y);
        vec3 art = texture(uCoverTex, cuv).rgb;
        float lum = dot(art, vec3(0.299, 0.587, 0.114));
        art = mix(vec3(lum), art, 0.65);
        base_col = mix(base_col, art * 0.85 + uTint * 0.25, 0.28);
    }

    FragColor = vec4(clamp(base_col, 0.0, 1.0), 1.0);
}
)GLSL";

static const char* kKawaseFrag330 = R"GLSL(
#version 330 core
in vec2 vUV;
out vec4 FragColor;

uniform sampler2D uTex;
uniform vec2      uTexel;
uniform float     uOffset;

void main() {
    vec2 d = uTexel * uOffset;
    vec4 s = texture(uTex, vUV + vec2( d.x,  d.y))
           + texture(uTex, vUV + vec2(-d.x,  d.y))
           + texture(uTex, vUV + vec2( d.x, -d.y))
           + texture(uTex, vUV + vec2(-d.x, -d.y));
    FragColor = s * 0.25;
}
)GLSL";

static const char* kCompositeFrag330 = R"GLSL(
#version 330 core
in vec2 vUV;
out vec4 FragColor;

uniform sampler2D uFrostedTex;
uniform vec3      uTint;
uniform float     uOpacity;
uniform float     uHasCompBlur;
uniform vec2      uResolution;

void main() {
    vec3 frosted = texture(uFrostedTex, vUV).rgb;
    vec3 glass   = mix(frosted, uTint, 0.32);

    float diag  = vUV.x * 1.18 + (1.0 - vUV.y) * 0.82;
    float s1    = exp(-pow((diag - 0.36) * 9.5,  2.0)) * 0.20;
    float s2    = exp(-pow((diag - 0.54) * 16.0, 2.0)) * 0.13;
    float s3    = exp(-pow((diag - 0.88) * 11.0, 2.0)) * 0.16;
    float s4    = exp(-pow((diag - 1.32) * 14.0, 2.0)) * 0.10;
    float sheen = s1 + s2 + s3 + s4;

    float top_gloss = smoothstep(0.76, 1.0, vUV.y) * 0.14;
    float edge_dist = min(min(vUV.x, 1.0 - vUV.x), min(vUV.y, 1.0 - vUV.y));
    float inner_rim = (1.0 - smoothstep(0.0, 0.012, edge_dist)) * 0.12;

    vec3 rgb = clamp(glass + vec3(0.86, 0.94, 1.0) * (sheen + top_gloss + inner_rim), 0.0, 1.0);

    float base_a = mix(uOpacity * 0.72, uOpacity * 0.52, uHasCompBlur);
    float alpha  = clamp(base_a + sheen * 0.22 + top_gloss * 0.15, 0.18, 0.90);

    FragColor = vec4(rgb * alpha, alpha);
}
)GLSL";

// =============================================================================
// OpenGL 2.1 Compatibility Shaders (#version 120)
// =============================================================================
static const char* kFullscreenVert120 = R"GLSL(
#version 120
attribute vec2 aPos;
varying vec2 vUV;
void main() {
    vUV = aPos * 0.5 + 0.5;
    gl_Position = vec4(aPos, 0.0, 1.0);
}
)GLSL";

static const char* kBackdropFrag120 = R"GLSL(
#version 120
varying vec2 vUV;

uniform vec3      uTint;
uniform float     uTime;
uniform float     uHasCover;
uniform sampler2D uCoverTex;

void main() {
    vec2 uv = vUV;
    float vertical = smoothstep(0.0, 1.0, uv.y);
    vec3 sky_top   = mix(uTint, vec3(0.82, 0.92, 1.0), 0.36);
    vec3 sky_bot   = uTint * 0.42;
    vec3 base_col  = mix(sky_bot, sky_top, vertical);

    float wave1 = 0.5 + 0.5 * sin(uv.x * 4.2 + uv.y * 2.1 + uTime * 0.12);
    float wave2 = 0.5 + 0.5 * cos(uv.x * 2.6 - uv.y * 3.8 - uTime * 0.08);
    base_col += vec3(0.08, 0.12, 0.16) * (wave1 * 0.6 + wave2 * 0.4);

    if (uHasCover > 0.5) {
        vec2 cuv = vec2(uv.x, 1.0 - uv.y);
        vec3 art = texture2D(uCoverTex, cuv).rgb;
        float lum = dot(art, vec3(0.299, 0.587, 0.114));
        art = mix(vec3(lum), art, 0.65);
        base_col = mix(base_col, art * 0.85 + uTint * 0.25, 0.28);
    }

    gl_FragColor = vec4(clamp(base_col, 0.0, 1.0), 1.0);
}
)GLSL";

static const char* kKawaseFrag120 = R"GLSL(
#version 120
varying vec2 vUV;

uniform sampler2D uTex;
uniform vec2      uTexel;
uniform float     uOffset;

void main() {
    vec2 d = uTexel * uOffset;
    vec4 s = texture2D(uTex, vUV + vec2( d.x,  d.y))
           + texture2D(uTex, vUV + vec2(-d.x,  d.y))
           + texture2D(uTex, vUV + vec2( d.x, -d.y))
           + texture2D(uTex, vUV + vec2(-d.x, -d.y));
    gl_FragColor = s * 0.25;
}
)GLSL";

static const char* kCompositeFrag120 = R"GLSL(
#version 120
varying vec2 vUV;

uniform sampler2D uFrostedTex;
uniform vec3      uTint;
uniform float     uOpacity;
uniform float     uHasCompBlur;
uniform vec2      uResolution;

void main() {
    vec3 frosted = texture2D(uFrostedTex, vUV).rgb;
    vec3 glass   = mix(frosted, uTint, 0.32);

    float diag  = vUV.x * 1.18 + (1.0 - vUV.y) * 0.82;
    float s1    = exp(-pow((diag - 0.36) * 9.5,  2.0)) * 0.20;
    float s2    = exp(-pow((diag - 0.54) * 16.0, 2.0)) * 0.13;
    float s3    = exp(-pow((diag - 0.88) * 11.0, 2.0)) * 0.16;
    float s4    = exp(-pow((diag - 1.32) * 14.0, 2.0)) * 0.10;
    float sheen = s1 + s2 + s3 + s4;

    float top_gloss = smoothstep(0.76, 1.0, vUV.y) * 0.14;
    float edge_dist = min(min(vUV.x, 1.0 - vUV.x), min(vUV.y, 1.0 - vUV.y));
    float inner_rim = (1.0 - smoothstep(0.0, 0.012, edge_dist)) * 0.12;

    vec3 rgb = clamp(glass + vec3(0.86, 0.94, 1.0) * (sheen + top_gloss + inner_rim), 0.0, 1.0);

    float base_a = mix(uOpacity * 0.72, uOpacity * 0.52, uHasCompBlur);
    float alpha  = clamp(base_a + sheen * 0.22 + top_gloss * 0.15, 0.18, 0.90);

    gl_FragColor = vec4(rgb * alpha, alpha);
}
)GLSL";

unsigned int compile_shader(GLenum type, const char* src) {
    unsigned int sh = g_gl.CreateShader(type);
    if (!sh) return 0;
    g_gl.ShaderSource(sh, 1, &src, nullptr);
    g_gl.CompileShader(sh);
    GLint ok = 0;
    g_gl.GetShaderiv(sh, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        g_gl.DeleteShader(sh);
        return 0;
    }
    return sh;
}

unsigned int link_program(const char* vert_src, const char* frag_src, bool bind_aPos) {
    unsigned int vs = compile_shader(GL_VERTEX_SHADER, vert_src);
    unsigned int fs = compile_shader(GL_FRAGMENT_SHADER, frag_src);
    if (!vs || !fs) {
        if (vs) g_gl.DeleteShader(vs);
        if (fs) g_gl.DeleteShader(fs);
        return 0;
    }
    unsigned int prog = g_gl.CreateProgram();
    g_gl.AttachShader(prog, vs);
    g_gl.AttachShader(prog, fs);
    if (bind_aPos && g_gl.BindAttribLocation) {
        g_gl.BindAttribLocation(prog, 0u, "aPos");
    }
    g_gl.LinkProgram(prog);
    g_gl.DeleteShader(vs);
    g_gl.DeleteShader(fs);

    GLint ok = 0;
    g_gl.GetProgramiv(prog, GL_LINK_STATUS, &ok);
    if (!ok) {
        g_gl.DeleteProgram(prog);
        return 0;
    }
    return prog;
}

} // namespace

AeroGlassRenderer::~AeroGlassRenderer() {
    shutdown();
}

bool AeroGlassRenderer::load_gl_functions(bool gl21_mode) {
    if (!gl21_mode && g_gl.loaded_core) return true;
    if (gl21_mode && g_gl.loaded_gl21)  return true;

    bool common_ok =
        load_proc(g_gl.GenFramebuffers,        "glGenFramebuffers",        "glGenFramebuffersEXT") &&
        load_proc(g_gl.DeleteFramebuffers,     "glDeleteFramebuffers",     "glDeleteFramebuffersEXT") &&
        load_proc(g_gl.BindFramebuffer,        "glBindFramebuffer",        "glBindFramebufferEXT") &&
        load_proc(g_gl.FramebufferTexture2D,   "glFramebufferTexture2D",   "glFramebufferTexture2DEXT") &&
        load_proc(g_gl.CheckFramebufferStatus, "glCheckFramebufferStatus", "glCheckFramebufferStatusEXT") &&
        load_proc(g_gl.CreateShader,           "glCreateShader") &&
        load_proc(g_gl.ShaderSource,           "glShaderSource") &&
        load_proc(g_gl.CompileShader,          "glCompileShader") &&
        load_proc(g_gl.GetShaderiv,            "glGetShaderiv") &&
        load_proc(g_gl.DeleteShader,           "glDeleteShader") &&
        load_proc(g_gl.CreateProgram,          "glCreateProgram") &&
        load_proc(g_gl.AttachShader,           "glAttachShader") &&
        load_proc(g_gl.LinkProgram,            "glLinkProgram") &&
        load_proc(g_gl.GetProgramiv,           "glGetProgramiv") &&
        load_proc(g_gl.DeleteProgram,          "glDeleteProgram") &&
        load_proc(g_gl.UseProgram,             "glUseProgram") &&
        load_proc(g_gl.GetUniformLocation,     "glGetUniformLocation") &&
        load_proc(g_gl.Uniform1i,              "glUniform1i") &&
        load_proc(g_gl.Uniform1f,              "glUniform1f") &&
        load_proc(g_gl.Uniform2f,              "glUniform2f") &&
        load_proc(g_gl.Uniform3f,              "glUniform3f") &&
        load_proc(g_gl.ActiveTexture,          "glActiveTexture");

    if (!common_ok) return false;
    load_proc(g_gl.BlendFuncSeparate, "glBlendFuncSeparate");

    if (gl21_mode) {
        bool gl21_ok =
            load_proc(g_gl.BindAttribLocation,       "glBindAttribLocation") &&
            load_proc(g_gl.GenBuffers,               "glGenBuffers") &&
            load_proc(g_gl.DeleteBuffers,            "glDeleteBuffers") &&
            load_proc(g_gl.BindBuffer,               "glBindBuffer") &&
            load_proc(g_gl.BufferData,               "glBufferData") &&
            load_proc(g_gl.EnableVertexAttribArray,  "glEnableVertexAttribArray") &&
            load_proc(g_gl.DisableVertexAttribArray, "glDisableVertexAttribArray") &&
            load_proc(g_gl.VertexAttribPointer,      "glVertexAttribPointer");
        g_gl.loaded_gl21 = gl21_ok;
        return gl21_ok;
    }

    bool core_ok =
        load_proc(g_gl.GenVertexArrays,    "glGenVertexArrays") &&
        load_proc(g_gl.DeleteVertexArrays, "glDeleteVertexArrays") &&
        load_proc(g_gl.BindVertexArray,    "glBindVertexArray");
    g_gl.loaded_core = core_ok;
    return core_ok;
}

bool AeroGlassRenderer::build_shaders(bool gl21_mode) {
    if (gl21_mode) {
        backdrop_prog_ = link_program(kFullscreenVert120, kBackdropFrag120, true);
        kawase_prog_   = link_program(kFullscreenVert120, kKawaseFrag120,   true);
        comp_prog_     = link_program(kFullscreenVert120, kCompositeFrag120,true);
    } else {
        backdrop_prog_ = link_program(kFullscreenVert330, kBackdropFrag330, false);
        kawase_prog_   = link_program(kFullscreenVert330, kKawaseFrag330,   false);
        comp_prog_     = link_program(kFullscreenVert330, kCompositeFrag330,false);
    }
    if (!backdrop_prog_ || !kawase_prog_ || !comp_prog_) {
        return false;
    }

    u_bg_tint_       = g_gl.GetUniformLocation(backdrop_prog_, "uTint");
    u_bg_time_       = g_gl.GetUniformLocation(backdrop_prog_, "uTime");
    u_bg_has_cover_  = g_gl.GetUniformLocation(backdrop_prog_, "uHasCover");
    u_bg_cover_tex_  = g_gl.GetUniformLocation(backdrop_prog_, "uCoverTex");

    u_kw_tex_        = g_gl.GetUniformLocation(kawase_prog_, "uTex");
    u_kw_texel_      = g_gl.GetUniformLocation(kawase_prog_, "uTexel");
    u_kw_offset_     = g_gl.GetUniformLocation(kawase_prog_, "uOffset");

    u_cp_tex_        = g_gl.GetUniformLocation(comp_prog_, "uFrostedTex");
    u_cp_tint_       = g_gl.GetUniformLocation(comp_prog_, "uTint");
    u_cp_opacity_    = g_gl.GetUniformLocation(comp_prog_, "uOpacity");
    u_cp_comp_blur_  = g_gl.GetUniformLocation(comp_prog_, "uHasCompBlur");
    u_cp_resolution_ = g_gl.GetUniformLocation(comp_prog_, "uResolution");
    return true;
}

bool AeroGlassRenderer::ensure_fbos(int half_w, int half_h) {
    half_w = std::clamp(half_w, 64, 2048);
    half_h = std::clamp(half_h, 64, 2048);
    if (fbo_w_ == half_w && fbo_h_ == half_h && kawase_fbo_[0] != 0 && kawase_fbo_[1] != 0) {
        return true;
    }

    destroy_fbos();
    g_gl.GenFramebuffers(2, kawase_fbo_);
    glGenTextures(2, kawase_tex_);

    for (int i = 0; i < 2; ++i) {
        glBindTexture(GL_TEXTURE_2D, kawase_tex_[i]);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, half_w, half_h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

        g_gl.BindFramebuffer(GL_FRAMEBUFFER, kawase_fbo_[i]);
        g_gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, kawase_tex_[i], 0);
        if (g_gl.CheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
            g_gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
            glBindTexture(GL_TEXTURE_2D, 0);
            destroy_fbos();
            return false;
        }
    }

    g_gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
    glBindTexture(GL_TEXTURE_2D, 0);
    fbo_w_ = half_w;
    fbo_h_ = half_h;
    return true;
}

void AeroGlassRenderer::destroy_fbos() {
    if (g_gl.DeleteFramebuffers && (kawase_fbo_[0] || kawase_fbo_[1])) {
        g_gl.DeleteFramebuffers(2, kawase_fbo_);
    }
    if (kawase_tex_[0] || kawase_tex_[1]) {
        glDeleteTextures(2, kawase_tex_);
    }
    kawase_fbo_[0] = kawase_fbo_[1] = 0;
    kawase_tex_[0] = kawase_tex_[1] = 0;
    fbo_w_ = fbo_h_ = 0;
}

bool AeroGlassRenderer::init(bool use_gl21_fallback) {
    shutdown();
    gl21_mode_ = use_gl21_fallback;
    if (!load_gl_functions(gl21_mode_)) {
        return false;
    }
    if (!build_shaders(gl21_mode_)) {
        shutdown();
        return false;
    }
    if (gl21_mode_) {
        static const float kTriVerts[6] = {-1.0f, -1.0f, 3.0f, -1.0f, -1.0f, 3.0f};
        g_gl.GenBuffers(1, &quad_vbo_);
        if (!quad_vbo_) {
            shutdown();
            return false;
        }
        g_gl.BindBuffer(GL_ARRAY_BUFFER, quad_vbo_);
        g_gl.BufferData(GL_ARRAY_BUFFER, sizeof(kTriVerts), kTriVerts, GL_STATIC_DRAW);
        g_gl.BindBuffer(GL_ARRAY_BUFFER, 0);
    } else {
        g_gl.GenVertexArrays(1, &vao_);
        if (!vao_) {
            shutdown();
            return false;
        }
    }
    ready_ = true;
    return true;
}

void AeroGlassRenderer::shutdown() {
    destroy_fbos();
    if (vao_ && g_gl.DeleteVertexArrays) {
        g_gl.DeleteVertexArrays(1, &vao_);
    }
    if (quad_vbo_ && g_gl.DeleteBuffers) {
        g_gl.DeleteBuffers(1, &quad_vbo_);
    }
    if (g_gl.DeleteProgram) {
        if (backdrop_prog_) g_gl.DeleteProgram(backdrop_prog_);
        if (kawase_prog_)   g_gl.DeleteProgram(kawase_prog_);
        if (comp_prog_)     g_gl.DeleteProgram(comp_prog_);
    }
    vao_           = 0;
    quad_vbo_      = 0;
    backdrop_prog_ = 0;
    kawase_prog_   = 0;
    comp_prog_     = 0;
    ready_         = false;
}

void AeroGlassRenderer::render_backdrop(int fb_w,
                                        int fb_h,
                                        int tint_preset,
                                        float glass_opacity,
                                        bool has_compositor_blur,
                                        unsigned int cover_art_tex,
                                        float anim_time_sec) {
    const AeroTintColor tint = get_aero_tint_preset(tint_preset);
    render_backdrop_rgb(fb_w, fb_h, tint.r, tint.g, tint.b,
                        glass_opacity, has_compositor_blur,
                        cover_art_tex, true, anim_time_sec);
}

void AeroGlassRenderer::render_backdrop_rgb(int fb_w,
                                            int fb_h,
                                            float tint_r,
                                            float tint_g,
                                            float tint_b,
                                            float glass_opacity,
                                            bool has_compositor_blur,
                                            unsigned int cover_art_tex,
                                            bool ambient_cover_refraction,
                                            float anim_time_sec) {
    if (!ready_ || fb_w <= 0 || fb_h <= 0) return;

    const int half_w = std::max(64, fb_w / 3);
    const int half_h = std::max(64, fb_h / 3);
    if (!ensure_fbos(half_w, half_h)) return;

    const float tr         = std::clamp(tint_r, 0.0f, 1.0f);
    const float tg         = std::clamp(tint_g, 0.0f, 1.0f);
    const float tb         = std::clamp(tint_b, 0.0f, 1.0f);
    const float clamped_op = std::clamp(glass_opacity, 0.25f, 0.90f);

    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_BLEND);

    if (gl21_mode_) {
        g_gl.BindBuffer(GL_ARRAY_BUFFER, quad_vbo_);
        g_gl.EnableVertexAttribArray(0u);
        g_gl.VertexAttribPointer(0u, 2, GL_FLOAT, GL_FALSE, 2 * sizeof(float), nullptr);
    } else {
        g_gl.BindVertexArray(vao_);
    }
    g_gl.ActiveTexture(GL_TEXTURE0);

    // Pass 1: Synthesize ambient Aero atmospheric + optional cover-art refraction field -> FBO[0]
    g_gl.BindFramebuffer(GL_FRAMEBUFFER, kawase_fbo_[0]);
    glViewport(0, 0, fbo_w_, fbo_h_);
    g_gl.UseProgram(backdrop_prog_);
    g_gl.Uniform3f(u_bg_tint_, tr, tg, tb);
    g_gl.Uniform1f(u_bg_time_, anim_time_sec);
    g_gl.Uniform1f(u_bg_has_cover_, (ambient_cover_refraction && cover_art_tex != 0) ? 1.0f : 0.0f);
    g_gl.Uniform1i(u_bg_cover_tex_, 0);
    glBindTexture(GL_TEXTURE_2D, ambient_cover_refraction ? cover_art_tex : 0);
    glDrawArrays(GL_TRIANGLES, 0, 3);

    // Pass 2: 4-iteration Ping-Pong Kawase Frosted Glass Blur (FBO[0] <-> FBO[1], ending in FBO[0])
    static constexpr float kOffsets[4] = {0.5f, 1.5f, 2.5f, 3.5f};
    g_gl.UseProgram(kawase_prog_);
    g_gl.Uniform1i(u_kw_tex_, 0);
    g_gl.Uniform2f(u_kw_texel_, 1.0f / static_cast<float>(fbo_w_), 1.0f / static_cast<float>(fbo_h_));

    int src_idx = 0;
    for (int it = 0; it < 4; ++it) {
        const int dst_idx = 1 - src_idx;
        g_gl.BindFramebuffer(GL_FRAMEBUFFER, kawase_fbo_[dst_idx]);
        glBindTexture(GL_TEXTURE_2D, kawase_tex_[src_idx]);
        g_gl.Uniform1f(u_kw_offset_, kOffsets[it]);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        src_idx = dst_idx;
    }

    // Pass 3: Composite frosted Kawase texture + Aero diagonal specular streaks to default FBO (0)
    g_gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(0, 0, fb_w, fb_h);
    g_gl.UseProgram(comp_prog_);
    g_gl.Uniform1i(u_cp_tex_, 0);
    g_gl.Uniform3f(u_cp_tint_, tr, tg, tb);
    g_gl.Uniform1f(u_cp_opacity_, clamped_op);
    g_gl.Uniform1f(u_cp_comp_blur_, has_compositor_blur ? 1.0f : 0.0f);
    g_gl.Uniform2f(u_cp_resolution_, static_cast<float>(fb_w), static_cast<float>(fb_h));
    glBindTexture(GL_TEXTURE_2D, kawase_tex_[src_idx]);
    glDrawArrays(GL_TRIANGLES, 0, 3);

    // Restore clean GL state before Dear ImGui OpenGL3 backend renders
    glBindTexture(GL_TEXTURE_2D, 0);
    g_gl.UseProgram(0);
    if (gl21_mode_) {
        g_gl.DisableVertexAttribArray(0u);
        g_gl.BindBuffer(GL_ARRAY_BUFFER, 0);
    } else {
        g_gl.BindVertexArray(0);
    }
}

#endif // !_WIN32

} // namespace xcm
