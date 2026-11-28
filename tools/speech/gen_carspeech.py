"""Generates src/mw_carspeech.h: the player car's MW speech words for P9's car description lines (EAXCop::VehicleReport
0x718150, EAXDispatch::VehicleDescription 0x7179B0).

- Car type (pvehicle VerbalType, nfsmw COPSPEECH.hpp Type_car_type): U2 car types that are MW cars take MW's own
  VerbalType from MW's GLOBAL/attributes.bin. U2 adaptation: a U2 model MW lacks takes the word of its make where MW has
  one (from the MW collection of that make, else the Type_car_type enum value: Nissan / Opel have no MW car). Makes
  without a MW word take the word MW gives its own cars of makes without a word (monaro, punto: 0x10000000, the
  "sports car" clip, sample 27 of banks 566-568 / 564 sample 88); MW's "sedan" (0x8000000) is on no MW car.
- Colour (SoundAI::GetCustomized 0x7012E0: the base paint part's SPEECHCOLOUR through ColourHashToSoundColourMap
  0x902028): U2 paint parts have no SPEECHCOLOUR. U2 adaptation: each U2 paint part takes the SPEECHCOLOUR of the MW base
  paint (CarPartID 0x4C) nearest in RGB among those with the same paint material (attribute 0x6BA02C05, shared by both
  games), else the same paint type (0xEBB03E66), else all of them.

usage: python -I tools/speech/gen_carspeech.py
"""
import os
import struct
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
import jdlz  # noqa: E402
from dump_vault import Vault  # noqa: E402

GAMES = os.path.dirname(ROOT)
MW_ATTRIB = os.path.join(GAMES, 'Need For Speed Most Wanted Black Edition', 'GLOBAL', 'attributes.bin')
MW_GLOBALB = os.path.join(GAMES, 'Need For Speed Most Wanted Black Edition', 'GLOBAL', 'GlobalB.lzc')
U2_GLOBALB = os.path.join(GAMES, 'Need for Speed - Underground 2', 'GLOBAL', 'GlobalB.lzc')
OUT = os.path.join(ROOT, 'src', 'mw_carspeech.h')

# U2 car type (CarTypeInfo name) -> MW pvehicle collection of the same model
SAME_MODEL = [('A3', 'a3'), ('TT', 'tt'), ('IS300', 'is300'), ('ECLIPSE', 'eclipsegt'), ('LANCEREVO8', 'lancerevo8'),
              ('IMPREZAWRX', 'imprezawrx'), ('RX7', 'rx7'), ('RX8', 'rx8'), ('SUPRA', 'supra'), ('GTO', 'gto'),
              ('MUSTANGGT', 'mustanggt'), ('GOLF', 'gti')]
# U2 car type -> its make's word: (MW collection with that word, or None and the enum value)
SAME_MAKE = [('350Z', 'Nissan', None), ('240SX', 'Nissan', None), ('SKYLINE', 'Nissan', None), ('SENTRA', 'Nissan', None),
             ('MIATA', 'Mazda', 'rx7'), ('LANCER', 'Mitsubishi', 'lancerevo8'), ('3000GT', 'Mitsubishi', 'lancerevo8'),
             ('IMPREZA', 'Subaru', 'imprezawrx'), ('CORSA', 'Opel', None), ('ESCALADE', 'Cadillac', 'cts')]
# U2 car types whose make has no MW word -> MW's word for its own such cars (MW collection monaro, also punto)
NO_MAKE_WORD = ['PEUGOT', 'PEUGOT106', 'FOCUS', 'COROLLA', 'CELICA', 'CIVIC', 'RSX', 'TIBURON', 'G35', 'HUMMER', 'NAVIGATOR']
ENUM = {'Nissan': 32768, 'Opel': 67108864}   # nfsmw EAXSound/SND_GEN/COPSPEECH.hpp Type_car_type
COLOURS = ['RED', 'BLACK', 'WHITE', 'BLUE', 'GREEN', 'ORANGE', 'SILVER', 'GOLD', 'PURPLE', 'BROWN', 'YELLOW', 'PINK', 'BEIGE']


def bhash(s):   # bStringHash (U2 0x43DB50, MW 0x460BF0)
    h = 0xFFFFFFFF
    for c in s.encode():
        h = (h * 33 + c) & 0xFFFFFFFF
    return h


def verbal_type(vault, name):
    for (ck, kk), c in vault.collections.items():
        if vault.name(ck) == 'pvehicle' and c['name'] == name:
            return struct.unpack('<I', bytes.fromhex(vault.values(c)['VerbalType']))[0]
    raise KeyError(name)


def parts(lzc):
    """Car part pack (chunk 0x80034602): [(key dword, part id, name, {attribute hash: value})]."""
    d = jdlz.decompress(open(lzc, 'rb').read())
    o = 0
    while o < len(d) - 8:
        t, s = struct.unpack_from('<II', d, o)
        if t == 0x80034602:
            break
        o += 8 + s
    else:
        raise ValueError('no car part pack in ' + lzc)
    ch, p, end = {}, o + 8, o + 8 + s
    while p < end:
        t, sz = struct.unpack_from('<II', d, p)
        ch[t] = (p + 8, sz)
        p += 8 + sz
    so, ss = ch[0x34606]
    strings = d[so:so + ss]
    ao, asz = ch[0x34605]
    attrs = [struct.unpack_from('<II', d, ao + 8 * i) for i in range(asz // 8)]
    to = ch[0x3460C][0]
    po, ps = ch[0x34604]
    out = []
    for i in range(ps // 14):
        key, pid, _, _, _, no, at, _ = struct.unpack_from('<IBBBBHHH', d, po + 14 * i)
        if at == 0xFFFF:
            continue
        k = struct.unpack_from('<H', d, to + 2 * at)[0]
        kv = dict(attrs[j] for j in struct.unpack_from('<%dH' % k, d, to + 2 * at + 2) if j < len(attrs))
        name = strings[no * 4:strings.find(b'\0', no * 4)].decode('latin1') if no * 4 < len(strings) else '?'
        out.append((key, pid, name, kv))
    return out


def main():
    R, G, B, SC, MAT, TYPE = bhash('RED'), bhash('GREEN'), bhash('BLUE'), bhash('SPEECHCOLOUR'), 0x6BA02C05, 0xEBB03E66
    colour_of = {bhash(c): (c, 1 << i) for i, c in enumerate(COLOURS)}
    mw = [(n, kv) for _, pid, n, kv in parts(MW_GLOBALB) if pid == 0x4C and colour_of.get(kv.get(SC)) and R in kv]
    u2 = [(key, n, kv) for key, pid, n, kv in parts(U2_GLOBALB) if pid == 48 and R in kv]
    rows = []
    for key, n, kv in u2:
        rgb = (kv[R], kv.get(G, 0), kv.get(B, 0))
        for rule, cands in (('material', [m for m in mw if m[1].get(MAT) == kv.get(MAT)]),
                            ('type', [m for m in mw if m[1].get(TYPE) == kv.get(TYPE)]), ('all', mw)):
            if cands:
                break
        best = min(cands, key=lambda m: sum((a - b) ** 2 for a, b in zip(rgb, (m[1][R], m[1].get(G, 0), m[1].get(B, 0)))))
        cname, word = colour_of[best[1][SC]]
        rows.append((key, word, '%s %02X%02X%02X -> MW %s %02X%02X%02X %s (%s)' % (
            n, *rgb, best[0], best[1][R], best[1].get(G, 0), best[1].get(B, 0), cname, rule)))
    vault = Vault(MW_ATTRIB)
    types = [(u2n, verbal_type(vault, col), 'MW ' + col) for u2n, col in SAME_MODEL]
    types += [(u2n, verbal_type(vault, col) if col else ENUM[make], '%s (%s)' % (make, ('MW ' + col) if col else 'enum'))
              for u2n, make, col in SAME_MAKE]
    types += [(u2n, verbal_type(vault, 'monaro'), 'no MW make word (MW monaro / punto: sports car)') for u2n in NO_MAKE_WORD]
    with open(OUT, 'w', newline='\n') as f:
        f.write('// Generated by tools/speech/gen_carspeech.py from MW GLOBAL/attributes.bin, MW and U2 GLOBAL/GlobalB.lzc.\n')
        f.write('// P9 car description words (VehicleReport 0x718150 / DispVehDescrip 0x7179B0); rules in the generator.\n')
        f.write('#pragma once\n#include <stdint.h>\n\nnamespace mwcarspeech {\n\n')
        f.write('struct CarType { const char* u2Type; uint32_t verbalType; };   // pvehicle VerbalType (Type_car_type)\n')
        f.write('const CarType kCarTypes[] = {\n')
        for u2n, w, src in types:
            f.write('    {"%s", 0x%X},   // %s\n' % (u2n, w, src))
        f.write('};\n\n// U2 paint part (CarPart +0 key) -> Type_car_color (Red 1 .. Beige 0x1000)\n')
        f.write('struct Paint { uint32_t part; uint32_t colour; };\nconst Paint kPaints[] = {\n')
        for key, word, c in rows:
            f.write('    {0x%08X, 0x%X},   // %s\n' % (key, word, c))
        f.write('};\n\n}  // namespace mwcarspeech\n')
    print('%d car types, %d U2 paints (%d MW labelled base paints) -> %s' % (len(types), len(rows), len(mw), OUT))


if __name__ == '__main__':
    main()
