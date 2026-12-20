#!/usr/bin/env python3
"""RSX (NV40-class) fragment program disassembler for Cg .fpo binaries. usage: fpdis.py file.fpo"""
import struct, sys

OPS = {0x00: 'NOP', 0x01: 'MOV', 0x02: 'MUL', 0x03: 'ADD', 0x04: 'MAD', 0x05: 'DP3', 0x06: 'DP4', 0x07: 'DST',
       0x08: 'MIN', 0x09: 'MAX', 0x0A: 'SLT', 0x0B: 'SGE', 0x0C: 'SLE', 0x0D: 'SGT', 0x0E: 'SNE', 0x0F: 'SEQ',
       0x10: 'FRC', 0x11: 'FLR', 0x12: 'KIL', 0x13: 'PK4', 0x14: 'UP4', 0x15: 'DDX', 0x16: 'DDY', 0x17: 'TEX',
       0x18: 'TXP', 0x19: 'TXD', 0x1A: 'RCP', 0x1B: 'RSQ', 0x1C: 'EX2', 0x1D: 'LG2', 0x1E: 'LIT', 0x1F: 'LRP',
       0x20: 'STR', 0x21: 'SFL', 0x22: 'COS', 0x23: 'SIN', 0x24: 'PK2', 0x25: 'UP2', 0x26: 'POW', 0x27: 'PKB',
       0x28: 'UPB', 0x29: 'PK16', 0x2A: 'UP16', 0x2B: 'BEM', 0x2C: 'PKG', 0x2D: 'UPG', 0x2E: 'DP2A', 0x2F: 'TXL',
       0x31: 'TXB', 0x33: 'TEXBEM', 0x34: 'TXPBEM', 0x35: 'BEMLUM', 0x36: 'REFL', 0x37: 'TIMESWTEX', 0x38: 'DP2',
       0x39: 'NRM', 0x3A: 'DIV', 0x3B: 'DIVSQ', 0x3C: 'LIF', 0x3D: 'FENCT', 0x3E: 'FENCB', 0x40: 'BRK', 0x41: 'CAL',
       0x42: 'IFE', 0x43: 'LOOP', 0x44: 'REP', 0x45: 'RET'}
ATTR = ['WPOS', 'COL0', 'COL1', 'FOGC'] + ['TEX%d' % i for i in range(10)] + ['SSA', '?15']
NSRC = {'MOV': 1, 'FRC': 1, 'FLR': 1, 'RCP': 1, 'RSQ': 1, 'EX2': 1, 'LG2': 1, 'COS': 1, 'SIN': 1, 'DDX': 1,
        'DDY': 1, 'NRM': 1, 'TEX': 1, 'TXP': 1, 'TXB': 1, 'TXL': 1, 'KIL': 0, 'NOP': 0, 'MAD': 3, 'LRP': 3,
        'DP2A': 3, 'TXD': 3}
XYZW = 'xyzw'


def sw(w):
    return ((w & 0xffff) << 16) | (w >> 16)


def swz(bits):
    s = ''.join(XYZW[(bits >> (2 * i)) & 3] for i in range(4))
    return '' if s == 'xyzw' else '.' + s


def main():
    d = open(sys.argv[1], 'rb').read()
    # CgBinaryProgram: profile, rev, totalSize, paramCount, paramArray, program, ucodeSize, ucode
    hdr = struct.unpack('>8I', d[:32])
    ucode_size, ucode = hdr[6], hdr[7]
    # parameter names for constant-buffer params
    names = {}
    for i in range(hdr[3]):
        p = struct.unpack('>12I', d[hdr[4] + i * 48:hdr[4] + i * 48 + 48])
        nm = d[p[4]:].split(b'\0')[0].decode() if p[4] else ''
        names[i] = (nm, p)
    print('; params:', ', '.join('%s(res=%x,var=%x,ofs=%x)' % (n, p[1], p[2], p[6]) for n, p in names.values()))
    u = d[ucode:ucode + ucode_size]
    pc = 0
    n = 0
    while pc + 16 <= len(u):
        w = [sw(x) for x in struct.unpack('>4I', u[pc:pc + 16])]
        dst, s0, s1, s2 = w
        op = ((dst >> 24) & 0x3f) | (((s1 >> 31) & 1) << 6)
        name = OPS.get(op, 'OP%02x' % op)
        end = dst & 1
        rd = (dst >> 1) & 0x3f
        fp16 = (dst >> 7) & 1
        setc = (dst >> 8) & 1
        mask = ''.join(c for i, c in enumerate('xyzw') if dst >> (9 + i) & 1)
        attr = (dst >> 13) & 0xf
        tex = (dst >> 17) & 0xf
        nodst = (dst >> 30) & 1
        sat = (dst >> 31) & 1
        prec = (dst >> 22) & 3
        scale = (s1 >> 28) & 7  # dst scale (SRC1 bits 28-30)
        hasconst = False
        srcs = []
        for k, sv in enumerate((s0, s1, s2)):
            rt = sv & 3
            idx = (sv >> 2) & 0x3f
            h = (sv >> 8) & 1
            sz = swz((sv >> 9) & 0xff)
            neg = (sv >> 17) & 1
            ab = (sv >> 29) & 1 if k == 0 else (sv >> 18) & 1
            if rt == 0:
                r = '%s%d' % ('H' if h else 'R', idx)
            elif rt == 1:
                r = 'f[%s]' % ATTR[attr]
            elif rt == 2:
                r = 'C'
                hasconst = True
            else:
                r = '?%d' % rt
            r += sz
            if ab:
                r = '|%s|' % r
            if neg:
                r = '-' + r
            srcs.append(r)
        nsrc = NSRC.get(name, 2)
        cond = ''
        ex = (s0 >> 18) & 7
        if ex != 7:
            cond = ' (CC%s%s%s)' % ('1' if (s0 >> 31) & 1 else '',{1: '<', 2: '==', 3: '<=', 4: '>', 5: '!=', 6: '>=', 0: 'FL'}[ex],
                                   swz((s0 >> 21) & 0xff))
        if setc and (s0 >> 30) & 1:
            name += '1'  # sets CC1
        dname = 'CC.%s' % mask if nodst else '%s%d.%s' % ('H' if fp16 else 'R', rd, mask)
        if name.startswith('TEX') or name in ('TXP', 'TXB', 'TXL', 'TXD'):
            srcs = srcs[:nsrc] + ['tex%d' % tex]
            nsrc += 1
        line = '%04x: %s%s%s%s%s %s, %s%s' % (pc, name, '_SAT' if sat else '', 'C' if setc else '', {0: '', 1: '.H', 2: '.X12', 3: '.X9'}[prec],
                                         (' x%d' % (1 << scale) if 0 < scale < 4 else (' /%d' % (1 << (scale - 4)) if scale > 4 else '')),
                                         dname, ', '.join(srcs[:nsrc]), cond)
        pc += 16
        if hasconst:
            c = [struct.unpack('>f', struct.pack('>I', sw(x)))[0] for x in struct.unpack('>4I', u[pc:pc + 16])]
            line += '    C = (%s)' % ', '.join('%.7g' % x for x in c)
            pc += 16
        print(line)
        n += 1
        if end:
            break
    print('; %d instructions' % n)


main()
