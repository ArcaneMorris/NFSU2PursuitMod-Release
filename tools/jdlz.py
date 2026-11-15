"""EA JDLZ decompressor (port of GlobalLib/Utils/JDLZ.cs)."""
import struct


def decompress(block):
    if block[:4] != b'JDLZ' or block[4] != 2:
        raise ValueError('not JDLZ')
    out = bytearray(struct.unpack_from('<I', block, 8)[0])
    r, w, f1, f2 = 0x10, 0, 1, 1
    n = len(out)
    while r < len(block) and w < n:
        if f1 == 1:
            f1 = block[r] | 0x100; r += 1
        if f2 == 1:
            f2 = block[r] | 0x100; r += 1
        if f1 & 1:
            if f2 & 1:
                length = (block[r + 1] | ((block[r] & 0xF0) << 4)) + 3
                off = (block[r] & 0x0F) + 1
            else:
                off = (block[r + 1] | ((block[r] & 0xE0) << 3)) + 17
                length = (block[r] & 0x1F) + 3
            r += 2
            for i in range(length):
                out[w + i] = out[w + i - off]
            w += length
            f2 >>= 1
        else:
            out[w] = block[r]; r += 1; w += 1
        f1 >>= 1
    return bytes(out)


def compress(data, hash_size=0x2000, max_depth=16):
    """EA JDLZ compressor (port of GlobalLib/Utils/JDLZ.cs Compress)."""
    MIN = 3
    n = len(data)
    out = bytearray(b'JDLZ\x02\x10\x00\x00') + struct.pack('<I', n) + b'\0\0\0\0'
    hash_pos = [0] * hash_size
    chain = [0] * max(n, 1)
    inp = 0
    remaining = n
    f1bit = f2bit = 1
    f1 = f2 = 0
    f1pos = len(out); out.append(0)
    f2pos = len(out); out.append(0)
    f1bit <<= 1
    out.append(data[inp]); inp += 1; remaining -= 1
    while remaining > 0:
        best_len, best_dist = MIN - 1, 0
        if remaining >= MIN:
            h = (-0x1A1 * (data[inp] ^ ((data[inp + 1] ^ (data[inp + 2] << 4)) << 4))) & (hash_size - 1)
            mpos = hash_pos[h]
            hash_pos[h] = inp
            chain[inp] = mpos
            prev = inp
            for _ in range(max_depth):
                dist = inp - mpos
                if dist > 2064 or mpos >= prev:
                    break
                limit = 4098 if dist <= 16 else 34
                maxlen = min(remaining, limit)
                if best_len >= maxlen:
                    break
                l = 0
                while l < maxlen and data[inp + l] == data[mpos + l]:
                    l += 1
                if l > best_len:
                    best_len, best_dist = l, dist
                prev = mpos
                mpos = chain[mpos]
        if best_len >= MIN:
            f1 |= f1bit
            inp += best_len
            remaining -= best_len
            best_len -= MIN
            if best_dist < 17:
                f2 |= f2bit
                out.append(((best_dist - 1) | ((best_len >> 4) & 0xF0)) & 0xFF)
                out.append(best_len & 0xFF)
            else:
                best_dist -= 17
                out.append((best_len | ((best_dist >> 3) & 0xE0)) & 0xFF)
                out.append(best_dist & 0xFF)
            f2bit = (f2bit << 1) & 0xFF
        else:
            out.append(data[inp]); inp += 1; remaining -= 1
        f1bit = (f1bit << 1) & 0xFF
        if f1bit == 0:
            out[f1pos] = f1; f1 = 0; f1pos = len(out); out.append(0); f1bit = 1
        if f2bit == 0:
            out[f2pos] = f2; f2 = 0; f2pos = len(out); out.append(0); f2bit = 1
    # Keep a flag byte even when no token uses it: U2's decoder reads the next flag byte as soon as
    # the previous one runs out, and stops only when its byte counter hits exactly 0.
    out[f2pos] = f2
    out[f1pos] = f1
    struct.pack_into('<I', out, 12, len(out))
    return bytes(out)
