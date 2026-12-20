#!/usr/bin/env python3
"""Minimal Cell SPU disassembler. usage: spudis.py file.elf > out.s"""
import struct, sys

RRR = {0x8: 'selb', 0xb: 'shufb', 0xc: 'mpya', 0xd: 'fnms', 0xe: 'fma', 0xf: 'fms'}
RI18 = {0x21: 'ila', 0x08: 'hbra', 0x09: 'hbrr'}
RI10 = {0x74: 'mpyi', 0x75: 'mpyui', 0x1c: 'ai', 0x1d: 'ahi', 0x0c: 'sfi', 0x0d: 'sfhi', 0x14: 'andi',
        0x15: 'andhi', 0x16: 'andbi', 0x04: 'ori', 0x05: 'orhi', 0x06: 'orbi', 0x44: 'xori', 0x45: 'xorhi',
        0x46: 'xorbi', 0x4c: 'cgti', 0x4d: 'cgthi', 0x4e: 'cgtbi', 0x4f: 'hgti', 0x5c: 'clgti', 0x5d: 'clgthi',
        0x5e: 'clgtbi', 0x5f: 'hlgti', 0x7c: 'ceqi', 0x7d: 'ceqhi', 0x7e: 'ceqbi', 0x7f: 'heqi', 0x34: 'lqd',
        0x24: 'stqd'}
RI16 = {0x064: 'br', 0x060: 'bra', 0x066: 'brsl', 0x062: 'brasl', 0x042: 'brnz', 0x040: 'brz', 0x046: 'brhnz',
        0x044: 'brhz', 0x061: 'lqa', 0x067: 'lqr', 0x041: 'stqa', 0x047: 'stqr', 0x083: 'ilh', 0x082: 'ilhu',
        0x081: 'il', 0x0c1: 'iohl', 0x065: 'fsmbi'}
RI8 = {0x1d8: 'cflts', 0x1d9: 'cfltu', 0x1da: 'csflt', 0x1db: 'cuflt'}
RR = {0x000: 'stop', 0x001: 'lnop', 0x002: 'sync', 0x003: 'dsync', 0x00c: 'mfspr', 0x00d: 'rdch', 0x00f: 'rchcnt',
      0x040: 'sf', 0x041: 'or', 0x042: 'bg', 0x048: 'sfh', 0x049: 'nor', 0x053: 'absdb', 0x058: 'rot',
      0x059: 'rotm', 0x05a: 'rotma', 0x05b: 'shl', 0x05c: 'roth', 0x05d: 'rothm', 0x05e: 'rotmah', 0x05f: 'shlh',
      0x0c0: 'a', 0x0c1: 'and', 0x0c2: 'cg', 0x0c8: 'ah', 0x0c9: 'nand', 0x0d3: 'avgb', 0x10c: 'mtspr',
      0x10d: 'wrch', 0x128: 'biz', 0x129: 'binz', 0x12a: 'bihz', 0x12b: 'bihnz', 0x140: 'stopd', 0x144: 'stqx',
      0x1a8: 'bi', 0x1a9: 'bisl', 0x1aa: 'iret', 0x1ab: 'bisled', 0x1ac: 'hbr', 0x1b0: 'gb', 0x1b1: 'gbh',
      0x1b2: 'gbb', 0x1b4: 'fsm', 0x1b5: 'fsmh', 0x1b6: 'fsmb', 0x1b8: 'frest', 0x1b9: 'frsqest', 0x1c4: 'lqx',
      0x1cc: 'rotqbybi', 0x1cd: 'rotqmbybi', 0x1cf: 'shlqbybi', 0x1d4: 'cbx', 0x1d5: 'chx', 0x1d6: 'cwx',
      0x1d7: 'cdx', 0x1d8: 'rotqbi', 0x1d9: 'rotqmbi', 0x1db: 'shlqbi', 0x1dc: 'rotqby', 0x1dd: 'rotqmby',
      0x1df: 'shlqby', 0x1f0: 'orx', 0x201: 'nop', 0x240: 'cgt', 0x241: 'xor', 0x248: 'cgth', 0x249: 'eqv',
      0x250: 'cgtb', 0x253: 'sumb', 0x258: 'hgt', 0x2a5: 'clz', 0x2a6: 'xswd', 0x2ae: 'xshw', 0x2b4: 'cntb',
      0x2b6: 'xsbh', 0x2c0: 'clgt', 0x2c1: 'andc', 0x2c2: 'fcgt', 0x2c3: 'dfcgt', 0x2c4: 'fa', 0x2c5: 'fs',
      0x2c6: 'fm', 0x2c8: 'clgth', 0x2c9: 'orc', 0x2ca: 'fcmgt', 0x2cb: 'dfcmgt', 0x2cc: 'dfa', 0x2cd: 'dfs',
      0x2ce: 'dfm', 0x2d0: 'clgtb', 0x2d8: 'hlgt', 0x35c: 'dfma', 0x35d: 'dfms', 0x35e: 'dfnms', 0x35f: 'dfnma',
      0x3c0: 'ceq', 0x3ce: 'mpyhhu', 0x340: 'addx', 0x341: 'sfx', 0x342: 'cgx', 0x343: 'bgx', 0x346: 'mpyhha',
      0x34e: 'mpyhhau', 0x398: 'fscrrd', 0x3b8: 'fesd', 0x3b9: 'frds', 0x3ba: 'fscrwr', 0x3bf: 'dftsv',
      0x3c2: 'fceq', 0x3c3: 'dfceq', 0x3c4: 'mpy', 0x3c5: 'mpyh', 0x3c6: 'mpyhh', 0x3c7: 'mpys', 0x3c8: 'ceqh',
      0x3ca: 'fcmeq', 0x3cb: 'dfcmeq', 0x3cc: 'mpyu', 0x3d0: 'ceqb', 0x3d4: 'fi', 0x3d8: 'heq'}
RI7 = {0x078: 'roti', 0x079: 'rotmi', 0x07a: 'rotmai', 0x07b: 'shli', 0x07c: 'rothi', 0x07d: 'rothmi',
       0x07e: 'rotmahi', 0x07f: 'shlhi', 0x1f4: 'cbd', 0x1f5: 'chd', 0x1f6: 'cwd', 0x1f7: 'cdd', 0x1f8: 'rotqbii',
       0x1f9: 'rotqmbii', 0x1fb: 'shlqbii', 0x1fc: 'rotqbyi', 0x1fd: 'rotqmbyi', 0x1ff: 'shlqbyi'}


def sx(v, bits):
    return v - (1 << bits) if v & (1 << (bits - 1)) else v


def dis(w, pc):
    rt, ra, rb = w & 0x7f, (w >> 7) & 0x7f, (w >> 14) & 0x7f
    op4 = w >> 28
    if op4 in RRR:
        rc = w & 0x7f
        rt4 = (w >> 21) & 0x7f
        return '%s r%d,r%d,r%d,r%d' % (RRR[op4], rt4, ra, rb, rc)
    op7 = w >> 25
    if op7 in RI18:
        i18 = (w >> 7) & 0x3ffff
        if RI18[op7] == 'ila':
            return 'ila r%d,0x%x' % (rt, i18)
        return '%s ...' % RI18[op7]
    op8 = w >> 24
    if op8 in RI10:
        i10 = sx((w >> 14) & 0x3ff, 10)
        n = RI10[op8]
        if n in ('lqd', 'stqd'):
            return '%s r%d,%d(r%d)' % (n, rt, i10 * 16, ra)
        return '%s r%d,r%d,%d' % (n, rt, ra, i10)
    op9 = w >> 23
    if op9 in RI16:
        i16 = (w >> 7) & 0xffff
        n = RI16[op9]
        if n in ('br', 'brsl', 'brnz', 'brz', 'brhnz', 'brhz', 'lqr', 'stqr'):
            tgt = (pc + sx(i16, 16) * 4) & 0x3ffff
            return '%s r%d,0x%05x' % (n, rt, tgt)
        if n in ('bra', 'brasl', 'lqa', 'stqa'):
            return '%s r%d,0x%05x' % (n, rt, (sx(i16, 16) * 4) & 0x3ffff)
        if n in ('il', 'ilh'):
            return '%s r%d,%d' % (n, rt, sx(i16, 16))
        return '%s r%d,0x%04x' % (n, rt, i16)
    op10 = w >> 22
    if op10 in RI8:
        return '%s r%d,r%d,%d' % (RI8[op10], rt, ra, 155 - ((w >> 14) & 0xff) if op10 in (0x1d8, 0x1d9) else ((w >> 14) & 0xff) - 155)
    op11 = w >> 21
    if op11 in RI7:
        return '%s r%d,r%d,%d' % (RI7[op11], rt, ra, sx(rb, 7))
    if op11 in RR:
        n = RR[op11]
        if n in ('bi', 'bisl', 'iret', 'hbr'):
            return '%s r%d' % (n, ra)
        if n in ('biz', 'binz', 'bihz', 'bihnz'):
            return '%s r%d,r%d' % (n, rt, ra)
        if n in ('rdch', 'rchcnt'):
            return '%s r%d,ch%d' % (n, rt, ra)
        if n == 'wrch':
            return 'wrch ch%d,r%d' % (ra, rt)
        if n in ('fsm', 'fsmh', 'fsmb', 'gb', 'gbh', 'gbb', 'frest', 'frsqest', 'clz', 'cntb', 'xswd', 'xshw', 'xsbh', 'orx', 'fesd', 'frds'):
            return '%s r%d,r%d' % (n, rt, ra)
        return '%s r%d,r%d,r%d' % (n, rt, ra, rb)
    return '.long 0x%08x' % w


def main():
    d = open(sys.argv[1], 'rb').read()
    shoff, = struct.unpack('>I', d[32:36])
    shnum, shstr = struct.unpack('>HH', d[48:52])
    secs = [struct.unpack('>10I', d[shoff + i * 40:shoff + i * 40 + 40]) for i in range(shnum)]
    for s in secs:
        if s[2] & 4:  # executable
            addr, off, size = s[3], s[4], s[5]
            for i in range(0, size, 4):
                w, = struct.unpack('>I', d[off + i:off + i + 4])
                print('%05x: %08x  %s' % (addr + i, w, dis(w, addr + i)))


main()
