# 07 -- Verification: interpreter, testbench, examples

Files: `interp.cpp`, `tbgen.cpp`, `al_cells_v.cpp`, `scripts/run_examples.sh`,
`examples/`. Spec: 16, 18.

## The idea

For a program without `select`, the sequence of values on every channel
does not depend on timing (spec D5). So the test for a compiled design is:
run the program in a plain software interpreter, run the gate-level netlist
in a simulator with random delays, and compare the output streams byte for
byte. If any gate delay could break the circuit, enough random runs will
show it as a mismatch, a deadlock, or a protocol violation.

## Reference interpreter (`--interp`)

Executes the analyzed AST directly with rendezvous channels and a
round-robin scheduler. Input vectors come from `<in-dir>/<Port>.in`, outputs
go to `<out-dir>/<Port>.out`, and `consumed.txt` records how many tokens each
input port accepted. It stops at quiescence (nothing can make progress,
which is the normal end: the loops are waiting for input) or at
`--max-steps`.

## Cell models (`al_cells.v`)

Behavioural models of the sixteen abstract cells. Each instance draws its own
propagation delay once, uniformly from `[flx_dmin, flx_dmax]`, from a seeded
PRNG, and uses transport delay so glitches propagate. The mutex breaks
simultaneous requests by the same PRNG. Running with `+flx_dmin=1
+flx_dmax=200` means some gates are 200x slower than others, with a
different assignment per seed.

## Testbench (`tb_<Top>.v`)

- A driver per input port reads tokens and performs 4-phase handshakes
  with random delays, raising and lowering each rail at its own random
  time.
- A receiver per output port acknowledges with random delays and logs
  values.
- Protocol monitors on every top port and internal channel check the five
  rules P1-P5 (no `(1,1)` codes, data stable until acknowledged, ack only
  on valid data, no new data before ack falls, ack falls only on neutral).
  A violation prints `FLX-PROTOCOL` and aborts.
- Termination: when no top-level wire has changed for `flx_quiet` time
  units, print `FLX-CONSUMED <port> <n>` per input and `FLX-DONE`.

## Examples (`examples/`)

| Example | What it shows |
|---|---|
| `count10` | a trigger produces 1..10: dataless receive, while loop |
| `handshake` | two processes exchanging request/response over internal channels |
| `buf` | the minimal process |
| `acc` | loop-carried state, self-referencing assignment |
| `gcd` | `par`, `while`, `if/else`, data-dependent iteration count |
| `merge2` | `select`: arbitration between two inputs; checked by multiset |
| `pipeline` | four processes, fan-out/fan-in with `par` |
| `multisite` | one channel sent at 3 sites and received at 2; init block; dataless trigger |
| `ifchain` | if/elif/elif/else: one-hot selector and a 4-way Case |
| `earlyout` | outputs that complete while a carry chain is still settling |

`scripts/run_cellmap_test.sh` (also a ctest) compiles three of these with
the sample cell map in `tests/tst.map` plus `--decompose`, so the C-element
and latch decompositions of spec 15.2 are simulated too.

Each directory holds `prog.flx` and one `<Port>.in` per input. Add a new
example by creating a directory with those files; `run_examples.sh` picks
it up. If outputs legitimately depend on arbitration order, add a
`check.sh` (see `merge2/`).

## Random programs (`scripts/fuzz.py`)

Generates random programs and compares simulation with the interpreter, for
`dr` at `-O1` and `-O0` and for `dims`. A third of them overwrite registers
right after an expression has read them and get many delay seeds, because
settling failures show up in only about 1% of runs or less. Run it after any
change to the optimizer or the netlist builder:

```bash
scripts/fuzz.py -n 200 --seed 1
```

## What this does not prove

- Real IGZO electrical behaviour (slow resistor-driven rising edges). The
  simulation uses ideal digital gates with random delays.
- Metastability in the mutex.
- The spec's remaining timing assumptions (section 13), notably TA4 for
  the `dr` style. Run the examples with `STYLES=dims` to exercise the
  strictly delay-insensitive datapath.
