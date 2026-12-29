# 01 -- Overview: the pipeline and the source files

`flaxc` is a straight pipeline. Each stage is one pair of files in `src/`
and one section of the spec. Stages only communicate through the data
structures in the headers, so each can be read on its own.

```
 prog.flx
   |  lexer.cpp        spec 4.1   text -> tokens
   |  parser.cpp       spec 4.2   tokens -> AST (ast.h)
   |  sema.cpp         spec 4.3-4.9  names, widths, rules; annotates the AST
   |  consteval.cpp    spec 4.4   constant folding helper used by sema
   v
 analyzed AST ----------------------------> interp.cpp  (reference run)
   |  lower.cpp        spec 5     AST -> Core IR (core_ir.h); E018 check
   |  core_ir.cpp      spec 5.5   Core IR dump (normative text format)
   v
 Core IR -------------------------------- > dot.cpp     (diagrams)
   |  opt.cpp          spec 5.6   Core IR optimizer (-O1)
   |  aig.cpp          spec 6     each expression -> AND-inverter graph
   |  railmap.cpp      spec 8.3   AIG -> dual-rail AND / XOR / MUX gates
   |  build_netlist.cpp spec 7-12 Core IR + AIGs -> abstract-cell netlist
   |  netlist.cpp      spec 17.5  data structure + static checker
   |  cellmap.cpp      spec 15    optional mapping / decomposition
   v
 netlist
   |  verilog.cpp      spec 14    structural Verilog + stats JSON
   |  al_cells_v.cpp   spec 14.3  simulation models of the 16 abstract cells
   |  tbgen.cpp        spec 16.2  testbench with protocol monitors
   v
 <Top>.v  al_cells.v  tb_<Top>.v  <Top>.stats.json  *.dot
```

`main.cpp` wires the stages together and implements the command line
(spec 17.3). `diag.cpp` is the diagnostics sink used by every stage.

## Reading order

1. `docs/02-language.md` -- what a Flax program means.
2. `docs/03-frontend.md` -- lexer, parser, semantic analysis.
3. `docs/04-lowering.md` -- Core IR and the rewrite rules.
4. `docs/05-datapath.md` -- AIGs, dual-rail evaluation, registers.
5. `docs/06-control.md` -- handshake control templates, select arbitration,
   module assembly.
6. `docs/07-verification.md` -- interpreter, testbench, examples runner.
7. `docs/08-visualization.md` -- the diagrams.
8. `docs/09-cellmap.md` -- targeting a real cell library.

## Design principles that shape every stage

- **Correct for any delays.** The datapath is dual-rail with completion
  detection; control uses C-elements and full 4-phase handshakes. The only
  timing assumptions are the local ones in spec section 13.
- **Deterministic output.** Construction order is fixed (spec 12.1), names
  are counters, no timestamps. The same input always yields byte-identical
  files, so outputs can be diffed and golden-tested.
- **Checkable at every stage.** `--dump=core` is a normative text format;
  `--interp` gives the reference behaviour; the testbench monitors the
  protocol; the netlist checker runs on every compile.
- **Small language on purpose.** Only what a FlexIC design needs. Each
  omitted feature (signed types, arrays, procedures) is listed in spec 19.
