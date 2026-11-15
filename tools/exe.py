# Small helper over SPEED2.EXE (v1.2) for mapping patch sites.
#   python exe.py refs 0x883DBC [0x883DC0 ...]   every instruction mentioning the address (as imm or disp)
#   python exe.py dis 0x5DEBFA [count]            disassemble from an address
#   python exe.py fn 0x410750                     disassemble a function up to the first ret+int3 padding
# Set EXE=<path> to read another exe (e.g. MW's speed.exe).
import os, struct, sys
import capstone, pefile

EXE = os.environ.get("EXE", os.path.join(os.path.expanduser("~"), "Downloads", "AbandonWare games",
                                         "Need for Speed - Underground 2", "SPEED2.EXE"))
pe = pefile.PE(EXE, fast_load=True)
base = pe.OPTIONAL_HEADER.ImageBase
text = next(s for s in pe.sections if s.Name.rstrip(b"\0") == b".text")
code = text.get_data()
tva = base + text.VirtualAddress
md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)


def dis(addr, count=30):
    off = addr - tva
    for i, ins in enumerate(md.disasm(code[off:off + count * 15], addr)):
        if i >= count:
            break
        print(f"{ins.address:08X}  {ins.bytes.hex():<20} {ins.mnemonic} {ins.op_str}")


def fn(addr, limit=600):
    off = addr - tva
    for ins in md.disasm(code[off:off + limit * 15], addr):
        print(f"{ins.address:08X}  {ins.bytes.hex():<20} {ins.mnemonic} {ins.op_str}")
        if ins.mnemonic == "ret" and code[ins.address + ins.size - tva] in (0xCC, 0x90):
            break


def refs(values):
    pats = {struct.pack("<I", v): v for v in values}
    hits = set()
    for p in pats:
        i = code.find(p)
        while i >= 0:
            hits.add(i)
            i = code.find(p, i + 1)
    for h in sorted(hits):
        # decode from a few bytes back so the operand is inside one instruction
        for back in range(1, 8):
            start = h - back
            ins = next(md.disasm(code[start:start + 16], tva + start), None)
            if ins and start + ins.size >= h + 4 and start < h:
                print(f"{ins.address:08X}  {ins.bytes.hex():<20} {ins.mnemonic} {ins.op_str}")
                break


if __name__ == "__main__":
    cmd, args = sys.argv[1], [int(a, 0) for a in sys.argv[2:]]
    if cmd == "refs":
        refs(args)
    elif cmd == "dis":
        dis(*args)
    elif cmd == "fn":
        fn(*args)
