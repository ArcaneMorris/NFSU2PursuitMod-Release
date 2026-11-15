// Decompiles the functions at the given addresses (creating them in memory if Ghidra hadn't), 300 s timeout each.
// usage: analyzeHeadless <projDir> <proj> -process <exe> -noanalysis -readOnly -scriptPath <this dir> -postScript DecompOne.java <out.c> <addr>...
//@category Export
import ghidra.app.cmd.function.CreateFunctionCmd;
import ghidra.app.decompiler.DecompInterface;
import ghidra.app.decompiler.DecompileResults;
import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.Address;
import ghidra.program.model.listing.Function;

import java.io.FileWriter;
import java.io.PrintWriter;

public class DecompOne extends GhidraScript {
    @Override
    public void run() throws Exception {
        String[] args = getScriptArgs();
        DecompInterface di = new DecompInterface();
        di.openProgram(currentProgram);
        try (PrintWriter w = new PrintWriter(new FileWriter(args[0]))) {
            for (int i = 1; i < args.length; ++i) {
                Address a = toAddr(args[i]);
                Function f = getFunctionAt(a);
                if (f == null) {
                    disassemble(a);
                    new CreateFunctionCmd(a).applyTo(currentProgram, monitor);
                    f = getFunctionAt(a);
                }
                w.println("// ==== " + args[i] + (f != null ? " " + f.getName() + " " + f.getBody() : " (no function)"));
                if (f == null) continue;
                DecompileResults r = di.decompileFunction(f, 300, monitor);
                w.println(r != null && r.decompileCompleted() ? r.getDecompiledFunction().getC() : "// decompile failed: " + (r != null ? r.getErrorMessage() : "?"));
            }
        }
        di.dispose();
    }
}
