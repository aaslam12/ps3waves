# Extract the wave draw (lines1) mesh from a capture: python3 mesh.py CAPTURE.rrc.gz DRAW_INDEX out.npz
# Reads attribute 0 (clip-space position, float4), 9 (SPU normal, float4) and 8 (crd, float2) and the u32
# index buffer from the addresses the draw itself set up.
import sys, os, numpy as np
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import draws as D
o, mem, dr = D.walk(sys.argv[1]); d = dr[int(sys.argv[2])]
def attr(i, comps):
    a, f = d['arrays'][i]
    loc = 1 if a & 0x80000000 else 0; off = a & 0x7fffffff; stride = (f >> 8) & 0xff
    for o_, v in mem[loc].items():
        if o_ <= off < o_ + len(v):
            n = (o_ + len(v) - off) // stride
            raw = v[off - o_: off - o_ + n * stride]
            return np.frombuffer(raw, np.uint8).reshape(n, stride)[:, :comps * 4].copy().view('>f4').astype(np.float64)
    raise SystemExit('attribute %d not captured' % i)
ia = d['index_addr']
idx = None
for o_, v in mem[0].items():
    if o_ == ia & 0x7fffffff:
        idx = np.frombuffer(v, dtype='>u4').astype(np.int64)
nv = 16384
pos = attr(0, 4)[:nv]; a9 = attr(9, 4)[:nv]; crd = attr(8, 2)[:nv]
print('pos min', pos.min(0).round(3), 'max', pos.max(0).round(3), 'verts', len(pos))
np.savez(sys.argv[3], pos=pos, a9=a9, crd=crd, idx=idx if idx is not None else np.zeros(0))
