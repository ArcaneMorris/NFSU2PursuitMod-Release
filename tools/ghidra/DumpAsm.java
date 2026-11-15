// Prints the disassembly of the functions at the given addresses (headless, on an analysed project). An address
// outside any function is disassembled in memory (not saved) straight through to its first RET (max 400 lines).
// usage: analyzeHeadless <projDir> <proj> -process <exe> -noanalysis -readOnly -scriptPath <this dir> -postScript DumpAsm.java <out.txt> <addr>...
//@category Export
import ghidra.app.cmd.disassemble.DisassembleCommand;
import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.Address;
import ghidra.program.model.listing.Function;
import ghidra.program.model.listing.Instruction;
import ghidra.program.model.listing.InstructionIterator;

import java.io.FileWriter;
import java.io.PrintWriter;

public class DumpAsm extends GhidraScript {
    @Override
    public void run() throws Exception {
        String[] args = getScriptArgs();
        try (PrintWriter w = new PrintWriter(new FileWriter(args[0]))) {
            for (int i = 1; i < args.length; ++i) {
                if (args[i].contains("-")) {   // start-end: linear disassembly of the range
                    String[] se = args[i].split("-");
                    Address p = toAddr(se[0]), end = toAddr(se[1]);
                    w.println("==== " + args[i] + " (range)");
                    while (p.compareTo(end) < 0) {
                        Instruction ins = getInstructionAt(p);
                        if (ins == null) {
                            new DisassembleCommand(p, null, false).applyTo(currentProgram, monitor);
                            ins = getInstructionAt(p);
                        }
                        if (ins == null) { w.println(p + "  ??"); p = p.next(); continue; }
                        w.println(ins.getAddress() + "  " + ins);
                        p = ins.getMaxAddress().next();
                    }
                    continue;
                }
                Address a = toAddr(args[i]);
                Function f = getFunctionContaining(a);
                if (f != null && f.getEntryPoint().equals(a)) {
                    w.println("==== " + args[i] + " " + f.getName() + " " + f.getBody());
                    InstructionIterator it = currentProgram.getListing().getInstructions(f.getBody(), true);
                    while (it.hasNext()) {
                        Instruction ins = it.next();
                        w.println(ins.getAddress() + "  " + ins);
                    }
                    continue;
                }
                w.println("==== " + args[i] + " (raw)");
                Address p = a;
                for (int n = 0; n < 400; ++n) {
                    Instruction ins = getInstructionAt(p);
                    if (ins == null) {
                        new DisassembleCommand(p, null, false).applyTo(currentProgram, monitor);
                        ins = getInstructionAt(p);
                    }
                    if (ins == null) { w.println(p + "  ??"); break; }
                    w.println(ins.getAddress() + "  " + ins);
                    if (ins.getMnemonicString().startsWith("RET")) break;
                    p = ins.getMaxAddress().next();
                }
            }
        }
    }
}
