"""U2 free-roam road network: TRACKS/ROUTESL4RA/RoutesFreeRoam.bin (chunk 0x34121 = route banks,
each a 0x8C header + 0x38-byte nodes; same layout the game keeps in memory)."""
import struct
import sys


def read_banks(path):
    d = open(path, 'rb').read()
    cid, sz = struct.unpack_from('<II', d, 0)
    assert cid == 0x34121
    p, end, banks = 8, 8 + sz, []
    while p + 0x8C <= end:
        bank_id = struct.unpack_from('<H', d, p + 0x0A)[0]
        n = struct.unpack_from('<H', d, p + 0x34)[0]
        name = d[p + 0x10:p + 0x30].split(b'\0')[0].decode('latin1')
        nodes = [d[p + 0x8C + 0x38 * k:p + 0x8C + 0x38 * (k + 1)] for k in range(n)]
        banks.append({'at': p, 'id': bank_id, 'name': name, 'n': n, 'hdr': d[p:p + 0x8C], 'nodes': nodes})
        p += 0x8C + 0x38 * n
    return banks, d


if __name__ == '__main__':
    banks, d = read_banks(sys.argv[1])
    print(len(banks), 'banks,', sum(b['n'] for b in banks), 'nodes; ids', [b['id'] for b in banks[:12]], 'names', sorted(set(b['name'] for b in banks))[:10])
    b = banks[0]
    print('bank0 id', b['id'], 'n', b['n'], 'hdr', b['hdr'][:0x40].hex(' '))
    for k in range(6):
        e = b['nodes'][k]
        print(k, ['%.1f' % v for v in struct.unpack_from('<3f', e)], ' '.join('%04x' % w for w in struct.unpack_from('<22H', e, 0x0C)))
