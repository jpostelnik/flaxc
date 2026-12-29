# flaxc -- asynchronous HLS for FlexIC

`flaxc` compiles a small process-and-channel language (Flax) into a
clockless, gate-level Verilog netlist. The output is quasi delay-insensitive
(QDI): it is correct for any gate delays, which is the point on FlexIC, where
delay varies with process, voltage, temperature, bending and aging.

The authoritative design document is `../spec/spec.md`. This README is the
"how to use" guide. `docs/` explains how each stage works.

## Build

Requirements: a C++17 compiler, CMake >= 3.16 (or plain `make`), and for
simulation Icarus Verilog (`iverilog`, `vvp`). Graphviz (`dot`) is optional,
for diagrams.

```bash
cmake -S . -B build && cmake --build build -j
```

or, without CMake:

```bash
make
```

Either way the compiler is `build/flaxc`.

## Run the validation examples

```bash
scripts/run_examples.sh
```

This builds the compiler, then for every directory in `examples/`:

1. compiles `prog.flx` to Verilog, a testbench and diagrams;
2. runs the reference interpreter on the `*.in` vectors;
3. simulates the netlist with random per-gate delays (3 seeds x 3 delay
   ranges by default, up to a 200x spread);
4. checks that every output stream and token count matches the
   interpreter, and that no handshake protocol rule was violated;
5. renders the diagrams to SVG.

It prints one PASS/FAIL line per run and exits non-zero on any failure.
`scripts/run_cellmap_test.sh` additionally checks the cell-mapping and
decomposition path. `ctest --test-dir build` runs the unit tests, the
examples and the cell-map test together.
Options: `SEEDS="1 2 3 4 5"`, `DELAYS="10,10 1,1000"`, `STYLES="dr dims"`, or
example names as arguments (`scripts/run_examples.sh gcd merge2`).

Outputs land in `examples/<name>/out/<style>/`:

| File | What |
|---|---|
| `<Top>.v` | the generated netlist (structural Verilog over 16 abstract cells) |
| `al_cells.v` | simulation models of those cells, with random delays |
| `tb_<Top>.v` | testbench: drivers, receivers, protocol monitors |
| `<Top>.stats.json` | cell counts per module |
| `<Top>.system.svg` | block diagram: instances and channels |
| `<Top>.<Process>.svg` | flowchart of one process |
| `ref/*.out` | interpreter outputs (the reference) |
| `sim_s<seed>_d<min>_<max>/*.out` | simulation outputs per run |

## Write your own design

```
process Counter(in Go: chan, out N: chan<u4>) {
  var i: u4;
  loop {
    Go ?;                 // wait for a trigger (dataless receive)
    i = 0;
    while (i < 10) {
      i = i + 1;
      N ! i;              // send i; blocks until the receiver takes it
    }
  }
}

top Count10(in Go: chan, out N: chan<u4>) {
  inst c = Counter(Go, N);
}
```

A design is a set of `process` definitions wired together in one `top`.
Processes talk only through channels; a send `C ! e` and a receive `C ? x`
complete together (rendezvous). Statements: `x = e;`, `C ! e;`, `C ? x;`,
`par { ... }`, `if / elif / else`, `while`, `do ... while`, and `select` for
waiting on several input channels at once. Types are `uN` (1..64 bits) and
`bool`. Full rules: spec section 4.

Compile and inspect:

```bash
build/flaxc mydesign.flx -o out --emit-tb --emit-dot
build/flaxc mydesign.flx --dump=core        # the intermediate form
build/flaxc mydesign.flx --dump=aig         # gate counts per expression
build/flaxc mydesign.flx --interp --in-dir vectors --out-dir ref
```

Test vectors: one file per top input port, `<Port>.in`, one token per line
(hex without prefix, or `-` for a dataless channel). Outputs appear as
`<Port>.out` in the same format.

Simulate by hand:

```bash
iverilog -g2012 -o sim.vvp out/al_cells.v out/MyTop.v out/tb_MyTop.v
vvp -n sim.vvp +flx_in=vectors +flx_out=simout +flx_seed=7 +flx_dmin=1 +flx_dmax=200
```

Plusargs: `flx_seed` picks the random delay assignment; `flx_dmin` /
`flx_dmax` give the per-gate delay range; `flx_quiet` and `flx_timeout` tune
termination (spec 16.2). The run prints `FLX-DONE` on success, and
`FLX-PROTOCOL: <chan> <rule>` on a handshake violation.

## Options

```
-o <dir>                 output directory
--top <name>             choose the top when a file has several
--eval-style dr|dims     datapath style: dr (default, smaller) or dims
                         (strictly delay-insensitive, 3-4x the area)
-O0 | -O1                Core IR optimization level (default -O1;
                         docs/04-lowering.md)
--emit-tb                also write the testbench
--emit-dot               also write Graphviz diagrams
--cellmap <file>         map abstract cells to a real library (docs/09-cellmap.md)
--decompose              build C-elements and latches from simple gates
--dump=ast|core|aig|netlist
--interp                 run the reference interpreter instead of compiling
```

Exit codes: 0 ok, 1 user error (diagnostics printed), 2 internal error.

## Editor support

`editors/vscode/` is a VS Code extension (grammar + problem matcher) and
`editors/vim/` provides Vim/Neovim syntax, filetype detection and a
`:make` compiler plugin. Both use `flaxc --lint <file>`, which checks a
file (parse, analyze, lower) and prints diagnostics without writing any
output. See the README in each directory for installation.

## Troubleshooting

- **macOS: `ld: ... tbd ... unknown architecture`** when linking anything.
  The Command Line Tools SDK is newer than the linker. Point the build at
  an older SDK that is still installed, for example:

  ```bash
  export SDKROOT=/Library/Developer/CommandLineTools/SDKs/MacOSX26.5.sdk
  ```

  The Makefile, CMakeLists.txt and `scripts/run_examples.sh` all run
  `scripts/find_sdk.sh`, which picks a working SDK automatically; set
  `SDKROOT` yourself only if that fails.
- **`iverilog` errors mentioning `string` methods**: Icarus 11+ with
  `-g2012` is required (`brew install icarus-verilog`).
- **A run ends in `FLX-TIMEOUT`**: the design is deadlocked or the input
  vectors never let it quiesce. Compare with `--interp`, which prints which
  statement each instance is blocked on.

## Layout

```
src/        compiler sources, one file per stage (see docs/01-overview.md)
docs/       how each stage works
examples/   validation designs with input vectors
scripts/    run_examples.sh, fuzz.py (random programs), area_report.py,
            perf_report.sh
tests/      unit tests (ctest)
```

## Reliability notes

- The control templates were validated by random-delay simulation before
  the compiler was written (spec Appendix D, 600 runs, 0 failures).
- The netlist checker (single driver, no floating nets, every loop through
  a state cell) runs on every compile.
- Every example run is an end-to-end equivalence check: interpreter vs
  gate-level simulation with randomized delays and protocol monitors.
- Remaining timing assumptions are listed in spec section 13. The `dr`
  datapath has one (TA4); `dims` has none beyond isochronic forks.
