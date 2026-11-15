// Lists every analysed instruction whose text contains each given substring (case-insensitive), with its function.
// usage: analyzeHeadless <projDir> <proj> -process <exe> -noanalysis -readOnly -scriptPath <this dir> -postScript FindOperand.java <out.txt> <text>...
//@category Search
import ghidra.app.script.GhidraScript;
import ghidra.program.model.listing.Function;
import ghidra.program.model.listing.Instruction;
import ghidra.program.model.listing.InstructionIterator;

import java.io.FileWriter;
import java.io.PrintWriter;

public class FindOperand extends GhidraScript {
    @Override
    public void run() throws Exception {
        String[] args = getScriptArgs();
        try (PrintWriter w = new PrintWriter(new FileWriter(args[0]))) {
            InstructionIterator it = currentProgram.getListing().getInstructions(true);
            while (it.hasNext()) {
                Instruction ins = it.next();
                String s = ins.toString().toLowerCase();
                for (int i = 1; i < args.length; ++i) {
                    if (!s.contains(args[i].toLowerCase())) continue;
                    Function f = getFunctionContaining(ins.getAddress());
                    w.println(ins.getAddress() + "  " + ins + "  in " + (f == null ? "?" : f.getEntryPoint()));
                    break;
                }
            }
        }
    }
}
