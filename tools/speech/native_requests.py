"""Export MW speech request callsites from the local decompile and original PE.

Read-only research tool. No transcript matching or inferred bank/clip mappings.
Usage: native_requests.py <speed.exe> <mw_speed_decomp.c> <output.json>
"""
import argparse
import hashlib
import json
from pathlib import Path
import re
import struct


class PE:
    def __init__(self, data):
        self.data = data
        pe = struct.unpack_from('<I', data, 0x3c)[0]
        if data[:2] != b'MZ' or data[pe:pe + 4] != b'PE\0\0':
            raise ValueError('Expected original MW PE executable')
        count, opt = (struct.unpack_from('<H', data, pe + x)[0] for x in (6, 20))
        self.base = struct.unpack_from('<I', data, pe + 52)[0]
        self.sections = [struct.unpack_from('<IIII', data, pe + 24 + opt + i * 40 + 8)
                         for i in range(count)]

    def offset(self, address, size=1):
        rva = address - self.base
        for _, start, length, raw in self.sections:
            if start <= rva and rva + size <= start + length:
                return raw + rva - start
        raise ValueError('Address not backed by file: %08X' % address)

    def u32(self, address):
        return struct.unpack_from('<I', self.data, self.offset(address, 4))[0]

    def string(self, address):
        off = self.offset(address)
        end = self.data.find(b'\0', off, off + 256)
        if end < 0:
            raise ValueError('Unterminated native string')
        return self.data[off:end].decode('ascii')


def catalogue(executable, decompile):
    pe = PE(executable)
    requests = []
    # A symbolic pointer is not itself the string. Resolve the original PE dword.
    pattern = re.compile(r'FUN_00713b20\((.*?)\);', re.S)
    for function in re.split(r'(?=// ==== )', decompile):
        header = re.match(r'// ==== ([0-9a-f]{8})', function)
        if not header:
            continue
        for call in pattern.finditer(function):
            args = ' '.join(call.group(1).split())
            symbol = re.search(r'&PTR_s_(\w+)_([0-9a-f]{8})', args)
            if not symbol:
                continue
            address = int(symbol[2], 16)
            name = pe.string(pe.u32(address))
            size = args.split(',', 1)[0]
            requests.append(dict(function='0x' + header[1],
                                 sequence=name, symbol_pointer='0x%08x' % address,
                                 parameter_bytes=int(size, 0), native_arguments=args))
    if not any(r['function'] == '0x00717560' and
               r['sequence'] == 'AnytimeEvents_Disp911Report' and
               r['parameter_bytes'] == 32 for r in requests):
        raise ValueError('Native 911 anchor mismatch; wrong executable/decompile?')
    return dict(exe_sha256=hashlib.sha256(executable).hexdigest(),
                decompile_sha256=hashlib.sha256(decompile.encode('latin1')).hexdigest(),
                scope='Native request callsites only; no bank mapping or trigger parity claim',
                requests=requests)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('exe', type=Path)
    parser.add_argument('decompile', type=Path)
    parser.add_argument('output', type=Path)
    args = parser.parse_args()
    result = catalogue(args.exe.read_bytes(), args.decompile.read_bytes().decode('latin1'))
    args.output.write_text(json.dumps(result, indent=2) + '\n', encoding='utf-8')
    print('%d native requests; 911 anchor verified; no bank mapping claimed' % len(result['requests']))


if __name__ == '__main__':
    main()
