/**
 * GLSL source for the wave scene, split out of scene.hpp so the renderer file is the GL logic and
 * this file is the shader text. These are plain string literals (static const char *), included by
 * scene.hpp; moving them here changes nothing about how they compile or run.
 *
 * Each program is assembled in Scene::init / BackgroundShader from these pieces. See the comments on
 * each literal and docs/REVERSE_ENGINEERING.md for what the firmware shaders do and how they were
 * decoded.
 */
#pragma once

// ==========================================
// SHADERS
// ==========================================

// Fullscreen triangle. vUV is the fragment's position in the destination viewport (0..1). gUV is
// that remapped into global desktop UV via uUvLo/uUvHi, so the background shader can draw just this
// view's sub-rectangle of the whole desktop. On a single monitor uUvLo=(0,0), uUvHi=(1,1).
static const char *FULLSCREEN_VS = R"(
#version 330 core
out vec2 vUV;
out vec2 gUV;
uniform vec2 uUvLo = vec2(0.0);
uniform vec2 uUvHi = vec2(1.0);
void main() {
    vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
    vUV = p;
    gUV = mix(uUvLo, uUvHi, p);
    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
)";

// Same triangle for the firmware background shader, but its vUV is the GLOBAL desktop UV, so each
// output renders only its slice of one continuous sky.
static const char *BACKGROUND_VS = R"(
#version 330 core
out vec2 vUV;
uniform vec2 uUvLo = vec2(0.0);
uniform vec2 uUvHi = vec2(1.0);
void main() {
    vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
    vUV = mix(uUvLo, uUvHi, p);
    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
)";

// The wave, as decoded from the firmware.
//   ffd_shader1.fpo: displacement of each lattice control point at lattice coords (u, w) and time T
//   spline.elf:      cubic B-spline FFD over 8x4x4 cells (11x7x7 control points)
//   LINE1.mnu:       sheet = (lattice + disp * FFD SCALE2) * FFD SCALE1 + FFD OFFSET,
//                    then rotated by ANG/ANG ROT and placed at POS in view space (camera at origin)
static const char *WAVE_COMMON = R"(
uniform float uT;
uniform mat4  uProj;
uniform mat3  uRot;
uniform vec3  uPos, uS1, uS2, uOff;
uniform float uBendX;
uniform float uLatShift;
uniform float uAddOff;
uniform float uShiftY; // screen-space lens shift, calibrated against PS3 footage
vec4 project(vec3 p) { vec4 c = uProj * vec4(p, 1.0); c.y += uShiftY * c.w; return c; }

// The displacement is a function of u plus a function of w (y only): ffdDispU(u) + (0, ffdDispW(w)).
vec2 ffdDispU(float u, float T) {
    float e   = exp(2.0 * (u - 0.5));
    float th  = (e - 1.0) / (e + 1.0);                       // tanh(u - 0.5)
    float amp = 0.24 * (th + 1.0) * (sin(2.0 * T) + 3.0) * exp(-0.0001 * T);
    float d   = u - 0.8333333 * (sin(0.1 * T) + 0.2);        // drifting hump
    float dy  = amp * sin(7.85 * u - 2.5 * T - 1.25) + 0.5 * sin(0.25 * T) + exp(-50.0 * d * d);
    float dx  = 0.2 * u + 1.3 * u * u - 0.15;
    return vec2(dx, dy);
}
float ffdDispW(float w, float T) { return 0.125 * sin(T - 6.28 * w); }

vec4 bspline(float t) {
    float t2 = t * t, t3 = t2 * t, it = 1.0 - t;
    return vec4(it * it * it, 3.0 * t3 - 6.0 * t2 + 4.0, -3.0 * t3 + 3.0 * t2 + 3.0 * t + 1.0, t3) / 6.0;
}

vec2 latticeDisp(float s, float w, float T) {
    // cells past 7 / below 0 only occur on the wallpaper extension (the displacement is analytic in u)
    float cu = (s < 0.0 || s >= 1.0) ? floor(s * 8.0) : clamp(floor(s * 8.0), 0.0, 7.0), cw = clamp(floor(w * 4.0), 0.0, 3.0);
    vec4  bu = bspline(s * 8.0 - cu), bw = bspline(w * 4.0 - cw);
    // sum over m, n of bu[m] bw[n] disp(u_m, w_n): the weights each sum to 1, so the two parts of the
    // displacement separate and 4 + 4 evaluations replace 16
    vec2  acc = vec2(0.0);
    for (int m = 0; m < 4; ++m)
    {
        acc += bu[m] * ffdDispU((cu + float(m) - 1.0) / 8.0, T);
        acc.y += bw[m] * ffdDispW((cw + float(m) - 1.0) / 4.0, T);
    }
    return acc;
}

// The cloth (see cloth.hpp): 19 strands x 19 points, uploaded each frame. The surface through it is a
// uniform bicubic B-spline (a along a strand, b across strands), then bent by the FFD lattice:
// lattice coords L = cloth / FFD SCALE1, sheet = (L + disp(L.x, L.z) * FFD SCALE2) * FFD SCALE1 + FFD OFFSET.
uniform sampler2D uCloth;
vec3 clothCP(int p, int l) { return texelFetch(uCloth, ivec2(clamp(p, 0, 18), clamp(l, 0, 18)), 0).xyz; }
vec3 clothPoint(float a, float b) {
    float ta = a * 16.0, tb = b * 16.0;
    float ka = clamp(floor(ta), 0.0, 15.0), kb = clamp(floor(tb), 0.0, 15.0);
    vec4  wa = bspline(ta - ka), wb = bspline(tb - kb);
    vec3  acc = vec3(0.0);
    for (int m = 0; m < 4; ++m)
        for (int n = 0; n < 4; ++n)
            acc += wa[m] * wb[n] * clothCP(int(ka) + m, int(kb) + n);
    return acc;
}
// spline.elf: L = (p - FFD OFFSET) / FFD SCALE1, lattice cell from L clamped to [0, 1),
// out = (L + sum B(L) disp) * FFD SCALE2. The extra FFD SCALE1 factor on the way to world space
// is inferred (it gives the footage's length); the world transform is rotate(ANG, ANG ROT) + POS.
// Along the wave (x) the PS3 uses the lattice's x alone, sum B(L) * (0.2u + 1.3u^2 - 0.15), not L.x plus it:
// that places all 19 points of every strand within ~1 unit of five RSX captures (L.x + lattice overshoots the
// free end by ~20 units). Inferred from the captures; the SPU code for it is not decoded. uBendX = 0 restores
// the old mapping.
vec3 deformCloth(vec3 c, float T, bool ext) {
    vec3 L = (c - uOff) / uS1;
    L.x += uLatShift;
    vec2 d = latticeDisp(ext ? L.x : clamp(L.x, 0.0, 0.9999), clamp(L.z, 0.0, 0.9999), T);
    vec3 q = L + vec3(d, 0.0);
    q.x -= uBendX * L.x;
    return uRot * (q * uS2 * uS1 + uAddOff * uOff) + uPos;
}
vec3 sheetView0(float a, float b, float T) { return deformCloth(clothPoint(a, b), T, false); }
// Past either end of the PS3's sheet (a < 0 or a > 1, only drawn when Tuning::extend > 0 for wide
// desktops) the cloth continues straight along its end direction (shared by all strands, x and y
// only, so strands neither fan out nor run toward the camera) and goes through the same lattice,
// so the extension keeps the wave's motion and folds and runs off screen.
vec3 sheetView(float a, float b, float T) {
    if (a >= 0.0 && a <= 1.0) return sheetView0(a, b, T);
    const float h = 0.1;
    float e = clamp(a, 0.0, 1.0), f = a > 1.0 ? 1.0 - h : h;
    vec3  d = vec3(0.0);
    if (a > 1.0)
    {
        d = (clothPoint(e, b) - clothPoint(f, b)) / h; // free end: each strand its own way (folds keep crossing)
        d.z = 0.0; // but never toward the camera (it swung into the lens when the end pointed at it)
    }
    else
    {
        for (int i = 0; i < 3; ++i) // anchor end: strands converge there, so share one direction
        {
            float bb = 0.25 + 0.25 * float(i);
            d += (clothPoint(e, bb) - clothPoint(f, bb)) / (3.0 * h);
        }
        d.z = 0.0;
    }
    vec3 p = deformCloth(clothPoint(e, b) + d * abs(a - e), T, true);
    // x keeps the end's own stretch (the lattice's x grows quadratically past the end, which would
    // smear the lines into a blur and thin the sparkles out)
    vec3 pe = sheetView0(e, b, T), pf = sheetView0(a > 1.0 ? e - 0.02 : e + 0.02, b, T);
    p.x = pe.x + (pe.x - pf.x) / 0.02 * abs(a - e);
    return p;
}
)";

// lines1.vpo, decoded: params = (Fresnel*k, Brightness*k, |e.t|*k, crd.y) with
// k = |e . T_raw| / |pos| * MipmapBias. The vertex attribute the shader calls "nrm" is the SPU's
// spline derivative across the sheet (dP/dw), not the surface normal: |e.t| peaks where the sheet
// turns edge-on, which is what makes the folds glow on a real PS3.
static const char *WAVE_VS_TAIL = R"(
layout (location = 0) in vec2 aSW; // lattice s (along), w (across)
out vec2  vCrd;
out float vK;
out float vLutX;
uniform float uMipBias, uNormScale;

void main() {
    float s = aSW.x, w = aSW.y;
    const float h = 0.002;
    vec3 p  = sheetView(s, w, uT);
    vec3 ds = (sheetView(s + h, w, uT) - sheetView(s - h, w, uT)) / (2.0 * h);
    vec3 dw = (sheetView(s, w + h, uT) - sheetView(s, w - h, uT)) / (2.0 * h);
    vec3 e = normalize(p);
    vec3 n = normalize(cross(ds, dw));
    // Thin-film brightness: faint where the sheet faces the camera, bright where it turns
    // edge-on (folds). Fitted to footage of a real PS3; see docs for the decoded k term.
    float c = abs(dot(e, n));
    vK    = min(1.0 / (c + uNormScale), 1.0 / uNormScale) * uMipBias / 1.86707;
    vLutX = c;
    vCrd  = vec2(aSW.y, s);
    gl_Position = project(p);
}
)";

// lines1.fpo, decoded: I = (Fresnel*k*LUT.r + Brightness*k*LUT.g*stripe) * crd.y, then _Encode.
static const char *WAVE_FS = R"(
#version 330 core
in vec2  vCrd;
in float vK;
in float vLutX;
out vec4 FragColor;
uniform sampler2D uFresLUT;
uniform float uBrightness, uFresnel, uSpacing, uGain;
uniform bool  uMask;

void main() {
    vec2 lut = texture(uFresLUT, vec2(vLutX, 0.5)).rg;

    // _Stripes: SPACING fine lines across the sheet. The texture is built at runtime, so this is
    // an antialiased line profile that averages out to haze where lines are closer than a pixel.
    float x  = vCrd.x * uSpacing;
    float px = max(fwidth(x), 1e-4);
    const float LINE_W = 0.22;
    float d  = abs(fract(x) - 0.5);
    float line = clamp((d - (0.5 - LINE_W)) / px + 0.5, 0.0, 1.0);
    float stripe = mix(line, LINE_W * 2.0, smoothstep(0.15, 0.6, px)) / (LINE_W * 2.0); // MIPMAP BIAS-like blur

    // crd.y: fade toward the ends of the sheet
    float ends = smoothstep(0.0, 0.12, vCrd.y) * smoothstep(1.0, 0.88, vCrd.y);

    float i = vK * uBrightness * stripe * ends * uGain * 0.06;
    if (uMask) i = 1000.0; // debugging: solid silhouette (PS3W_MASK)
    FragColor = vec4(vec3(i), 1.0);
}
)";

// lines1.vpo + lines1.fpo, run as the firmware does (checked against two RSX captures of the real XMB):
//   pos  = clip-space position (the SPU hands the GPU projected vertices)
//   nrm  = cross(dP/du, dP/dv) in clip space, u across strands and v along, in B-spline segment units
//          (captured attribute 9: direction cosine 1.0000, scale 1/16^2 of per-unit derivatives)
//   e = normalize(pos.xyz),  k = |e.nrm| / |pos.xyz| * MipmapBias
//   crd  = (u, ramp(u) * ramp(v)),  ramp(x) = clamp(10 min(x, 1 - x), 0, 1)
// Shading uses a fixed copy of the PS3's own 16:9 projection (uShadeProj) rather than the view's, so k
// is identical on every monitor of a spanning wallpaper.
static const char *WAVE_FW_VS_TAIL = R"(
layout (location = 0) in vec2 aSW; // s along the strands, w across
out vec2 vT0;     // (crd.x, k)
out vec4 vParams; // (Fresnel k, Brightness k, |e.n| k, crd.y)
uniform mat4  uShadeProj;
uniform float uMipBias, uFresnelP, uBrightnessP;
uniform float uExt; // Tuning::extend: the edge fade moves to the ends of the extended sheet
// Shading camera, moved sideways per vertex just enough that the vertex lies inside the PS3's 16:9
// frame (|x / distance| <= 0.886): unchanged on a 16:9 screen, continuous across wide desktops,
// where the PS3's one camera would make the outer parts dim and soft.
float shadeShift;
vec3 clipS(float s, float w) { return (uShadeProj * vec4(sheetView(s, w, uT) - vec3(shadeShift, 0.0, 0.0), 1.0)).xyz; }
float ramp(float x) { return clamp(10.0 * min(x, 1.0 - x), 0.0, 1.0); }
void main() {
    float s = aSW.x, w = aSW.y;
    const float h = 0.002;
    vec3  p0 = sheetView(s, w, uT);
    float dist = 2.0 - p0.z;
    shadeShift = p0.x - clamp(p0.x / dist, -0.886, 0.886) * dist;
    vec3  cp  = clipS(s, w);
    vec3  du  = (clipS(s, w + h) - clipS(s, w - h)) / (2.0 * h) / 16.0;
    vec3  dv  = (clipS(s + h, w) - clipS(s - h, w)) / (2.0 * h) / 16.0;
    vec3  nrm = cross(du, dv);
    float len = length(cp);
    vec3  e   = cp / len;
    float k   = abs(dot(e, nrm)) / len * uMipBias;
    float c   = abs(dot(e, normalize(nrm)));
    vT0     = vec2(w, k);
    vParams = vec4(uFresnelP * k, uBrightnessP * k, c * k, ramp(w) * ramp((s + uExt) / (1.0 + 2.0 * uExt)));
    gl_Position = project(sheetView(s, w, uT));
}
)";

static const char *WAVE_FW_VS_BAKED = R"(
layout (location = 0) in vec2 aSW; // s along the strands, w across
out vec2 vT0;     // (crd.x, k)
out vec4 vParams; // (Fresnel k, Brightness k, |e.n| k, crd.y)
uniform mat4  uShadeProj;
uniform float uMipBias, uFresnelP, uBrightnessP;
uniform float uExt; // Tuning::extend: the edge fade moves to the ends of the extended sheet
// Shading camera, moved sideways per vertex just enough that the vertex lies inside the PS3's 16:9
// frame (|x / distance| <= 0.886): unchanged on a 16:9 screen, continuous across wide desktops,
// where the PS3's one camera would make the outer parts dim and soft.
float shadeShift;
// The sheet at every mesh vertex and its four neighbours (+-h in s and w), computed once per frame for
// all monitors (WAVE_BAKE_FS): the same values the lines above would compute per vertex and per view.
uniform sampler2D uB0, uB1, uB2, uB3, uB4;
uniform int uSegS, uSegW;
ivec2 cell;
vec3 fetchB(sampler2D t) { return texelFetch(t, cell, 0).xyz; }
vec3 clipP(vec3 p) { return (uShadeProj * vec4(p - vec3(shadeShift, 0.0, 0.0), 1.0)).xyz; }
float ramp(float x) { return clamp(10.0 * min(x, 1.0 - x), 0.0, 1.0); }
void main() {
    float s = aSW.x, w = aSW.y;
    const float h = 0.002;
    cell = ivec2(int(round((s + uExt) / (1.0 + 2.0 * uExt) * float(uSegS))), int(round(w * float(uSegW))));
    vec3  p0 = fetchB(uB0);
    float dist = 2.0 - p0.z;
    shadeShift = p0.x - clamp(p0.x / dist, -0.886, 0.886) * dist;
    vec3  cp  = clipP(p0);
    vec3  du  = (clipP(fetchB(uB3)) - clipP(fetchB(uB4))) / (2.0 * h) / 16.0;
    vec3  dv  = (clipP(fetchB(uB1)) - clipP(fetchB(uB2))) / (2.0 * h) / 16.0;
    vec3  nrm = cross(du, dv);
    float len = length(cp);
    vec3  e   = cp / len;
    float k   = abs(dot(e, nrm)) / len * uMipBias;
    float c   = abs(dot(e, normalize(nrm)));
    vT0     = vec2(w, k);
    vParams = vec4(uFresnelP * k, uBrightnessP * k, c * k, ramp(w) * ramp((s + uExt) / (1.0 + 2.0 * uExt)));
    gl_Position = project(p0);
}
)";
static const char *WAVE_BAKE_FS     = R"(
uniform int   uSegS, uSegW;
uniform float uExt;
layout(location = 0) out vec4 o0; // sheet at the vertex
layout(location = 1) out vec4 o1; // s + h
layout(location = 2) out vec4 o2; // s - h
layout(location = 3) out vec4 o3; // w + h
layout(location = 4) out vec4 o4; // w - h
void main() {
    int   i = int(gl_FragCoord.x), j = int(gl_FragCoord.y);
    float s = -uExt + (1.0 + 2.0 * uExt) * float(i) / float(uSegS), w = float(j) / float(uSegW);
    const float h = 0.002;
    o0 = vec4(sheetView(s, w, uT), 1.0);
    o1 = vec4(sheetView(s + h, w, uT), 1.0);
    o2 = vec4(sheetView(s - h, w, uT), 1.0);
    o3 = vec4(sheetView(s, w + h, uT), 1.0);
    o4 = vec4(sheetView(s, w - h, uT), 1.0);
}
)";

// Debugging (PS3W_CAPMESH=file): lines1.vpo run on a mesh replayed from an RSX capture (clip-space
// position, SPU normal, crd), to compare our shading and composite against a screenshot of that frame.
static const char *WAVE_CAP_VS = R"(
#version 330 core
layout (location = 0) in vec4 aPos;
layout (location = 1) in vec4 aNrm;
layout (location = 2) in vec2 aCrd;
out vec2 vT0;
out vec4 vParams;
uniform float uMipBias, uFresnelP, uBrightnessP;
void main() {
    float len = length(aPos.xyz);
    vec3  e   = aPos.xyz / len;
    float k   = abs(dot(e, aNrm.xyz)) / len * uMipBias;
    float c   = abs(dot(e, normalize(aNrm.xyz)));
    vT0     = vec2(aCrd.x, k);
    vParams = vec4(uFresnelP * k, uBrightnessP * k, c * k, aCrd.y);
    gl_Position = aPos;
}
)";

// I = (Fresnel k LUT.r + Brightness k LUT.g Stripes(s, k)) crd.y, written as _Encode(I) and summed with
// additive blending in an 8-bit target (it saturates where layers pile up, as on the PS3).
// s = saturate(frac(crd.x Spacing) - Thinness) / (1 - Thinness). LINE1's THINNESS is 1, which makes s 0/0
// on the PS3 too (RPCS3 compiles it as plain x / y); we read it as 0, the stripe texture's edge column.
static const char *WAVE_FW_FS = R"(
#version 330 core
in vec2 vT0;
in vec4 vParams;
out vec4 FragColor;
uniform sampler2D uStripes, uFresLUT, uEncode;
uniform float uSpacing, uThinness;
void main() {
    float den = 1.0 - uThinness;
    float s   = den > 0.0 ? clamp(fract(vT0.x * uSpacing) - uThinness, 0.0, 1.0) / den : 0.0;
    float stripe = texture(uStripes, vec2(s, vT0.y)).r;
    vec2  lut = texture(uFresLUT, vParams.zw).rg;
    float I   = (vParams.x * lut.r + vParams.y * lut.g * stripe) * vParams.w;
    FragColor = texture(uEncode, vec2(I, 0.5));
}
)";

// LinesController's decode of the 8-bit lines buffer: 0.5 hi + lo / 32.
static const char *LINES_DECODE_FS = R"(
#version 330 core
in vec2 vUV;
out vec4 FragColor;
uniform sampler2D uLines8;
void main() {
    vec4 c = texture(uLines8, vUV);
    float d = c.g * 0.5 + c.r * 0.03125;
    FragColor = vec4(vec3(d), 1.0);
}
)";

static const char *PARTICLE_VS_TAIL = R"(
layout (location = 0) in vec3 aSeed;
out float vAlpha;
out float vSoft;
uniform float uViewportH;
uniform float uTanHalfFov;
uniform float uSS = 1.0; // supersampling factor: point-size clamps are in screen pixels
uniform float uTime; // seconds

float h1(float n) { return fract(sin(n) * 43758.5453); }

void main() {
    float life  = 5.0 + aSeed.x * 6.0;
    float t     = uTime + aSeed.y * 97.0;
    float cycle = floor(t / life);
    float age   = mod(t, life);
    float k     = cycle * 13.17 + aSeed.z * 71.3;

    // born on the sheet, then drift (PARTICLES.mnu: slow emit, high friction, brownian motion)
    float s = 0.08 + 0.84 * h1(k + 1.0);
    float w = h1(k + 2.0);
    vec3  p = sheetView(s, w, uT);
    // most sparkles hug the ribbon; some drift further out
    float spread = h1(k + 9.0) < 0.7 ? 0.6 : 3.0;
    p += vec3(0.0, (h1(k + 8.0) - 0.5) * spread, (h1(k + 10.0) - 0.5) * 2.0);
    vec3 vel = vec3(0.12 + 0.10 * h1(k + 3.0), 0.06 * (h1(k + 4.0) - 0.5), 0.15 * (h1(k + 5.0) - 0.5));
    p += vel * age + 0.08 * vec3(sin(age * 1.3 + k), sin(age * 1.7 + k * 2.0), sin(age * 0.9 + k * 3.0));

    vec4 clip = project(p);
    gl_Position = clip;

    // depth of field from PARTICLES.mnu: sharp between near focus (6.1) and far focus (12.8)
    float dist = clip.w;
    float blur = clamp(max(6.12 - dist, dist - 12.8) / 3.5, 0.0, 1.0);
    float pxs  = uViewportH / (2.0 * uTanHalfFov * dist);
    gl_PointSize = clamp((0.016 + 0.08 * blur) * pxs * (0.5 + 1.0 * h1(k + 6.0) * h1(k + 6.0)), 1.5 * uSS, 30.0 * uSS);

    float lifeFade = smoothstep(0.0, 0.15, age / life) * (1.0 - smoothstep(0.7, 1.0, age / life));
    float twinkle  = 0.55 + 0.45 * sin(uTime * (2.0 + 3.0 * h1(k + 7.0)) + k);
    vAlpha = lifeFade * twinkle * mix(1.0, 0.3, blur);
    vSoft  = blur;
}
)";

static const char *PARTICLE_FS = R"(
#version 330 core
in float vAlpha;
in float vSoft;
out vec4 FragColor;
void main() {
    float r = length(gl_PointCoord - 0.5) * 2.0;
    if (r > 1.0) discard;
    // small sparkles are crisp pin-points; defocused ones become soft discs (bokeh)
    float sharp = 1.0 - smoothstep(0.35, 1.0, r);
    float soft  = (1.0 - smoothstep(0.55, 1.0, r)) * 0.45;
    float core  = mix(sharp, soft, vSoft);
    FragColor = vec4(vec3(core * vAlpha * 0.5), 1.0);
}
)";

// Bright pass (HDR.mnu GLARE THRESH) into a quarter-res buffer. uEncoded: uScene is the 8-bit lines
// buffer itself, decoded here as in LINES_DECODE_FS (linear, so it commutes with the filtering).
static const char *BRIGHT_FS = R"(
#version 330 core
in vec2 vUV;
out vec4 FragColor;
uniform sampler2D uScene;
uniform bool  uEncoded;
uniform float uThresh;
void main() {
    vec4 s = texture(uScene, vUV);
    vec3 c = uEncoded ? vec3(s.g * 0.5 + s.r * 0.03125) : s.rgb;
    float l = max(c.r, max(c.g, c.b));
    FragColor = vec4(c * max(l - uThresh, 0.0) / max(l, 1e-4), 1.0);
}
)";

static const char *BLUR_FS = R"(
#version 330 core
in vec2 vUV;
out vec4 FragColor;
uniform sampler2D uTex;
uniform vec2 uDir; // texel step * direction
void main() {
    const float w[5] = float[](0.227027, 0.1945946, 0.1216216, 0.054054, 0.016216);
    vec3 c = texture(uTex, vUV).rgb * w[0];
    for (int i = 1; i < 5; ++i) {
        c += texture(uTex, vUV + uDir * float(i)).rgb * w[i];
        c += texture(uTex, vUV - uDir * float(i)).rgb * w[i];
    }
    FragColor = vec4(c, 1.0);
}
)";

// Final composite, after LinesController.fpo: col = Back * vgradcol + lines * hgradcol.
// The background is the monthly day/night texture blend (back_colours0.fpo); the lines layer
// (wave + sparkles, HDR) gets glare and the extended-Reinhard tone map (_Exposure, _WhiteSqrRcp).
// vUV is this view's local 0..1; gUV is the global desktop UV for the background gradients/texture.
static const char *COMPOSITE_FS = R"(
#version 330 core
in vec2 vUV;
in vec2 gUV;
out vec4 FragColor;
uniform sampler2D uDay, uNight, uLines, uGlare, uBack;
uniform float uNightAmt, uExposure, uWhite, uGlareLevel, uBackExposure;
uniform bool uFirmwareBack; // uBack holds back_colours0.fpo's output
uniform float uLinesGain;
uniform bool  uFwTone;
uniform bool  uEncoded; // uLines is the 8-bit lines buffer: decode it here (LINES_DECODE_FS)
uniform vec3 uCol1, uCol2, uCol3, uCol4;
uniform vec2 uGridMm; // desktop size in mm; (0,0) = no grid
vec3 linesAt(vec2 uv) {
    vec4 s = texture(uLines, uv);
    return uEncoded ? vec3(s.g * 0.5 + s.r * 0.03125) : s.rgb;
}
void main() {
    vec2 tuv  = gUV; // DDS row 0 is the bottom of the screen (checked against PS3 footage)
    vec3 back = uFirmwareBack ? texture(uBack, vUV).rgb
                              : mix(texture(uDay, tuv).rgb, texture(uNight, tuv).rgb, uNightAmt);
    vec3 vgrad = mix(uCol2, uCol1, tuv.y);
    vec3 hgrad = mix(uCol3, uCol4, tuv.x);

    vec3 c;
    if (uFwTone) {
        // LinesController + preexpose tables + ToneApplyDisplay, read from an RSX capture: the tables are
        // linear (EXPOSURE x input over 0..16) and the display pass multiplies by 1, so the PS3's final image
        // is EXPOSURE (lines hgrad + back vgrad), plus glare.
        // The tables hold E*i/8 at texel i and are read with linear filtering at unnormalised coordinate 8x,
        // i.e. between texel centres, so the result is E * max(0, x - 1/16). Checked against two screenshot +
        // RSX-capture pairs of the real XMB (RMS 5.1 and 4.8 levels, better than any straight-line fit).
        vec3 lines = linesAt(vUV) * uLinesGain;
        c = uExposure * max(lines * hgrad + back * vgrad - 0.0625, 0.0) + texture(uGlare, vUV).rgb * uGlareLevel * uExposure * uLinesGain;
    } else {
        vec3 l = (linesAt(vUV) + texture(uGlare, vUV).rgb * uGlareLevel) * uExposure;
        l = l * (1.0 + l / (uWhite * uWhite)) / (1.0 + l);
        c = back * vgrad * uBackExposure + l * hgrad * uLinesGain;
    }
    if (uGridMm.x > 0.0) {
        // Alignment aid: a physical grid in mm over the whole desktop, 50 mm thin / 100 mm bold.
        vec2 mm = gUV * uGridMm;
        vec2 g50 = abs(fract(mm / 50.0 + 0.5) - 0.5) * 50.0, g100 = abs(fract(mm / 100.0 + 0.5) - 0.5) * 100.0;
        vec2 w = fwidth(mm);
        float thin = 1.0 - min(min(smoothstep(0.0, w.x, g50.x), smoothstep(0.0, w.y, g50.y)), 1.0);
        float bold = 1.0 - min(min(smoothstep(0.0, 2.0 * w.x, g100.x), smoothstep(0.0, 2.0 * w.y, g100.y)), 1.0);
        c = mix(c, vec3(1.0, 0.1, 0.1), max(thin * 0.45, bold));
    }
    FragColor = vec4(clamp(c, 0.0, 1.0), 1.0);
}
)";
