# P7: finds every SPEED2.EXE (v1.2) instruction that addresses the AI world's car array (world +0x1C, 25 dwords;
# world = [0x890080], built by 0x5F0D20), so the array can move.
#   python worldcars.py            list the sites (function, address, instruction, how the base was found)
# Method: per function (Ghidra's function starts in ghidra/u2_speed2_decomp.c), a linear register track: a register holds
# the world after "mov reg, [0x890080]" or a copy of such a register, and ecx holds it at the entry of functions called
# with "mov ecx, [0x890080]" (or a copy) just before the call. A site is a memory operand on such a register with a
# displacement in 0x1C..0x7F (the array), or any lea of it, or "add reg, 0x1C" on it (pointer walks). Also listed:
# offset registers (mov reg, 0x1C / lea reg, [idx*4 + 0x1C] then [reg + world]: IMMS) and reads through pointers at
# world + K (0x609CE0's racer loops). The -worldguard hidden test (carpool.cpp) found one more by fault: 0x44AC5F, the
# 0x1C kept in a stack local (gen_worldcars.py MANUAL_IMMS).
import os, re, struct, sys
import capstone, pefile
from capstone import x86

HERE = os.path.dirname(os.path.abspath(__file__))
EXE = os.environ.get("EXE", os.path.join(os.path.expanduser("~"), "Downloads", "AbandonWare games",
                                         "Need for Speed - Underground 2", "SPEED2.EXE"))
WORLD = 0x890080
pe = pefile.PE(EXE, fast_load=True)
base = pe.OPTIONAL_HEADER.ImageBase
text = next(s for s in pe.sections if s.Name.rstrip(b"\0") == b".text")
code = text.get_data()
tva = base + text.VirtualAddress
md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
md.detail = True

starts = sorted({int(m.group(1), 16) for m in re.finditer(r"^// ==== ([0-9a-f]{8}) ",
                 open(os.path.join(HERE, "ghidra", "u2_speed2_decomp.c"), encoding="utf-8", errors="replace").read(), re.M)})

IMMS = []   # (function, mov reg-imm instruction, the access) for offset registers
REG32 = {x86.X86_REG_EAX, x86.X86_REG_EBX, x86.X86_REG_ECX, x86.X86_REG_EDX, x86.X86_REG_ESI, x86.X86_REG_EDI, x86.X86_REG_EBP}


def funcs():
    for i, s in enumerate(starts):
        e = starts[i + 1] if i + 1 < len(starts) else tva + len(code)
        if s < tva or e > tva + len(code) or e - s > 0x20000:
            continue
        yield s, e


def insns(s, e):
    off = s - tva
    return list(md.disasm(code[off:e - tva], s))


def is_world_load(ins):
    # mov reg, dword ptr [0x890080]
    if ins.id != x86.X86_INS_MOV or len(ins.operands) != 2:
        return None
    d, src = ins.operands
    if d.type == x86.X86_OP_REG and src.type == x86.X86_OP_MEM and src.mem.base == 0 and src.mem.index == 0 \
            and (src.mem.disp & 0xFFFFFFFF) == WORLD:
        return d.reg
    return None


def written_regs(ins):
    try:
        _, w = ins.regs_access()
    except Exception:
        return set()
    out = set()
    for r in w:
        out.add(full(r))
    return out


def full(r):
    m = {x86.X86_REG_AX: x86.X86_REG_EAX, x86.X86_REG_AL: x86.X86_REG_EAX, x86.X86_REG_AH: x86.X86_REG_EAX,
         x86.X86_REG_BX: x86.X86_REG_EBX, x86.X86_REG_BL: x86.X86_REG_EBX, x86.X86_REG_BH: x86.X86_REG_EBX,
         x86.X86_REG_CX: x86.X86_REG_ECX, x86.X86_REG_CL: x86.X86_REG_ECX, x86.X86_REG_CH: x86.X86_REG_ECX,
         x86.X86_REG_DX: x86.X86_REG_EDX, x86.X86_REG_DL: x86.X86_REG_EDX, x86.X86_REG_DH: x86.X86_REG_EDX,
         x86.X86_REG_SI: x86.X86_REG_ESI, x86.X86_REG_DI: x86.X86_REG_EDI, x86.X86_REG_BP: x86.X86_REG_EBP}
    return m.get(r, r)


def scan(s, e, this_world, sites, callees, offs=None):
    offs = offs if offs is not None else []
    imms = IMMS
    world = {x86.X86_REG_ECX} if this_world else set()
    derived = {}
    immregs = {}
    for ins in insns(s, e):
        # alignment fillers (lea reg, [reg] / [reg + 0]) change nothing
        if ins.id == x86.X86_INS_LEA and ins.operands[1].mem.index == 0 and ins.operands[1].mem.disp == 0 \
                and ins.operands[1].mem.base == ins.operands[0].reg:
            continue
        # memory operands on a world register
        for op in ins.operands:
            if op.type != x86.X86_OP_MEM:
                continue
            if op.mem.base in world or (op.mem.index in world and op.mem.scale == 1 and op.mem.base == 0):
                disp = op.mem.disp
                if 0x1C <= disp < 0x80 or (ins.id == x86.X86_INS_LEA and 0x1C <= disp < 0x80):
                    sites.append((s, ins, "this" if this_world else "load"))
        # add reg, imm on a world register: a pointer walk over the array (0x432876, 0x475613)
        if ins.id == x86.X86_INS_ADD and len(ins.operands) == 2 and ins.operands[0].type == x86.X86_OP_REG \
                and ins.operands[0].reg in world and ins.operands[1].type == x86.X86_OP_IMM \
                and 0x1C <= ins.operands[1].imm < 0x80:
            sites.append((s, ins, "add"))
        # lea reg, [world + idx*4] (no displacement): the element's address minus 0x1C, read later at +0x1C
        if ins.id == x86.X86_INS_LEA and ins.operands[1].mem.base in world and ins.operands[1].mem.index != 0 \
                and ins.operands[1].mem.disp == 0:
            sites.append((s, ins, "derived?"))
        # an offset register (mov reg, 0x1C; add reg, 4 ...) added to the world in the address: 0x5EF0B7
        for op in ins.operands:
            if op.type == x86.X86_OP_MEM and op.mem.scale == 1 and op.mem.disp == 0 and \
                    ((op.mem.base in world and op.mem.index in immregs) or (op.mem.index in world and op.mem.base in immregs)):
                other = op.mem.index if op.mem.base in world else op.mem.base
                imms.append((s, immregs[other], ins))
        if ins.id == x86.X86_INS_MOV and len(ins.operands) == 2 and ins.operands[0].type == x86.X86_OP_REG \
                and ins.operands[1].type == x86.X86_OP_IMM and 0x1C <= ins.operands[1].imm < 0x80:
            immregs[ins.operands[0].reg] = ins
        elif ins.id == x86.X86_INS_LEA and ins.operands[1].mem.base == 0 and 0x1C <= ins.operands[1].mem.disp < 0x80:
            immregs[ins.operands[0].reg] = ins   # lea reg, [idx*4 + 0x1C]
        elif ins.id in (x86.X86_INS_ADD, x86.X86_INS_INC) and ins.operands[0].type == x86.X86_OP_REG \
                and ins.operands[0].reg in immregs:
            pass
        elif ins.id == x86.X86_INS_CALL:
            for r in (x86.X86_REG_EAX, x86.X86_REG_ECX, x86.X86_REG_EDX):
                immregs.pop(r, None)
        else:
            for r in written_regs(ins):
                immregs.pop(r, None)
        if ins.id == x86.X86_INS_ADD and len(ins.operands) == 2 and ins.operands[0].type == x86.X86_OP_REG \
                and ins.operands[1].type == x86.X86_OP_REG and ((ins.operands[0].reg in immregs and ins.operands[1].reg in world)
                                                                or (ins.operands[0].reg in world and ins.operands[1].reg in immregs)):
            other = ins.operands[0].reg if ins.operands[0].reg in immregs else ins.operands[1].reg
            imms.append((s, immregs[other], ins))
        # pointers at world + K (lea reg, [world (+ idx*s) + K], K past the array): a read at K + disp in the array
        for op in ins.operands:
            if op.type == x86.X86_OP_MEM and op.mem.base in derived and ins.id != x86.X86_INS_LEA \
                    and 0x1C <= derived[op.mem.base] + op.mem.disp < 0x80:
                offs.append((s, ins, derived[op.mem.base]))
        if ins.id == x86.X86_INS_CALL and x86.X86_REG_ECX in world and ins.operands[0].type == x86.X86_OP_IMM:
            callees.add(ins.operands[0].imm)
        if ins.id == x86.X86_INS_LEA and ins.operands[1].mem.base in world and ins.operands[1].mem.disp >= 0x80:
            derived[ins.operands[0].reg] = ins.operands[1].mem.disp
            continue
        if ins.id in (x86.X86_INS_ADD, x86.X86_INS_INC, x86.X86_INS_SUB) and ins.operands[0].type == x86.X86_OP_REG \
                and ins.operands[0].reg in derived:
            continue   # a pointer walk keeps its base
        if ins.id == x86.X86_INS_CALL:
            for r in (x86.X86_REG_EAX, x86.X86_REG_ECX, x86.X86_REG_EDX):
                derived.pop(r, None)
        else:
            for r in written_regs(ins):
                derived.pop(r, None)
        # register flow
        wl = is_world_load(ins)
        if ins.id == x86.X86_INS_MOV and len(ins.operands) == 2 and ins.operands[0].type == x86.X86_OP_REG \
                and ins.operands[1].type == x86.X86_OP_REG:
            dst, src = ins.operands[0].reg, ins.operands[1].reg
            if src in world:
                world.add(dst)
            else:
                world.discard(dst)
            continue
        if ins.id == x86.X86_INS_CALL:
            world -= {x86.X86_REG_EAX, x86.X86_REG_ECX, x86.X86_REG_EDX}
            continue
        for r in written_regs(ins):
            world.discard(r)
        if wl is not None:
            world.add(wl)


def main():
    sites, callees, offs = [], set(), []
    fl = list(funcs())
    for s, e in fl:
        scan(s, e, False, sites, callees, offs)
    done = set()
    while True:
        new = [c for c in callees if c not in done and c in set(starts)]
        if not new:
            break
        for c in new:
            done.add(c)
            i = starts.index(c)
            e = starts[i + 1] if i + 1 < len(starts) else tva + len(code)
            scan(c, e, True, sites, callees, offs)
    for s, mv, acc in sorted(IMMS, key=lambda t: t[1].address):
        print(f"{s:08X} {mv.address:08X}  {mv.bytes.hex():<22} {mv.mnemonic} {mv.op_str}   [imm, used at {acc.address:08X} {acc.mnemonic} {acc.op_str}]")
    for s, ins, k in sorted(offs, key=lambda t: t[1].address):
        print(f"{s:08X} {ins.address:08X}  {ins.bytes.hex():<22} {ins.mnemonic} {ins.op_str}   [world+0x{k:X}]")
    seen = set()
    for s, ins, how in sorted(sites, key=lambda t: t[1].address):
        if ins.address in seen:
            continue
        seen.add(ins.address)
        print(f"{s:08X} {ins.address:08X}  {ins.bytes.hex():<22} {ins.mnemonic} {ins.op_str}   [{how}]")
    print(f"# {len(seen)} sites; world-method callees: " + " ".join(f"{c:08X}" for c in sorted(done)), file=sys.stderr)


if __name__ == "__main__":
    main()
