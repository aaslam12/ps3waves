# Fit a 19x19 uniform bicubic B-spline to an extracted mesh (view space): python3 fit.py mesh.npz view.npy
import sys, numpy as np
m = np.load(sys.argv[1]); pos = m['pos']; crd = m['crd']
N = 128
view = np.stack([pos[:, 0] / 1.1282, pos[:, 1] / 2.00569, 2 - pos[:, 3]], 1).reshape(N, N, 3)  # [row, col]
crd = crd.reshape(N, N, 2)
print('crd row0', crd[0, :4].round(4).tolist(), 'col0', crd[:4, 0].round(4).tolist(), 'corner', crd[-1, -1].round(4).tolist(), crd[1, 1].round(4).tolist())
def bs_basis(npts, nctl, kind):
    t = np.linspace(0, 1, npts)
    B = np.zeros((npts, nctl))
    seg = nctl - 3
    for i, ti in enumerate(t):
        x = ti * seg; k = min(int(np.floor(x)), seg - 1); f = x - k
        if kind == 'bspline':
            w = [(1 - f) ** 3 / 6, (3 * f ** 3 - 6 * f ** 2 + 4) / 6, (-3 * f ** 3 + 3 * f ** 2 + 3 * f + 1) / 6, f ** 3 / 6]
        else:  # catmull-rom
            w = [(-f ** 3 + 2 * f ** 2 - f) / 2, (3 * f ** 3 - 5 * f ** 2 + 2) / 2, (-3 * f ** 3 + 4 * f ** 2 + f) / 2, (f ** 3 - f ** 2) / 2]
        B[i, k:k + 4] = w
    return B
for kind in ('bspline', 'catmull'):
    for nc in (19, 21):
        B = bs_basis(N, nc, kind)
        Bp = np.linalg.pinv(B)
        res = []
        C = np.einsum('ai,ijc,bj->abc', Bp, view, Bp)
        fitv = np.einsum('ia,abc,jb->ijc', B, C, B)
        r = np.sqrt(((fitv - view) ** 2).sum(-1))
        print('%-8s %d ctl: rms resid %.5f  max %.4f  (view extent x %.1f..%.1f)' % (kind, nc, np.sqrt((r ** 2).mean()), r.max(), view[..., 0].min(), view[..., 0].max()))
np.save(sys.argv[2], view)
