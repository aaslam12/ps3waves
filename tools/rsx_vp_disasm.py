#!/usr/bin/env python3
"""RSX vertex program disassembler for Cg .vpo binaries. usage: vpdis.py file.vpo"""
import struct, sys

VEC = ['NOP', 'MOV', 'MUL', 'ADD', 'MAD', 'DP3', 'DPH', 'DP4', 'DST', 'MIN', 'MAX', 'SLT', 'SGE', 'ARL', 'FRC',
       'FLR', 'SEQ', 'SFL', 'SGT', 'SLE', 'SNE', 'STR', 'SSG', 'TXL'] + ['V%d' % i for i in range(24, 32)]
SCA = ['NOP', 'MOV', 'RCP', 'RCC', 'RSQ', 'EXP', 'LOG', 'LIT', 'BRA', 'BRI', 'CAL', 'CLI', 'RET', 'LG2', 'EX2',
       'SIN', 'COS', 'BRB', 'CLB', 'PSH', 'POP'] + ['S%d' % i for i in range(21, 32)]
VNSRC = {'MOV': 1, 'FRC': 1, 'FLR': 1, 'ARL': 1, 'SSG': 1, 'MAD': 3}
# ADD reads src0 and src2 (not src1), as RPCS3's VertexProgramDecompiler does
VSRCS = {'ADD': (0, 2)}
COND = ['FL', 'LT', 'EQ', 'LE', 'GT', 'NE', 'GE', 'TR']
OUTS = ['HPOS', 'COL0', 'COL1', 'BFC0', 'BFC1', 'FOGC', 'PSZ', 'TEX0', 'TEX1', 'TEX2', 'TEX3', 'TEX4', 'TEX5',
        'TEX6', 'TEX7', 'TEX8', 'TEX9'] + ['o%d' % i for i in range(17, 32)]


def src(v, inp, const, ab):
    rt = v & 3
    tmp = (v >> 2) & 0x3f
    s = ''.join('xyzw'[(v >> sh) & 3] for sh in (14, 12, 10, 8))
    neg = (v >> 16) & 1
    r = {1: 'R%d' % tmp, 2: 'v%d' % inp, 3: 'c[%d]' % const}.get(rt, '?')
    if s != 'xyzw':
        r += '.' + s
    if ab:
        r = '|%s|' % r
    return ('-' if neg else '') + r


def main():
    d = open(sys.argv[1], 'rb').read()
    h = struct.unpack('>8I', d[:32])
    consts = {}
    for i in range(h[3]):
        p = struct.unpack('>12I', d[h[4] + i * 48:h[4] + i * 48 + 48])
        nm = d[p[4]:].split(b'\0')[0].decode() if p[4] else ''
        dv = ''
        if p[5]:
            dv = ' = (%s)' % ', '.join('%.7g' % x for x in struct.unpack('>4f', d[p[5]:p[5] + 16]))
        if p[0] in (0x1005, 0x1006) or True:
            print('; param %-22s type=%x res=%x var=%x resIndex=%d%s' % (nm, p[0], p[1], p[2], p[3], dv))
    u = d[h[7]:h[7] + h[6]]
    for pc in range(0, len(u), 16):
        D0, D1, D2, D3 = struct.unpack('>4I', u[pc:pc + 16])
        dst_tmp = (D0 >> 15) & 0x3f
        sat = (D0 >> 26) & 1
        vec_result = (D0 >> 30) & 1
        abs0, abs1, abs2 = (D0 >> 21) & 1, (D0 >> 22) & 1, (D0 >> 23) & 1
        inp = (D1 >> 8) & 0xf
        const = (D1 >> 12) & 0x3ff
        sop = SCA[(D1 >> 27) & 0x1f]
        vop = VEC[(D1 >> 22) & 0x1f]
        src0 = ((D1 & 0xff) << 9) | (D2 >> 23)
        src1 = (D2 >> 6) & 0x1ffff
        src2 = ((D2 & 0x3f) << 11) | (D3 >> 21)
        end = D3 & 1
        dst = (D3 >> 2) & 0x1f
        sca_tmp = (D3 >> 7) & 0x3f
        vmask = ''.join(c for c, b in zip('xyzw', (16, 15, 14, 13)) if D3 >> b & 1)
        smask = ''.join(c for c, b in zip('xyzw', (20, 19, 18, 17)) if D3 >> b & 1)
        S = [src(src0, inp, const, abs0), src(src1, inp, const, abs1), src(src2, inp, const, abs2)]
        ctest = (D0 >> 13) & 1
        cupd = (D0 >> 14) & 1 and (D0 >> 29) & 1
        ccsel = (D0 >> 25) & 1
        cswz = ''.join('xyzw'[(D0 >> sh) & 3] for sh in (8, 6, 4, 2))
        cond = COND[(D0 >> 10) & 7]
        pre = ('(CC%d.%s %s) ' % (ccsel, cswz, cond)) if ctest and cond != 'TR' else ''
        if D3 >> 1 & 1:
            pre += '[idxconst a%d.%s] ' % ((D0 >> 24) & 1, 'xyzw'[D0 & 3])
        if (D0 >> 27) & 1:
            pre += '[idxinput] '
        out = []
        if vop != 'NOP' and vmask:
            dn = []
            if vec_result and dst != 0x1f:
                dn.append('o[%s]' % OUTS[dst])
            if dst_tmp != 0x3f:
                dn.append('R%d' % dst_tmp)
            if cupd:
                dn.append('CC%d' % ccsel)
            ops = [S[i] for i in VSRCS.get(vop, range(VNSRC.get(vop, 2)))]
            out.append('%s%s%s %s.%s, %s' % (pre, vop, '_SAT' if sat else '', '+'.join(dn) or '-', vmask,
                                            ', '.join(ops)))
        if sop != 'NOP' and smask:
            dn = []
            if sca_tmp == 0x3f and dst != 0x1f:
                dn.append('o[%s]' % OUTS[dst])
            if sca_tmp != 0x3f:
                dn.append('R%d' % sca_tmp)
            if cupd and (vop == 'NOP' or not vmask):
                dn.append('CC%d' % ccsel)
            out.append('%s%s %s.%s, %s' % (pre, sop, '+'.join(dn) or '-', smask, S[2]))
        print('%03d: %s%s' % (pc // 16, ' ; '.join(out) or 'NOP', '   [END]' if end else ''))
        if end:
            break


main()
