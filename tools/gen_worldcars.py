# P7: builds src/worldcars_sites.h, the redirect table for U2's AI world car array (world +0x1C, 25 dwords) moved to
# world +0x1600 (the world's allocation, push 0x1600 at 0x60A715, grows by the new array).
#   python gen_worldcars.py
# Sites come from worldcars.py's scan. Each site's instruction is re-encoded with the new displacement (disp8 0x1C ->
# disp32 0x1600; "add reg, 0x1C" -> "add reg, 0x1600") and followed in a stub by the instructions it displaces (at least
# 5 bytes for the jmp), relative branches re-encoded as rel32. A site whose displaced bytes hold another branch target
# is refused (listed). 0x5F0D20 (the array's builder) is replaced as a whole in carpool.cpp, so its sites are left out.
import os, struct, sys
import capstone
from capstone import x86

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import worldcars as wc

NEW = 0x1600
OLD = 0x1C
SKIP_FUNCS = {0x5F0D20}
MANUAL_IMMS = [(0x44AC5F, 0x44AC10, "mov dword ptr [esp + 0x1c], 0x1c; later [that + world] at 0x44AC74")]


def all_targets():
    t = set()
    for s, e in wc.funcs():
        for ins in wc.insns(s, e):
            if ins.group(capstone.CS_GRP_JUMP) or ins.id == x86.X86_INS_CALL:
                if ins.operands and ins.operands[0].type == x86.X86_OP_IMM:
                    t.add(ins.operands[0].imm)
    return t


def rewrite(ins):
    b = bytearray(ins.bytes)
    if ins.id == x86.X86_INS_ADD:   # 83 /0 ib -> 81 /0 id
        assert b[0] == 0x83 and len(b) == 3 and b[2] == OLD, ins.bytes.hex()
        return bytes([0x81, b[1]]) + struct.pack("<I", NEW)
    assert ins.disp_size == 1 and b[ins.disp_offset] == OLD, (hex(ins.address), ins.bytes.hex())
    m = ins.modrm_offset
    assert (b[m] >> 6) == 1, hex(ins.address)
    b[m] = (b[m] & 0x3F) | 0x80
    return bytes(b[:ins.disp_offset]) + struct.pack("<I", NEW) + bytes(b[ins.disp_offset + 1:])


def main():
    sites, callees = [], set()
    for s, e in wc.funcs():
        wc.scan(s, e, False, sites, callees)
    done = set()
    starts = set(wc.starts)
    while True:
        new = [c for c in callees if c not in done and c in starts]
        if not new:
            break
        for c in new:
            done.add(c)
            i = wc.starts.index(c)
            e = wc.starts[i + 1] if i + 1 < len(wc.starts) else wc.tva + len(wc.code)
            wc.scan(c, e, True, sites, callees)
    bysite = {}
    for f, ins, how in sites:
        if f in SKIP_FUNCS:
            continue
        bysite.setdefault(ins.address, (f, ins, how))
    targets = all_targets()
    out, refused = [], []
    addrs = sorted(bysite)
    for a in addrs:
        f, ins, how = bysite[a]
        off = a - wc.tva
        region = list(wc.md.disasm(wc.code[off:off + 64], a))
        take, n = [], 0
        for r in region:
            take.append(r)
            n += r.size
            if n >= 5:
                break
        inner = [t for t in targets if a < t < a + n]
        clash = [b for b in addrs if a < b < a + n]
        start = a
        if inner or clash:
            # the site's end is a branch target (a loop head): take the instructions before it instead
            fi = wc.starts.index(f)
            fe = wc.starts[fi + 1] if fi + 1 < len(wc.starts) else wc.tva + len(wc.code)
            body = wc.insns(f, fe)
            k = next((j for j, r in enumerate(body) if r.address == a), None)
            take, n = [ins], ins.size
            while k is not None and n < 5 and k > 0:
                k -= 1
                take.insert(0, body[k])
                n += body[k].size
            start = take[0].address
            inner = [t for t in targets if start < t < a + ins.size]
            clash = [b for b in addrs if start <= b < a + ins.size and b != a]
            bad = []   # branches before the site are re-encoded like any other
            if n < 5 or inner or clash or bad:
                refused.append((a, f, ins, inner, clash))
                continue
            off = start - wc.tva
        stub = bytearray()
        fix = []   # (offset of a rel32 in the stub, absolute target, region offset of a live rel32 or -1)
        roff = 0
        for r in take:
            if r.address == a:
                stub += rewrite(r)
                roff += r.size
                continue
            rb = bytes(r.bytes)
            if r.id == x86.X86_INS_CALL and rb[0] == 0xE8:
                stub += b"\xE8\0\0\0\0"; fix.append((len(stub) - 4, r.operands[0].imm, roff + 1))
            elif r.id == x86.X86_INS_JMP and rb[0] in (0xE9, 0xEB):
                stub += b"\xE9\0\0\0\0"; fix.append((len(stub) - 4, r.operands[0].imm, -1))
            elif r.group(capstone.CS_GRP_JUMP) and rb[0] in range(0x70, 0x80):
                stub += bytes([0x0F, 0x80 + (rb[0] - 0x70)]) + b"\0\0\0\0"; fix.append((len(stub) - 4, r.operands[0].imm, -1))
            elif r.group(capstone.CS_GRP_JUMP) and rb[0] == 0x0F and 0x80 <= rb[1] < 0x90:
                stub += rb[:2] + b"\0\0\0\0"; fix.append((len(stub) - 4, r.operands[0].imm, -1))
            elif rb[0] in (0xE0, 0xE1, 0xE2, 0xE3):   # loop / jecxz: rel8 only
                raise SystemExit(f"unhandled branch {r.address:08X} {r.mnemonic} {r.op_str}")
            else:
                # position-independent (no eip-relative forms in 32-bit code)
                stub += rb
            roff += r.size
        out.append((start, f, how, bytes(wc.code[off:off + n]), bytes(stub), fix,
                    "; ".join(f"{r.mnemonic} {r.op_str}" for r in take)))
    imm_at = {}
    for f, mv, acc in wc.IMMS:
        at = mv.address + mv.imm_offset if mv.id == x86.X86_INS_MOV else mv.address + mv.disp_offset
        assert struct.unpack_from("<I", wc.code, at - wc.tva)[0] == OLD, hex(mv.address)
        imm_at[at] = (f, mv)
    # found by the -worldguard hidden test, not by the scan: the 0x1C kept in a stack local
    for at, f, txt in MANUAL_IMMS:
        assert struct.unpack_from("<I", wc.code, at - wc.tva)[0] == OLD, hex(at)
        imm_at[at] = (f, type("I", (), {"address": at, "mnemonic": txt, "op_str": "(hidden test)"}))
    path = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "src", "worldcars_sites.h")
    with open(path, "w", newline="\n") as fo:
        fo.write("// Generated by tools/gen_worldcars.py from SPEED2.EXE v1.2. Do not edit.\n#pragma once\n\n")
        fo.write("// P7: every instruction that addresses the AI world's car array at world +0x1C (25 dwords), redirected to\n")
        fo.write(f"// world +0x{NEW:X}. orig = the bytes replaced by the jmp (checked first), stub = the site re-encoded plus the\n")
        fo.write("// instructions it displaces; fix = rel32s in the stub: absolute target, or the region offset of a live call rel32\n")
        fo.write("// (another hook may have moved it).\n")
        fo.write("namespace worldcars {\n")
        fo.write(f"constexpr DWORD kNewOffset = 0x{NEW:X};\n")
        fo.write("struct Fix { BYTE at; DWORD target; signed char live; };\n")
        fo.write("struct Site { DWORD addr; DWORD func; BYTE len; BYTE orig[16]; BYTE stubLen; BYTE stub[40]; BYTE nfix; Fix fix[3]; };\n")
        fo.write(f"inline const Site kSites[{len(out)}] = {{\n")
        for a, f, how, orig, stub, fix, txt in out:
            ob = ", ".join(f"0x{x:02X}" for x in orig)
            sb = ", ".join(f"0x{x:02X}" for x in stub)
            fx = ", ".join(f"{{{o}, 0x{t:08X}, {l}}}" for o, t, l in fix) or "{0, 0, -1}"
            fo.write(f"    // {txt}  [{how}]\n")
            fo.write(f"    {{0x{a:08X}, 0x{f:08X}, {len(orig)}, {{{ob}}}, {len(stub)}, {{{sb}}}, {len(fix)}, {{{fx}}}}},\n")
        fo.write("};\n")
        fo.write("// the 0x1C held in a register and added to the world (mov reg, 0x1C / lea reg, [idx*4 + 0x1C]): the dword, in place\n")
        fo.write(f"inline const DWORD kImms[{len(imm_at)}] = {{\n")
        for at in sorted(imm_at):
            f, mv = imm_at[at]
            fo.write(f"    0x{at:08X},   // {mv.address:08X} {mv.mnemonic} {mv.op_str} (fn {f:08X})\n")
        fo.write("};\n}  // namespace worldcars\n")
    print(f"{len(out)} sites, {len(imm_at)} in-place immediates written to {os.path.normpath(path)}")
    for a, f, ins, inner, clash in refused:
        print(f"REFUSED {a:08X} (fn {f:08X}) {ins.mnemonic} {ins.op_str}: targets {[hex(t) for t in inner]} sites {[hex(c) for c in clash]}")


if __name__ == "__main__":
    main()
