# How the real PS3 XMB wave is built

Sources (from an RPCS3 firmware 4.93 install):

- `dev_flash/vsh/resource/qgl/lines.qrc`: data, shaders and the SPU program. sha256 `dc6f6e30…fb685`
- `dev_flash/vsh/module/custom_render_plugin.sprx`: the PPU code that drives it. Decrypted with
  `rpcs3 --decrypt`.

Tags: **read** = seen directly in the file. **decoded** = disassembled microcode, translated by hand.
**inferred** = reasoning from names or behaviour, not confirmed.

Tools in this repo: `tools/extract_qrc.py` unpacks a `.qrc`. The RSX/SPU disassemblers used are described below.

## lines.qrc container (read)

- `QRCC` + big-endian u32 uncompressed size + zlib stream → a 563,936-byte `QRCF` image.
- QRCF header, big-endian u32s from offset 4: version `0x110`, toc `0x40`/`0x257c`, names `0x25c0`/`0x1402`,
  string table `0x39d0`/`0x1b` (`qrc file-table file src id`), data `0x39f0`/`0x860f0`.
- Each `file` element has a `src` attribute (type 6: data offset, size) and an `id` attribute (type 7: offset into
  the names table, whose entries are u32 + C string). There are 159 files.

## What it contains

| File | What it is |
|---|---|
| `LINE1.mnu`, `override/<mode>/LINE1.mnu` | Wave settings (read). Every key's semantics below |
| `BACKGROUND.mnu` | `FOVY 71.85`; 4 tint colours; `day`/`night` add `NIGHT2DAY 0→5.17 h`, `DAY2NIGHT 18.50→20.33 h` |
| `HDR.mnu` | `EXPOSURE 1.05, WHITE LEVEL 0.899, GLARE LEVEL 1.10, GLARE THRESH 0.739` |
| `PARTICLES.mnu` | Sparkle emitter; depth of field `near focus 6.12`, `far focus 12.8` |
| `textures/month_bg/{rgb,night}/MM.dds` | The real monthly backgrounds: 64×32 ARGB8 with 5 mips, day and night |
| `textures/TGA/freslut{,0,1,2}.tga` | 512×1 LUTs. `freslutN` pairs with `SHADER N`. `freslut1`: R = narrow spike at x≈0.0625, G = 1 |
| `spurs/moyou/spline/spline.elf` | SPU program: B-spline FFD evaluator (below) |
| `lib/moyou/ffd_shader{0-3}.fpo` | RSX fragment programs that animate the FFD lattice (`FFD SHADER` picks one) |
| `lib/moyou/lines{0,1,2}.{vpo,fpo}` | RSX wave shaders (`SHADER` picks one; 1 by default) |
| `lib/moyou/LinesController.fpo` | Final composite |
| `override/*` | `day night yoake(dawn) higure(dusk) black bright coldboot* gameboot* welcome* music_1 initial_setting` |

## The wave, decoded

The pipeline, end to end: a **cloth** of 19 strands × 19 points is simulated on the PPU (`custom_render_plugin`),
an **FFD lattice** animated on the RSX (`ffd_shader1.fpo`) bends it on the SPU (`spline.elf`), the result is
transformed into place and shaded as a striped translucent film (`lines1.vpo/.fpo`), then composited over the
**background** (`back_colours0.fpo`) by `LinesController.fpo`.

### Cloth: `custom_render_plugin` (decoded, PPU)

The lines object holds `N = 19` strands (`+0x30`) of `N = 19` points (`+0x2c`): positions at `+0xd4`, velocities at
`+0x164`. The constructor (`0x4e600`) loads one of three pre-settled 19×19 states from the plugin (variant 1 matches
LINE1's `END`); we start from a straight net and run the same simulation for 30,000 steps instead.

One step (`0x4bed0`, run at a fixed **60 Hz**: `0x4f814` accumulates frame time × 60):

```
time += TIMESTEP·1e-4          (reset to 0 past 10)
for strand l, point p:  spring(p, p−1, LENGTH, TENSION)          spring(p, p−2, 2·LENGTH, 10·TENSION)
                        spring(p, p−19, LENGTH, TENSION)          spring(p, p−38, 2·LENGTH, 10·TENSION)
                        V[p] += PERTURBATION · (noise, noise, noise)
    spring(a, b, rest, k): d = P[b]−P[a];  f = d/|d| · (|d| − rest)·k;  V[a] += f;  V[b] −= f
P += V · TIMESTEP·1e-4;   V −= V · DAMPING·TIMESTEP
then (0x4bce0):  phase += (time − phase)·0.1
    for strand i: φ = i/19 + phase
        V[first point] += (TIMESTEP·0.02, 0, 0)                    the free end streams out along +x
        P[last point]  = (0, END Y·(0.5 + 0.5·sin 11φ), END Z·0.5·(1 + cos 15φ)),  V = 0   pinned anchor
noise (0x4ab04): n = (c<<13)^c;  n = (n·(n·n·15731 + 789221) + 1376312589) & 0x7fffffff;  1 − n/2^30
                 with c a counter incremented per call
```

The anchors trace a Lissajous curve, so the strands spread over `0..END Y` vertically and `0..END Z` in depth:
that spread is the wave's thickness and its layered folds.

### Motion: `ffd_shader1.fpo` (decoded)

43 RSX instructions. With `T` the lattice time and `(u, w)` a lattice control point's coordinates (from the
`_UVW` texture), the output is that control point's displacement. Three instructions carry an output scale
(`/2`, `×2`, `/8`), missed in the first decode:

```
dy = 0.24·(1 + tanh(u−0.5))·(3 + sin 2T)·e^(−0.0001·T)·sin(7.85u − 2.5T − 1.25)   travelling wave, grows to the right
   + 0.5·sin(0.25T)                                                                slow vertical bob
   + exp(−50·(u − 0.8333·(sin 0.1T + 0.2))²)                                       hump drifting back and forth
   + 0.125·sin(T − 6.28w)                                                          small phase across the depth
dx = 0.2u + 1.3u² − 0.15                                                           static stretch to the right
```

`T = 10 × cloth time` (`0x4c4e4` passes `+0x2c0 × 10` to the lattice update `0x4a220`), i.e. 0.12 per second.

#### Continuous lattice time (deliberate divergence from the firmware)

The cloth clock resets to 0 once it passes 10 (the `if (time > 10) time = 0` in `Cloth::step`, decoded
from `custom_render_plugin.sprx`). Because `T = 10 × cloth time`, that reset makes `T` jump by ~100
radians in a single frame. The FFD terms are `sin(0.1 T)`, `sin(0.25 T)`, `sin(T …)` and an
`exp(−0.0001 T)` amplitude envelope; a 100-radian jump is not a whole period of any of them, so the
whole sheet changes shape in one frame. On a real PS3 the wave therefore snaps roughly every
`10 / (TIMESTEP·1e-4·60) ≈` a few minutes. This is faithful but ugly on a long-running wallpaper.

So by default we drive `T` from a **monotonic** copy of the cloth clock (`Scene::latTime`) that advances
by the same per-step amount but never wraps. The spring/anchor simulation still uses the wrapping
`cloth.time` exactly as the firmware does (only the lattice time `T` differs), so the wave's shape is
unchanged within a cycle and the motion is simply seamless across what would have been the reset. The
first rendered frame is seeded so the two agree exactly; they differ only where the firmware would have
snapped. `--loop-snap 1` (config `loop_snap = 1`) restores the authentic periodic reset.

One consequence of a non-wrapping `T`: the `exp(−0.0001 T)` amplitude envelope, which the firmware keeps
in `[exp(−0.01), 1]` by resetting, now decays slowly as `T` grows over very long uptimes (about −3 % per
PS3 cycle of ~a few minutes becomes a gradual flattening over many hours). It is imperceptible frame to
frame and far less objectionable than the snap; use `--loop-snap 1` for exact-hardware behaviour.

### Deformation: `spline.elf` (decoded, SPU)

The job's parameter block is the lattice object from `+0x40`: `+32 = FFD SCALE1`, `+48 = FFD SCALE2`,
`+64 = FFD OFFSET`; `+0`/`+16` are addresses of a 4×4 matrix and the lattice displacements. For each of the 361
cloth points (`0x3c68`):

```
L   = (p − FFD OFFSET) / FFD SCALE1
c   = clamp(L, 0, 0.9993) · (8, 4, 4)       cell + fraction in an 8×4×4-cell lattice (11×7×7 control points)
out = (L + Σ B(c) · disp) · FFD SCALE2      uniform cubic B-spline basis [-1 3 -3 1; 3 -6 3 0; -3 0 3 0; 1 4 1 0]/6
```

then multiplies by the matrix and tessellates the surface (64-step basis tables). The renderer evaluates a
bicubic B-spline surface over the net (**inferred**: exact tessellation not decoded).

### Placement and camera (decoded + read from an RSX capture)

The world matrix (`0x29e8c`) is a rotation about `ANG X/Y/Z` by `ANG ROT` degrees, translated by `POS`
(the constant basis it is multiplied with is the identity).

From two RPCS3 RSX captures of the real XMB (`tools/rsx_capture/`): the wave is one indexed triangle strip
(`lines1`, 35,306 indices) over a 128×128 vertex grid whose positions arrive already in clip space. The
projection in the same frame is `[1.1282 0 0 0; 0 2.00569 0 0; 0 0 −1.0002 1.80038; 0 0 −1 2]`: a 53°
vertical FOV, near 0.1, far 1000, eye 2 units behind the origin (`w = 2 − z`), and the wave's clip z obeys
exactly that matrix. `BACKGROUND.mnu`'s `FOVY 71.85` is not the wave camera's. Inverting it:

- the 128×128 grid is a **19×19 uniform bicubic B-spline** (fit residual 0.005 on a 24-unit-wide wave, with a
  sharp minimum at 19 control points in both directions);
- the anchor edge sits at x ≈ −2.5, which the decoded chain predicts (−2.60) only with the extra `× FFD SCALE1`,
  so `out = (L + Σ B·disp) · SCALE2 · SCALE1` before the world matrix.
- **along the wave, x comes from the lattice alone** (`--bend-x 1`, default): `out.x = Σ B·dx · SCALE2 · SCALE1` with
  `dx = 0.2u + 1.3u² − 0.15`, not `L.x + Σ B·dx`. Recovering the 19×19 net from five captures (one taken 19 minutes
  after boot, so this is not start-up behaviour) gives each point's mean view x along the strands; our cloth
  through `L.x + lattice` overshoots the free end by ~20 units (rms 7.9 over the 19 points), through the lattice
  alone it lands within rms 1.1 with the same spacing pattern, and the anchor end is unchanged. The cloth step
  itself was re-checked against the firmware (pull 0.02·TIMESTEP on the velocity array, anchors at x = 0), so the
  difference is in the mapping. Inferred from the captures: the SPU instructions doing it are not decoded.

### Shading: `lines1.vpo` + `lines1.fpo` (decoded)

The vertex shader gets the position already projected from the SPU (`HPOS = v0`, `e = normalize(pos)`):

```
k      = |e · N_raw| / |pos| · MipmapBias        N_raw = un-normalised normal from the SPU
params = (Fresnel·k, Brightness·k, |e·n|·k, crd.y)
```

The fragment shader:

```
stripe = _Stripes( saturate(frac(crd.x·Spacing) − Thinness) / (1 − Thinness),  k )
I      = (Fresnel·k·LUT.r(|e·n|·k) + Brightness·k·LUT.g(|e·n|·k)·stripe) · crd.y
colour = _Encode(I)
```

The renderer uses a fitted thin-film form instead (`1/(|e·n| + 0.2)`, gain 0.7; see below).

### Background: `back_colours0.fpo` (decoded, run as is)

395 instructions. `src/rsxfp.hpp` translates it to GLSL at load time, so the renderer runs the firmware's own
shader; a numpy emulation of the microcode agrees with the GPU to under 1/255 at noon and 3 AM. It converts this
month's and next month's day textures to HSV, reshapes them with time-of-day curves (a "sun" highlight on an arc,
vertical gradients), blends the months, and mixes in the night textures. Its inputs, as the plugin sets them
(`0x52ad8`):

```
t                = (h·3600 + m·60 + s) / 86400
_DayTime         = 2400 · hermite(0, 1, DAYSPREAD, DAYSPREAD; t)       COLOUR SHADER 0 (curve at 0x52a28)
_NightTime       = 2400 · frac(t + 0.5)
_MonthTime       = 30 · (day − 1) / days in month   textures: this month and the next
_NightDayBlend   = 1 + NIGHT BLEND · (smoothstep(NIGHT2DAY) · (1 − smoothstep(DAY2NIGHT)) − 1)   hours / 24
_NightBrightness = NIGHT WHIT BIAS
```

So the background slides from this month's colour into next month's over the course of the month.

### Disassembler notes

RSX fragment microcode: each 32-bit word has its 16-bit halves swapped. The output scale is `SRC1` bits 28–30
(`×2 ×4 ×8 /2 /4 /8`) and is used a lot by Cg to fold constants; condition-code writes carry a component mask.
Getting either wrong silently breaks the maths (the first decode of the background blew up to 10⁶ at noon).


## Shading, encoding and composite (decoded, checked against RSX captures)

**lines1.vpo** (19 instructions): `HPOS = pos` (the SPU hands over clip-space positions);
`e = normalize(pos.xyz)`, `n = normalize(nrm)`, `k = |e·nrm| / |pos.xyz| · MipmapBias`;
`TEX0 = (crd.x, k)`, `TEX1 = (Fresnel·k, Brightness·k, |e·n|·k, crd.y)` (TEX2/TEX3 = e and a reflection vector, unused).
From the captures: `nrm` (attribute 9) is the clip-space surface normal `cross(∂P/∂u, ∂P/∂v)` with u across strands
and v along, in B-spline segment units (cosine 1.0000, scale 1/16²); `crd = (u, ramp(u)·ramp(v))`,
`ramp(x) = clamp(10·min(x, 1−x), 0, 1)` (exact).

**lines1.fpo** (16 instructions): `s = saturate(frac(crd.x·Spacing) − Thinness)/(1 − Thinness)`,
`I = (Fresnel·k·FresLUT(|e·n|·k, crd.y).r + Brightness·k·FresLUT.g·Stripes(s, k)) · crd.y`, output `Encode(I, 0.5)`.
`_Thinness` patches two constants (0x20, 0xb0); with LINE1's THINNESS = 1 the stripe coordinate is 0/0 on the PS3
(RPCS3 compiles DIV as plain `x / y`), so there are effectively no fine stripes: the thin lines come from the
fresnel rim term on the many folds.

Runtime textures, rebuilt from their generators (`src/scene.hpp`):
- `_Stripes` (0x4bad0): 16×4, `min(1, (0.5 + 0.5r)(1.01 − 4(c/15 − 0.5)²)^(20r³))`, r = row/3; wrap s, clamp t, linear.
  Stored swizzled in RSX memory (format byte 0x85 lacks the linear bit).
- `_Encode` (0x4b94c): 4096×1, `x = i·128/4095`, `lo = 255·frac(x)/4`, `hi = 255·⌊x⌋/64` (clamped), texel (lo, hi, lo, hi)
  after the sampler remap 0xaa93. Nearest, clamp.
- The wave is drawn ONE/ONE additive into an 8-bit buffer (no depth, no culling); LinesController decodes
  `0.5·hi + lo/32`, which equals I up to 0.5. Overlapping layers saturate there.

**Composite** (LinesController + preexpose tables + ToneApplyDisplay): `8·(D·hgradcol + Back·vgradcol)` is looked up
in two 128×128 Y16X16-float tables with unnormalised coordinates. Both are linear over 0..16, scaling by the HDR
EXPOSURE (1.209 measured at the captured higure setting, EXPOSURE 1.2); ToneApplyDisplay multiplies by 1.0 and
removes the dither. The tables store `EXPOSURE·i/8` at texel i but are sampled at texel centres with unnormalised
coordinates, so the lookup lands half a texel low: an offset of 1/16 in input units. So the PS3's final image is
`EXPOSURE · max(0, D·hgrad + Back·vgrad − 1/16)` plus glare, with no tone curve (`--tone 1`, the default; `src/scene.hpp`
COMPOSITE_FS). Checked by replaying the captured wave mesh of two capture + screenshot pairs (RPCS3 21:26 and 21:27,
66 % night / 34 % higure) through our shading and composite: RMS 5.12 / 4.77 against the screenshots outside the
menus, against 16.5 without the offset and 5.25 / 5.09 for the best free linear fit. The leftover is the screenshot
being ~2.8 levels brighter on average, most likely the sparkles and glare.
The background in LinesController is a 64×32 texture (bilinear-upsampled).

Validation against the user's recording, with no fitted values: wave mean lift 22.4 vs 23.1, brightest 0.1 %
62.9 vs 72.8, coverage 6.4 % vs 6.1 %. The background comes out ~5 % brighter than that recording (both reference
videos run slightly darker than the raw shader output).

## Mode schedule: night / yoake / day / higure (decoded, checked against four RSX captures)

`custom_render_plugin` 0x11600 turns the clock into t = seconds/86400 and walks the table at 0x9c98c,
(time, mode) keys: (0 night) (1:00 night) (5:00 yoake) (7:00 yoake) (11:00 day) (13:00 day) (17:00 higure)
(19:00 higure) (23:00 night) (24:00 night). Between two keys it blends the override settings (LINE1, HDR, ...)
from one mode to the next, with weight smoothstep((t - t0)/(t1 - t0)). Checked: a capture at 17:28 is pure higure;
captures at 21:26 and 21:27 have brightness 0.95385 / 0.95262 and fresnel 0.51361 / 0.51375, predicted
0.95441 / 0.95346 and 0.51354 / 0.51365. The wave settings and EXPOSURE follow this schedule; the background
shader keeps its own NIGHT2DAY / DAY2NIGHT inputs.

## Cold boot: coldboot1 → coldboot2 → clock schedule (decoded; hand-over time estimated)

`custom_render_plugin` 0x11120 applies `override/coldboot1` to every layer with blend time 0.0, then
`override/coldboot2` with blend time 3.0, then sets the clock (0x10900, 7.5 s background blend). The
`page_coldboot` event handler (0x15b28) hands over to the clock schedule (0x10900 + 0x11600) with blend time 1.0
when the boot screen finishes; that moment comes from the XMB's boot-screen animation, which lives outside this
plugin. During the boot the background clock is 10:00 (0x11120 passes hour 10, minutes/seconds 0 to 0x10900); the
hand-over cross-fades it to the real time (we draw both through the background shader's `_Alpha`).

Timing from a screen recording of RPCS3 booting the XMB (Dell monitor, ~8.5 fps; 22:38 local time), measured from
the first light: coldboot1 alone until 1.6 s (`--boot-hold`), the background then ramps up linearly, and the
hand-over to night starts at 6.0 s (`--boot-handover`) and is a linear ~1 s fall; the PS3 logo is on screen during
it, the health warning and the menu follow at ~8.5 s and ~13 s. The recorded rise took ~4.4 s rather than the
firmware's 3.0 s; RPCS3 was dropping frames right after building its SPU cache, so we keep 3.0 s, and the measured
1.6 s / 6.0 s may be a few tenths long for the same reason. Bottom-of-frame red, PS3 vs ours: 2.5 s 29/42,
3.5 s 65/99, 4.5 s 97/137, 5.5 s 122/139, 6.5 s 87/100, 6.8 s 53/68, 7.5 s 44/42.

| | coldboot1 | coldboot2 | day |
|---|---|---|---|
| BACKGROUND colours 1–4 | ≈ 0.002 / 0 (black, wave tint 0: only its glare shows) | 1, 1, 0.847, 0.925 | same |
| HDR exposure / glare level / glare thresh | 1.64 / 1.74 / 0.2 | 1.05 / 1.10 / 0.74 | same |
| LINE1 | brightness 0.51, fresnel 2.0, perturbation 0, POS (−7.68, −1.09, −7), SCALE2 (2.83, 1.0, 2.85) | ≈ day | |
| PARTICLES emit vel mul | 3.75 (burst) | 3.75 | 0.19 |

`--boot 1` (default in the window and the wallpaper, off for `--screenshot`) plays it from t = 0. The boot blends are
linear, as recorded (the override blender 0x39728 itself is not decoded).
The particle burst is not reproduced (our sparkles do not read PARTICLES.mnu yet). The per-mode HDR glare
level/threshold and BACKGROUND colours now follow the mode blend too (before, day's were used at all hours).

## Sparkles

A separate system: `spurs/particles/particles.elf` (34 KB SPU program) simulates them from `PARTICLES.mnu` (emitter,
aging, friction, brownian, wind, gravity, lighting, focus curves), and `particles_quads` (vpo 135 / fpo 87
instructions) and `particles_second` (140 / 67) draw them as lit, depth-of-field quads in two passes after the
composite (RSX capture draws 35/36: ~2,020 quads each). Blend ONE/ONE/ADD, alpha test GREATER 0, no depth test.

**Shaders (done).** `src/rsxvp.hpp` translates RSX vertex programs to GLSL at run time (like `rsxfp.hpp` for
fragment programs); `src/particles.hpp` (`ParticleShaders`) runs both passes as instanced textured quads. Per
particle: 32 bytes, attribute 0 = pos xyz + w (fade 0..1), attribute 11 = rotation quaternion (half4), attribute 10
= old_pos (unused), attribute 8 = corner uv per vertex. `_IridescentTex` = `particles/proc_iridescent.tga`
(MIRRORED_REPEAT, LINEAR).

**Constants.** The vertex programs read named uniforms (from the .vpo param table). Both passes:
`_ModelviewProjection[0..3]` = rows of the wave camera (53 deg FOV, eye 2 back) = rows of our `view.proj`;
`_Modelview` = identity with row 2 w = -2; `_LightPack[0..3]` rows pack camera pos (col0), spot pos + specular
power (col1), spot attn (col2), and (lambert, specular coeff, exposure, color_control) (col3). Quads pass:
`_Darkness` (near, far darkness), `_LifeBoundsMax` (10,10,7), `_LifeBoundsMin` (-10,-10,-12),
`_NearControl` (size align, near fuzziness, near align), `_FrontFacingQuaternion` (0,0,0,1),
`_FocusCurves` (near/far focus_pow, **0.9250245 = 53 deg FOV in radians**, 0), `_Focus` (near focus,
near focus + near focus_dist, far focus, far focus + far focus_dist), `_Transparency` (fresnel, global alpha),
`_ParticleSize` (size middle, near, far). Second pass adds `_Glare` (glare, glare scale, glare p1, glare p2). The
internal constants (c455-458, and the second pass's shifted c268/c269 which it doesn't read) are the .vpo file
defaults. Fragment params: `_LightPack[0..3]`, `_Color` (1,1,1,0), `_NearControl`, `_IridescentExp`, `_Gamma`,
`_Glare` (second pass).

These PARTICLES.mnu keys are blended per mode (night/yoake/day/higure/coldboot1/coldboot2) through the same mode
schedule as the wave (`Params::part[6]`, `mixParticles`, `modeBlend`, cold-boot blend). Modes differ only in size
middle, far focus, far focus_dist and glare; cold boot also sets emit vel mul 3.7496 and global alpha 0.
`Scene::setParticleUniforms` computes every constant from the blended settings + the view's camera. Verified: every
vertex constant the two programs read matches the 21:26 capture to < 1e-4 (`PS3W_PART_DEBUG=1`), and total sparkle
energy to 0.07 %; the only pixel differences vs a capture replay are the capture file's `%g`-rounded matrix.

**Run-time hooks.** `PS3W_CAPPARTS=file` replays a capture's particles with the capture's own constants;
`PS3W_CAPPOS=file` replays the same particles but drives the shaders from settings (for the constant check).
Both files come from `.work/rrc/partexport.py`. Normal rendering uses the CPU simulation below (`--sparkles 1`,
the default); `--sparkles 0` restores the old hash-driven `GL_POINTS` approximation.

**Simulation (`particles.elf`, SPU; decoded, notes in `.work/SPARKLES_SIM_NOTES.md`).** The job steps once per
frame with a fixed `delta time` (0.0088883). The RNG is Park-Miller MINSTD (seed * 16807 mod 2^32, advanced in
place), and the float conversion returns a value in **[-1, 1)** (mantissa | 0x40000000 then - 3.0, SPU 0x030e8).
All PARTICLES.mnu physics constants are DMA'd in from the PPU (none are SPU immediates); the plugin serializes
them in `.mnu`-key order (PARTICLES_SPE table at PRX 0x8f4d0) into the SPU job buffer. The emitter (SPU
0x06ed0) draws a random azimuth (* 2pi), builds a direction with a sin/cos minimax poly, applies cone angle and
vel zscale, and gates births with a [0.02, 0.94] clamp + threshold (emit prob / neg prob). Each surviving
particle integrates with semi-implicit Euler: velocity gets gravity, wind * wind_scale, and `brownian_scale` *
randVec3, then a `(1 - friction)` decay; position += velocity * delta; a hidden age advances 0 -> 1 by
`aging_speed * (1 + aging_variance * rng)`; the quaternion spins by `spin_time_scale * delta`. Particles are
culled when the age reaches 1 or they leave LifeBounds [(-10,-10,-12),(10,10,7)].

`pos.w` (the 0..1 fade the shader reads) is **1 for most of the life and only ramps 1 -> 0 over the last ~7 %**:
the capture has 93 % of particles at fade 1 and the remaining 7 % spread uniformly from 0 to 1, which a short
end-of-life fade on a uniform age distribution reproduces (an earlier guess of a linear fade over the whole life
was wrong). Lifetime ~ 1/aging_speed ~ 280-350 frames; births ~ emit_per_frame (16.65) * emit_prob (0.479) ~ 8
/frame give the observed ~2,000 steady-state. Captured clouds (21:26 = 2,020, 21:27 = 2,034) are a tilted slab that
tracks the wave: x has a density gradient (denser near -x, hard-clipped at +-10), y and z are bell-shaped (std
~0.9, z centred ~-6.35), with corr(x,z) ~ -0.4..-0.5. Fresh (fade ~ 1) and old particles share the y/z
distribution, so the slab is the emission region itself, not a surface the particles then drift off.

**Implementation (`src/particles.hpp` `ParticleSim`, done).** A CPU sim in view space (particles are already in
the camera frame; `_Modelview` is identity with row 2 w = -2). It emits into a wave-aligned tilted slab (centre
anchored to the wave POS plus an along-wave and up offset, long axis along `rot * x`, a linear x-density gradient
and a y/z skew for the tilt), runs the decoded motion/aging/spin, and feeds `ParticleShaders`. The per-mode
settings come from the blended `PARTICLES.mnu`, so the cold-boot burst (emit vel mul 3.75) is automatic. Verified
against the 21:26 capture (`PS3W_SIM_DUMP`): count 1,911 vs 2,020; mean (-3.17, 0.43, -6.41) vs (-2.86, 0.17,
-6.36); std (5.64, 0.90, 0.94) vs (5.57, 0.89, 0.90); corr(x,z)/(x,y) -0.54/-0.47 vs -0.37/-0.49; fade 0.963 vs
0.964 (7.1 % vs 7.2 % fading). The exact emission geometry (the slab offset/tilt are hand-fitted to the capture;
the firmware's lives in SPU DMA plumbing not fully unrolled) is the only approximate part.

**Births on the wave sheet (`--spark-emit 1`, default; 2026-12-19).** Comparing the two captures 78 s apart
against their wave surfaces (`.work/pair/view_*.npy`) shows the cloud follows the moving wave: per x-slice the
particles' mean depth matches the sheet's to ~0.2 and their height profile shifts with the crest. The captured
x-density (28/18/14/10/10/9/7/5 % in 2.5-unit slices from x = -10) equals uniform sampling of the sheet's surface
parameters inside LifeBounds (26/17/14/12/10/10/7/5 %). So the emitter picks a uniformly random point of the sheet's
(a, b) parameter square. `Scene::sampleSheet` is a CPU copy of `sheetView` on a 33×33 grid, re-sampled each frame;
births are bilinear in it and dropped outside LifeBounds; the warm-up replays the last 400 steps of lattice time
so the initial cloud already trails the wave. This replaces the fitted slab (`--spark-emit 0`). Remaining gap:
our in-slice height spread is ~0.45 vs the capture's ~0.65 (depth ~0.85 vs ~0.8); whether the SPU emitter adds an
offset along the normal is not decoded. `emit vel zscale` semantics also undecoded (no measurable effect).
Brownian fix (2026-12-19): the kick is `brownian_scale * randVec3` per step with no delta, as decoded; the code had
multiplied it by delta (~110x too weak). With it, distance to the sheet matches both captures (median 0.29 vs 0.25,
p90 0.74-0.95 vs 0.76-0.80, >1 unit 4-9 % vs 5-7 %, height/depth spread 0.36-0.44/0.22-0.27 vs 0.37-0.45/0.22-0.23).
Simulating sparkles in cloth space and bending them with the lattice was tried and rejected (far too tight: p90 0.30); its switch has been removed.
Open: our sheet sits ~0.3-0.5 deeper than the captured wave (9-15 % of it beyond z = -8 vs 1-3 %), so the cloud
is too deep; and in a daytime screenshot (`.work/pair/shot_day_1039.png`, no capture) the PS3 shows a group of large
out-of-focus sparkles at the far right end that ours lacks.

Five captures now (`.work/pair/parts_*.txt`, `view_*.npy`; 21:26, 21:27, 10:48, 10:52 = ~start-up, 11:00):
- Start-up (10:52) shows the cold-boot burst: 19 % of sparkles > 1 unit from the sheet, 7 % > 3 (thrown up/down
  to ~6 units, a quarter already fading). Ours (`PS3W_RUNUP=1 --boot 1`, starting from an empty cloud) reaches
  only ~1.2 units: friction is confirmed by the steady-state captures (a 10x lower friction would put 35 % far
  from the sheet), so the start-up launch speed formula is what is short (not decoded).
- Wave right end (view x): PS3 8.2/8.7 at night but 10.4-10.7 in daytime; ours 7.4-9.0 at 11:00 over 12 sample
  times. Mean depth: PS3 -6.04..-6.58, ours -6.26..-7.04 (z < -8: PS3 0-8 %, ours 2-25 %). This is the wave
  (cloth/lattice), not the sparkles, and is the main reason the sparkles sit differently. The x-along-the-wave
  mapping (`--bend-x`) was inferred from evening captures only; re-fit it with the daytime ones.
- **Lattice x shift (`--lat-shift`, default 0.048; inferred).** Seven captured surfaces (`.work/rrc/waveset.py`)
  show ours lagging the PS3 along the whole wave (x at 10 % steps along it: rms 1.31 units, up to 2 at 70 %).
  Adding 0.048 to the lattice x of every sheet point (`L.x += 0.048`, before the FFD; ~ one spring LENGTH / S1.x
  = 0.054) brings it to rms 0.25, moves the right end to 9.5-11.1 (PS3 8.2-10.7) and makes the anchor-end x spread
  0.74, exactly the captures' 0.74 (not fitted). The firmware source of the offset is not found.
- **FFD OFFSET added back (`--add-off`, default 1).** The decoded placement ends `... * FFD SCALE1 + FFD OFFSET`, but
  the renderer had dropped the last term (OFFSET Y = -0.47). Adding it, vs the four daytime captures (mean y/z at
  six points along the wave, 10 sample times): height rms 0.72 -> 0.37, depth rms 0.36 -> 0.25.
  Halving ANG ROT would cut depth to 0.15 but has no firmware support; not applied.
- **Left-end flare: left as is.** Screen height of the wave in the left band vs the middle: PS3 day 1.54 (246/175 px),
  night 1.28 (263/205); ours day 1.16 (242/211), night 1.07 (208/200). Day wants a shorter middle, night a taller
  left; moving the shaping peak (d - 0.5, = the night FFD PARAM 1) fixes one and breaks the other, and the PS3's
  own value swings 0.88-2.23 between captures, so with 3-4 captures per condition this is not separable from the
  wave's slow cycles. No change.
- **Start-up burst (`--boot-vel`, default 5.5; fitted).** A booting run now starts with no sparkles (the PS3 starts
  empty; before, the cloud was pre-settled). The cold-boot modes raise emit vel mul 0.19 -> 3.75; scaling that
  excess by 5.5 reproduces the 10:52 start-up capture ~10 s after boot (distance from the sheet: median 0.36 vs
  0.30, p90 2.1-2.6 vs 2.29, > 1 unit 22 % vs 19 %, > 3 units 5-8 % vs 7 %). The SPU's speed formula is not decoded;
  the capture's time since boot is estimated from the fade of its far sparkles. Global alpha is 0 in coldboot1/2, so
  the burst becomes visible at the hand-over (~6 s).
- `FALLOFF` (day 1.0, night 0.048) is a lines*.vpo shading uniform ("Falloff"), not a cloth setting.
- `PS3W_RUNUP=1` with --screenshot steps every frame up to --at; `PS3W_SIM_DUMP` is rewritten every frame.

## Open: anchor edge, thickness
`tools/rsx_capture/anchor_fit.py` still fails to reproduce the captured anchor edge (higure settings, with and
without the 0x4f8a0 shaping). The captured edge's depth span is about 2.2x what the anchor formula predicts. Our
band measures ~42 px at 480p against 34 px in the user's recording; probably the same cause.

## Checked against footage

References: the user's 42 s recording of the XMB with the UI hidden (June, day), and short clips of a
4.5-hour full-day RPCS3 recording (<https://www.youtube.com/watch?v=NDxCEV2fj-g>).

| Check | Result |
|---|---|
| Background vs the user's recording | RMS 12/255 over the whole frame (wave included), best fit at midday early in June |
| Background, 4.5 h video | Same structure and sun path; that video is consistently redder-dim (≈0.75 R, 0.93 G/B), taken as its capture chain |
| Motion (frame difference at 0.5/1/2/3 s, contrast-normalised) | 0.25/0.38/0.55/0.65 vs footage 0.26/0.41/0.56/0.65, with the decoded 60 Hz step and T = 10 × cloth time, no tuning |
| Vertical position of the wave | Centre 0.45 vs 0.46 of the frame height, no lens shift |
| Wave brightness | Mean lift 20 vs 23, coverage 6.1 % vs 6.1 %, after fitting gain 0.7, fold 0.2, sparkles × 0.5 |

## What is still approximate

| Item | Status |
|---|---|
| Cloth length | Resolved (`--bend-x`, above): the captured strands only looked short because x along the wave is the lattice's x alone |
| Band thickness | Not a difference. The lattice's slow terms (0.5·sin 0.25T bob, ~3.5 min; the drifting hump, ~9 min) swing the band between ~19 and ~49 px at 480p in 40 s windows over 10 minutes (mean 36); the user's 42 s recording measures 34. Projected through the capture camera with each capture's own ANG ROT and cloth states spread over a full cycle, ours is 0.87–1.11× the five captures' band. Compare thickness only over many windows or a full cycle, never one 40 s clip against another |
| Wave thickness | 32 vs 34 px at 480p against footage; the captured silhouette is 34–52 px |
| Wave shading | Fitted thin-film form; the decoded `_Stripes`/`_Encode` textures are generated at runtime |
| Final tone mapping | `LinesController` packs the composite through runtime-built LUTs (`preexpose_ExposeTex0/1`); the background is shown as the shader outputs it, the lines get extended Reinhard |
| Cloth start state | Settled from a straight net, not the firmware's stored state |

## How to go further

- **Camera:** `0x47708` builds two cameras from the BACKGROUND menu (`FOVY` and a neighbouring field) via
  `0x4617c`/`0x44640`; decoding them should explain the `× SCALE1`.
- **Tessellation:** `spline.elf` after `0x54e0` (64-step tables at `0x089b0`…).
- **Tone LUTs:** `HDR::tone_apply_display` / `PreExposeMem` in the plugin.
