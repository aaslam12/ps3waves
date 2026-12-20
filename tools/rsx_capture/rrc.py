"""Reader for RPCS3 RSX frame captures (.rrc / .rrc.gz), format version 6 (RPCS3 0.0.40-19421).
Layout follows rsx::frame_capture_data and utils::serial (LEB128 sizes, bitwise POD)."""
import gzip, struct, sys


class R:
    def __init__(self, b): self.b = b; self.p = 0
    def raw(self, n): v = self.b[self.p:self.p + n]; self.p += n; return v
    def u32(self): return struct.unpack('<I', self.raw(4))[0]
    def u64(self): return struct.unpack('<Q', self.raw(8))[0]
    def vle(self):
        v = 0; s = 0
        while True:
            c = self.b[self.p]; self.p += 1
            v |= (c & 0x7f) << s; s += 7
            if not c & 0x80: return v


def load(path):
    b = gzip.open(path).read() if path.endswith('.gz') else open(path, 'rb').read()
    r = R(b)
    hdr = (r.raw(4), r.u32(), r.u32())
    out = {'hdr': hdr}
    n = r.vle(); out['tile_map'] = [(r.raw(432), r.u64()) for _ in range(n)]
    n = r.vle(); mm = {}
    for _ in range(n):
        off, loc, ds = struct.unpack('<IIQ', r.raw(16)); key = r.u64(); mm[key] = (off, loc, ds)
    out['memory_map'] = mm
    n = r.vle(); md = {}
    for _ in range(n):
        sz = r.vle(); data = r.raw(sz); key = r.u64(); md[key] = data
    out['memory_data_map'] = md
    n = r.vle(); out['display_buffers_map'] = [(r.raw(132), r.u64()) for _ in range(n)]
    n = r.vle(); cmds = []
    for _ in range(n):
        reg, val = struct.unpack('<II', r.raw(8))
        k = r.vle(); ms = [r.u64() for _ in range(k)]
        ts = r.u64(); dbs = r.u64()
        cmds.append((reg, val, ms, ts, dbs))
    out['commands'] = cmds
    out['rest_offset'] = r.p; out['size'] = len(b)
    return out


if __name__ == '__main__':
    o = load(sys.argv[1])
    print('hdr', o['hdr'], 'tiles', len(o['tile_map']), 'memblocks', len(o['memory_map']), 'datablocks', len(o['memory_data_map']),
          'display', len(o['display_buffers_map']), 'commands', len(o['commands']), 'rest at', o['rest_offset'], 'of', o['size'])
    print('first cmds', [(hex(c[0]), hex(c[1]), len(c[2])) for c in o['commands'][:8]])
    print('data sizes', sorted(len(v) for v in o['memory_data_map'].values())[-10:])
