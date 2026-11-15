"""Check every JDLZ block of a texture pack the way U2's own decoder (SPEED2.EXE 0x573700) runs it.

The game counts compressed bytes down from the header's size field and stops only when the counter
is exactly 0. It reads a new flag byte as soon as the previous one runs out, also after the last
token, and it doesn't bound back-references by the output size. A block that leaves the counter at
-1 makes the game decode past its buffer.
usage: python check_jdlz.py <TEXTURES.BIN>
"""
import struct
import sys

from tpk import find_tpks, read_tpk


def game_decode(block, limit_extra=0x10000):
    """Return (bytes written, final counter) as SPEED2.EXE would, or raise on a runaway."""
    n = struct.unpack_from('<I', block, 8)[0]
    clen = struct.unpack_from('<I', block, 12)[0]
    f1, f2 = block[0x10] | 0x100, block[0x11] | 0x100
    r, w, left = 0x12, 0, clen - 0x12
    out = bytearray(n + limit_extra)
    if left == 0:
        return 0, 0
    while True:
        if f1 & 1:
            b0, b1 = block[r], block[r + 1]
            if f2 & 1:
                length, dist = (((b0 & 0xF0) << 4) | b1) + 3, (b0 & 0x0F) + 1
            else:
                dist, length = (((b0 & 0xE0) << 3) | b1) + 0x11, (b0 & 0x1F) + 3
            for i in range(length):
                if w + i >= len(out) or w + i - dist < 0:
                    raise OverflowError('back-reference runs past the buffer at %d' % w)
                out[w + i] = out[w + i - dist]
            f2 >>= 1
            r += 2
            left -= 2
            w += length
        else:
            if w < n:
                out[w] = block[r]
                w += 1
                r += 1
            left -= 1
        f1 >>= 1
        if f1 == 1:
            f1 = (block[r] if r < len(block) else 0) | 0x100
            r += 1
            left -= 1
        if f2 == 1:
            f2 = (block[r] if r < len(block) else 0) | 0x100
            r += 1
            left -= 1
        if left == 0:
            return w, left
        if left < 0:
            raise OverflowError('counter went negative (%d): game would decode past the buffer' % left)


def main():
    d = open(sys.argv[1], 'rb').read()
    bad = 0
    total = 0
    for start, size in find_tpks(d):
        for t in read_tpk(d, start, size)[1]:
            if t.block[:4] != b'JDLZ':
                continue
            total += 1
            try:
                w, _ = game_decode(t.block)
                if w != t.ulen:
                    raise OverflowError('wrote %d bytes, table says %d' % (w, t.ulen))
            except (OverflowError, IndexError) as e:
                bad += 1
                print('%08X: %s' % (t.hash, e))
    print('%d JDLZ blocks checked, %d would break the game' % (total, bad))


if __name__ == '__main__':
    main()
