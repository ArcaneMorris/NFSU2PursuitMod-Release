"""Dump Most Wanted's gameplay vault (GLOBAL/gameplay.lzc: JDLZ -> VPAK of 272 vaults) to JSON, with the field
definitions from GLOBAL/attributes.bin (the gameplay collections use its classes). NF23 research (2026-12-14): the
Blacklist bins race_bin_01..16 (BinIndex, MaxOpenWorldHeat = hash 0xe8c24416, RequiredBounty, RequiredRacesWon, ...),
each race's MaxHeatLevel / ForceHeatLevel, the Challenge Series races.

usage: python -I tools/dump_gameplay.py <MW folder> <out.json>
"""
import json
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import jdlz  # noqa: E402
from dump_vault import Vault, load_names  # noqa: E402
from vlt import hash32  # noqa: E402


def load(mw):
    """{vault name: {'class:collection': {'parent', 'values'}}} for every vault in MW's gameplay.lzc."""
    va = Vault(os.path.join(mw, 'GLOBAL', 'attributes.bin'))
    d = jdlz.decompress(open(os.path.join(mw, 'GLOBAL', 'gameplay.lzc'), 'rb').read())
    assert d[:4] == b'VPAK'
    count, ntOff, _ = struct.unpack_from('<3I', d, 4)
    names = load_names(d)
    names.update(va.names)
    out = {}
    for i in range(count):
        nameOff, binSize, vltSize, binOff, vltOff = struct.unpack_from('<5I', d, 16 + 20 * i)
        vname = d[ntOff + nameOff:d.index(b'\0', ntOff + nameOff)].decode('latin1')
        v = Vault.__new__(Vault)
        v.d, v.binSize, v.vltSize, v.binOff, v.vltOff, v.names = d, binSize, vltSize, binOff, vltOff, names
        v.chunks = {}
        off = vltOff
        while off < vltOff + vltSize:
            tag, size = d[off:off + 4][::-1].decode(), struct.unpack_from('<I', d, off + 4)[0]
            v.chunks[tag] = (off, size)
            if not size:
                break
            off += size
        o, s = v.chunks['PtrN']
        v.fix = {}
        for j in range((s - 8) // 12):
            fo, ty, ix, dst = struct.unpack_from('<IHHI', d, o + 8 + 12 * j)
            v.fix[fo] = (ty, ix, dst)
        o, _ = v.chunks['ExpN']
        n = struct.unpack_from('<I', d, o + 8)[0]
        v.exports = [struct.unpack_from('<5I', d, o + 12 + 20 * j) for j in range(n)]
        v.classes, v.collections = dict(va.classes), {}
        for key, typ, _, _, eoff in v.exports:
            if typ == hash32('Attrib::ClassLoadData'):
                v.classes[key] = v._class(eoff)
        for key, typ, _, _, eoff in v.exports:
            if typ == hash32('Attrib::CollectionLoadData'):
                c = v._collection(eoff)
                out.setdefault(vname, {})[v.name(c['class']) + ':' + c['name']] = dict(
                    parent=v.name(c['parent']) if c['parent'] else None, values=v.values(c))
    return out


def bins(out):
    """Blacklist bins 1..16: {bin: values of gpcore race_bin_NN}."""
    g = out.get('gpcore', {})
    res = {}
    for b in range(1, 17):
        c = g.get('gameplay:race_bin_%02d' % b)
        if c:
            v = dict(c['values'])
            # the class field is named by hash only (0xe8c24416 = hash32("MaxOpenWorldHeat"), NF23 2026-12-14)
            if '0x%08x' % hash32('MaxOpenWorldHeat') in v:
                v['MaxOpenWorldHeat'] = v.pop('0x%08x' % hash32('MaxOpenWorldHeat'))
            res[b] = v
    return res


def main():
    mw, out_path = sys.argv[1], sys.argv[2]
    out = load(mw)
    count = len(out)
    json.dump(out, open(out_path, 'w'), indent=1, default=str)
    print('vaults', count)
    for b, v in bins(out).items():
        if True:
            print('race_bin_%02d MaxOpenWorldHeat %s RequiredBounty %s RequiredRacesWon %s' % (
                b, v.get('MaxOpenWorldHeat', '-'), v.get('RequiredBounty', '-'),
                v.get('RequiredRacesWon', '-')))


if __name__ == '__main__':
    main()
