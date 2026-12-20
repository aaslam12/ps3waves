#!/usr/bin/env python3
"""Unpack a PS3 VSH .qrc container (e.g. dev_flash/vsh/resource/qgl/lines.qrc).

usage: python3 -I tools/extract_qrc.py <file.qrc> <out_dir>

Format notes are in docs/REVERSE_ENGINEERING.md. Extracted files are Sony's;
keep them out of the repository (out_dir should be outside it or gitignored).
"""
import os
import struct
import sys
import zlib


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    d = open(sys.argv[1], 'rb').read()
    if d[:4] == b'QRCC':
        d = zlib.decompress(d[8:])
    if d[:4] != b'QRCF':
        sys.exit('not a QRC file')
    out = sys.argv[2]

    (_ver, toc_off, toc_sz, nm_off, nm_sz, st_off, st_sz,
     _a, _b, _c, _d, data_off, _data_sz) = struct.unpack('>13I', d[4:56])

    strtab = d[st_off:st_off + st_sz]
    src_attr = strtab.index(b'\0src\0') + 1
    id_attr = strtab.index(b'\0id\0') + 1

    w = struct.unpack('>%dI' % (toc_sz // 4), d[toc_off:toc_off + toc_sz])
    n = 0
    for i in range(len(w) - 7):
        if w[i] == src_attr and w[i + 1] == 6 and w[i + 4] == id_attr and w[i + 5] == 7:
            off, size, name_off = w[i + 2], w[i + 3], w[i + 6]
            name = d[nm_off + name_off + 4:nm_off + nm_sz].split(b'\0')[0].decode()
            path = os.path.normpath(os.path.join(out, name))
            if not path.startswith(os.path.normpath(out) + os.sep):
                continue  # refuse names that escape out_dir
            os.makedirs(os.path.dirname(path), exist_ok=True)
            with open(path, 'wb') as f:
                f.write(d[data_off + off:data_off + off + size])
            print('%08x %7d %s' % (off, size, name))
            n += 1
    print(n, 'files')


if __name__ == '__main__':
    main()
