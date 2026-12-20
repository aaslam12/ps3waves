#!/usr/bin/env python3
"""Does the decoded pipeline reproduce the captured anchor edge of the wave?

    mesh.py CAPTURE.rrc.gz 4 mesh.npz          # extract the wave draw first
    anchor_fit.py mesh.npz QRC_DIR [override]  # QRC_DIR = unpacked lines.qrc (tools/extract_qrc.py)

The 19 control points of the last column (the pinned end of each strand) sit at cloth x = 0, so their
view-space position depends only on two unknowns: the anchor phase and the lattice time T. Everything
else comes from the LINE1.mnu override that was active when the capture was taken (the draw constants
identify it: higure = brightness 1.06, mipmap bias 1.75802, fresnel 0.501002).

The chain (docs/REVERSE_ENGINEERING.md):
    P      = (0, END_Y (.5 + .5 sin 11 phi), END_Z .5 (1 + cos 15 phi)),   phi = strand / 19 + phase
    Q      = P * (1, F, F)               F = 1.3 - cos(d pi/2) (1 - m)^2 (1 + 2m),  d = Q.x - FFD PARAM 1,
                                         m = min(d / 5, 1)  (d < 0: cos term is cos 0, m = 0)   [0x4f8a0]
    L      = (Q - FFD OFFSET) / FFD SCALE1
    out    = (L + lattice(L.x, L.z, T)) * FFD SCALE2 * FFD SCALE1
    view   = rotate(ANG, ANG ROT) out + POS
The fit is run with the F shaping and without it (F = 1) as the control.
"""
import sys
import numpy as np

N = 128


def bs_basis(npts, nctl):
    t = np.linspace(0, 1, npts)
    B = np.zeros((npts, nctl))
    seg = nctl - 3
    for i, ti in enumerate(t):
        x = ti * seg
        k = min(int(np.floor(x)), seg - 1)
        f = x - k
        B[i, k:k + 4] = [(1 - f) ** 3 / 6, (3 * f ** 3 - 6 * f ** 2 + 4) / 6,
                         (-3 * f ** 3 + 3 * f ** 2 + 3 * f + 1) / 6, f ** 3 / 6]
    return B


def control_net(npz):
    """19 x 19 x 3 view-space control net [strand, point, xyz] fitted to the captured 128 x 128 grid."""
    pos = np.load(npz)['pos']
    view = np.stack([pos[:, 0] / 1.1282, pos[:, 1] / 2.00569, 2 - pos[:, 3]], 1).reshape(N, N, 3)
    Bp = np.linalg.pinv(bs_basis(N, 19))
    return np.einsum('ai,ijc,bj->abc', Bp, view, Bp)


def load_mnu(path):
    d = {}
    for ln in open(path, errors='replace'):
        t = ln.strip().split(':')
        if len(t) == 3:
            d[t[0]] = float(t[2])
    return d


def rotation(axis, deg):
    k = np.array(axis, float)
    k /= np.linalg.norm(k)
    a = np.radians(deg)
    K = np.array([[0, -k[2], k[1]], [k[2], 0, -k[0]], [-k[1], k[0], 0]])
    return np.cos(a) * np.eye(3) + np.sin(a) * K + (1 - np.cos(a)) * np.outer(k, k)


def shaping(x, x0):
    d = x - x0
    m = np.clip(d / 5.0, 0, 1)
    c = np.where(d < 0, 1.0, np.cos(d * np.pi / 2))
    return 1.3 - c * (1 - m) ** 2 * (1 + 2 * m)


def ffd(u, w, T):
    e = np.exp(2 * (u - 0.5))
    th = (e - 1) / (e + 1)
    amp = 0.24 * (th + 1) * (np.sin(2 * T) + 3) * np.exp(-0.0001 * T)
    d = u - 0.8333333 * (np.sin(0.1 * T) + 0.2)
    dy = amp * np.sin(7.85 * u - 2.5 * T - 1.25) + 0.5 * np.sin(0.25 * T) + np.exp(-50 * d * d) \
        + 0.125 * np.sin(T - 6.28 * w)
    return 0.2 * u + 1.3 * u * u - 0.15, dy


def bspl(t):
    t2, t3 = t * t, t * t * t
    return np.stack([(1 - t) ** 3, 3 * t3 - 6 * t2 + 4, -3 * t3 + 3 * t2 + 3 * t + 1, t3], -1) / 6


def lattice_u0(w, T):
    """FFD displacement at lattice u = 0 for arrays w (..., ) and T broadcastable to it."""
    cw = np.clip(np.floor(w * 4), 0, 3)
    bw = bspl(w * 4 - cw)                       # (..., 4)
    bu = bspl(np.zeros(1))[0]                   # (4,) cell 0, fraction 0
    dx = dy = 0.0
    for m in range(4):
        for n in range(4):
            gx, gy = ffd((m - 1) / 8.0, (cw + n - 1) / 4.0, T)
            dx = dx + bu[m] * bw[..., n] * gx
            dy = dy + bu[m] * bw[..., n] * gy
    return dx, dy


def predict(prm, phase, T, shaped):
    """View-space anchor edge for arrays phase (P,) and T (Q,) -> (P, Q, 19, 3)."""
    i = np.arange(19)
    phi = i[None, :] / 19.0 + phase[:, None]                       # (P, 19)
    y = prm['END Y'] * (0.5 + 0.5 * np.sin(11 * phi))
    z = prm['END Z'] * 0.5 * (1 + np.cos(15 * phi))
    if shaped:
        F = shaping(0.0, prm['FFD PARAM 1'])
        y, z = y * F, z * F
    S1 = np.array([prm['FFD SCALE1 X'], prm['FFD SCALE1 Y'], prm['FFD SCALE1 Z']])
    S2 = np.array([prm['FFD SCALE2 X'], prm['FFD SCALE2 Y'], prm['FFD SCALE2 Z']])
    off = np.array([prm['FFD OFFSET X'], prm['FFD OFFSET Y'], prm['FFD OFFSET Z']])
    Lx = (0.0 - off[0]) / S1[0]
    Ly = (y - off[1]) / S1[1]
    Lz = (z - off[2]) / S1[2]
    w = np.clip(Lz, 0, 0.9999)                                     # (P, 19)
    dx, dy = lattice_u0(w[:, None, :], np.asarray(T)[None, :, None])   # (P, Q, 19)
    out = np.stack([np.broadcast_to((Lx + dx) * S2[0] * S1[0], dy.shape),
                    (Ly[:, None, :] + dy) * S2[1] * S1[1],
                    np.broadcast_to((Lz * S2[2] * S1[2])[:, None, :], dy.shape)], -1)
    R = rotation([prm['ANG X'], prm['ANG Y'], prm['ANG Z']], prm['ANG ROT'])
    pos = np.array([prm['POS X'], prm['POS Y'], prm['POS Z']])
    return out @ R.T + pos


def main():
    npz, qrc = sys.argv[1], sys.argv[2]
    ov = sys.argv[3] if len(sys.argv) > 3 else 'higure'
    prm = load_mnu('%s/override/%s/LINE1.mnu' % (qrc, ov))
    C = control_net(npz)
    edge = C[:, 18, :]
    print('captured anchor edge (strand 0..2):', edge[:3].round(3).tolist(), ' x spread %.3f' % np.ptp(edge[:, 0]))
    phases = np.linspace(0, 1, 360, endpoint=False)
    Ts = np.arange(0, 100, 0.02)
    for shaped in (False, True):
        best = (1e9, None, None)
        for pi in range(0, len(phases), 12):
            pass
        err = np.empty((len(phases), len(Ts)))
        for a, ph in enumerate(phases):
            pr = predict(prm, np.array([ph]), Ts, shaped)[0]               # (Q, 19, 3)
            err[a] = np.sqrt(((pr - edge[None]) ** 2).mean((1, 2)))
        a, q = np.unravel_index(err.argmin(), err.shape)
        print('%-22s best rms %.4f at phase %.3f T %.2f   (median over the grid %.3f)' % (
            'with F shaping' if shaped else 'no shaping (F = 1)', err.min(), phases[a], Ts[q], np.median(err)))
        pr = predict(prm, np.array([phases[a]]), np.array([Ts[q]]), shaped)[0, 0]
        print('   per-axis rms  x %.4f  y %.4f  z %.4f' % tuple(np.sqrt(((pr - edge) ** 2).mean(0))))


if __name__ == '__main__':
    main()
