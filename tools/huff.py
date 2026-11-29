"""EA "HUFF" block decompressor: runs Most Wanted's own decoder (speed.exe 0x64DCA0) under unicorn.

MW (PC speed.exe) decompresses a block in 0x650350: 'HUFF' (0x46465548) version 1 -> 0x6500F0 -> 0x64DCA0(EAX = block
+ 0x10, [esp+4] = destination); the output size is the dword at block + 8 (+0xC = the block's size with its 16-byte
header; the stream reads on past it, so the decoder gets the following bytes too). 0x64DCA0 reads no other memory but the global [0x92592C] (zero-initialised data, never written by MW), so it is
run here as is on a copy of the exe image. JDLZ blocks are decoded with tools/jdlz.py (pure Python port).

usage:
  python -I tools/huff.py <speed.exe> <file> [out_dir]
      decode every HUFF / JDLZ block found in <file> (e.g. GLOBAL/gameplay.bin); writes <out_dir>/<offset>.bin
      (default out_dir: <file>.blocks next to the input) and prints one line per block
  as a module: Huff(exe_path).decompress(data[offset:]) -> bytes   (starts at b'HUFF'; include what follows it)

needs: pip install unicorn. Run with -I (or from outside tools/ghidra: its dis.py shadows the stdlib module unicorn loads).
"""
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
DECODER = 0x64DCA0
# first bytes of 0x64DCA0 in the PC speed.exe the mod's addresses come from (checked before running):
# sub esp, 0x408; mov ecx, [esp + 0x40C]
KNOWN_HEAD = bytes.fromhex('81ec080400008b8c240c040000')


class Huff:
    SRC, DST, STACK, STOP = 0x10000000, 0x20000000, 0x30000000, 0x3F000000

    def __init__(self, exe):
        from unicorn import Uc, UC_ARCH_X86, UC_MODE_32, UC_PROT_ALL
        from unicorn.x86_const import UC_X86_REG_EAX, UC_X86_REG_ESP
        self._regs = (UC_X86_REG_EAX, UC_X86_REG_ESP)
        d = open(exe, 'rb').read()
        pe = struct.unpack_from('<I', d, 0x3C)[0]
        nsec = struct.unpack_from('<H', d, pe + 6)[0]
        opt = struct.unpack_from('<H', d, pe + 20)[0]
        base = struct.unpack_from('<I', d, pe + 24 + 28)[0]
        image = struct.unpack_from('<I', d, pe + 24 + 56)[0]
        self.uc = uc = Uc(UC_ARCH_X86, UC_MODE_32)
        uc.mem_map(base, (image + 0xFFF) & ~0xFFF, UC_PROT_ALL)
        for i in range(nsec):
            vsize, va, rsize, raw = struct.unpack_from('<IIII', d, pe + 24 + opt + i * 40 + 8)
            uc.mem_write(base + va, d[raw:raw + min(rsize, vsize or rsize)])
        head = bytes(uc.mem_read(DECODER, len(KNOWN_HEAD)))
        if head != KNOWN_HEAD:
            raise ValueError('0x64DCA0 starts %s, not %s: not the PC speed.exe this tool knows' % (head.hex(), KNOWN_HEAD.hex()))
        uc.mem_map(self.STACK, 0x100000, UC_PROT_ALL)
        uc.mem_map(self.STOP, 0x1000, UC_PROT_ALL)
        self._srcsize = self._dstsize = 0

    def _ensure(self, at, size, have):
        if size <= have:
            return have
        from unicorn import UC_PROT_ALL
        if have:
            self.uc.mem_unmap(at, have)
        size = (size + 0xFFFF) & ~0xFFFF
        self.uc.mem_map(at, size, UC_PROT_ALL)
        return size

    def decompress(self, block):
        if block[:4] != b'HUFF' or block[4] != 1:
            raise ValueError('not a HUFF v1 block')
        out_size = struct.unpack_from('<I', block, 8)[0]
        # pass the bytes that follow too: the stream runs past the dword at +0xC (with zeros there instead the decoder
        # can run on and write past the output), so callers hand in the block with the rest of its file
        block = bytes(block[:0x40000]) + b'\0' * 64
        self._srcsize = self._ensure(self.SRC, len(block), self._srcsize)
        self._dstsize = self._ensure(self.DST, max(out_size * 2, 0x10000), self._dstsize)
        uc = self.uc
        uc.mem_write(self.SRC, block)
        eax, esp = self._regs
        sp = self.STACK + 0xFF000
        uc.mem_write(sp, struct.pack('<II', self.STOP, self.DST))   # return address, destination
        uc.reg_write(esp, sp)
        uc.reg_write(eax, self.SRC + 0x10)
        uc.emu_start(DECODER, self.STOP, count=200000000)
        return bytes(uc.mem_read(self.DST, out_size))


def blocks(data):
    """(offset, kind) of every HUFF v1 / JDLZ v2 block header in data"""
    import re
    for m in re.finditer(rb'HUFF\x01|JDLZ\x02', data):
        yield m.start(), m.group()[:4].decode()


def main():
    if len(sys.argv) < 3:
        print(__doc__)
        sys.exit(1)
    exe, path = sys.argv[1:3]
    out_dir = sys.argv[3] if len(sys.argv) > 3 else path + '.blocks'
    os.makedirs(out_dir, exist_ok=True)
    sys.path.insert(0, HERE)
    import jdlz
    data = open(path, 'rb').read()
    h = Huff(exe)
    ok = bad = 0
    for at, kind in blocks(data):
        try:
            raw = h.decompress(data[at:]) if kind == 'HUFF' else bytes(jdlz.decompress(data[at:at + 0x100000]))
        except Exception as e:   # a false match of the magic, or a damaged block
            print('%08X %s failed: %s' % (at, kind, e))
            bad += 1
            continue
        open(os.path.join(out_dir, '%08X.bin' % at), 'wb').write(raw)
        ok += 1
        print('%08X %s %6d B' % (at, kind, len(raw)))
    print('%d blocks decoded, %d failed -> %s' % (ok, bad, out_dir))


if __name__ == '__main__':
    main()
