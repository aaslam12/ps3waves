// XMB sparkles: the firmware's two particle passes (lib/particles/particles_quads.* and
// particles_second.*), translated from the user's lines.qrc at run time (rsxvp.hpp / rsxfp.hpp)
// and fed the same per-particle data and constants the PS3 uses.
//
// What the PS3 draws (RSX captures, draws 35/36): one textured quad per particle, both passes over
// the same particles, additively (ONE, ONE, FUNC_ADD) onto the final 8-bit frame after the
// composite, alpha test GREATER 0, no depth test. Per particle 32 bytes, attribute divisor 4:
//   v0  = position xyz + w (fade, 0..1)          float4
//   v11 = rotation quaternion                     half4
//   v10 = old position (unused by these programs) half4
//   v8  = quad corner uv (0,0) (1,0) (1,1) (0,1)  float2, per vertex (modulo 4)
// _IridescentTex = particles/proc_iridescent.tga (rows as stored).
#pragma once

#include "qrc.hpp"
#include "rsxfp.hpp"
#include "rsxvp.hpp"

#include <GL/glew.h>

#include <array>
#include <cstdlib>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <map>
#include <string>
#include <vector>

// CPU reimplementation of the firmware's particle SPU job (particles.elf), decoded in
// docs/REVERSE_ENGINEERING.md / .work/SPARKLES_SIM_NOTES.md. Particles live in view space (camera at
// the origin, looking down -z, eye 2 back; the firmware's _Modelview is identity with row 2 w = -2).
// Each frame the sim emits into a wave-aligned slab and integrates the survivors with the decoded
// motion, producing the n x 8 float buffer (pos xyzw with w = fade, rotation quaternion xyzw) that
// ParticleShaders::draw() wants.
//
// The firmware is table-driven off PARTICLES.mnu; the physics constants below are set per frame from
// the blended settings (ParticleSim::Settings). The emission region is anchored to the wave's
// view-space placement (centre, axes, extents) so the sparkles track the wave as it moves. The
// captured clouds are a tilted slab (x density gradient, y/z bell-shaped std ~0.9); we reproduce that
// distribution and the decoded drift/aging/spin, and verify against the capture marginals.
struct ParticleSim
{
    struct P
    {
        float pos[3];
        float fade; // 0..1, the shader's pos.w (1 for most of life, ramps down at the end)
        float vel[3];
        float age; // 0..1 over the lifetime; hidden state, not sent to the shader
        float quat[4];
        float world[3]; // view-space position sent to the shader (= pos)
        float prev[3];  // world at the previous step (drawn in between on displays faster than 60 Hz)
    };

    std::vector<P>     live;
    std::vector<float> buf; // n x 8 floats for the shader
    uint32_t           seed   = 2463534242u;
    bool               warmed = false;

    // Per-frame settings, filled from the blended PARTICLES.mnu by the caller.
    struct Settings
    {
        float emitPerFrame = 16.6539f, emitProb = 0.479115f;
        float emitVelMin = 0.15064f, emitVelMul = 0.19f, emitVelVar = 0.282567f;
        float emitConeAngle = 51.8695f, emitNegProb = 0.173899f, emitVelZScale = 0.0f;
        float agingSpeed = 0.00285223f, agingVariance = 0.493003f, friction = 0.030551f;
        float fadeFrac      = 0.07f; // fraction of the lifetime spent fading out (capture: ~7% are < fade 1)
        float spinTimeScale = 2.74f, deltaTime = 0.0088883f, gravity = -6.8e-05f;
        float wind[3] = {0.340188f, 0.0f, 0.35f}, windScale = 0.0f, brownianScale = 0.225311f;
        // Emission slab in view space: centre, three orthonormal-ish axes (already scaled to the
        // half-extent along each) and the LifeBounds box the firmware culls against.
        float centre[3]  = {-2.8f, 0.2f, -6.35f};
        float axX[3]     = {10.0f, 0.0f, 0.0f}; // along the wave (x); set from the wave transform
        float axY[3]     = {0.0f, 1.0f, 0.0f};  // across (thickness in y)
        float axZ[3]     = {0.0f, 0.0f, 1.0f};  // depth thickness
        float lifeMin[3] = {-10.0f, -10.0f, -12.0f}, lifeMax[3] = {10.0f, 10.0f, 7.0f};
        float xGradient = -0.733f;                // linear x-density slope (reproduces the captured 6:1 gradient)
        float tiltXY = 0.0f, tiltXZ = 0.0f;       // slab skew: y += tiltXY*x_offset, z += tiltXZ*x_offset
        float emitNormal[3] = {0.0f, 1.0f, 0.0f}; // cone axis for the initial velocity (across the wave)
        // Births on the wave sheet: a sheetG x sheetG grid of view-space points over the sheet's
        // surface parameters. A particle is born at a uniformly random parameter point (bilinear in
        // the grid); births outside LifeBounds are dropped. Null = the fitted slab above.
        const float *sheet  = nullptr;
        int          sheetG = 0, sheetGa = 0; // grid: sheetGa (0 = sheetG) along the wave x sheetG across
        // Optional length-sheetGa cumulative table of per-column birth weight, used to place a birth's
        // along-wave column (inverse-CDF). It encodes the desired spatial density: the PS3's natural
        // fall-off toward the free end over the base sheet, then a flat hold (constant density) across
        // the stretched extension, so a wide desktop keeps sparkles to its far edge instead of thinning
        // out. Strictly increasing, sheetWcdf[0] = 0. Null = sample the parameter uniformly (the PS3 /
        // single-monitor behaviour).
        const float *sheetWcdf    = nullptr;
        int          maxParticles = 2400;
    };

    // Park-Miller MINSTD (seed * 16807 mod 2^31-1 variant used by the SPU: *16807 mod 2^32 then the
    // float trick). Returns a float in [-1, 1).
    float rng()
    {
        seed          = (uint32_t)((uint64_t)seed * 16807u); // mod 2^32 (wraps)
        uint32_t mant = (seed >> 9) | 0x40000000u;           // [2.0, 4.0)
        float    f;
        std::memcpy(&f, &mant, 4);
        return f - 3.0f; // [-1, 1)
    }

    float rng01()
    {
        return 0.5f * (rng() + 1.0f);
    } // [0, 1)

    void reset()
    {
        live.clear();
        seed   = 2463534242u;
        warmed = false;
    }

    static void qmul(const float a[4], const float b[4], float o[4])
    {
        o[0] = a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1];
        o[1] = a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0];
        o[2] = a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3];
        o[3] = a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2];
    }

    void emitOne(const Settings &s)
    {
        if ((int)live.size() >= s.maxParticles)
            return;
        P p{};
        if (s.sheet)
        {
            const int Ga = s.sheetGa > 0 ? s.sheetGa : s.sheetG;
            float     u;
            if (s.sheetWcdf) // place the along-wave column by the birth-weight CDF (natural fall-off, then flat hold)
            {
                float wt = rng01() * s.sheetWcdf[Ga - 1];
                int   lo = 0;
                while (lo < Ga - 2 && s.sheetWcdf[lo + 1] < wt)
                    ++lo;
                float span = s.sheetWcdf[lo + 1] - s.sheetWcdf[lo];
                u          = lo + (span > 1e-9f ? (wt - s.sheetWcdf[lo]) / span : 0.0f);
            }
            else
                u = rng01() * (Ga - 1);
            float        v  = rng01() * (s.sheetG - 1);
            int          iu = std::min((int)u, Ga - 2), iv = std::min((int)v, s.sheetG - 2);
            float        fu = u - iu, fv = v - iv;
            const float *q00 = s.sheet + ((size_t)iv * Ga + iu) * 3, *q10 = q00 + 3;
            const float *q01 = q00 + (size_t)Ga * 3, *q11 = q01 + 3;
            for (int i = 0; i < 3; ++i)
                p.pos[i] = (1 - fv) * ((1 - fu) * q00[i] + fu * q10[i]) + fv * ((1 - fu) * q01[i] + fu * q11[i]);
            for (int i = 0; i < 3; ++i)
                if (p.pos[i] < s.lifeMin[i] || p.pos[i] > s.lifeMax[i])
                    return;
        }
        else
        {
            // Tilted slab in view space. x has a linear density gradient toward -x (capture: ~6x more
            // particles near x=-10 than +10): sample t in [-1,1] with p(t) = 1 + m*t via its inverse CDF.
            // y and z are gaussian-ish (sum of two uniforms), scaled to std ~0.9.
            float m = s.xGradient;
            float u = rng01();
            float tx;
            if (std::fabs(m) < 1e-4f)
                tx = -1.0f + 2.0f * u;
            else
            {
                float c    = 1.0f - 0.5f * m - 2.0f * u;
                float disc = 1.0f - 2.0f * m * c;
                tx         = (-1.0f + std::sqrt(std::max(0.0f, disc))) / m;
            }
            float ty = 0.5f * (rng() + rng());
            float tz = 0.5f * (rng() + rng());
            for (int i = 0; i < 3; ++i)
                p.pos[i] = s.centre[i] + tx * s.axX[i] + ty * s.axY[i] + tz * s.axZ[i];
            // Skew view-space y and z along the slab's x to tilt it (the wave droops and recedes toward
            // +x): this sets corr(x,y) and corr(x,z) to the captured values.
            p.pos[1] += s.tiltXY * tx * 2.2f;
            p.pos[2] += s.tiltXZ * tx * 2.2f;
        }
        // Clamp into the LifeBounds box at birth: the capture shows a hard pile-up at x = +-10 (the
        // emitter reaches past the box but births are confined to it), and this keeps a born particle
        // from dying on its first step.
        for (int i = 0; i < 3; ++i)
            p.pos[i] = std::fmin(std::fmax(p.pos[i], s.lifeMin[i]), s.lifeMax[i]);
        // Velocity: a cone around the slab normal (axZ), half-angle emitConeAngle, speed from the emit
        // vel settings. neg prob flips the cone to the other side.
        float speed = s.emitVelMin + s.emitVelMul * rng01() + s.emitVelVar * std::fabs(rng());
        float cone  = s.emitConeAngle * 3.14159265f / 180.0f;
        float az    = 3.14159265f * (rng() + 1.0f); // [0, 2pi)
        float el    = cone * rng01();
        float sN = std::sin(el), cN = std::cos(el);
        float dir[3];
        float nrm[3] = {s.emitNormal[0], s.emitNormal[1], s.emitNormal[2]}; // cone axis (across the wave)
        float nl     = std::sqrt(nrm[0] * nrm[0] + nrm[1] * nrm[1] + nrm[2] * nrm[2]) + 1e-6f;
        for (int i = 0; i < 3; ++i)
            nrm[i] /= nl;
        if (rng01() < s.emitNegProb)
            for (int i = 0; i < 3; ++i)
                nrm[i] = -nrm[i];
        // build a basis (nrm, t1, t2)
        float t1[3] = {nrm[1], -nrm[0], 0.0f};
        float t1l   = std::sqrt(t1[0] * t1[0] + t1[1] * t1[1]) + 1e-6f;
        for (int i = 0; i < 3; ++i)
            t1[i] /= t1l;
        float t2[3] = {nrm[1] * t1[2] - nrm[2] * t1[1], nrm[2] * t1[0] - nrm[0] * t1[2],
                       nrm[0] * t1[1] - nrm[1] * t1[0]};
        for (int i = 0; i < 3; ++i)
            dir[i] = cN * nrm[i] + sN * (std::cos(az) * t1[i] + std::sin(az) * t2[i]);
        dir[2] *=
            (1.0f -
             s.emitVelZScale); // vel zscale damps the depth component (semantics not decoded; no measurable effect)
        for (int i = 0; i < 3; ++i)
            p.vel[i] = dir[i] * speed;
        p.age  = 0.0f;
        p.fade = 1.0f;
        // random initial orientation
        float q[4];
        for (int i = 0; i < 4; ++i)
            q[i] = rng();
        float ql = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]) + 1e-6f;
        for (int i = 0; i < 4; ++i)
            p.quat[i] = q[i] / ql;
        for (int k = 0; k < 3; ++k)
            p.world[k] = p.prev[k] = p.pos[k];
        live.push_back(p);
    }

    void step(const Settings &s)
    {
        const float dt = s.deltaTime;
        // Emit: emitPerFrame candidates, each kept with emitProb.
        float n     = s.emitPerFrame;
        int   whole = (int)n;
        for (int i = 0; i < whole; ++i)
            if (rng01() < s.emitProb)
                emitOne(s);
        if (rng01() < (n - whole) * s.emitProb)
            emitOne(s);
        // Integrate survivors (semi-implicit Euler) and cull.
        float decay = 1.0f - s.friction;
        for (size_t i = 0; i < live.size();)
        {
            P &p = live[i];
            p.vel[1] += s.gravity; // gravity on the up axis
            for (int k = 0; k < 3; ++k)
                p.vel[k] += s.wind[k] * s.windScale; // wind (0 at night)
            // brownian: brownian_scale * randVec3 per step, no delta (SPARKLES_SIM_NOTES.md)
            const float bs = s.brownianScale;
            p.vel[0] += bs * rng();
            p.vel[1] += bs * rng();
            p.vel[2] += bs * rng();
            for (int k = 0; k < 3; ++k)
                p.vel[k] *= decay;
            for (int k = 0; k < 3; ++k)
                p.pos[k] += p.vel[k] * dt;
            // Age advances 0 -> 1 over the lifetime; pos.w (fade) stays 1 until the last fadeFrac of
            // life, then ramps to 0. The capture has ~93% of particles at fade 1 and the rest spread
            // uniformly 0..1, which this reproduces.
            p.age += s.agingSpeed * (1.0f + s.agingVariance * std::fabs(rng()));
            p.fade = p.age >= 1.0f ? 0.0f : std::fmin(1.0f, (1.0f - p.age) / s.fadeFrac);
            // spin: rotate the quaternion by a small angle about a fixed axis, rate spinTimeScale.
            float ang   = s.spinTimeScale * dt;
            float dq[4] = {0.0f, std::sin(0.5f * ang), 0.0f, std::cos(0.5f * ang)};
            float nq[4];
            qmul(p.quat, dq, nq);
            float nl = std::sqrt(nq[0] * nq[0] + nq[1] * nq[1] + nq[2] * nq[2] + nq[3] * nq[3]) + 1e-6f;
            for (int k = 0; k < 4; ++k)
                p.quat[k] = nq[k] / nl;
            for (int k = 0; k < 3; ++k)
                p.prev[k] = p.world[k], p.world[k] = p.pos[k];
            bool dead = p.age >= 1.0f;
            for (int k = 0; k < 3; ++k)
                dead = dead || p.world[k] < s.lifeMin[k] || p.world[k] > s.lifeMax[k];
            if (dead)
            {
                live[i] = live.back();
                live.pop_back();
            }
            else
                ++i;
        }
    }

    // Run many steps so the cloud reaches steady state before the first frame.
    void warmUp(const Settings &s, int steps)
    {
        for (int i = 0; i < steps; ++i)
            step(s);
        warmed = true;
    }

    // Pack into the shader buffer; returns the particle count.
    // frac: 0..1 between the previous and the current step (smooth motion above 60 Hz)
    int pack(float frac = 1.0f)
    {
        buf.resize(live.size() * 8);
        for (size_t i = 0; i < live.size(); ++i)
        {
            float   *o = &buf[i * 8];
            const P &q = live[i];
            for (int k = 0; k < 3; ++k)
                o[k] = q.prev[k] + (q.world[k] - q.prev[k]) * frac;
            o[3] = q.fade;
            o[4] = live[i].quat[0], o[5] = live[i].quat[1], o[6] = live[i].quat[2], o[7] = live[i].quat[3];
        }
        return (int)live.size();
    }
};

struct ParticleShaders
{
    struct Pass
    {
        GLuint                                      prog = 0;
        RsxVertexProgram                            vp;
        RsxFragmentProgram                          fp;
        GLint                                       locVC = -1, locC = -1, locCamPV = -1, locSparkSize = -1;
        std::map<int, std::array<float, 4>>         vcon; // constant register -> value
        std::map<std::string, std::array<float, 4>> fcon; // fragment param -> value
    } pass[2];

    GLuint irid = 0, vao = 0, cornerVbo = 0, partVbo = 0;
    int    capacity     = 0;
    bool   camPerVertex = false; // wide desktops: per-sparkle camera x (see init)
    // Per-sparkle size scale by along-wave x: (mid/near scale, far scale, seam x, ramp width). Sparkles
    // at x <= seam keep firmware size (the inner/single-monitor look); past it they ramp to the smaller,
    // sharper outer-panel sizes. seam = 1e9 disables it (every sparkle firmware size). See init/sparkSizeK.
    float sparkSize[4] = {1.0f, 1.0f, 1e9f, 1.0f};
    bool  ok           = false;

    static GLuint compile(GLenum type, const std::string &src)
    {
        GLuint      s = glCreateShader(type);
        const char *c = src.c_str();
        glShaderSource(s, 1, &c, nullptr);
        glCompileShader(s);
        GLint okc = 0;
        glGetShaderiv(s, GL_COMPILE_STATUS, &okc);
        if (!okc)
        {
            char log[4096];
            glGetShaderInfoLog(s, sizeof log, nullptr, log);
            std::cerr << "particle shader: " << log << std::endl;
        }
        return s;
    }

    bool init(const Qrc &qrc)
    {
        static const char *NAME[2] = {"particles_quads", "particles_second"};
        for (int k = 0; k < 2; ++k)
        {
            Pass       &p = pass[k];
            std::string err;
            const auto *vpo = qrc.get(std::string("lib/particles/") + NAME[k] + ".vpo");
            const auto *fpo = qrc.get(std::string("lib/particles/") + NAME[k] + ".fpo");
            // _LightPack[0].x is the camera x the vertex program measures focus (hence sparkle size)
            // from. Moving it per sparkle (to pull an off-axis sparkle into focus on a wide desktop)
            // tilts the billboard so sharp dots project as horizontal streaks on the outer panel, so we
            // leave it off (camPerVertex = false; uCamPerVertex = 0 -> return the real camera x). Far
            // sparkles are kept crisp instead by scaling their size per sparkle (sparkSizeK) by position.
            // The per-sparkle camera form is kept here, dormant, as uCamPerVertex * sparkle x.
            //
            // sparkSizeK gives the per-sparkle size scale. uSparkSize = (midNearK, farK, seamX, rampW).
            // A sparkle whose along-wave x is at/below seamX (the inner panel, e.g. the one showing the
            // PS3 1:1) keeps the firmware size (scale 1); past the seam it ramps over rampW to the outer
            // panel's smaller, sharper sizes. Returns (mid/near scale, far scale). Off (seamX huge) = 1.
            static const char *PRELUDE =
                "uniform float uCamPerVertex;\n"
                "uniform vec4  uSparkSize;\n" // (midNearK, farK, seamX, rampW)
                "float ps3CamX(vec3 p, float c) {\n"
                "    return uCamPerVertex <= 0.0 ? c : p.x * uCamPerVertex;\n"
                "}\n"
                "vec2 sparkSizeK(vec3 p) {\n"
                "    if (uSparkSize.z > 1e8) return vec2(1.0);\n"
                "    float t = clamp((p.x - uSparkSize.z) / max(uSparkSize.w, 1e-3), 0.0, 1.0);\n"
                "    return mix(vec2(1.0), uSparkSize.xy, t);\n"
                "}\n";
            RsxVertexProgram           probe;
            bool                       okv = vpo && translateRsxVertexProgram(*vpo, probe, err);
            std::map<int, std::string> ov;
            if (okv && probe.params.count("_LightPack[0]"))
                ov[probe.params["_LightPack[0]"]] = "vec4(ps3CamX(v0.xyz, $C.x), $C.yzw)";
            if (okv && probe.params.count("_ParticleSize"))
                ov[probe.params["_ParticleSize"]] =
                    "vec4($C.xy * sparkSizeK(v0.xyz).x, $C.z * sparkSizeK(v0.xyz).y, $C.w)";
            if (!okv || !fpo || !translateRsxVertexProgram(*vpo, p.vp, err, ov, PRELUDE) ||
                !translateRsxFragmentProgram(*fpo, p.fp, err, "vec4(0.0)", true))
            {
                std::cerr << "particle pass " << NAME[k] << ": " << (vpo && fpo ? err : "not found") << std::endl;
                return false;
            }
            // alpha test GREATER 0 (capture: ALPHA_FUNC 0x204, ref 0)
            size_t last = p.fp.glsl.rfind('}');
            p.fp.glsl.insert(last, "    if (!(FragColor.a > 0.0)) discard;\n");
            GLuint vs = compile(GL_VERTEX_SHADER, p.vp.glsl), fs = compile(GL_FRAGMENT_SHADER, p.fp.glsl);
            p.prog = glCreateProgram();
            glAttachShader(p.prog, vs);
            glAttachShader(p.prog, fs);
            glLinkProgram(p.prog);
            GLint linked = 0;
            glGetProgramiv(p.prog, GL_LINK_STATUS, &linked);
            if (!linked)
            {
                char log[4096];
                glGetProgramInfoLog(p.prog, sizeof log, nullptr, log);
                std::cerr << "particle program " << NAME[k] << ": " << log << std::endl;
                return false;
            }
            p.locVC        = glGetUniformLocation(p.prog, "uVC");
            p.locCamPV     = glGetUniformLocation(p.prog, "uCamPerVertex");
            p.locSparkSize = glGetUniformLocation(p.prog, "uSparkSize");
            p.locC         = glGetUniformLocation(p.prog, "uC");
            glUseProgram(p.prog);
            for (auto &s : p.fp.samplers)
                glUniform1i(glGetUniformLocation(p.prog, ("uTex" + std::to_string(s.second)).c_str()), 0);
        }

        int                  w = 0, h = 0;
        std::vector<uint8_t> rgba;
        if (!qrc.tga("particles/proc_iridescent.tga", w, h, rgba))
            return std::cerr << "particles: proc_iridescent.tga not found" << std::endl, false;
        glGenTextures(1, &irid);
        glBindTexture(GL_TEXTURE_2D, irid);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_MIRRORED_REPEAT); // capture: wrap s,t = mirror
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_MIRRORED_REPEAT);

        static const float corner[8] = {0, 0, 1, 0, 1, 1, 0, 1};
        glGenVertexArrays(1, &vao);
        glBindVertexArray(vao);
        glGenBuffers(1, &cornerVbo);
        glBindBuffer(GL_ARRAY_BUFFER, cornerVbo);
        glBufferData(GL_ARRAY_BUFFER, sizeof corner, corner, GL_STATIC_DRAW);
        glEnableVertexAttribArray(8);
        glVertexAttribPointer(8, 2, GL_FLOAT, GL_FALSE, 0, nullptr);
        glGenBuffers(1, &partVbo);
        glBindBuffer(GL_ARRAY_BUFFER, partVbo);
        for (int a : {0, 11})
        {
            glEnableVertexAttribArray(a);
            glVertexAttribPointer(a, 4, GL_FLOAT, GL_FALSE, 32, (void *)(intptr_t)(a == 0 ? 0 : 16));
            glVertexAttribDivisor(a, 1);
        }
        glVertexAttrib4f(10, 0, 0, 0, 0);
        glBindVertexArray(0);
        ok = true;
        return true;
    }

    // Per-pass constants: vertex program by register (only the registers the program reads are
    // uploaded; its internal constants keep their file values), fragment program by parameter name.
    void setVC(int k, int reg, float x, float y, float z, float w)
    {
        pass[k].vcon[reg] = {x, y, z, w};
    }

    void setFC(int k, const std::string &name, float x, float y, float z, float w)
    {
        pass[k].fcon[name] = {x, y, z, w};
    }

    // Set a vertex parameter by name (e.g. "_Focus", "_ModelviewProjection[2]") in both passes.
    void setParam(const std::string &name, float x, float y, float z, float w)
    {
        for (int k = 0; k < 2; ++k)
        {
            auto it = pass[k].vp.params.find(name);
            if (it != pass[k].vp.params.end())
                setVC(k, it->second, x, y, z, w);
            if (pass[k].fp.params.count(name))
                setFC(k, name, x, y, z, w);
        }
    }

    // data: n particles x 8 floats (pos xyzw, rotation quaternion xyzw). Draws into the bound
    // framebuffer, additively.
    void draw(const float *data, int n)
    {
        if (!ok || n <= 0)
            return;
        glBindBuffer(GL_ARRAY_BUFFER, partVbo);
        if (n > capacity)
        {
            glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)n * 32, data, GL_STREAM_DRAW);
            capacity = n;
        }
        else
            glBufferSubData(GL_ARRAY_BUFFER, 0, (GLsizeiptr)n * 32, data);
        glEnable(GL_BLEND);
        glBlendEquation(GL_FUNC_ADD);
        glBlendFunc(GL_ONE, GL_ONE);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, irid);
        glBindVertexArray(vao);
        for (int k = 0; k < 2; ++k)
        {
            Pass &p = pass[k];
            glUseProgram(p.prog);
            std::vector<float> vc = p.vp.constants;
            for (size_t i = 0; i < p.vp.regs.size(); ++i)
            {
                auto it = p.vcon.find(p.vp.regs[i]);
                if (it != p.vcon.end())
                    for (int j = 0; j < 4; ++j)
                        vc[i * 4 + j] = it->second[j];
            }
            if (!vc.empty())
                glUniform4fv(p.locVC, (GLsizei)(vc.size() / 4), vc.data());
            glUniform1f(p.locCamPV, camPerVertex ? 1.0f : 0.0f); // off by default (see ps3CamX)
            glUniform4fv(p.locSparkSize, 1, sparkSize);
            std::vector<float> fc = p.fp.constants;
            for (auto &kv : p.fcon)
            {
                auto it = p.fp.params.find(kv.first);
                if (it != p.fp.params.end())
                    for (int slot : it->second)
                        for (int j = 0; j < 4; ++j)
                            fc[slot * 4 + j] = kv.second[j];
            }
            if (!fc.empty())
                glUniform4fv(p.locC, (GLsizei)(fc.size() / 4), fc.data());
            glDrawArraysInstanced(GL_TRIANGLE_FAN, 0, 4, n);
        }
        glBindVertexArray(0);
        glDisable(GL_BLEND);
    }
};
