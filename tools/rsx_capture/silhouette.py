#!/usr/bin/env python3
"""Compare the wave's on-screen silhouette: the captured mesh (ground truth) against our renders.

    silhouette.py mesh1.npz mesh2.npz  ours1.ppm [ours2.ppm ...]  [--size WxH]

The captured wave is rasterised from its clip-space positions and index strip into a solid mask. Our
renders must be PS3W_MASK=1 screenshots at the same size (wave = near-white). Both are reduced to the
same statistics, per column that contains the wave:
    extent    row range from the top of the wave to its bottom (px at 480p)
    covered   number of lit rows (excludes gaps between folds)
    centre    middle of the extent, as a fraction of the frame height from the top
    gaps      extent - covered: space between the ribbons
and over the whole mask: lit fraction. Our cloth is in a different state from the capture's (its
state at capture time is unknown), so only the statistics are comparable, not the pixels.
"""
import sys
import numpy as np
from PIL import Image, ImageDraw


def mask_from_capture(npz, W, H):
    m = np.load(npz)
    pos, idx = m['pos'], m['idx']
    ndc = pos[:, :2] / pos[:, 3:4]
    px = np.stack([(ndc[:, 0] + 1) * 0.5 * W, (1 - (ndc[:, 1] + 1) * 0.5) * H], 1)
    img = Image.new('L', (W, H), 0)
    dr = ImageDraw.Draw(img)
    strips, cur = [], []
    for v in idx:
        if v == 0xFFFFFFFF:
            strips.append(cur)
            cur = []
        else:
            cur.append(int(v))
    strips.append(cur)
    for s in strips:
        for a, b, c in zip(s, s[1:], s[2:]):
            dr.polygon([tuple(px[a]), tuple(px[b]), tuple(px[c])], fill=255)
    return np.asarray(img) > 0


def mask_from_ppm(path):
    a = np.asarray(Image.open(path).convert('RGB')).astype(int)
    return a.min(axis=2) > 195


def stats(mask):
    H, W = mask.shape
    cols = np.nonzero(mask.any(axis=0))[0]
    ext, cov, cen = [], [], []
    for x in cols:
        ys = np.nonzero(mask[:, x])[0]
        ext.append(ys.max() - ys.min() + 1)
        cov.append(len(ys))
        cen.append((ys.max() + ys.min()) / 2 / H)
    ext, cov, cen = map(np.array, (ext, cov, cen))
    return dict(cols=len(cols) / W, extent=ext.mean(), covered=cov.mean(), gaps=(ext - cov).mean(),
                centre=cen.mean(), lit=mask.mean())


def show(name, s):
    print('%-26s cols %.2f  extent %5.1f px  covered %5.1f px  gaps %5.1f px  centre %.3f  lit %.3f' % (
        name, s['cols'], s['extent'], s['covered'], s['gaps'], s['centre'], s['lit']))


def main():
    args = [a for a in sys.argv[1:]]
    W, H = 854, 480
    if '--size' in args:
        i = args.index('--size')
        W, H = map(int, args[i + 1].split('x'))
        del args[i:i + 2]
    caps = [a for a in args if a.endswith('.npz')]
    ours = [a for a in args if a.endswith('.ppm')]
    for c in caps:
        show('capture ' + c.split('/')[-1], stats(mask_from_capture(c, W, H)))
    for o in ours:
        show(o.split('/')[-1], stats(mask_from_ppm(o)))


if __name__ == '__main__':
    main()
