#!/usr/bin/env python3
"""Annotated PPU disassembly of a decrypted PS3 PRX (custom_render_plugin.prx etc.).

    rpcs3 --decrypt custom_render_plugin.sprx          # -> custom_render_plugin.prx (an ELF)
    ppu_disasm.py custom_render_plugin.prx 0x4bed0 0x4c4e0

Does three things the stock tools do not:
  * applies the PRX relocations (24-byte entries in the LOPROC+0xa4 segment: offset, unk, value
    segment, address segment, type, addend; types 1 = 32 bit, 4 = LO16, 5 = HI16, 6 = HA16),
  * disassembles with llvm-objdump (powerpc64),
  * resolves lis/lfs, lis/addi and lis/lwz pairs: prints the address, the float/double/int stored there, or
    the string it points at.
Segment bases are the program headers' own vaddrs (segment 0 vaddr = file offset - 0xF0).
Needs llvm-objdump and llvm-objcopy. Addresses are printed as the segment-relative vaddrs.
"""
import re
import struct
import subprocess
import sys
import tempfile
import os


def load(path):
    d = bytearray(open(path, "rb").read())
    (_, _, _, _, phoff, _, _, _, phentsize, phnum, _, _, _) = struct.unpack(">HHIQQQIHHHHHH", d[16:64])
    segs = []
    for i in range(phnum):
        t, fl, off, va, pa, fs, ms, al = struct.unpack(">IIQQQQQQ", d[phoff + i * phentsize:phoff + (i + 1) * phentsize])
        segs.append(dict(type=t, off=off, va=va, fs=fs, ms=ms))
    return d, segs


def apply_relocs(d, segs):
    loads = [s for s in segs if s["type"] == 1]
    rel = [s for s in segs if s["type"] == 0x700000a4][0]
    n = rel["fs"] // 24
    patched = 0
    for i in range(n):
        off, unk, iv, ia, typ, ptr = struct.unpack(">QHBBIQ", d[rel["off"] + i * 24:rel["off"] + (i + 1) * 24])
        if iv >= len(loads) or ia >= len(loads):
            continue
        value = loads[iv]["va"] + ptr
        pos = loads[ia]["off"] + off
        if typ == 1:
            struct.pack_into(">I", d, pos, value & 0xFFFFFFFF)
        elif typ == 4:
            struct.pack_into(">H", d, pos, value & 0xFFFF)
        elif typ == 5:
            struct.pack_into(">H", d, pos, (value >> 16) & 0xFFFF)
        elif typ == 6:
            struct.pack_into(">H", d, pos, ((value + 0x8000) >> 16) & 0xFFFF)
        else:
            continue
        patched += 1
    return patched


class Mem:
    def __init__(self, d, segs):
        self.d, self.loads = d, [s for s in segs if s["type"] == 1]

    def read(self, va, n):
        for s in self.loads:
            if s["va"] <= va < s["va"] + s["fs"]:
                o = s["off"] + va - s["va"]
                return bytes(self.d[o:o + n])
        return None

    def cstr(self, va):
        b = self.read(va, 64)
        if not b:
            return None
        s = b.split(b"\0")[0]
        if len(s) >= 3 and all(32 <= c < 127 for c in s):
            return s.decode()
        return None


def disassemble(d, segs, lo, hi, base_dir):
    s0 = [s for s in segs if s["type"] == 1][0]
    raw = os.path.join(base_dir, "seg0.bin")
    open(raw, "wb").write(bytes(d[s0["off"]:s0["off"] + s0["fs"]]))
    elf = os.path.join(base_dir, "seg0.elf")
    subprocess.check_call(["llvm-objcopy", "-I", "binary", "-O", "elf64-powerpc", raw, elf])
    out = subprocess.run(["llvm-objdump", "-D", "--no-show-raw-insn", "--triple=powerpc64", "--mcpu=pwr7",
                          "--start-address=%d" % lo, "--stop-address=%d" % hi, elf],
                         capture_output=True, text=True).stdout
    return out


def sx16(v):
    v &= 0xFFFF
    return v - 0x10000 if v & 0x8000 else v


FP_PREFIX = ("lf", "stf", "f", "ps")


def annotate(text, mem):
    lis = {}
    lines = []
    for ln in text.split("\n"):
        m = re.match(r"\s*([0-9a-f]+):\s*(\S+)\s*(.*)", ln)
        if not m:
            continue
        addr, mn, ops = int(m.group(1), 16), m.group(2), m.group(3).strip()
        note = ""
        o = [x.strip() for x in ops.split(",")] if ops else []
        if mn == "lis" and len(o) == 2:
            lis[int(o[0])] = sx16(int(o[1], 0)) << 16
        else:
            mm = re.match(r"(-?\d+)\((\d+)\)", o[-1]) if o else None
            ra = None
            imm = None
            if mm and int(mm.group(2)) in lis:
                ra, imm = int(mm.group(2)), int(mm.group(1))
            elif mn == "addi" and len(o) == 3 and o[1].isdigit() and int(o[1]) in lis:
                ra, imm = int(o[1]), int(o[2], 0)
            if ra is not None:
                va = (lis[ra] + imm) & 0xFFFFFFFF
                if mn in ("lfs", "lfsx"):
                    b = mem.read(va, 4)
                    note = "  ; [%#x] = %.9g" % (va, struct.unpack(">f", b)[0]) if b else "  ; [%#x]" % va
                elif mn == "lfd":
                    b = mem.read(va, 8)
                    note = "  ; [%#x] = %.12g" % (va, struct.unpack(">d", b)[0]) if b else "  ; [%#x]" % va
                elif mn in ("lwz", "lwa"):
                    b = mem.read(va, 4)
                    note = "  ; [%#x] = %#x" % (va, struct.unpack(">I", b)[0]) if b else "  ; [%#x]" % va
                elif mn == "addi":
                    s = mem.cstr(va)
                    note = "  ; %#x%s" % (va, " \"%s\"" % s if s else "")
                else:
                    note = "  ; [%#x]" % va
            # a write to a GPR (not an FPR op) forgets its lis value
            if o and o[0].isdigit() and not mn.startswith(FP_PREFIX) and not mn.startswith(("st", "cmp", "b")):
                if not (mn == "addi" and ra is not None):
                    lis.pop(int(o[0]), None)
        lines.append("%x: %-8s %s%s" % (addr, mn, ops, note))
    return lines


def main():
    if len(sys.argv) < 4:
        print(__doc__)
        sys.exit(1)
    path, lo, hi = sys.argv[1], int(sys.argv[2], 0), int(sys.argv[3], 0)
    d, segs = load(path)
    n = apply_relocs(d, segs)
    sys.stderr.write("applied %d relocations\n" % n)
    with tempfile.TemporaryDirectory() as tmp:
        text = disassemble(d, segs, lo, hi, tmp)
    print("\n".join(annotate(text, Mem(d, segs))))


if __name__ == "__main__":
    main()
