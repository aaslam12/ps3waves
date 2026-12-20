// The XMB wave's cloth: a 19 x 19 spring net simulated on the CPU, as decoded from the PS3's
// custom_render_plugin.sprx (functions at 0x4bed0 = step, 0x4bce0 = anchors, 0x4ab04 = noise).
//
// Each of the 19 strands has 19 points. The last point of strand i is pinned to an anchor that traces
// a Lissajous curve; the first point is pulled along +x every step, so the strand streams out
// behind its anchor. Springs join neighbours along a strand (rest LENGTH) and across strands, plus
// stiffer springs to the point two away (rest 2*LENGTH, 10*TENSION). Every point also gets
// hash-noise jitter scaled by PERTURBATION. The result is then bent by the FFD lattice.
//
// The PS3 starts from pre-settled tables stored in the plugin; we start from a straight net and run
// the same simulation for a while instead (warmUp).
#pragma once

#include <cmath>
#include <cstdint>
#include <vector>

struct Cloth
{
    static const int N = 19; // strands, and points per strand

    struct V4
    {
        float x = 0, y = 0, z = 0, w = 0;
    };

    std::vector<V4> P, V;  // positions, velocities: index = strand * N + point
    std::vector<V4> prevP; // positions before the latest step (0x4bf4c copies P here at the top of every step)
    float           time = 0.0f, phase = 0.0f;
    uint32_t        counter = 0;

    // LINE1.mnu
    float damping = 0.0001f, length = 0.306001f, tension = 0.25f, timestep = 2.0f, perturbation = 0.0998587f;
    float endY = 0.4f, endZ = 0.2f;

    // 0x4ab04: classic integer hash noise in [-1, 1]
    static float noise(uint32_t n)
    {
        n = (n << 13) ^ n;
        n = (n * (n * n * 15731u + 789221u) + 1376312589u) & 0x7fffffffu;
        return 1.0f - (float)n * 9.313225746154785e-10f;
    }

    float rnd()
    {
        return noise(++counter);
    }

    void reset()
    {
        P.assign(N * N, V4{});
        V.assign(N * N, V4{});
        time = phase = 0.0f;
        counter      = 0;
        for (int i = 0; i < N; ++i)
        {
            float ph = (float)i / N;
            for (int p = 0; p < N; ++p)
            {
                V4 &q = P[i * N + p];
                q.x   = (float)(N - 1 - p) * length;
                q.y   = endY * (0.5f * std::sin(ph * 11.0f) + 0.5f);
                q.z   = (std::cos(ph * 15.0f) + 1.0f) * 0.5f * endZ;
                q.w   = 1.0f;
            }
        }
    }

    void spring(int a, int b, float rest, float k)
    {
        float dx = P[b].x - P[a].x, dy = P[b].y - P[a].y, dz = P[b].z - P[a].z;
        float len = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (len <= 0.0f)
            return;
        float s = (len - rest) * k / len;
        V[a].x += dx * s, V[a].y += dy * s, V[a].z += dz * s;
        V[b].x -= dx * s, V[b].y -= dy * s, V[b].z -= dz * s;
    }

    void step()
    {
        prevP    = P;
        float dt = timestep * 0.0001f;
        time += dt;
        if (time > 10.0f)
            time = 0.0f;
        for (int l = 0; l < N; ++l)
            for (int p = 0; p < N; ++p)
            {
                int i = l * N + p;
                if (p > 0)
                {
                    spring(i, i - 1, length, tension);
                    if (p > 1)
                        spring(i, i - 2, 2.0f * length, tension * 10.0f);
                }
                if (l > 0)
                {
                    spring(i, i - N, length, tension);
                    if (l > 1)
                        spring(i, i - 2 * N, 2.0f * length, tension * 10.0f);
                }
                float rx = rnd(), ry = rnd(), rz = rnd();
                V[i].x += rx * perturbation, V[i].y += ry * perturbation, V[i].z += rz * perturbation;
            }
        float damp = damping * timestep;
        for (int i = 0; i < N * N; ++i)
        {
            P[i].x += V[i].x * dt, P[i].y += V[i].y * dt, P[i].z += V[i].z * dt;
            V[i].x -= V[i].x * damp, V[i].y -= V[i].y * damp, V[i].z -= V[i].z * damp;
        }
        anchors();
    }

    // 0x4bce0
    void anchors()
    {
        phase += (time - phase) * 0.1f;
        for (int i = 0; i < N; ++i)
        {
            float ph = (float)i / N + phase;
            V[i * N].x += timestep * 0.02f; // pull the free end along +x
            V4 &a            = P[i * N + N - 1];
            a.x              = 0.0f;
            a.y              = (0.5f * std::sin(ph * 11.0f) + 0.5f) * endY;
            a.z              = (std::cos(ph * 15.0f) + 1.0f) * 0.5f * endZ;
            a.w              = 1.0f;
            V[i * N + N - 1] = V4{};
        }
    }

    // What the firmware hands the spline job (0x4f8a0, after the last step of the frame), per point:
    //   Q = prev * (1 - frac) + P * frac                       interpolate between the last two steps
    //   d = Q.x - FFD PARAM 1;  m = min(d / 5, 1)
    //   F = 1.3 - cos(d pi / 2) (1 - m)^2 (1 + 2m)             (d < 0: cos 0, m = 0, so F = 0.3)
    //   Q *= (1, F, F, 1)
    // F is 1.3 where d >= 5 and swings between about 1.7 and 1.2 over the first metres, so the
    // ribbon is thicker in y and z than the raw net, by an amount that changes along its length.
    void renderCopy(float frac, float param1, bool shape, std::vector<V4> &out) const
    {
        out.resize(P.size());
        for (size_t i = 0; i < P.size(); ++i)
        {
            const V4 &a = prevP.size() == P.size() ? prevP[i] : P[i], &b = P[i];
            V4        q{a.x + (b.x - a.x) * frac, a.y + (b.y - a.y) * frac, a.z + (b.z - a.z) * frac,
                        a.w + (b.w - a.w) * frac};
            if (shape)
            {
                float d = q.x - param1;
                float m = d < 0.0f ? 0.0f : std::fmin(d / 5.0f, 1.0f);
                float c = d < 0.0f ? 1.0f : std::cos(d * 1.57079637f);
                float F = 1.3f - c * (1.0f - m) * (1.0f - m) * (1.0f + 2.0f * m);
                q.y *= F, q.z *= F;
            }
            out[i] = q;
        }
    }

    void warmUp(int steps)
    {
        for (int s = 0; s < steps; ++s)
            step();
    }
};
