/**
 * PS3 XMB wave scene: cloth, clock, day/night parameters and all GL resources, plus a draw()
 * that renders one instant into a given viewport with a given camera projection and a global
 * background-UV rectangle.
 *
 * Split out of main.cpp so the same scene can be driven by either the GLFW window (dev mode,
 * --screenshot) or the Wayland layer-shell wallpaper backend. The window front-end owns the GL
 * context and the clock; the Scene owns everything needed to draw a frame.
 *
 * A RenderView describes where and how to draw: the destination framebuffer and its pixel size,
 * the viewport sub-rectangle within it, the camera projection (which may be an off-axis frustum
 * for multi-monitor spanning), and the rectangle of global desktop UV that this view covers (for
 * the background shader; 0..1 on a single monitor).
 *
 * See docs/REVERSE_ENGINEERING.md for what each piece is and where it comes from.
 */
#pragma once

#include "qrc.hpp"
#include "rsxfp.hpp"
#include "cloth.hpp"
#include "particles.hpp"

#include <GL/glew.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <ctime>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <map>
#include <random>
#include <string>
#include <vector>

// ==========================================
// CONFIGURATION
// ==========================================
namespace scene_cfg
{
static const int   SEG_S         = 320; // mesh resolution along the wave (lattice u)
static const int   SEG_W         = 96;  // mesh resolution across the wave (lattice w)
static const int   NUM_PARTICLES = 420;
static const float WAVE_FOVY     = 53.0f;
static const int   CLOTH_WARMUP  = 30000; // steps run before the first frame (~8 minutes of XMB time)
// The wave camera's eye sits this many units behind the origin (see withEyeBack). The particle
// _Modelview/_LightPack constants use the same value so sparkles share the wave's camera.
static const float EYE_BACK = 2.0f;
} // namespace scene_cfg

// Tuning values that are not in the firmware data; chosen to match the PS3's look (see docs).
// Kept as globals so the command-line flags in main.cpp can set them before Scene::init().
struct Tuning
{
    int   msaa     = 0;    // samples for the lines layer (0/1 = off)
    int   fwTone   = 1;    // 1: the PS3's linear EXPOSURE composite (from the capture); 0: Reinhard on the lines
    int   fwShade  = 1;    // 1: lines1 shading exactly as the firmware (encode/8-bit sum); 0: fitted thin-film model
    int   boot     = 0;    // 1: play the PS3's cold-boot intro (coldboot1 -> coldboot2 -> clock schedule) from t = 0
    float bootHold = 1.6f; // s of coldboot1 alone before coldboot2 starts blending in (measured, RPCS3 boot recording)
    float bootHandover = 6.0f; // s from start until the clock schedule takes over (measured, RPCS3 boot recording)
    int   bendX = 1; // 1: x along the wave comes from the lattice alone (fits all five RSX captures); 0: L.x + lattice
    int   shape = 1; // 1: the firmware's render-time interpolation + (1,F,F,1) shaping of the cloth (0 = raw net)
    std::string line1;                // use override/NAME/LINE1.mnu for both day and night (debug, e.g. higure)
    int         ssaa         = 1;     // supersampling factor for the lines layer (1 = off), box-filtered down
    float       normScale    = 0.2f;  // fold sharpness: brightness ~ 1 / (|e.n| + this); fitted to footage
    float       waveGain     = 0.7f;  // fitted: mean brightness and coverage of the wave in footage
    float       shiftY       = 0.0f;  // NDC lens shift (none needed with the decoded geometry)
    float       backExposure = -1.0f; // background gain; <0 = 1 with the firmware shader, 0.75 for the fallback
    float       angSign      = 1.0f;
    float       speed        = 1.0f;
    float       timeOffset   = 0.0f;
    int         sparkles = 1; // 1: the firmware particle sim + shaders; 0: the old hash-driven GL_POINTS approximation
    float extend = -1.0f;     // extra sheet length past each end, in sheet units (wallpaper: wide desktops); <0 = auto
    // Sparkle density falls off naturally toward the free end, then holds flat from this along-wave x out
    // to the end (wide desktops: keep sparkles across the outer panel instead of thinning out). <= -1e29 =
    // auto (hold from the base PS3 sheet's free end).
    float sparkHoldX = -1e30f;
    float addOff     = 1.0f; // 1: add FFD OFFSET back after the lattice (the decoded formula's last term); 0 = before
    int   earlySparkles = 0; // 1: sparkles visible from the first frame of the start-up intro (PS3: from ~6 s)
    float bootVelK      = 5.5f;   // start-up emission speed scale (fitted to the 10:52 start-up capture; 1 = mnu value)
    int   colour        = 0;      // theme colour: 0 = the PS3's "Original" (follows the month), 1-12 = that
                                  // month's colour, -1 = a random one of the 12 each day (never the same twice running)
    int      colourFlat     = 0;  // daily: 1 = today's palette only, no blend toward tomorrow's
    int      colourGradient = 0;  // daily: 1 = hold the two-colour gradient all day (dailyGradientTime)
    float    colourBlend = -1.0f; // >= 0: fixed blend toward the second palette (0..1) instead of following the clock
    unsigned colourSkip  = 0; // month palettes left out of daily and original (bit m); none by default (--colour-skip)
    float    latShift    = 0.048f; // lattice-x shift of the whole sheet (fit to 7 RSX captures; see docs); 0 = before
    int      sparkEmit   = 1;      // 1: sparkles are born on the wave sheet (captures); 0: the earlier fitted slab
    int      loopSnap    = 0;      // 1: the PS3's periodic lattice-time reset (cloth clock wraps at 10, so the wave
                                   // snaps ~every 14 min, as on real hardware). 0 (default): a continuous lattice
                                   // clock, so the wallpaper never snaps. See Scene::update and docs.
};

// LINE1.mnu. Defaults are the firmware's override/day values; night defaults below.
struct LineParams
{
    float brightness = 0.701917f, fresnel = 0.638971f, falloff = 1.00318f, mipBias = 1.86707f;
    float spacing = 407.658f, thinness = 1.0f, timestep = 2.0f;
    float pos[3]       = {-8.2f, -1.08844f, -6.40287f};
    float ang[3]       = {-0.994157f, 0.0867576f, 0.065364f};
    float angRot       = 18.1208f; // degrees
    float s1[3]        = {5.67726f, 1.00077f, 1.0f};
    float s2[3]        = {3.2f, 1.27579f, 2.88782f};
    float off[3]       = {0.0f, -0.469999f, 0.0f};
    float param1       = -1.33509f;
    float perturbation = 0.0998587f;
    float length = 0.306001f, damping = 0.0001f, tension = 0.25f;
    float end[3] = {3.0f, 0.4f, 0.2f};
    int   shader = 1;
};

inline LineParams nightDefaults()
{
    LineParams n;
    n.brightness = 0.9f, n.fresnel = 0.52f, n.falloff = 0.048f, n.mipBias = 1.75802f, n.spacing = 408.298f;
    n.angRot = 10.0f, n.s2[1] = 1.2f, n.s2[2] = 3.0f, n.param1 = -1.83395f;
    return n;
}

// PARTICLES.mnu, per mode. These drive the firmware particle shaders (and, later, the SPU
// simulation). Defaults are the base PARTICLES.mnu (= day's values for the shared keys); each mode
// overrides a few (size middle, far focus, far focus_dist, glare; cold boot also emit vel mul and
// global alpha). The quads/second shaders read them as the _Focus/_FocusCurves/_ParticleSize/...
// vertex constants and _LightPack/_Glare/... fragment constants; see Scene::setParticleUniforms.
struct ParticleParams
{
    // emitter / simulation (used by the SPU sim, not the shaders)
    float emitVelMin = 0.15064f, emitVelMul = 0.19f, emitVelVar = 0.282567f;
    float emitConeAngle = 51.8695f, emitNegProb = 0.173899f, emitVelZScale = 0.0f;
    float emitPerFrame = 16.6539f, emitProb = 0.479115f;
    float agingSpeed = 0.00285223f, agingVariance = 0.493003f, friction = 0.030551f;
    float spinTimeScale = 2.74f, deltaTime = 0.0088883f, gravity = -6.8e-05f;
    float windDir[3] = {0.340188f, 0.0f, 0.35f}, windScale = 0.0f, windScale10 = 0.0f, brownianScale = 0.225311f;
    // lighting (shaders: _LightPack, fragment params)
    float spotPos[3] = {4.16f, 2.63f, -7.6f}, spotAttn[3] = {1.0f, 0.0f, 0.0f};
    float specularPower = 35.2904f, specularCoeff = 74.74f, lambertCoeff = 8.0f, exposure = 0.0390458f;
    float fresnel = 1.33319f, colorControl = 1.0f, iridescentExp = 1.0f, globalAlpha = 1.0f;
    // size and depth of field (shaders: _ParticleSize, _Focus, _FocusCurves, _Darkness, _NearControl)
    float sizeMiddle = 0.0536233f, sizeNear = 0.0772033f, sizeFar = 0.874062f;
    float nearFocus = 6.12435f, nearFocusDist = 1.3193f, nearFocusPow = 2.47206f;
    float nearDarkness = 6.24028f, nearFuzziness = 3.79f;
    float farFocus = 12.8327f, farFocusDist = 3.54129f, farFocusPow = 1.83324f, farDarkness = 13.9f;
    float nearAlign = 0.722f, sizeAlign = 13.19f;
    float glare = 0.159705f, glareScale = 5.44386f, glareP1 = 0.99f, glareP2 = 4.44f;
};

struct Params
{
    LineParams day, night = nightDefaults();
    LineParams yoake, higure;                                // dawn and dusk overrides (copies of day until loaded)
    float      modeExposure[4] = {1.41f, 1.1f, 1.05f, 1.2f}; // HDR.mnu EXPOSURE for night, yoake, day, higure
    LineParams coldboot1, coldboot2;                         // start-up modes (copies of day until loaded)
    // Per-mode PARTICLES.mnu: 0 night, 1 yoake, 2 day, 3 higure, 4 coldboot1, 5 coldboot2.
    ParticleParams part[6];

    struct Look
    {
        float exposure = 1.05f, glareLevel = 1.10245f, glareThresh = 0.738857f;
        float col[4][3] = {{1, 1, 1}, {1, 1, 1}, {0.847347f, 0.846155f, 0.846448f}, {0.92487f, 0.922603f, 0.922933f}};
    } look[6];

    float fovy = 71.846f;
    // BACKGROUND.mnu gradient tints: 1,2 = vertical, 3,4 = horizontal
    float col[4][3]  = {{1, 1, 1}, {1, 1, 1}, {0.847347f, 0.846155f, 0.846448f}, {0.92487f, 0.922603f, 0.922933f}};
    float nightBlend = 0.499947f, n2dBegin = 0.0f, n2dEnd = 5.16611f, d2nBegin = 18.498f, d2nEnd = 20.3312f;
    float daySpread = 2.68038f, nightWhiteBias = 0.486059f;
    int   colourShader = 0;
    // HDR.mnu
    float exposure = 1.05f, whiteLevel = 0.899181f, glareLevel = 1.10245f, glareThresh = 0.738857f;
    float exposureDay = 1.05f, exposureNight = 1.41f; // override/{day,night}/HDR.mnu, blended by the night amount
};

// Where and how to draw one frame. For a single full-window view: dstFbo = 0, (dstW,dstH) = the
// framebuffer size, viewport covers it all, proj is the symmetric wave camera, and the background
// UV rect is the whole unit square. Multi-monitor spanning fills these in per output.
struct RenderView
{
    GLuint dstFbo = 0;         // destination framebuffer (0 = default / window)
    int    dstW = 0, dstH = 0; // destination framebuffer size in pixels
    int    vpX = 0, vpY = 0;   // viewport origin within the destination
    int    vpW = 0, vpH = 0;   // viewport size
    float  proj[16]    = {};   // camera projection (column-major), already incl. the eye offset
    float  tanHalfFovY = 0.0f; // for particle point-size scaling
    // Background global-UV rectangle this view covers: u in [uv0x, uv1x], v in [uv0y, uv1y].
    float uv0x = 0.0f, uv0y = 0.0f, uv1x = 1.0f, uv1y = 1.0f;
    // Size of the whole desktop image plane in mm, for the PS3W_GRID alignment overlay (0 = none).
    float unionMmW = 0.0f, unionMmH = 0.0f;
};

#include "shaders.hpp"

// ==========================================
// GL HELPERS
// ==========================================

inline GLuint compileShader(GLenum type, const std::string &src)
{
    GLuint      s = glCreateShader(type);
    const char *p = src.c_str();
    glShaderSource(s, 1, &p, nullptr);
    glCompileShader(s);
    GLint ok;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok)
    {
        char log[2048];
        glGetShaderInfoLog(s, sizeof log, nullptr, log);
        std::cerr << "shader compile error:\n" << log << std::endl;
        std::exit(1);
    }
    return s;
}

inline GLuint makeProgram(const std::string &vs, const std::string &fs)
{
    GLuint p = glCreateProgram(), v = compileShader(GL_VERTEX_SHADER, vs), f = compileShader(GL_FRAGMENT_SHADER, fs);
    glAttachShader(p, v);
    glAttachShader(p, f);
    glLinkProgram(p);
    GLint ok;
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok)
    {
        char log[2048];
        glGetProgramInfoLog(p, sizeof log, nullptr, log);
        std::cerr << "program link error:\n" << log << std::endl;
        std::exit(1);
    }
    glDeleteShader(v);
    glDeleteShader(f);
    return p;
}

inline GLuint makeTexture(int w, int h, const void *rgba, GLenum internal = GL_RGBA8, GLenum type = GL_UNSIGNED_BYTE)
{
    GLuint t;
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    glTexImage2D(GL_TEXTURE_2D, 0, internal, w, h, 0, GL_RGBA, type, rgba);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    return t;
}

struct Target
{
    GLuint fbo = 0, tex = 0;
    int    w = 0, h = 0;
    GLenum fmt = GL_RGBA16F;

    void resize(int nw, int nh)
    {
        if (nw == w && nh == h)
            return;
        if (fbo)
        {
            glDeleteFramebuffers(1, &fbo);
            glDeleteTextures(1, &tex);
        }
        w = nw, h = nh;
        tex = makeTexture(w, h, nullptr, fmt, fmt == GL_RGBA8 ? GL_UNSIGNED_BYTE : GL_FLOAT);
        glGenFramebuffers(1, &fbo);
        glBindFramebuffer(GL_FRAMEBUFFER, fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
    }

    void bind() const
    {
        glBindFramebuffer(GL_FRAMEBUFFER, fbo);
        glViewport(0, 0, w, h);
    }
};

// Multisampled colour target (RGBA16F renderbuffer), resolved into a Target with glBlitFramebuffer.
struct MsTarget
{
    GLuint fbo = 0, rb = 0;
    int    w = 0, h = 0, samples = 0;
    GLenum fmt = GL_RGBA16F;

    void resize(int nw, int nh, int ns)
    {
        if (nw == w && nh == h && ns == samples)
            return;
        if (fbo)
        {
            glDeleteFramebuffers(1, &fbo);
            glDeleteRenderbuffers(1, &rb);
        }
        w = nw, h = nh, samples = ns;
        glGenRenderbuffers(1, &rb);
        glBindRenderbuffer(GL_RENDERBUFFER, rb);
        glRenderbufferStorageMultisample(GL_RENDERBUFFER, samples, fmt, w, h);
        glGenFramebuffers(1, &fbo);
        glBindFramebuffer(GL_FRAMEBUFFER, fbo);
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, rb);
    }

    void bind() const
    {
        glBindFramebuffer(GL_FRAMEBUFFER, fbo);
        glViewport(0, 0, w, h);
    }
};

// ==========================================
// MATH (column-major 4x4)
// ==========================================

struct Mat4
{
    float m[16] = {};
};

inline Mat4 perspective(float fovyDeg, float aspect, float zn, float zf)
{
    float f = 1.0f / std::tan(fovyDeg * 0.5f * (float)M_PI / 180.0f);
    Mat4  r;
    r.m[0]  = f / aspect;
    r.m[5]  = f;
    r.m[10] = (zf + zn) / (zn - zf);
    r.m[11] = -1.0f;
    r.m[14] = 2.0f * zf * zn / (zn - zf);
    return r;
}

// Off-axis (asymmetric) frustum, OpenGL glFrustum convention. Used for multi-monitor spanning:
// each output renders a sub-rectangle (l,r,b,t) of the shared camera's image plane at the near
// plane. A symmetric (l=-r, b=-t) frustum is identical to perspective() with the matching FOV.
inline Mat4 frustum(float l, float r, float b, float t, float zn, float zf)
{
    Mat4 m;
    m.m[0]  = 2.0f * zn / (r - l);
    m.m[5]  = 2.0f * zn / (t - b);
    m.m[8]  = (r + l) / (r - l);
    m.m[9]  = (t + b) / (t - b);
    m.m[10] = (zf + zn) / (zn - zf);
    m.m[11] = -1.0f;
    m.m[14] = 2.0f * zf * zn / (zn - zf);
    return m;
}

// proj * translate(0, 0, -2): the wave camera's eye sits 2 units behind the origin (w = 2 - z).
// Column 3 of the product is P * (0, 0, -2, 1), which for an off-axis frustum touches rows 0 and 1
// as well (columns 8 and 9 of P are non-zero there), so all four rows are adjusted.
inline Mat4 withEyeBack(Mat4 p, float dist = scene_cfg::EYE_BACK)
{
    for (int r = 0; r < 4; ++r)
        p.m[12 + r] += -dist * p.m[8 + r];
    return p;
}

// Rotation matrix (column-major 3x3) from an axis and an angle in degrees.
inline void axisAngle(const float axis[3], float deg, float out[9])
{
    float l = std::sqrt(axis[0] * axis[0] + axis[1] * axis[1] + axis[2] * axis[2]);
    float x = axis[0] / l, y = axis[1] / l, z = axis[2] / l;
    float a = deg * (float)M_PI / 180.0f, c = std::cos(a), s = std::sin(a), t = 1.0f - c;
    float r[9] = {t * x * x + c,     t * x * y + s * z, t * x * z - s * y, // column 0
                  t * x * y - s * z, t * y * y + c,     t * y * z + s * x, // column 1
                  t * x * z + s * y, t * y * z - s * x, t * z * z + c};    // column 2
    for (int i = 0; i < 9; ++i)
        out[i] = r[i];
}

// ==========================================
// DATA LOADING
// ==========================================

// Fallback month colours (top, bottom) sampled from the firmware textures, used without lines.qrc.
static const unsigned char FALLBACK_DAY[12][2][3] = {
    {{220, 220, 220}, {201, 202, 202}}, {{210, 195, 40}, {213, 223, 50}}, {{147, 187, 38}, {108, 164, 27}},
    {{221, 140, 158}, {225, 95, 127}},  {{21, 131, 21}, {21, 132, 21}},   {{170, 105, 187}, {118, 89, 190}},
    {{1, 195, 174}, {8, 208, 207}},     {{2, 42, 126}, {33, 167, 216}},   {{173, 73, 188}, {190, 80, 211}},
    {{227, 164, 10}, {220, 188, 8}},    {{119, 74, 24}, {152, 116, 46}},  {{222, 66, 45}, {219, 64, 43}}};
static const unsigned char FALLBACK_NIGHT[12][2][3] = {
    {{181, 181, 181}, {22, 22, 22}}, {{194, 188, 133}, {22, 22, 14}}, {{145, 165, 106}, {17, 19, 12}},
    {{201, 166, 173}, {16, 15, 15}}, {{43, 105, 43}, {17, 31, 17}},   {{206, 159, 218}, {9, 9, 10}},
    {{16, 108, 105}, {16, 18, 18}},  {{34, 131, 153}, {0, 18, 62}},   {{85, 0, 117}, {39, 0, 54}},
    {{216, 142, 0}, {5, 0, 0}},      {{127, 85, 37}, {17, 17, 16}},   {{126, 48, 36}, {16, 14, 14}}};

inline GLuint loadMonthTexture(const Qrc *qrc, int month, bool night)
{
    int                  w, h;
    std::vector<uint8_t> px;
    char                 name[64];
    std::snprintf(name, sizeof name, "textures/month_bg/%s/%02d.dds", night ? "night" : "rgb", month);
    if (!qrc || !qrc->dds(name, w, h, px))
    {
        const unsigned char (*c)[3] = night ? FALLBACK_NIGHT[month - 1] : FALLBACK_DAY[month - 1];
        w = 1, h = 2;
        px = {c[0][0], c[0][1], c[0][2], 255, c[1][0], c[1][1], c[1][2], 255};
    }
    return makeTexture(w, h, px.data());
}

// freslutN.tga pairs with SHADER N (lines N). For lines1: R = narrow rim spike, G = 1.
inline float smooth(float a, float b, float x)
{
    float t = std::fmin(std::fmax((x - a) / (b - a), 0.0f), 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

inline GLuint loadFresnelLUT(const Qrc *qrc, int shader)
{
    int                  w, h;
    std::vector<uint8_t> px;
    char                 name[64];
    std::snprintf(name, sizeof name, "textures/TGA/freslut%d.tga", shader);
    if (!qrc || !qrc->tga(name, w, h, px))
    {
        // Fit of freslut1.tga: R rises sharply to a peak at x = 0.0625 then decays; G = 1.
        w = 512, h = 1;
        px.assign(512 * 4, 0);
        for (int i = 0; i < 512; ++i)
        {
            float x       = i / 512.0f;
            float r       = x < 0.0625f ? smooth(0.035f, 0.0625f, x) : std::exp(-(x - 0.0625f) / 0.028f);
            px[i * 4 + 0] = (uint8_t)(r * 255.0f);
            px[i * 4 + 1] = 255;
            px[i * 4 + 3] = 255;
        }
    }
    return makeTexture(w, h, px.data());
}

// _Stripes, rebuilt from the generator in custom_render_plugin (0x4bad0): 16 x 4, row r of 4 =
// min(1, (0.5 + 0.5 r/3) (1.01 - 4 (c/15 - 0.5)^2)^(20 (r/3)^3)). Row 0 is flat (fully blurred), row 3 sharp.
// Wrap in s, clamp in t, linear (sampler state from the RSX capture).
inline GLuint makeStripesTexture()
{
    std::vector<uint8_t> px(16 * 4 * 4);
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 16; ++c)
        {
            float   rr = r / 3.0f, x = c / 15.0f - 0.5f;
            float   v = (0.5f + 0.5f * rr) * std::pow(1.01f - 4.0f * x * x, 20.0f * rr * rr * rr);
            uint8_t b = (uint8_t)(std::fmin(v, 1.0f) * 255.0f);
            for (int k = 0; k < 4; ++k)
                px[(r * 16 + c) * 4 + k] = b;
        }
    GLuint t = makeTexture(16, 4, px.data());
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    return t;
}

// _Encode, rebuilt from the generator at 0x4b94c: 4096 x 1, x = i * 128 / 4095,
// lo = 255 frac(x) / 4, hi = 255 floor(x) / 64 (clamped), texel = (lo, hi, lo, hi) after the sampler's remap.
// Nearest, clamp. LinesController decodes 0.5 hi + lo / 32, which is I up to I = 0.5.
inline GLuint makeEncodeTexture()
{
    std::vector<uint8_t> px(4096 * 4);
    for (int i = 0; i < 4096; ++i)
    {
        float x = i * 128.0f / 4095.0f, ip = std::floor(x), fr = x - ip;
        int   lo      = (int)std::fmin(std::fmax(fr * 0.25f * 255.0f, 0.0f), 255.0f);
        int   hi      = (int)std::fmin(std::fmax(ip * 0.015625f * 255.0f, 0.0f), 255.0f);
        px[i * 4 + 0] = (uint8_t)lo, px[i * 4 + 1] = (uint8_t)hi, px[i * 4 + 2] = (uint8_t)lo,
                   px[i * 4 + 3] = (uint8_t)hi;
    }
    GLuint t = makeTexture(4096, 1, px.data());
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    return t;
}

inline void loadParams(const Qrc &qrc, Params &p, const std::string &line1 = "")
{
    auto get = [](const std::map<std::string, float> &m, const char *k, float &out)
    {
        auto it = m.find(k);
        if (it != m.end())
            out = it->second;
    };
    auto line = [&](const char *file, LineParams &l)
    {
        auto m = qrc.mnu(file);
        get(m, "BRIGHTNESS", l.brightness);
        get(m, "FRESNEL", l.fresnel);
        get(m, "FALLOFF", l.falloff);
        get(m, "MIPMAP BIAS", l.mipBias);
        get(m, "SPACING", l.spacing);
        get(m, "THINNESS", l.thinness);
        get(m, "TIMESTEP", l.timestep);
        get(m, "ANG ROT", l.angRot);
        get(m, "FFD PARAM 1", l.param1);
        get(m, "PERTURBATION", l.perturbation);
        get(m, "LENGTH", l.length);
        get(m, "DAMPING", l.damping);
        get(m, "TENSION", l.tension);
        const char *ax[3] = {"X", "Y", "Z"};
        for (int i = 0; i < 3; ++i)
        {
            get(m, ("POS " + std::string(ax[i])).c_str(), l.pos[i]);
            get(m, ("ANG " + std::string(ax[i])).c_str(), l.ang[i]);
            get(m, ("FFD SCALE1 " + std::string(ax[i])).c_str(), l.s1[i]);
            get(m, ("FFD SCALE2 " + std::string(ax[i])).c_str(), l.s2[i]);
            get(m, ("FFD OFFSET " + std::string(ax[i])).c_str(), l.off[i]);
            get(m, ("END " + std::string(ax[i])).c_str(), l.end[i]);
        }
        float sh = (float)l.shader;
        get(m, "SHADER", sh);
        l.shader = (int)sh;
    };
    line("override/day/LINE1.mnu", p.day);
    line("override/night/LINE1.mnu", p.night);
    p.yoake = p.day, p.higure = p.day, p.coldboot1 = p.day, p.coldboot2 = p.day;
    line("override/yoake/LINE1.mnu", p.yoake);
    line("override/higure/LINE1.mnu", p.higure);
    line("override/coldboot1/LINE1.mnu", p.coldboot1);
    line("override/coldboot2/LINE1.mnu", p.coldboot2);
    if (!line1.empty()) // debug: pin every mode to one override (the capture's constants identify higure)
    {
        line(("override/" + line1 + "/LINE1.mnu").c_str(), p.day);
        p.night = p.yoake = p.higure = p.day;
    }

    auto bg = qrc.mnu("override/day/BACKGROUND.mnu");
    get(bg, "FOVY", p.fovy);
    const char *ch[3] = {"RED", "GREEN", "BLUE"};
    for (int i = 0; i < 4; ++i)
        for (int c = 0; c < 3; ++c)
        {
            std::string k = std::to_string(i + 1) + " " + ch[c];
            get(bg, k.c_str(), p.col[i][c]);
        }
    get(bg, "NIGHT BLEND", p.nightBlend);
    get(bg, "NIGHT2DAY BEGIN", p.n2dBegin);
    get(bg, "NIGHT2DAY END", p.n2dEnd);
    get(bg, "DAY2NIGHT BEGIN", p.d2nBegin);
    get(bg, "DAY2NIGHT END", p.d2nEnd);
    get(bg, "DAYSPREAD", p.daySpread);
    get(bg, "NIGHT WHIT BIAS", p.nightWhiteBias);
    float cs = (float)p.colourShader;
    get(bg, "COLOUR SHADER", cs);
    p.colourShader = (int)cs;

    auto hdr = qrc.mnu("HDR.mnu");
    get(hdr, "EXPOSURE", p.exposure);
    p.exposureDay = p.exposureNight = p.exposure;
    {
        const char *modes[4] = {"night", "yoake", "day", "higure"};
        for (int i = 0; i < 4; ++i)
        {
            p.modeExposure[i] = p.exposure;
            get(qrc.mnu(std::string("override/") + (line1.empty() ? modes[i] : line1.c_str()) + "/HDR.mnu"), "EXPOSURE",
                p.modeExposure[i]);
        }
    }
    {
        const char *modes[6] = {"night", "yoake", "day", "higure", "coldboot1", "coldboot2"};
        const char *ch[3]    = {"RED", "GREEN", "BLUE"};
        for (int i = 0; i < 6; ++i)
        {
            std::string   dir = std::string("override/") + (line1.empty() || i >= 4 ? modes[i] : line1.c_str());
            Params::Look &k   = p.look[i];
            k.exposure = p.exposure, k.glareLevel = p.glareLevel, k.glareThresh = p.glareThresh;
            std::memcpy(k.col, p.col, sizeof k.col);
            auto h = qrc.mnu(dir + "/HDR.mnu");
            get(h, "EXPOSURE", k.exposure);
            get(h, "GLARE LEVEL", k.glareLevel);
            get(h, "GLARE THRESH", k.glareThresh);
            auto b = qrc.mnu(dir + "/BACKGROUND.mnu");
            for (int j = 0; j < 4; ++j)
                for (int c = 0; c < 3; ++c)
                    get(b, (std::to_string(j + 1) + " " + ch[c]).c_str(), k.col[j][c]);
        }
    }
    get(qrc.mnu("override/day/HDR.mnu"), "EXPOSURE", p.exposureDay);
    get(qrc.mnu("override/night/HDR.mnu"), "EXPOSURE", p.exposureNight);
    if (!line1.empty())
        get(qrc.mnu("override/" + line1 + "/HDR.mnu"), "EXPOSURE", p.exposureDay), p.exposureNight = p.exposureDay;
    get(hdr, "WHITE LEVEL", p.whiteLevel);
    get(hdr, "GLARE LEVEL", p.glareLevel);
    get(hdr, "GLARE THRESH", p.glareThresh);

    // PARTICLES.mnu per mode. Each override starts from the base file, then applies its own keys.
    {
        auto parts = [&](const char *file, ParticleParams &q)
        {
            auto m = qrc.mnu(file);
            get(m, "emit vel min", q.emitVelMin);
            get(m, "emit vel mul", q.emitVelMul);
            get(m, "emit vel var", q.emitVelVar);
            get(m, "emit cone angle", q.emitConeAngle);
            get(m, "emit neg prob", q.emitNegProb);
            get(m, "emit vel zscale", q.emitVelZScale);
            get(m, "emit per frame", q.emitPerFrame);
            get(m, "emit prob", q.emitProb);
            get(m, "aging speed", q.agingSpeed);
            get(m, "aging variance", q.agingVariance);
            get(m, "friction", q.friction);
            get(m, "spin time scale", q.spinTimeScale);
            get(m, "delta time", q.deltaTime);
            get(m, "gravity", q.gravity);
            get(m, "wind dir x", q.windDir[0]);
            get(m, "wind dir y", q.windDir[1]);
            get(m, "wind dir z", q.windDir[2]);
            get(m, "wind scale", q.windScale);
            get(m, "wind scale 10", q.windScale10);
            get(m, "brownian scale", q.brownianScale);
            get(m, "spot pos x", q.spotPos[0]);
            get(m, "spot pos y", q.spotPos[1]);
            get(m, "spot pos z", q.spotPos[2]);
            get(m, "spot attn x", q.spotAttn[0]);
            get(m, "spot attn y", q.spotAttn[1]);
            get(m, "spot attn z", q.spotAttn[2]);
            get(m, "specular power", q.specularPower);
            get(m, "specular coeff", q.specularCoeff);
            get(m, "lambert coeff", q.lambertCoeff);
            get(m, "exposure", q.exposure);
            get(m, "fresnel", q.fresnel);
            get(m, "color_control", q.colorControl);
            get(m, "iridescent exp", q.iridescentExp);
            get(m, "global alpha", q.globalAlpha);
            get(m, "size middle", q.sizeMiddle);
            get(m, "size near", q.sizeNear);
            get(m, "size far", q.sizeFar);
            get(m, "near focus", q.nearFocus);
            get(m, "near focus_dist", q.nearFocusDist);
            get(m, "near focus_pow", q.nearFocusPow);
            get(m, "near darkness", q.nearDarkness);
            get(m, "near fuzziness", q.nearFuzziness);
            get(m, "far focus", q.farFocus);
            get(m, "far focus_dist", q.farFocusDist);
            get(m, "far focus_pow", q.farFocusPow);
            get(m, "far darkness", q.farDarkness);
            get(m, "near align", q.nearAlign);
            get(m, "size align", q.sizeAlign);
            get(m, "glare", q.glare);
            get(m, "glare scale", q.glareScale);
            get(m, "glare p1", q.glareP1);
            get(m, "glare p2", q.glareP2);
        };
        const char *modes[6] = {"night", "yoake", "day", "higure", "coldboot1", "coldboot2"};
        for (int i = 0; i < 6; ++i)
        {
            parts("PARTICLES.mnu", p.part[i]); // base, then the mode override on top
            parts((std::string("override/") + (line1.empty() || i >= 4 ? modes[i] : line1.c_str()) + "/PARTICLES.mnu")
                      .c_str(),
                  p.part[i]);
        }
    }
}

// The XMB's mode schedule (custom_render_plugin 0x11600, table at 0x9c98c): keys (time of day, mode) =
// (0 night) (1:00 night) (5:00 yoake) (7:00 yoake) (11:00 day) (13:00 day) (17:00 higure) (19:00 higure)
// (23:00 night) (24:00 night); between two keys it blends from one mode to the next. Checked against four
// RSX captures: the blend weight is the smoothstep of the linear fraction (21:26 -> 0.660 night, captured 0.663).
// Modes: 0 night, 1 yoake, 2 day, 3 higure.
inline LineParams mixLine(const LineParams &D, const LineParams &N, float w)
{
    auto       lerp = [&](float a, float b) { return a + (b - a) * w; };
    LineParams L    = D;
    L.brightness = lerp(D.brightness, N.brightness), L.fresnel = lerp(D.fresnel, N.fresnel);
    L.mipBias = lerp(D.mipBias, N.mipBias), L.spacing = lerp(D.spacing, N.spacing);
    L.timestep = lerp(D.timestep, N.timestep), L.angRot = lerp(D.angRot, N.angRot);
    L.perturbation = lerp(D.perturbation, N.perturbation), L.length = lerp(D.length, N.length);
    L.param1 = lerp(D.param1, N.param1);
    for (int i = 0; i < 3; ++i)
    {
        L.pos[i] = lerp(D.pos[i], N.pos[i]), L.ang[i] = lerp(D.ang[i], N.ang[i]);
        L.s1[i] = lerp(D.s1[i], N.s1[i]), L.s2[i] = lerp(D.s2[i], N.s2[i]), L.off[i] = lerp(D.off[i], N.off[i]);
    }
    return L;
}

inline Params::Look mixLook(const Params::Look &A, const Params::Look &B, float w)
{
    auto         lerp = [&](float a, float b) { return a + (b - a) * w; };
    Params::Look k;
    k.exposure = lerp(A.exposure, B.exposure), k.glareLevel = lerp(A.glareLevel, B.glareLevel);
    k.glareThresh = lerp(A.glareThresh, B.glareThresh);
    for (int j = 0; j < 4; ++j)
        for (int c = 0; c < 3; ++c)
            k.col[j][c] = lerp(A.col[j][c], B.col[j][c]);
    return k;
}

inline float smoothRamp(float x)
{
    x = std::fmin(std::fmax(x, 0.0f), 1.0f);
    return x * x * (3.0f - 2.0f * x);
}

// ParticleParams is all floats; blend field-for-field. (static_assert guards that assumption.)
inline ParticleParams mixParticles(const ParticleParams &A, const ParticleParams &B, float w)
{
    static_assert(sizeof(ParticleParams) % sizeof(float) == 0, "ParticleParams must be all-float");
    ParticleParams out;
    const float   *a = reinterpret_cast<const float *>(&A), *b = reinterpret_cast<const float *>(&B);
    float         *o = reinterpret_cast<float *>(&out);
    for (size_t i = 0; i < sizeof(ParticleParams) / sizeof(float); ++i)
        o[i] = a[i] + (b[i] - a[i]) * w;
    return out;
}

struct ModeBlend
{
    int   a = 2, b = 2;
    float w = 0.0f;
};

inline ModeBlend modeBlend(float hour)
{
    static const float key[10]  = {0, 1, 5, 7, 11, 13, 17, 19, 23, 24};
    static const int   mode[10] = {0, 0, 1, 1, 2, 2, 3, 3, 0, 0};
    float              h        = std::fmod(std::fmod(hour, 24.0f) + 24.0f, 24.0f);
    for (int i = 1; i < 10; ++i)
        if (h < key[i] || i == 9)
        {
            float f = std::fmin(std::fmax((h - key[i - 1]) / (key[i] - key[i - 1]), 0.0f), 1.0f);
            return {mode[i - 1], mode[i], f * f * (3.0f - 2.0f * f)};
        }
    return {};
}

inline float smooth01(float a, float b, float x)
{
    if (b <= a)
        return x >= b ? 1.0f : 0.0f;
    float t = std::fmin(std::fmax((x - a) / (b - a), 0.0f), 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

// 0 = full day, 1 = full night. Ramps use the NIGHT2DAY / DAY2NIGHT hours from BACKGROUND.mnu.
inline float nightAmount(const Params &p, float hour)
{
    float night = hour < 12.0f ? 1.0f - smooth01(p.n2dBegin, p.n2dEnd, hour) : smooth01(p.d2nBegin, p.d2nEnd, hour);
    return night; // NIGHT BLEND's exact role is not known yet, so it is read but unused
}

inline int daysIn(int month, int year)
{
    static const int D[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    bool             leap  = (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
    return month == 2 && leap ? 29 : D[(month + 11) % 12];
}

// The XMB background: the firmware's own back_coloursN.fpo, translated to GLSL at load time.
// Its inputs are set the way custom_render_plugin.sprx sets them (see docs/REVERSE_ENGINEERING.md):
//   t           = time of day, 0..1
//   _DayTime    = 2400 * hermite(0, 1, DAYSPREAD, DAYSPREAD; t)      (COLOUR SHADER 0)
//   _NightTime  = 2400 * frac(t + 0.5)
//   _MonthTime  = 30 * (day - 1) / days in month; textures are this month and the next
//   _NightDayBlend = 1 + NIGHT BLEND * (smoothstep(NIGHT2DAY) * (1 - smoothstep(DAY2NIGHT)) - 1)
//   _NightBrightness = NIGHT WHIT BIAS
struct BackgroundShader
{
    GLuint                                  prog = 0;
    std::vector<float>                      consts;
    std::map<std::string, std::vector<int>> params;
    std::map<std::string, int>              samplers;
    GLint                                   locC        = -1;
    GLuint                                  tex[4]      = {}; // Tex1Day, Tex2Day, Tex1Night, Tex2Night
    int                                     loadedMonth = 0;

    bool init(const Qrc &qrc, int colourShader)
    {
        std::string                 name = "lib/moyou/back_colours" + std::to_string(colourShader) + ".fpo";
        const std::vector<uint8_t> *fpo  = qrc.get(name);
        RsxFragmentProgram          fp;
        std::string                 err;
        if (!fpo || !translateRsxFragmentProgram(*fpo, fp, err))
        {
            std::cerr << "background shader " << name << ": " << (fpo ? err : "not found") << std::endl;
            return false;
        }
        prog     = makeProgram(BACKGROUND_VS, fp.glsl);
        consts   = fp.constants;
        params   = fp.params;
        samplers = fp.samplers;
        locC     = glGetUniformLocation(prog, "uC");
        return true;
    }

    void set(const char *name, float v)
    {
        auto it = params.find(name);
        if (it != params.end())
            for (int slot : it->second)
                consts[slot * 4] = v;
    }

    // The two colours the background blends between (_MonthTime): normally this month and the next.
    void loadTextures(const Qrc &qrc, int month, int next)
    {
        if (month * 16 + next == loadedMonth)
            return;
        glDeleteTextures(4, tex);
        tex[0]      = loadMonthTexture(&qrc, month, false);
        tex[1]      = loadMonthTexture(&qrc, next, false);
        tex[2]      = loadMonthTexture(&qrc, month, true);
        tex[3]      = loadMonthTexture(&qrc, next, true);
        loadedMonth = month * 16 + next;
    }

    // Draws into the currently-bound framebuffer/viewport. uvLo..uvHi is the global desktop UV this
    // view covers, passed to the shader so a per-monitor render covers only its slice of the sky.
    // monthTime: the blend from the first colour to the second, 0..30 (the PS3 passes 30 * (day - 1) /
    // days in the month)
    void draw(const Params &p, float hour, float monthTime, float uvLo[2], float uvHi[2], float alpha = 1.0f)
    {
        float t = std::fmod(hour / 24.0f + 1.0f, 1.0f), k = p.daySpread;
        float hm = 3 * t * t - 2 * t * t * t + k * t * (1 - t) * (1 - 2 * t); // Hermite, tangents k
        float s1 = smooth01(p.n2dBegin / 24, p.n2dEnd / 24, t), s2 = smooth01(p.d2nBegin / 24, p.d2nEnd / 24, t);
        glUseProgram(prog);
        set("_DayTime", 2400.0f * (p.colourShader == 0 ? hm : t));
        set("_NightTime", 2400.0f * std::fmod(t + 0.5f, 1.0f));
        set("_MonthTime", monthTime);
        set("_NightDayBlend", 1.0f + p.nightBlend * (s1 * (1.0f - s2) - 1.0f));
        set("_NightBrightness", p.nightWhiteBias);
        set("_Alpha", alpha);
        glUniform2f(glGetUniformLocation(prog, "uUvLo"), uvLo[0], uvLo[1]);
        glUniform2f(glGetUniformLocation(prog, "uUvHi"), uvHi[0], uvHi[1]);
        glUniform4fv(locC, (GLsizei)(consts.size() / 4), consts.data());
        const char *names[4] = {"_MonthlyTex1Day", "_MonthlyTex2Day", "_MonthlyTex1Night", "_MonthlyTex2Night"};
        for (int i = 0; i < 4; ++i)
        {
            auto it   = samplers.find(names[i]);
            int  unit = it != samplers.end() ? it->second : i;
            glActiveTexture(GL_TEXTURE0 + unit);
            glBindTexture(GL_TEXTURE_2D, tex[i]);
            glUniform1i(glGetUniformLocation(prog, ("uTex" + std::to_string(unit)).c_str()), unit);
        }
        glActiveTexture(GL_TEXTURE0);
        glDrawArrays(GL_TRIANGLES, 0, 3);
    }
};

// ==========================================
// SCENE
// ==========================================

// Per-view render targets. One set per output (or one for the window). The glare bright-pass and
// blur run per target, so each view keeps its own; expect tiny glare differences at monitor seams.
struct ViewTargets
{
    Target                scene, bright, blurA, blurB, backT;
    std::array<float, 11> backKey{}; // what backT was drawn with; redrawn only when this changes
    MsTarget              sceneMS;   // only used when MSAA is on; resolved into `scene`
    Target                lines8;    // firmware shading: the wave's 8-bit encoded lines buffer
    MsTarget              lines8MS;

    ViewTargets()
    {
        lines8.fmt   = GL_RGBA8;
        lines8MS.fmt = GL_RGBA8;
    }
};

// Owns the cloth, the clock-derived parameters, and all GL resources. init() needs a current GL
// context. update() advances to a given instant once per frame; render() draws that instant into
// a RenderView. Both the GLFW window and the Wayland backend drive the same Scene.
class Scene
{
  public:
    Tuning tune;

    bool init(const std::string &qrcPath)
    {
        haveQrc = qrc.load(qrcPath);
        if (haveQrc)
        {
            loadParams(qrc, prm, tune.line1);
            std::cout << "loaded firmware resources from " << qrcPath << std::endl;
        }
        else
            std::cout << "ps3waves: firmware resource file not found at " << qrcPath << "\n"
                      << "  Running with rough built-in approximations of the wave colours and\n"
                      << "  parameters. For the real look, supply the PS3 firmware's lines.qrc\n"
                      << "  (in an RPCS3 install: dev_flash/vsh/resource/qgl/lines.qrc).\n"
                      << "  Point ps3waves at it with any one of:\n"
                      << "    --qrc /path/to/lines.qrc\n"
                      << "    qrc = /path/to/lines.qrc   (in the config file)\n"
                      << "    copy it to ~/.local/share/ps3waves/lines.qrc\n"
                      << "    or to firmware/lines.qrc next to the executable.\n"
                      << "  (make firmware QRC=/path/to/lines.qrc does the copy for you.)" << std::endl;

        const std::string head = "#version 330 core\n";
        waveProg               = makeProgram(head + WAVE_COMMON + WAVE_VS_TAIL, WAVE_FS);
        waveFwProg             = makeProgram(head + WAVE_COMMON + WAVE_FW_VS_TAIL, WAVE_FW_FS);
        waveBakedProg          = makeProgram(head + WAVE_COMMON + WAVE_FW_VS_BAKED, WAVE_FW_FS);
        bakeProg               = makeProgram(FULLSCREEN_VS, head + WAVE_COMMON + WAVE_BAKE_FS);
        if (const char *cm = std::getenv("PS3W_CAPMESH"))
            loadCaptureMesh(cm);
        decodeProg = makeProgram(FULLSCREEN_VS, LINES_DECODE_FS);
        partProg   = makeProgram(head + WAVE_COMMON + PARTICLE_VS_TAIL, PARTICLE_FS);
        if (haveQrc)
            sparkles.init(qrc);
        if (const char *cp = std::getenv("PS3W_CAPPARTS"))
            loadCaptureParticles(cp);
        // PS3W_CAPPOS: same file, but only its particle positions (the settings drive the shaders,
        // so I can diff settings-driven constants against the capture's on identical particles).
        if (const char *cp = std::getenv("PS3W_CAPPOS"))
            loadCapturePositions(cp);
        brtProg  = makeProgram(FULLSCREEN_VS, BRIGHT_FS);
        blurProg = makeProgram(FULLSCREEN_VS, BLUR_FS);
        compProg = makeProgram(FULLSCREEN_VS, COMPOSITE_FS);

        src        = haveQrc ? &qrc : nullptr;
        texDay     = loadMonthTexture(src, 1, false); // real month set in update()
        texNight   = loadMonthTexture(src, 1, true);
        texFres    = loadFresnelLUT(src, prm.day.shader);
        texStripes = makeStripesTexture();
        texEncode  = makeEncodeTexture();
        fwBack     = haveQrc && backShader.init(qrc, prm.colourShader);
        if (tune.backExposure < 0.0f)
            tune.backExposure = fwBack ? 1.0f : 0.75f;
        loadedMonth = 0;

        buildMesh();
        buildParticles();

        glGenTextures(1, &clothTex);
        glBindTexture(GL_TEXTURE_2D, clothTex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, Cloth::N, Cloth::N, 0, GL_RGBA, GL_FLOAT, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);

        setClothParams(prm.day);
        cloth.reset();
        cloth.warmUp(scene_cfg::CLOTH_WARMUP);
        clothSteps = 0;
        // Seed the continuous lattice clock to the (wrapped) cloth clock after warm-up, so the first
        // frame matches the authentic path exactly; it then diverges only at the cloth clock's wrap.
        latTime = cloth.time;

        glEnable(GL_PROGRAM_POINT_SIZE);
        glDisable(GL_DEPTH_TEST);
        return true;
    }

    bool firmwareBackground() const
    {
        return fwBack;
    }

    // Advance to the instant (month, day, hour, year) at wall-clock time t seconds. Steps the cloth
    // the right number of fixed-rate steps, reloads month textures on change, and blends the
    // day/night LINE1 parameters. Call once per frame, before render().
    // The colour of the day for --colour daily: the PS3's twelve month palettes (less the skipped ones) dealt
    // like a shuffled deck, so each comes up once before any repeats. The deck is two fixed halves (every other
    // palette), each reshuffled every time round, so a colour stays away for at least about half a deck. The
    // shuffle is seeded by the date, so a date always gives the same colour.
    static int dailyColour(int year, int month, int day, unsigned skip)
    {
        std::vector<int> half[2];
        int              n = 0;
        for (int m = 1; m <= 12; ++m)
            if (!(skip >> m & 1))
                half[n++ % 2].push_back(m);
        if (n == 0)
            return month;
        std::tm tm{};
        tm.tm_year = year - 1900, tm.tm_mon = month - 1, tm.tm_mday = day; // timegm normalises day + 1
        const long        date   = (long)(timegm(&tm) / 86400);
        const size_t      at     = (size_t)(date % n);
        const bool        second = at >= half[0].size();
        std::vector<int> &h      = half[second];
        std::mt19937      rng((uint32_t)(date / n * 2 + second));
        for (size_t i = h.size() - 1; i > 0; --i) // not std::shuffle: its order differs between libraries
            std::swap(h[i], h[rng() % (i + 1)]);
        return h[second ? at - half[0].size() : at];
    }

    // --colour daily-gradient: the blend time (0..30, as _MonthTime) at an hour of the day. The firmware
    // shader blends by height: at screen height y (0 bottom, 1 top) the second palette's weight is
    // 0.5 - 0.5 tanh(k (1 + y - time / 10)), k = 0.1 + (time - 15)^2 * 2 / 45. The two ends of the screen
    // differ most near time = 10 (about half the second palette at the bottom, almost none at the top), so
    // that is held all day. The hour either side of midnight runs the rest of the blend, 10 -> 30 and then
    // 0 -> 10 with the next day's pair, whose first palette is this day's second: no jump at midnight.
    static float dailyGradientTime(float hour)
    {
        const float HOLD = 10.0f, FADE_H = 1.0f;
        float       in = smooth(0.0f, FADE_H, hour), out = smooth(24.0f - FADE_H, 24.0f, hour);
        return HOLD * in + (30.0f - HOLD) * out;
    }

    void update(int month, int day, float hour, int year, float t)
    {
        // Theme colour. The background blends from one month palette (colA) to a second (colB) by colT:
        //  original: this month -> the next palette not skipped, across the month (as the PS3 does). Skipped
        //            months lengthen the blend: with 10 and 11 skipped, September -> December runs over all
        //            three months;
        //  daily:    today's palette -> tomorrow's, across the day (seamless at midnight);
        //            daily-gradient holds the two-colour part of that blend all day (dailyGradientTime);
        //  1-12:     that palette alone.
        {
            auto  skipped = [&](int m) { return (tune.colourSkip >> m & 1) != 0; };
            int   a = month, b = month;
            float mt = 30.0f * (float)(day - 1) / (float)daysIn(month, year);
            if (tune.colour == -1)
            {
                a  = dailyColour(year, month, day, tune.colourSkip);
                b  = dailyColour(year, month, day + 1, tune.colourSkip);
                mt = 30.0f * std::fmin(std::fmax(hour, 0.0f), 24.0f) / 24.0f;
            }
            else if (tune.colour >= 1 && tune.colour <= 12)
                a = b = tune.colour, mt = 0.0f;
            else
            {
                int before = 0, y = year; // days from the start of palette a's month to this one
                for (int k = 0; k < 12 && skipped(a); ++k)
                {
                    a = (a + 10) % 12 + 1; // previous palette
                    y -= a == 12;
                    before += daysIn(a, y);
                }
                int span = daysIn(a, y); // days from there to the start of palette b's month
                b        = a % 12 + 1;
                for (int k = 0; k < 12 && skipped(b); ++k)
                {
                    y += b == 1;
                    span += daysIn(b, y);
                    b = b % 12 + 1;
                }
                if (skipped(a))
                    a = b = month; // every month is skipped
                else
                    mt = 30.0f * (float)(before + day - 1) / (float)span;
            }
            if (tune.colour == -1 && tune.colourFlat)
                b = a, mt = 0.0f;
            else if (tune.colour == -1 && tune.colourGradient && tune.colourBlend < 0.0f)
                mt = dailyGradientTime(hour);
            else if (tune.colourBlend >= 0.0f && !(tune.colour >= 1 && tune.colour <= 12))
                mt = 30.0f * std::fmin(tune.colourBlend, 1.0f);
            month = a, colB = b, colT = mt;
        }
        curMonth = month;
        curDay   = day;
        curYear  = year;
        curHour  = hour;
        curT     = t;
        night    = nightAmount(prm, hour);

        if (month != loadedMonth)
        {
            glDeleteTextures(1, &texDay);
            glDeleteTextures(1, &texNight);
            texDay      = loadMonthTexture(src, month, false);
            texNight    = loadMonthTexture(src, month, true);
            loadedMonth = month;
        }

        // Blend every LINE1 parameter between the two modes the schedule is between (night/yoake/day/higure).
        const ModeBlend   mb       = modeBlend(hour);
        const LineParams *modes[4] = {&prm.night, &prm.yoake, &prm.day, &prm.higure};
        L                          = mixLine(*modes[mb.a], *modes[mb.b], mb.w);
        curLook                    = mixLook(prm.look[mb.a], prm.look[mb.b], mb.w);
        curPart                    = mixParticles(prm.part[mb.a], prm.part[mb.b], mb.w);
        // Cold boot (custom_render_plugin 0x11120): coldboot1 at once, blend to coldboot2 over 3 s; when the boot
        // screen finishes (page_coldboot event, 0x15b28) the clock schedule takes over with a 1 s blend. Timing from
        // an RPCS3 boot recording: coldboot2 starts 1.6 s after first light, the hand-over 6.0 s after it.
        bootBack = 1.0f;
        if (tune.boot && t < tune.bootHandover + 1.0f)
        {
            // Both blends are linear in the recording (brightness ramps evenly in and out).
            auto         lin = [](float x) { return std::fmin(std::fmax(x, 0.0f), 1.0f); };
            float        wc = lin((t - tune.bootHold) / 3.0f), wh = lin(t - tune.bootHandover);
            LineParams   cb   = mixLine(prm.coldboot1, prm.coldboot2, wc);
            Params::Look cl   = mixLook(prm.look[4], prm.look[5], wc);
            bootBack          = wh;
            L                 = mixLine(cb, L, wh);
            curLook           = mixLook(cl, curLook, wh);
            ParticleParams cp = mixParticles(prm.part[4], prm.part[5], wc);
            curPart           = mixParticles(cp, curPart, wh);
        }
        curExposure = curLook.exposure;
        setClothParams(L);
        double acc  = (double)t * tune.speed * CLOTH_HZ;
        long   want = (long)acc;
        for (; clothSteps < want; ++clothSteps)
        {
            cloth.step();
            // A monotonic copy of the cloth clock's increment. cloth.time itself wraps at 10 (the
            // firmware does this), which makes the lattice time T = 10*cloth.time snap back ~100
            // radians roughly every 14 minutes and the whole wave jump in one frame. latTime
            // advances by the same per-step amount but never wraps, so by default the lattice motion
            // is seamless (see waveT below and docs/REVERSE_ENGINEERING.md). --loop-snap restores the
            // authentic reset.
            latTime += cloth.timestep * 1e-4;
        }
        if (tune.shape)
        {
            // the accumulator's remainder is the interpolation fraction (this+716)
            cloth.renderCopy((float)(acc - (double)want), L.param1, true, clothOut);
            glBindTexture(GL_TEXTURE_2D, clothTex);
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, Cloth::N, Cloth::N, GL_RGBA, GL_FLOAT, clothOut.data());
        }
        else
        {
            glBindTexture(GL_TEXTURE_2D, clothTex);
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, Cloth::N, Cloth::N, GL_RGBA, GL_FLOAT, cloth.P.data());
        }

        axisAngle(L.ang, L.angRot * tune.angSign, rot);
        // Lattice time (0x4c4e4): 10 x the cloth's clock, which advances TIMESTEP * 1e-4 per step.
        // Rendered between the last two steps (renderCopy's fraction), so on displays faster than 60 Hz
        // the lattice moves smoothly too instead of in 1/60 s steps.
        //
        // The clock we scale by 10 is latTime (monotonic) by default, or cloth.time (wraps at 10, like
        // the firmware) when --loop-snap is set. The two agree within each ~14 min cycle; they differ
        // only at the cloth clock's wrap, where cloth.time resets to 0 and the wave visibly snaps. See
        // docs/REVERSE_ENGINEERING.md ("Continuous lattice time").
        stepFrac        = (float)(acc - (double)want);
        double latClock = tune.loopSnap ? (double)cloth.time : latTime;
        waveT           = (float)((latClock - (1.0 - stepFrac) * cloth.timestep * 1e-4) * 10.0) + tune.timeOffset;
        ++frameNo; // the baked sheet (bakeSheet) is redone once per update
        sampleSheet(
            reinterpret_cast<const float *>(tune.shape ? (const void *)clothOut.data() : (const void *)cloth.P.data()));

        // Particle simulation (tune.sparkles = 1). Skipped during capture replay (PS3W_CAPPARTS /
        // PS3W_CAPPOS set their own buffers).
        if (tune.sparkles && sparkles.ok && capParts.empty() && simParts.empty())
        {
            ParticleSim::Settings ps = particleSettings();
            // a cold boot starts with no sparkles, like the PS3, and the start-up modes burst them out
            if (!psim.warmed && tune.boot)
                psim.warmed = true;
            if (!psim.warmed)
            {
                // ~ one particle lifetime, to reach steady state. Births follow the wave as it moved
                // over that time (lattice time runs 10 * TIMESTEP * 1e-4 per 60 Hz step); the cloth
                // net itself is held at its current state.
                const int   W  = 400;
                const float T1 = waveT, dT = 10.0f * L.timestep * 1e-4f * tune.speed;
                for (int k = 0; k < W; ++k)
                {
                    if (k % 8 == 0 && ps.sheet)
                    {
                        waveT = T1 - dT * (W - k);
                        sampleSheet(reinterpret_cast<const float *>(tune.shape ? (const void *)clothOut.data()
                                                                               : (const void *)cloth.P.data()));
                    }
                    psim.step(ps);
                }
                waveT = T1;
                sampleSheet(reinterpret_cast<const float *>(tune.shape ? (const void *)clothOut.data()
                                                                       : (const void *)cloth.P.data()));
                psim.warmed = true;
                psimSteps   = (long)((double)t * tune.speed * CLOTH_HZ);
            }
            else
            {
                // the SPU job runs once per 60 Hz frame: step on that clock, whatever the display rate
                // (at most 10 steps of catch-up, e.g. after the wallpaper was hidden)
                long want = (long)((double)t * tune.speed * CLOTH_HZ);
                if (psimSteps < 0 || want - psimSteps > 10)
                    psimSteps = want - 1;
                for (; psimSteps < want; ++psimSteps)
                    psim.step(ps);
            }
            if (const char *df = std::getenv("PS3W_SIM_DUMP"))
            {
                // rewritten every frame, so it holds the last frame (with PS3W_RUNUP, the shot's)
                {
                    FILE *f = std::fopen(df, "w");
                    if (f)
                    {
                        std::fprintf(f, "n %d\n", (int)psim.live.size());
                        for (auto &p : psim.live)
                            std::fprintf(f, "%g %g %g %g %g %g %g %g\n", p.world[0], p.world[1], p.world[2], p.fade,
                                         p.quat[0], p.quat[1], p.quat[2], p.quat[3]);
                        std::fprintf(f, "sheet %d\n", SHEET_G);
                        for (size_t k = 0; k < sheetPts.size(); k += 3)
                            std::fprintf(f, "%g %g %g\n", sheetPts[k], sheetPts[k + 1], sheetPts[k + 2]);
                        std::fclose(f);
                    }
                }
            }
            if (std::getenv("PS3W_SIM_DEBUG"))
            {
                static int frame = 0;
                if (frame++ % 60 == 0)
                {
                    double mx[3] = {0, 0, 0}, sx[3] = {0, 0, 0}, mf = 0;
                    int    nf = 0, n = (int)psim.live.size();
                    for (auto &p : psim.live)
                    {
                        for (int k = 0; k < 3; ++k)
                            mx[k] += p.pos[k];
                        mf += p.fade;
                        if (p.fade < 0.99f)
                            ++nf;
                    }
                    for (int k = 0; k < 3; ++k)
                        mx[k] /= std::max(1, n);
                    for (auto &p : psim.live)
                        for (int k = 0; k < 3; ++k)
                            sx[k] += (p.pos[k] - mx[k]) * (p.pos[k] - mx[k]);
                    std::fprintf(stderr, "SIM n=%d mean(%.2f %.2f %.2f) std(%.2f %.2f %.2f) fade=%.3f frac<0.99=%.3f\n",
                                 n, mx[0], mx[1], mx[2], std::sqrt(sx[0] / std::max(1, n)),
                                 std::sqrt(sx[1] / std::max(1, n)), std::sqrt(sx[2] / std::max(1, n)),
                                 mf / std::max(1, n), (float)nf / std::max(1, n));
                }
            }
        }
    }

    // Build the particle simulation's per-frame settings from the blended PARTICLES.mnu (curPart) and
    // the wave's view-space placement. The emission slab is anchored to the wave: centred near the
    // wave's POS, its long axis along the wave (rot * x) and its thin axes across (y) and in depth
    // (z); half-extents chosen to reproduce the captured slab (x +-10, y/z std ~0.9). See
    // .work/SPARKLES_SIM_NOTES.md.
    ParticleSim::Settings particleSettings() const
    {
        const ParticleParams &q = curPart;
        ParticleSim::Settings s;
        s.emitPerFrame = q.emitPerFrame, s.emitProb = q.emitProb;
        s.emitVelMin = q.emitVelMin, s.emitVelMul = q.emitVelMul, s.emitVelVar = q.emitVelVar;
        // the cold-boot modes raise emit vel mul (0.19 -> 3.75); scale that excess (start-up burst)
        s.emitVelMul    = 0.19f + std::max(0.0f, q.emitVelMul - 0.19f) * tune.bootVelK;
        s.emitConeAngle = q.emitConeAngle, s.emitNegProb = q.emitNegProb, s.emitVelZScale = q.emitVelZScale;
        s.agingSpeed = q.agingSpeed, s.agingVariance = q.agingVariance, s.friction = q.friction;
        s.spinTimeScale = q.spinTimeScale, s.deltaTime = q.deltaTime, s.gravity = q.gravity;
        s.wind[0] = q.windDir[0], s.wind[1] = q.windDir[1], s.wind[2] = q.windDir[2];
        s.windScale = q.windScale, s.brownianScale = q.brownianScale;
        // Wave basis in view space = columns of the column-major 3x3 rot (rot*x, rot*y, rot*z).
        float wx[3] = {rot[0], rot[1], rot[2]};
        float wy[3] = {rot[3], rot[4], rot[5]};
        float wz[3] = {rot[6], rot[7], rot[8]};
        // Slab centre: the wave anchor POS sits at its free end (~ view x -8.2); the particle cloud
        // fills the wave body, centred ~5.4 along +x and ~1.3 up from there (captures: centre ~
        // (-2.8, 0.17, -6.35), std x ~5.5, y/z ~0.9). Anchor the centre to POS + a fixed along-wave
        // and up offset so it tracks the wave, and align the long axis to the wave's x direction so
        // the slab tilts with it (captured corr(x,z) ~ -0.45).
        float along = 6.6f, up = 1.26f;
        for (int i = 0; i < 3; ++i)
            s.centre[i] = L.pos[i] + wx[i] * along + (i == 1 ? up : 0.0f);
        // Long axis along the wave, half-extent 10.6 (with the linear gradient this gives std ~5.5 and
        // the -10 pile-up at the LifeBounds edge). Thin axes in world y and z: 0.5*(u+u) has std ~0.41,
        // so axis 2.2 gives std ~0.9.
        for (int i = 0; i < 3; ++i)
        {
            s.axX[i] = wx[i] * 12.0f;
            s.axY[i] = wy[i] * 1.95f;
            s.axZ[i] = wz[i] * 1.95f;
        }
        // The captured slab is tilted (corr(x,y) ~ -0.49, corr(x,z) ~ -0.37): the wave's body droops
        // and recedes toward +x. Reproduce it by skewing the slab's y and z linearly along its x axis.
        s.tiltXY = -0.45f;
        s.tiltXZ = -0.35f;
        for (int i = 0; i < 3; ++i)
            s.emitNormal[i] = wy[i]; // cone axis: across the wave
        if (tune.sparkEmit == 1 && !sheetPts.empty())
        {
            s.sheet  = sheetPts.data();
            s.sheetG = SHEET_G;
            if (tune.extend > 0.0f)
            {
                // wide desktops: emit along the extended sheet with a density that falls off naturally
                // then holds flat past the outer panel's edge (sheetWcdf), and let sparkles live across
                // the whole extended wave.
                const_cast<Scene *>(this)->extendSheet();
                s.sheet     = sheetExt.data();
                s.sheetGa   = sheetExtGa;
                s.sheetWcdf = sheetExtWcdf.data();
                float k     = (float)(sheetExtGa - 1) / (SHEET_G - 1);
                s.emitPerFrame *= k;
                s.maxParticles = (int)(s.maxParticles * k);
                // Bound x to the extended wave's own x span (plus a little slack for drift), not infinity,
                // so far out-of-focus blobs do not pile up past the ribbon on the widest panel.
                float xmax = sheetExtXmax, xmin = sheetExtXcdf.back(), m = 0.2f * (xmax - xmin) + 3.0f;
                s.lifeMin[0] = xmin - m, s.lifeMax[0] = xmax + m;
            }
        }
        return s;
    }

    // Build a symmetric wave-camera projection for a view of the given pixel size. This is the
    // single-monitor / window camera; multi-monitor spanning builds off-axis frusta instead.
    Mat4 windowProjection(int w, int h) const
    {
        return withEyeBack(perspective(scene_cfg::WAVE_FOVY, (float)w / h, 0.1f, 1000.0f));
    }

    static float tanHalfFovY()
    {
        return std::tan(scene_cfg::WAVE_FOVY * 0.5f * (float)M_PI / 180.0f);
    }

    // Render the current instant into one view. Loads this view's background target, draws the
    // lines layer (wave + sparkles) into an HDR buffer, builds glare, and composites to view.dstFbo.
    void render(const RenderView &view, ViewTargets &t)
    {
        const int  fw = view.vpW, fh = view.vpH;
        const int  S = std::max(1, tune.ssaa), sw = fw * S, sh = fh * S;
        const bool ms = tune.msaa > 1;

        // Resize this view's render targets to the (super-sampled) viewport.
        const bool fwShade = tune.fwShade && !std::getenv("PS3W_MASK");
        // Old hash-driven point approximation (--sparkles 0), drawn into the lines layer.
        const bool oldPoints = !tune.sparkles && capParts.empty() && simParts.empty();
        const bool direct    = fwShade && !oldPoints;
        if (!direct)
        {
            t.scene.resize(sw, sh);
            if (ms)
                t.sceneMS.resize(sw, sh, tune.msaa);
        }
        if (fwShade)
        {
            t.lines8.resize(sw, sh);
            if (ms)
                t.lines8MS.resize(sw, sh, tune.msaa);
        }

        if (fwBack)
        {
            // The background is a smooth gradient: rendered at quarter resolution and filtered up it differs
            // by at most one 8-bit level, at a quarter of the cost of the firmware shader.
            // Its inputs change about once a second (the clock), so it is kept until one of them does.
            const std::array<float, 11> key = {(float)fw,       (float)fh,   view.uv0x, view.uv0y, view.uv1x, view.uv1y,
                                               (float)curMonth, (float)colB, colT,      curHour,   bootBack};
            if (key != t.backKey)
            {
                t.backKey = key;
                t.backT.resize(std::max(1, fw / 4), std::max(1, fh / 4));
                t.backT.bind();
                glBindVertexArray(emptyVAO);
                backShader.loadTextures(qrc, curMonth, colB);
                float lo[2] = {view.uv0x, view.uv0y}, hi[2] = {view.uv1x, view.uv1y};
                // During a cold boot the PS3 shows the background at 10:00 (0x11120 passes hour 10 to 0x10900) and
                // cross-fades to the real time at the hand-over (_Alpha = the 1 s blend weight).
                if (bootBack < 1.0f)
                {
                    backShader.draw(prm, 10.0f, colT, lo, hi);
                    glEnable(GL_BLEND);
                    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
                }
                if (bootBack > 0.0f)
                    backShader.draw(prm, curHour, colT, lo, hi, bootBack);
                glDisable(GL_BLEND);
            }
        }

        // Glare buffers (bright pass + two blur ping-pong targets), quarter resolution.
        t.bright.resize(std::max(1, fw / 4), std::max(1, fh / 4));
        t.blurA.resize(t.bright.w, t.bright.h);
        t.blurB.resize(t.bright.w, t.bright.h);

        auto setWave = [&](GLuint prog)
        {
            glUniform1f(glGetUniformLocation(prog, "uT"), waveT);
            glActiveTexture(GL_TEXTURE1);
            glBindTexture(GL_TEXTURE_2D, clothTex);
            glUniform1i(glGetUniformLocation(prog, "uCloth"), 1);
            glActiveTexture(GL_TEXTURE0);
            glUniform1f(glGetUniformLocation(prog, "uShiftY"), tune.shiftY);
            glUniformMatrix4fv(glGetUniformLocation(prog, "uProj"), 1, GL_FALSE, view.proj);
            glUniformMatrix3fv(glGetUniformLocation(prog, "uRot"), 1, GL_FALSE, rot);
            glUniform3fv(glGetUniformLocation(prog, "uPos"), 1, L.pos);
            glUniform3fv(glGetUniformLocation(prog, "uS1"), 1, L.s1);
            glUniform1f(glGetUniformLocation(prog, "uBendX"), (float)tune.bendX);
            glUniform1f(glGetUniformLocation(prog, "uExt"), std::max(0.0f, tune.extend));
            glUniform1f(glGetUniformLocation(prog, "uLatShift"), tune.latShift);
            glUniform1f(glGetUniformLocation(prog, "uAddOff"), tune.addOff);
            glUniform3fv(glGetUniformLocation(prog, "uS2"), 1, L.s2);
            glUniform3fv(glGetUniformLocation(prog, "uOff"), 1, L.off);
        };

        // --- firmware shading: the wave into the 8-bit encoded lines buffer, then decoded ---
        if (fwShade)
        {
            if (ms)
                t.lines8MS.bind();
            else
                t.lines8.bind();
            glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
            glClear(GL_COLOR_BUFFER_BIT);
            glEnable(GL_BLEND);
            glBlendFunc(GL_ONE, GL_ONE); // ONE, ONE, add (blend state from the capture); saturates in 8 bits
            const bool baked = bakeProg && waveBakedProg && !capProg;
            if (baked)
                bakeSheet(setWave);
            const GLuint fwProg = baked ? waveBakedProg : waveFwProg;
            if (ms)
                t.lines8MS.bind();
            else
                t.lines8.bind();
            glUseProgram(fwProg);
            setWave(fwProg);
            if (baked)
            {
                for (int k = 0; k < 5; ++k)
                {
                    glActiveTexture(GL_TEXTURE5 + k);
                    glBindTexture(GL_TEXTURE_2D, bakeTex[k]);
                    glUniform1i(glGetUniformLocation(fwProg, ("uB" + std::to_string(k)).c_str()), 5 + k);
                }
                glActiveTexture(GL_TEXTURE0);
                glUniform1i(glGetUniformLocation(fwProg, "uSegS"), meshSegS);
                glUniform1i(glGetUniformLocation(fwProg, "uSegW"), scene_cfg::SEG_W);
            }
            Mat4 shadeProj = withEyeBack(perspective(scene_cfg::WAVE_FOVY, 16.0f / 9.0f, 0.1f, 1000.0f));
            // per-monitor shading camera: moved sideways to this view's centre (0 for one window)
            // (the wave's shading camera moves per vertex instead: see WAVE_FW_VS_TAIL)
            glUniformMatrix4fv(glGetUniformLocation(fwProg, "uShadeProj"), 1, GL_FALSE, shadeProj.m);
            GLuint      fwTex[3]  = {texStripes, texFres, texEncode};
            const char *fwName[3] = {"uStripes", "uFresLUT", "uEncode"};
            for (int i = 0; i < 3; ++i)
            {
                glActiveTexture(GL_TEXTURE2 + i);
                glBindTexture(GL_TEXTURE_2D, fwTex[i]);
                glUniform1i(glGetUniformLocation(fwProg, fwName[i]), 2 + i);
            }
            glActiveTexture(GL_TEXTURE0);
            glUniform1f(glGetUniformLocation(fwProg, "uBrightnessP"), L.brightness);
            glUniform1f(glGetUniformLocation(fwProg, "uFresnelP"), L.fresnel);
            glUniform1f(glGetUniformLocation(fwProg, "uMipBias"), L.mipBias);
            glUniform1f(glGetUniformLocation(fwProg, "uSpacing"), L.spacing);
            glUniform1f(glGetUniformLocation(fwProg, "uThinness"), L.thinness);
            if (capProg)
            {
                // replay: the captured mesh and the captured draw constants (PS3W_CAPPARAMS=fres,bright,mip,spacing,thin)
                float cp[5] = {L.fresnel, L.brightness, L.mipBias, L.spacing, L.thinness};
                if (const char *e = std::getenv("PS3W_CAPPARAMS"))
                    std::sscanf(e, "%f,%f,%f,%f,%f", &cp[0], &cp[1], &cp[2], &cp[3], &cp[4]);
                glUseProgram(capProg);
                glUniform1f(glGetUniformLocation(capProg, "uFresnelP"), cp[0]);
                glUniform1f(glGetUniformLocation(capProg, "uBrightnessP"), cp[1]);
                glUniform1f(glGetUniformLocation(capProg, "uMipBias"), cp[2]);
                glUniform1f(glGetUniformLocation(capProg, "uSpacing"), cp[3]);
                glUniform1f(glGetUniformLocation(capProg, "uThinness"), cp[4]);
                for (int i = 0; i < 3; ++i)
                    glUniform1i(glGetUniformLocation(capProg, fwName[i]), 2 + i);
                glBindVertexArray(capVAO);
                glEnable(GL_PRIMITIVE_RESTART);
                glPrimitiveRestartIndex(0xffffffffu);
                glDrawElements(GL_TRIANGLE_STRIP, capIdx, GL_UNSIGNED_INT, nullptr);
                glDisable(GL_PRIMITIVE_RESTART);
            }
            else
            {
                glBindVertexArray(waveVAO);
                glDrawArrays(GL_TRIANGLE_STRIP, 0, (GLsizei)(meshVerts));
            }
            glDisable(GL_BLEND);
            if (ms)
            {
                glBindFramebuffer(GL_READ_FRAMEBUFFER, t.lines8MS.fbo);
                glBindFramebuffer(GL_DRAW_FRAMEBUFFER, t.lines8.fbo);
                glBlitFramebuffer(0, 0, sw, sh, 0, 0, sw, sh, GL_COLOR_BUFFER_BIT, GL_NEAREST);
            }
        }

        // --- lines layer (wave + sparkles) into an HDR buffer ---
        // With firmware shading the only thing this layer would hold is the decoded wave, so the glare and
        // composite passes read the 8-bit buffer directly and the HDR buffer is skipped.
        if (!direct)
        {
            if (ms)
                t.sceneMS.bind();
            else
                t.scene.bind();
            glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
            glClear(GL_COLOR_BUFFER_BIT);
            if (fwShade)
            {
                glBindVertexArray(emptyVAO);
                glUseProgram(decodeProg);
                glActiveTexture(GL_TEXTURE0);
                glBindTexture(GL_TEXTURE_2D, t.lines8.tex);
                glUniform1i(glGetUniformLocation(decodeProg, "uLines8"), 0);
                glDrawArrays(GL_TRIANGLES, 0, 3);
            }
            glEnable(GL_BLEND);
            glBlendFunc(GL_ONE, GL_ONE); // light is additive

            if (!fwShade)
            {
                glUseProgram(waveProg);
                setWave(waveProg);
                glActiveTexture(GL_TEXTURE0);
                glBindTexture(GL_TEXTURE_2D, texFres);
                glUniform1i(glGetUniformLocation(waveProg, "uFresLUT"), 0);
                glUniform1f(glGetUniformLocation(waveProg, "uBrightness"), L.brightness);
                glUniform1f(glGetUniformLocation(waveProg, "uFresnel"), L.fresnel);
                glUniform1f(glGetUniformLocation(waveProg, "uMipBias"), L.mipBias);
                glUniform1f(glGetUniformLocation(waveProg, "uSpacing"), L.spacing);
                glUniform1f(glGetUniformLocation(waveProg, "uNormScale"), tune.normScale);
                glUniform1f(glGetUniformLocation(waveProg, "uGain"), tune.waveGain);
                glUniform1i(glGetUniformLocation(waveProg, "uMask"), std::getenv("PS3W_MASK") ? 1 : 0);
                glBindVertexArray(waveVAO);
                glDrawArrays(GL_TRIANGLE_STRIP, 0, (GLsizei)(meshVerts));
            }

            // Old hash-driven point approximation (--sparkles 0). The firmware sim (--sparkles 1) draws
            // after the composite instead, so it is not tone-mapped by our glare/exposure (matching the
            // PS3, which draws the particles onto the final frame).
            if (oldPoints)
            {
                glUseProgram(partProg);
                setWave(partProg);
                glUniform1f(glGetUniformLocation(partProg, "uTime"), curT);
                glUniform1f(glGetUniformLocation(partProg, "uViewportH"), (float)sh);
                glUniform1f(glGetUniformLocation(partProg, "uTanHalfFov"), view.tanHalfFovY);
                glUniform1f(glGetUniformLocation(partProg, "uSS"), (float)S);
                glBindVertexArray(partVAO);
                glDrawArrays(GL_POINTS, 0, scene_cfg::NUM_PARTICLES);
            }
            glDisable(GL_BLEND);
            if (ms)
            {
                glBindFramebuffer(GL_READ_FRAMEBUFFER, t.sceneMS.fbo);
                glBindFramebuffer(GL_DRAW_FRAMEBUFFER, t.scene.fbo);
                glBlitFramebuffer(0, 0, sw, sh, 0, 0, sw, sh, GL_COLOR_BUFFER_BIT, GL_NEAREST);
            }
        }

        // --- glare: bright pass + separable blur ---
        glBindVertexArray(emptyVAO);
        t.bright.bind();
        glUseProgram(brtProg);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, direct ? t.lines8.tex : t.scene.tex);
        glUniform1i(glGetUniformLocation(brtProg, "uScene"), 0);
        glUniform1i(glGetUniformLocation(brtProg, "uEncoded"), direct);
        glUniform1f(glGetUniformLocation(brtProg, "uThresh"), tune.fwTone ? curLook.glareThresh : prm.glareThresh);
        glDrawArrays(GL_TRIANGLES, 0, 3);

        glUseProgram(blurProg);
        glUniform1i(glGetUniformLocation(blurProg, "uTex"), 0);
        GLuint srcTex = t.bright.tex;
        for (int pass = 0; pass < 2; ++pass)
        {
            t.blurA.bind();
            glBindTexture(GL_TEXTURE_2D, srcTex);
            glUniform2f(glGetUniformLocation(blurProg, "uDir"), 1.5f / t.blurA.w, 0.0f);
            glDrawArrays(GL_TRIANGLES, 0, 3);
            t.blurB.bind();
            glBindTexture(GL_TEXTURE_2D, t.blurA.tex);
            glUniform2f(glGetUniformLocation(blurProg, "uDir"), 0.0f, 1.5f / t.blurB.h);
            glDrawArrays(GL_TRIANGLES, 0, 3);
            srcTex = t.blurB.tex;
        }

        // --- composite + tone map to the destination ---
        glBindFramebuffer(GL_FRAMEBUFFER, view.dstFbo);
        glViewport(view.vpX, view.vpY, view.vpW, view.vpH);
        glUseProgram(compProg);
        GLuint      compTex[5]  = {texDay, texNight, direct ? t.lines8.tex : t.scene.tex, t.blurB.tex,
                                   fwBack ? t.backT.tex : texDay};
        const char *compName[5] = {"uDay", "uNight", "uLines", "uGlare", "uBack"};
        for (int i = 0; i < 5; ++i)
        {
            glActiveTexture(GL_TEXTURE0 + i);
            glBindTexture(GL_TEXTURE_2D, compTex[i]);
            glUniform1i(glGetUniformLocation(compProg, compName[i]), i);
        }
        glActiveTexture(GL_TEXTURE0);
        // The firmware background is pre-rendered per view, so the composite samples it with local
        // UV (uUvLo/uUvHi identity); the fallback blend samples month textures with global UV.
        glUniform2f(glGetUniformLocation(compProg, "uUvLo"), view.uv0x, view.uv0y);
        glUniform2f(glGetUniformLocation(compProg, "uUvHi"), view.uv1x, view.uv1y);
        glUniform2f(glGetUniformLocation(compProg, "uGridMm"), std::getenv("PS3W_GRID") ? view.unionMmW : 0.0f,
                    std::getenv("PS3W_GRID") ? view.unionMmH : 0.0f);
        glUniform1i(glGetUniformLocation(compProg, "uEncoded"), direct);
        glUniform1f(glGetUniformLocation(compProg, "uNightAmt"), night);
        glUniform1f(glGetUniformLocation(compProg, "uBackExposure"), tune.backExposure);
        glUniform1i(glGetUniformLocation(compProg, "uFirmwareBack"), fwBack ? 1 : 0);
        glUniform1f(glGetUniformLocation(compProg, "uLinesGain"), std::getenv("PS3W_BACK_ONLY") ? 0.0f : 1.0f);
        glUniform1i(glGetUniformLocation(compProg, "uFwTone"), tune.fwTone && fwShade ? 1 : 0);
        glUniform3fv(glGetUniformLocation(compProg, "uCol1"), 1, tune.fwTone ? curLook.col[0] : prm.col[0]);
        glUniform3fv(glGetUniformLocation(compProg, "uCol2"), 1, tune.fwTone ? curLook.col[1] : prm.col[1]);
        glUniform3fv(glGetUniformLocation(compProg, "uCol3"), 1, tune.fwTone ? curLook.col[2] : prm.col[2]);
        glUniform3fv(glGetUniformLocation(compProg, "uCol4"), 1, tune.fwTone ? curLook.col[3] : prm.col[3]);
        glUniform1f(glGetUniformLocation(compProg, "uExposure"), std::getenv("PS3W_EXPOSURE")
                                                                     ? (float)std::atof(std::getenv("PS3W_EXPOSURE"))
                                                                 : tune.fwTone && fwShade ? curExposure
                                                                                          : prm.exposure);
        glUniform1f(glGetUniformLocation(compProg, "uWhite"), prm.whiteLevel);
        glUniform1f(glGetUniformLocation(compProg, "uGlareLevel"), std::getenv("PS3W_MASK") ? 0.0f
                                                                   : tune.fwTone            ? curLook.glareLevel
                                                                                            : prm.glareLevel);
        glDrawArrays(GL_TRIANGLES, 0, 3);

        // --- sparkles: the firmware's two particle passes, additively onto the final frame ---
        // Capture replay (PS3W_CAPPARTS) keeps the capture's own constants; PS3W_CAPPOS and the live
        // simulation both drive the shaders from the blended PARTICLES.mnu settings and this camera.
        if (!capParts.empty())
            sparkles.draw(capParts.data(), (int)capParts.size() / 8);
        else if (sparkles.ok && !simParts.empty())
        {
            setParticleUniforms(view);
            sparkles.draw(simParts.data(), (int)simParts.size() / 8);
        }
        else if (tune.sparkles && sparkles.ok)
        {
            setParticleUniforms(view);
            // PS3W_ONE_SPARKLE=x,y,z: draw a single, fixed, full-brightness sparkle at that view-space
            // point (identity rotation) instead of the live cloud. Deterministic, so a --dump frame can
            // be measured to check whether a sparkle is round on each monitor. Debug only.
            if (const char *os = std::getenv("PS3W_ONE_SPARKLE"))
            {
                float p[3] = {0.0f, 0.0f, -6.0f};
                std::sscanf(os, "%f,%f,%f", &p[0], &p[1], &p[2]);
                std::array<float, 8> one = {p[0], p[1], p[2], 1.0f, 0.0f, 0.0f, 0.0f, 1.0f};
                sparkles.draw(one.data(), 1);
            }
            else
            {
                int n = psim.pack(stepFrac);
                if (n > 0)
                    sparkles.draw(psim.buf.data(), n);
            }
        }
    }

    // Push the blended PARTICLES.mnu settings and this view's camera into the particle shaders, the
    // same constants the firmware uploads (verified against the 21:26 and 22:05 captures). Register
    // meanings are from docs/REVERSE_ENGINEERING.md; names come from the .vpo param table.
    void setParticleUniforms(const RenderView &view)
    {
        const ParticleParams &q = curPart;
        const float          *P = view.proj;
        // _ModelviewProjection[i] is row i of the (column-major) projection; apply the wave's shiftY
        // (row 1 += shiftY * row 3) so multi-monitor wallpaper views stay seamless.
        const float row3[4] = {P[3], P[7], P[11], P[15]};
        for (int i = 0; i < 4; ++i)
        {
            float r[4] = {P[i], P[4 + i], P[8 + i], P[12 + i]};
            if (i == 1) // vUV lens shift: row 1 += shiftY * row 3 (matches the wave's project())
                for (int c = 0; c < 4; ++c)
                    r[c] += tune.shiftY * row3[c];
            char name[32];
            std::snprintf(name, sizeof name, "_ModelviewProjection[%d]", i);
            sparkles.setParam(name, r[0], r[1], r[2], r[3]);
        }
        // _Modelview: identity, then the eye is pushed back EYE_BACK (row 2's w), the same offset
        // withEyeBack applies to the wave camera; there is no projection here.
        sparkles.setParam("_Modelview[0]", 1, 0, 0, 0);
        sparkles.setParam("_Modelview[1]", 0, 1, 0, 0);
        sparkles.setParam("_Modelview[2]", 0, 0, 1, -scene_cfg::EYE_BACK);
        sparkles.setParam("_Modelview[3]", 0, 0, 0, 1);
        // _LightPack rows (col0 = camera pos, col1 = spot pos + specular power, col2 = spot attn,
        // col3 = lambert, specular coeff, exposure, color_control).
        // _LightPack column 0 is the camera position (0, 0, EYE_BACK): focus distance and lighting are
        // measured from it. On a wide desktop its x moves per sparkle in the vertex program.
        sparkles.setParam("_LightPack[0]", 0.0f, q.spotPos[0], q.spotAttn[0], q.lambertCoeff);
        // Keep the camera on-axis for every sparkle (no per-sparkle x shift): shifting it tilts the
        // billboard and projects the sharp dots as horizontal streaks on the outer panel. Sparkles stay
        // round. Far sparkles are kept crisp instead by capping the far-focus size growth below (sizeFar),
        // not by moving the camera.
        sparkles.camPerVertex = false;
        sparkles.setParam("_LightPack[1]", 0, q.spotPos[1], q.spotAttn[1], q.specularCoeff);
        sparkles.setParam("_LightPack[2]", scene_cfg::EYE_BACK, q.spotPos[2], q.spotAttn[2], q.exposure);
        sparkles.setParam("_LightPack[3]", 1, q.specularPower, 0, q.colorControl);

        // Size, focus and lighting curves.
        sparkles.setParam("_Darkness", q.nearDarkness, q.farDarkness, 0, 0);
        // The shader fades sparkles out as they approach the LifeBounds box (min..max per axis, in
        // wave units). On the wallpaper extension the box is opened wide in x (as in particleSettings),
        // or everything past the PS3's +-LIFE_BOUNDS_X would be invisible off the sides.
        const float LIFE_BOUNDS_X    = 10.0f; // PS3 half-width of the sparkle life box in x
        const float LIFE_BOUNDS_OPEN = 1e6f;  // effectively unbounded, for the wide-desktop extension
        const float bx               = tune.extend > 0.0f ? LIFE_BOUNDS_OPEN : LIFE_BOUNDS_X;
        sparkles.setParam("_LifeBoundsMax", bx, 10, 7, 0);
        sparkles.setParam("_LifeBoundsMin", -bx, -10, -12, 0);

        sparkles.setParam("_NearControl", q.sizeAlign, q.nearFuzziness, q.nearAlign, 0);
        sparkles.setParam("_FrontFacingQuaternion", 0, 0, 0, 1);
        sparkles.setParam("_FocusCurves", q.nearFocusPow, q.farFocusPow, scene_cfg::WAVE_FOVY * (float)M_PI / 180.0f,
                          0); // .z = FOV in radians (53 deg)
        sparkles.setParam("_Focus", q.nearFocus, q.nearFocus + q.nearFocusDist, q.farFocus,
                          q.farFocus + q.farFocusDist);
        // The start-up modes hold the sparkles at global alpha 0 until the hand-over (the PS3 waits out its
        // health warning); --early-sparkles shows them from the first frame instead.
        sparkles.setParam("_Transparency", q.fresnel, tune.earlySparkles ? 1.0f : q.globalAlpha, 0, 0);
        // _ParticleSize stays at the firmware values, so the inner panel (the one showing the PS3 1:1,
        // like a single monitor) looks exactly like the original. On a wide desktop the outer panel keeps
        // the same near/mid sparkle size as the inner one (scale 1), so the dots match across monitors;
        // only the far bloom is capped (to 0.06x) per sparkle, ramping in from the seam, so the far
        // sparkles stay sharp dots instead of the firmware's big faint smears. The seam (sparkHoldX, the
        // outer panel's inner edge) set huge off the wide-desktop path disables the per-sparkle scale.
        sparkles.setParam("_ParticleSize", q.sizeMiddle, q.sizeNear, q.sizeFar, 0);
        if (tune.extend > 0.0f && tune.sparkHoldX > -1e29f)
            sparkles.sparkSize[0] = 1.0f, sparkles.sparkSize[1] = 0.06f, sparkles.sparkSize[2] = tune.sparkHoldX,
            sparkles.sparkSize[3] = 6.0f;
        else
            sparkles.sparkSize[2] = 1e9f; // disabled: every sparkle keeps the firmware size
        sparkles.setParam("_Glare", q.glare, q.glareScale, q.glareP1, q.glareP2);

        // Fragment-only params not covered by a vertex uniform of the same name.
        sparkles.setFC(0, "_Color", 1, 1, 1, 0);
        sparkles.setFC(1, "_Color", 1, 1, 1, 0);
        sparkles.setFC(0, "_IridescentExp", q.iridescentExp, 0, 0, 0);
        sparkles.setFC(1, "_IridescentExp", q.iridescentExp, 0, 0, 0);
        sparkles.setFC(0, "_Gamma", 1, 0, 0, 0);
        sparkles.setFC(1, "_Gamma", 1, 0, 0, 0);
        sparkles.setFC(0, "_NearControl", q.sizeAlign, q.nearFuzziness, q.nearAlign, 0);

        if (std::getenv("PS3W_PART_DEBUG"))
        {
            static bool once = false;
            if (!once)
            {
                once = true;
                for (int k = 0; k < 2; ++k)
                    for (auto &kv : sparkles.pass[k].vcon)
                        std::fprintf(stderr, "vp %d %d %.6g %.6g %.6g %.6g\n", k, kv.first, kv.second[0], kv.second[1],
                                     kv.second[2], kv.second[3]);
            }
        }
    }

  private:
    static constexpr float CLOTH_HZ = 60.0f; // 0x4f814: one step per 60 Hz frame

    Qrc              qrc;
    const Qrc       *src     = nullptr;
    bool             haveQrc = false;
    Params           prm;
    BackgroundShader backShader;
    bool             fwBack = false;

    GLuint          waveProg = 0, partProg = 0, brtProg = 0, blurProg = 0, compProg = 0;
    GLuint          waveFwProg = 0, decodeProg = 0, texStripes = 0, texEncode = 0;
    GLuint          capProg = 0, capVAO = 0;
    ParticleShaders sparkles;
    ParticleSim     psim;             // the CPU particle simulation (tune.sparkles = 1)
    long            psimSteps = -1;   // 60 Hz steps taken
    float           stepFrac  = 0.0f; // position between the last two 60 Hz steps (0..1)
    int             colB      = 1;    // second background palette and the blend to it (0..30)
    float           colT      = 0.0f;
    // Per-frame bake of the sheet at every wave-mesh vertex (+ the 4 neighbours the shading needs) into
    // five RGBA32F textures, shared by every monitor (WAVE_BAKE_FS / WAVE_FW_VS_BAKED).
    GLuint bakeProg = 0, waveBakedProg = 0, bakeFbo = 0, bakeTex[5] = {};
    int    bakeW = 0, bakeH = 0, meshSegS = 0;
    long   bakedFrame = -1, frameNo = 0;

    template <class SetWave> void bakeSheet(SetWave &setWave)
    {
        if (bakedFrame == frameNo)
            return;
        bakedFrame  = frameNo;
        const int W = meshSegS + 1, H = scene_cfg::SEG_W + 1;
        if (W != bakeW || H != bakeH)
        {
            if (bakeFbo)
            {
                glDeleteFramebuffers(1, &bakeFbo);
                glDeleteTextures(5, bakeTex);
            }
            bakeW = W, bakeH = H;
            glGenFramebuffers(1, &bakeFbo);
            glBindFramebuffer(GL_FRAMEBUFFER, bakeFbo);
            GLenum bufs[5];
            for (int k = 0; k < 5; ++k)
            {
                glGenTextures(1, &bakeTex[k]);
                glBindTexture(GL_TEXTURE_2D, bakeTex[k]);
                glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, W, H, 0, GL_RGBA, GL_FLOAT, nullptr);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
                glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0 + k, GL_TEXTURE_2D, bakeTex[k], 0);
                bufs[k] = GL_COLOR_ATTACHMENT0 + k;
            }
            glDrawBuffers(5, bufs);
        }
        GLboolean blend = glIsEnabled(GL_BLEND);
        glDisable(GL_BLEND);
        glBindFramebuffer(GL_FRAMEBUFFER, bakeFbo);
        glViewport(0, 0, W, H);
        glUseProgram(bakeProg);
        setWave(bakeProg);
        glUniform1i(glGetUniformLocation(bakeProg, "uSegS"), meshSegS);
        glUniform1i(glGetUniformLocation(bakeProg, "uSegW"), scene_cfg::SEG_W);
        glBindVertexArray(emptyVAO);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        if (blend)
            glEnable(GL_BLEND);
    }

    // The wave sheet sampled on a SHEET_G x SHEET_G grid of its surface parameters (a, b), in view
    // space, for the particle emitter: a CPU copy of WAVE_COMMON's sheetView().
    static constexpr int SHEET_G = 33;
    std::vector<float>   sheetPts, sheetCloth; // view space / cloth space (before the lattice)

    static void bsplW(float t, float w[4])
    {
        float t2 = t * t, t3 = t2 * t, it = 1.0f - t;
        w[0] = it * it * it / 6.0f;
        w[1] = (3.0f * t3 - 6.0f * t2 + 4.0f) / 6.0f;
        w[2] = (-3.0f * t3 + 3.0f * t2 + 3.0f * t + 1.0f) / 6.0f;
        w[3] = t3 / 6.0f;
    }

    static void ffdDispC(float u, float w, float T, float &dx, float &dy)
    {
        float e = std::exp(2.0f * (u - 0.5f)), th = (e - 1.0f) / (e + 1.0f);
        float amp = 0.24f * (th + 1.0f) * (std::sin(2.0f * T) + 3.0f) * std::exp(-0.0001f * T);
        float d   = u - 0.8333333f * (std::sin(0.1f * T) + 0.2f);
        dy = amp * std::sin(7.85f * u - 2.5f * T - 1.25f) + 0.5f * std::sin(0.25f * T) + std::exp(-50.0f * d * d) +
             0.125f * std::sin(T - 6.28f * w);
        dx = 0.2f * u + 1.3f * u * u - 0.15f;
    }

    void sampleSheet(const float *net)
    {
        const int N = Cloth::N, G = SHEET_G;
        sheetPts.resize((size_t)G * G * 3);
        sheetCloth.resize((size_t)G * G * 3);
        for (int ib = 0; ib < G; ++ib)
            for (int ia = 0; ia < G; ++ia)
            {
                float a = (float)ia / (G - 1), b = (float)ib / (G - 1);
                float ta = a * 16.0f, tb = b * 16.0f;
                float ka = std::fmin(std::fmax(std::floor(ta), 0.0f), 15.0f),
                      kb = std::fmin(std::fmax(std::floor(tb), 0.0f), 15.0f);
                float wa[4], wb[4];
                bsplW(ta - ka, wa);
                bsplW(tb - kb, wb);
                float c[3] = {0, 0, 0};
                for (int m = 0; m < 4; ++m)
                    for (int n = 0; n < 4; ++n)
                    {
                        int          pp = std::min(std::max((int)ka + m, 0), N - 1),
                                     ll = std::min(std::max((int)kb + n, 0), N - 1);
                        const float *q  = net + ((size_t)ll * N + pp) * 4;
                        for (int i = 0; i < 3; ++i)
                            c[i] += wa[m] * wb[n] * q[i];
                    }
                float *cc = &sheetCloth[((size_t)ib * G + ia) * 3];
                for (int i = 0; i < 3; ++i)
                    cc[i] = c[i];
                deformPoint(c, &sheetPts[((size_t)ib * G + ia) * 3]);
            }
    }

    // WAVE_COMMON's sheetView() after clothPoint(): the lattice FFD + world placement of one cloth-space point.
    void deformPoint(const float c[3], float o[3], bool ext = false) const
    {
        float Lc[3];
        for (int i = 0; i < 3; ++i)
            Lc[i] = (c[i] - L.off[i]) / L.s1[i];
        Lc[0] += tune.latShift;
        float sx = ext ? Lc[0] : std::fmin(std::fmax(Lc[0], 0.0f), 0.9999f),
              sw = std::fmin(std::fmax(Lc[2], 0.0f), 0.9999f);
        float cu = (sx < 0.0f || sx >= 1.0f) ? std::floor(sx * 8.0f)
                                             : std::fmin(std::fmax(std::floor(sx * 8.0f), 0.0f), 7.0f),
              cw = std::fmin(std::fmax(std::floor(sw * 4.0f), 0.0f), 3.0f);
        float bu[4], bw[4], ddx = 0, ddy = 0;
        bsplW(sx * 8.0f - cu, bu);
        bsplW(sw * 4.0f - cw, bw);
        for (int m = 0; m < 4; ++m)
            for (int n = 0; n < 4; ++n)
            {
                float dx, dy;
                ffdDispC((cu + m - 1.0f) / 8.0f, (cw + n - 1.0f) / 4.0f, waveT, dx, dy);
                ddx += bu[m] * bw[n] * dx;
                ddy += bu[m] * bw[n] * dy;
            }
        float q[3] = {Lc[0] + ddx - tune.bendX * Lc[0], Lc[1] + ddy, Lc[2]};
        for (int i = 0; i < 3; ++i)
            q[i] = q[i] * L.s2[i] * L.s1[i] + tune.addOff * L.off[i];
        for (int i = 0; i < 3; ++i) // rot is column-major: rot * q
            o[i] = rot[i] * q[0] + rot[3 + i] * q[1] + rot[6 + i] * q[2] + L.pos[i];
    }

    // The sheet grid extended past both ends (Tuning::extend), straight along the end tangent like
    // WAVE_COMMON's sheetView(): sheetExtGa columns along the wave x SHEET_G across.
    std::vector<float> sheetExt;
    int                sheetExtGa = 0;
    std::vector<float> sheetExtXcdf;        // per-column mean world x (strictly decreasing), to find the hold column
    std::vector<float> sheetExtWcdf;        // per-column cumulative birth weight (natural fall-off, then flat hold)
    float              sheetExtXmax = 0.0f; // free-end x where births stop (end of the held region)

    void extendSheet()
    {
        const int G = SHEET_G, E = (int)std::lround(std::max(0.0f, tune.extend) * (G - 1)), Ga = G + 2 * E;
        sheetExtGa = Ga;
        sheetExt.resize((size_t)Ga * G * 3);
        for (int ib = 0; ib < G; ++ib)
            for (int ia = 0; ia < Ga; ++ia)
            {
                int    k = ia - E, e = std::min(std::max(k, 0), G - 1);
                float *o = &sheetExt[((size_t)ib * Ga + ia) * 3];
                if (k == e)
                {
                    for (int i = 0; i < 3; ++i)
                        o[i] = sheetPts[((size_t)ib * G + e) * 3 + i];
                    continue;
                }
                // as sheetView(): the cloth continued along its shared end direction (x, y), then deformed
                const int H = (int)std::lround(0.1f * (G - 1)), f = k < 0 ? H : G - 1 - H;
                float     d[3] = {0, 0, 0};
                if (k > e) // free end: own strand direction, no depth component (as in sheetView)
                {
                    for (int i = 0; i < 2; ++i)
                        d[i] =
                            (sheetCloth[((size_t)ib * G + e) * 3 + i] - sheetCloth[((size_t)ib * G + f) * 3 + i]) / H;
                }
                else
                {
                    for (int j = 1; j <= 3; ++j)
                    {
                        int jb = j * (G - 1) / 4;
                        for (int i = 0; i < 3; ++i)
                            d[i] +=
                                (sheetCloth[((size_t)jb * G + e) * 3 + i] - sheetCloth[((size_t)jb * G + f) * 3 + i]) /
                                (3.0f * H);
                    }
                    d[2] = 0.0f;
                }
                float t = (float)std::abs(k - e), c[3];
                for (int i = 0; i < 3; ++i)
                    c[i] = sheetCloth[((size_t)ib * G + e) * 3 + i] + d[i] * t;
                deformPoint(c, o, true);
                // x at the end's own stretch, as in sheetView
                const int e2 = k > e ? e - 1 : e + 1;
                o[0]         = sheetPts[((size_t)ib * G + e) * 3] +
                               (sheetPts[((size_t)ib * G + e) * 3] - sheetPts[((size_t)ib * G + e2) * 3]) * t;
            }

        // Mean world x per along-wave column (column 0 = free end +x, column Ga-1 = anchor -x), forced
        // strictly decreasing so neighbour differences give each column's x-width.
        sheetExtXcdf.resize(Ga);
        for (int ia = 0; ia < Ga; ++ia)
        {
            double sum = 0.0;
            for (int ib = 0; ib < G; ++ib)
                sum += sheetExt[((size_t)ib * Ga + ia) * 3];
            sheetExtXcdf[ia] = (float)(sum / G);
        }
        for (int ia = 1; ia < Ga; ++ia)
            if (sheetExtXcdf[ia] >= sheetExtXcdf[ia - 1])
                sheetExtXcdf[ia] = sheetExtXcdf[ia - 1] - 1e-4f;

        // Per-column birth weight -> cumulative CDF (increasing in ia). The sparkle density should fall
        // off naturally toward the free end up to the hold boundary, then HOLD that fallen-off density
        // flat out to the free end, so a wide desktop keeps sparkles across the panel past the boundary.
        // The hold boundary column hc is the one whose mean x first reaches sparkHoldX (the outer panel's
        // inner edge, set by the wallpaper); without it, the base (PS3) sheet's free end, column E.
        // Columns [0, hc-1] are held; [hc, Ga-1] are natural (uniform-parameter), giving the PS3 fall-off.
        int hc = E;
        if (tune.sparkHoldX > -1e29f)
        {
            hc = 0;
            while (hc < Ga - 2 && sheetExtXcdf[hc] > tune.sparkHoldX)
                ++hc;
        }
        sheetExtWcdf.resize(Ga);
        float  dxHold = sheetExtXcdf[hc] - sheetExtXcdf[hc + 1]; // x-width at the hold boundary
        double acc    = 0.0;
        for (int ia = 0; ia < Ga; ++ia)
        {
            float w;
            if (ia < hc) // free-end side of the boundary: hold the boundary's spatial density
            {
                float dx = (ia < Ga - 1) ? (sheetExtXcdf[ia] - sheetExtXcdf[ia + 1]) : dxHold;
                w        = dxHold > 1e-6f ? dx / dxHold : 1.0f;
            }
            else // natural (uniform-parameter) fall-off, as the PS3
                w = 1.0f;
            acc += w;
            sheetExtWcdf[ia] = (float)acc;
        }
        sheetExtXmax = sheetExtXcdf[0]; // births reach the free-end column (end of the held region)
    }

    std::vector<float> capParts; // PS3W_CAPPARTS replay: n x (pos xyzw, rot xyzw)
    std::vector<float> simParts; // live particles (sim, or a capture's positions for settings-check): n x 8 floats

    // PS3W_CAPPARTS=file (from .work/rrc/partexport.py): particles and both passes' constants from a capture.
    void loadCaptureParticles(const char *path)
    {
        FILE *f = std::fopen(path, "r");
        if (!f)
        {
            std::cerr << "PS3W_CAPPARTS: cannot open " << path << std::endl;
            return;
        }
        char tag[16];
        while (std::fscanf(f, "%15s", tag) == 1)
        {
            if (!std::strcmp(tag, "n"))
            {
                int n = 0;
                if (std::fscanf(f, "%d", &n) != 1)
                    break;
                capParts.resize((size_t)n * 8);
                for (auto &v : capParts)
                    if (std::fscanf(f, "%f", &v) != 1)
                        break;
            }
            else if (!std::strcmp(tag, "vp") || !std::strcmp(tag, "fp"))
            {
                int   k = 0;
                char  name[64];
                float v[4];
                if (std::fscanf(f, "%d %63s %f %f %f %f", &k, name, &v[0], &v[1], &v[2], &v[3]) != 6)
                    break;
                if (tag[0] == 'v')
                    sparkles.setVC(k, std::atoi(name), v[0], v[1], v[2], v[3]);
                else
                    sparkles.setFC(k, name, v[0], v[1], v[2], v[3]);
            }
        }
        std::fclose(f);
        std::cout << "PS3W_CAPPARTS: " << capParts.size() / 8 << " particles" << std::endl;
    }

    // Load only the "n N ..." particle block of a PS3W_CAPPARTS file into simParts; ignore the
    // vp/fp constants so the settings-driven path renders the same particles for comparison.
    void loadCapturePositions(const char *path)
    {
        FILE *f = std::fopen(path, "r");
        if (!f)
        {
            std::cerr << "PS3W_CAPPOS: cannot open " << path << std::endl;
            return;
        }
        char tag[16];
        while (std::fscanf(f, "%15s", tag) == 1)
        {
            if (!std::strcmp(tag, "n"))
            {
                int n = 0;
                if (std::fscanf(f, "%d", &n) != 1)
                    break;
                simParts.resize((size_t)n * 8);
                for (auto &v : simParts)
                    if (std::fscanf(f, "%f", &v) != 1)
                        break;
                break;
            }
        }
        std::fclose(f);
        std::cout << "PS3W_CAPPOS: " << simParts.size() / 8 << " particles (settings-driven)" << std::endl;
    }

    GLsizei capIdx = 0;

    // file: int32 nv, nidx; float pos[nv][4], nrm[nv][4], crd[nv][2]; uint32 idx[nidx]
    void loadCaptureMesh(const char *path)
    {
        FILE *f = std::fopen(path, "rb");
        if (!f)
        {
            std::cerr << "PS3W_CAPMESH: cannot open " << path << std::endl;
            return;
        }
        int32_t nv = 0, ni = 0;
        if (std::fread(&nv, 4, 1, f) != 1 || std::fread(&ni, 4, 1, f) != 1)
        {
            std::fclose(f);
            return;
        }
        std::vector<float>    pos(nv * 4), nrm(nv * 4), crd(nv * 2);
        std::vector<uint32_t> idx(ni);
        bool                  ok = std::fread(pos.data(), 4, pos.size(), f) == pos.size() &&
                                   std::fread(nrm.data(), 4, nrm.size(), f) == nrm.size() &&
                                   std::fread(crd.data(), 4, crd.size(), f) == crd.size() &&
                                   std::fread(idx.data(), 4, idx.size(), f) == idx.size();
        std::fclose(f);
        if (!ok)
        {
            std::cerr << "PS3W_CAPMESH: short file" << std::endl;
            return;
        }
        capProg = makeProgram(WAVE_CAP_VS, WAVE_FW_FS);
        glGenVertexArrays(1, &capVAO);
        glBindVertexArray(capVAO);
        GLuint b[4];
        glGenBuffers(4, b);
        const std::vector<float> *src[3]   = {&pos, &nrm, &crd};
        const int                 comps[3] = {4, 4, 2};
        for (int i = 0; i < 3; ++i)
        {
            glBindBuffer(GL_ARRAY_BUFFER, b[i]);
            glBufferData(GL_ARRAY_BUFFER, src[i]->size() * 4, src[i]->data(), GL_STATIC_DRAW);
            glVertexAttribPointer(i, comps[i], GL_FLOAT, GL_FALSE, 0, nullptr);
            glEnableVertexAttribArray(i);
        }
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, b[3]);
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, idx.size() * 4, idx.data(), GL_STATIC_DRAW);
        capIdx = (GLsizei)ni;
        glBindVertexArray(0);
        std::cout << "replaying captured mesh: " << nv << " vertices, " << ni << " indices" << std::endl;
    }

    GLuint emptyVAO = 0, waveVAO = 0, waveVBO = 0, partVAO = 0, partVBO = 0;
    GLuint texDay = 0, texNight = 0, texFres = 0, clothTex = 0;
    size_t meshVerts   = 0;
    int    loadedMonth = 0;

    Cloth                  cloth;
    std::vector<Cloth::V4> clothOut;
    long                   clothSteps = 0;
    // Monotonic twin of cloth.time (which wraps at 10): the continuous lattice clock used for the
    // wave motion unless --loop-snap asks for the firmware's periodic reset. Double so it keeps
    // sub-step precision over long wallpaper uptimes.
    double latTime = 0.0;

    // Current frame state, set by update().
    LineParams     L;
    float          rot[9] = {};
    float          waveT = 0.0f, curHour = 12.0f, curT = 0.0f, night = 0.0f, curExposure = 1.05f;
    Params::Look   curLook;
    ParticleParams curPart;         // PARTICLES.mnu blended for the current instant (drives the sparkles)
    float          bootBack = 1.0f; // weight of the real-time background over the boot's 10:00 one
    int            curMonth = 1, curDay = 1, curYear = 2020;

    void setClothParams(const LineParams &l)
    {
        cloth.damping = l.damping, cloth.length = l.length, cloth.tension = l.tension;
        cloth.timestep = l.timestep, cloth.perturbation = l.perturbation;
        cloth.endY = l.end[1], cloth.endZ = l.end[2];
    }

    void buildMesh()
    {
        using namespace scene_cfg;
        const float        ext = std::max(0.0f, tune.extend);
        std::vector<float> mesh;
        for (int j = 0; j < SEG_W; ++j)
        {
            float     w0 = (float)j / SEG_W, w1 = (float)(j + 1) / SEG_W;
            const int segS = (int)(SEG_S * (1.0f + 2.0f * ext));
            meshSegS       = segS;
            for (int i = 0; i <= segS; ++i)
            {
                float u = -ext + (1.0f + 2.0f * ext) * (float)i / segS;
                if (i == 0 && j > 0)
                    mesh.insert(mesh.end(), {u, w0});
                mesh.insert(mesh.end(), {u, w0, u, w1});
            }
            mesh.insert(mesh.end(), {1.0f + ext, w1});
        }
        meshVerts = mesh.size() / 2;
        glGenVertexArrays(1, &emptyVAO);
        glGenVertexArrays(1, &waveVAO);
        glGenBuffers(1, &waveVBO);
        glBindVertexArray(waveVAO);
        glBindBuffer(GL_ARRAY_BUFFER, waveVBO);
        glBufferData(GL_ARRAY_BUFFER, mesh.size() * sizeof(float), mesh.data(), GL_STATIC_DRAW);
        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 2 * sizeof(float), nullptr);
        glEnableVertexAttribArray(0);
    }

    void buildParticles()
    {
        std::vector<float>                    seeds;
        std::mt19937                          rng(1234);
        std::uniform_real_distribution<float> U(0.0f, 1.0f);
        for (int i = 0; i < scene_cfg::NUM_PARTICLES * 3; ++i)
            seeds.push_back(U(rng));
        glGenVertexArrays(1, &partVAO);
        glGenBuffers(1, &partVBO);
        glBindVertexArray(partVAO);
        glBindBuffer(GL_ARRAY_BUFFER, partVBO);
        glBufferData(GL_ARRAY_BUFFER, seeds.size() * sizeof(float), seeds.data(), GL_STATIC_DRAW);
        glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 3 * sizeof(float), nullptr);
        glEnableVertexAttribArray(0);
    }
};
