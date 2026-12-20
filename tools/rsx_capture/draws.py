"""Walk an RSX capture's command stream and list draw calls with their programs, constants and vertex arrays."""
import sys, struct, pickle
sys.path.insert(0, sys.argv[0].rsplit('/', 1)[0])
import rrc

SHADER_PROGRAM = 0x08e4
TRANSFORM_PROGRAM_START = 0x1ea0
TRANSFORM_PROGRAM_LOAD = 0x1e9c
TRANSFORM_PROGRAM = 0x0b80     # 0x0b80..0x0bfc
TRANSFORM_CONSTANT_LOAD = 0x1efc
TRANSFORM_CONSTANT = 0x1f00    # 0x1f00..0x1f7c
VERTEX_ARRAY_OFFSET = 0x1680   # +4*i
VERTEX_ARRAY_FORMAT = 0x1740   # +4*i
BEGIN_END = 0x1808
DRAW_ARRAYS = 0x1814
DRAW_INDEX_ARRAY = 0x1824
INDEX_ARRAY_ADDRESS = 0x181c
TEXTURE_OFFSET = 0x1a00        # +0x20*i
TEXTURE_FORMAT = 0x1a04
TEXTURE_IMAGE_RECT = 0x1a18


def walk(path):
    o = rrc.load(path)
    mem = {0: {}, 1: {}}          # location -> {offset: bytes}
    regs = {}
    vp = [0] * (512 * 4); vp_load = 0
    consts = {}; c_load = 0
    draws = []; cur = None; last_m = None
    for reg, val, ms, ts, dbs in o['commands']:
        for k in ms:
            off, loc, ds = o['memory_map'][k]
            mem[loc][off] = o['memory_data_map'][ds]
        if reg == 0 and last_m is not None:
            m = last_m + 4            # continuation word of an incrementing method run
        else:
            m = reg & 0xfffc
        last_m = m
        regs[m] = val
        if m == TRANSFORM_PROGRAM_LOAD: vp_load = val * 4
        elif TRANSFORM_PROGRAM <= m < TRANSFORM_PROGRAM + 0x80:
            vp[vp_load % len(vp)] = val; vp_load += 1
        elif m == TRANSFORM_CONSTANT_LOAD: c_load = val * 4
        elif TRANSFORM_CONSTANT <= m < TRANSFORM_CONSTANT + 0x80:
            consts[c_load] = struct.unpack('<f', struct.pack('<I', val))[0]; c_load += 1
        elif m == BEGIN_END:
            if val:
                cur = {'prim': val, 'count': 0, 'ranges': []}
            elif cur is not None:
                cur['fp'] = regs.get(SHADER_PROGRAM, 0)
                cur['vp_start'] = regs.get(TRANSFORM_PROGRAM_START, 0)
                cur['arrays'] = {i: (regs.get(VERTEX_ARRAY_OFFSET + 4 * i, 0), regs.get(VERTEX_ARRAY_FORMAT + 4 * i, 0))
                                 for i in range(16) if (regs.get(VERTEX_ARRAY_FORMAT + 4 * i, 0) >> 4) & 0xf}
                cur['tex'] = {i: (regs.get(TEXTURE_OFFSET + 0x20 * i, 0), regs.get(TEXTURE_FORMAT + 0x20 * i, 0), regs.get(TEXTURE_IMAGE_RECT + 0x20 * i, 0)) for i in range(16)}
                cur['texregs'] = {i: [regs.get(0x1a00 + 0x20 * i + 4 * j, 0) for j in range(8)] for i in range(16)}  # offset format address control0 control1 filter rect border
                cur['regs'] = dict(regs)
                cur['consts'] = dict(consts)
                cur['vp'] = list(vp)
                cur['index_addr'] = regs.get(INDEX_ARRAY_ADDRESS, 0)
                draws.append(cur); cur = None
        elif m in (DRAW_ARRAYS, DRAW_INDEX_ARRAY) and cur is not None:
            first = val & 0xffffff; cnt = (val >> 24) + 1
            cur['count'] += cnt; cur['ranges'].append((first, cnt, m == DRAW_INDEX_ARRAY))
    return o, mem, draws


def read(mem, loc, addr, n):
    """Read n bytes at rsx address addr in location loc from the captured blocks."""
    for off, data in mem[loc].items():
        if off <= addr and addr + n <= off + len(data):
            return data[addr - off:addr - off + n]
    return None


if __name__ == '__main__':
    o, mem, draws = walk(sys.argv[1])
    for loc in (0, 1):
        print('loc', loc, 'blocks', sorted((hex(k), len(v)) for k, v in mem[loc].items())[:40])
    print(len(draws), 'draws')
    for i, d in enumerate(draws):
        print(i, 'prim', d['prim'], 'count', d['count'], 'fp %08x' % d['fp'], 'vp_start', d['vp_start'],
              'arrays', {k: (hex(a), hex(f)) for k, (a, f) in d['arrays'].items()}, 'ranges', d['ranges'][:2])
    pickle.dump((draws,), open(sys.argv[2], 'wb')) if len(sys.argv) > 2 else None
