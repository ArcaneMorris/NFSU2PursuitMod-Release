"""Reader for Need for Speed: Most Wanted (2005) attribute vaults (GLOBAL/attributes.bin, VPAK).

Layout as found in the file:
  VPAK header -> one entry "db": a data blob ("db.bin": StrE strings + raw data) and an index
  ("db.vlt": DepN, StrN, DatN, ExpN, PtrN chunks).
Names are hashed with Attrib::StringHash32 (Bob Jenkins lookup2, initval 0xABCDEF00).
"""
import struct

M = 0xFFFFFFFF


def _mix(a, b, c):
    a = (a - b - c) & M; a ^= c >> 13
    b = (b - c - a) & M; b ^= (a << 8) & M
    c = (c - a - b) & M; c ^= b >> 13
    a = (a - b - c) & M; a ^= c >> 12
    b = (b - c - a) & M; b ^= (a << 16) & M
    c = (c - a - b) & M; c ^= b >> 5
    a = (a - b - c) & M; a ^= c >> 3
    b = (b - c - a) & M; b ^= (a << 10) & M
    c = (c - a - b) & M; c ^= b >> 15
    return a, b, c


def hash32(s, init=0xABCDEF00):
    k = s.encode('latin1') if isinstance(s, str) else bytes(s)
    a = b = 0x9E3779B9
    c = init
    i, rem = 0, len(k)
    while rem >= 12:
        a = (a + struct.unpack_from('<I', k, i)[0]) & M
        b = (b + struct.unpack_from('<I', k, i + 4)[0]) & M
        c = (c + struct.unpack_from('<I', k, i + 8)[0]) & M
        a, b, c = _mix(a, b, c)
        i += 12
        rem -= 12
    c = (c + len(k)) & M
    t = k[i:]
    for j in range(rem):  # same as the reference fall-through switch
        if j < 4:
            a = (a + (t[j] << (8 * j))) & M
        elif j < 8:
            b = (b + (t[j] << (8 * (j - 4)))) & M
        else:
            c = (c + (t[j] << (8 * (j - 7)))) & M
    a, b, c = _mix(a, b, c)
    return c
