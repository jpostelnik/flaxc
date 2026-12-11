# 05 -- Datapath: AIGs, dual-rail logic, registers

Files: `aig.cpp`, the datapath half of `build_netlist.cpp`. Spec: 6, 7, 8.

## Signals

Every data bit travels on two wires, `t` and `f`:

| t | f | meaning |
|---|---|---|
| 0 | 0 | neutral ("no value yet") |
| 1 | 0 | valid 1 |
| 0 | 1 | valid 0 |
| 1 | 1 | never happens (the testbench monitor flags it) |

A value is "valid" when every bit is valid and "neutral" when every bit is
neutral. A receiver can therefore tell, from the data wires alone, when a
value has fully arrived. This is the completion detection that replaces a
clock.

## Expressions: AND-inverter graphs (`aig.cpp`)

Each assignment and each data send is an "expression site". Its expression
is translated into an AIG: a graph of 2-input AND nodes where edges may be
complemented. Adders are ripple-carry, multipliers shift-and-add, compares
go through a subtractor's carry. Structural hashing merges identical nodes;
constants and `x & ~x` are simplified away. Nothing is shared between sites,
because two sites never evaluate at the same time and sharing would need
extra control.

## From AIG to gates (`dr` and `dims`)

Each AIG node becomes a pair of rails. Complement edges cost nothing: they
just swap `t` and `f`. An AND node with inputs x, y becomes:

- `dr` (default): `n.t = AND2(x.t, y.t)`, `n.f = OR2(x.f, y.f)`.
  Two gates. Not strictly delay-insensitive: an internal gate can switch
  without any output noticing (an "orphan"), so its reset is not observed.
  Spec TA4 states the assumption: orphans settle before the same site is
  used again, which is at least a full handshake later.
- `dims`: four C-elements detect each of the four input combinations,
  then `n.t = p11`, `n.f = OR(p00, p01, p10)`. Every transition is
  acknowledged. 5 gates and much larger C-elements; use when robustness
  matters more than area.

A site is activated by a request `r`. Read ports gate the register
outputs with `r` (`in_t = AND2(r, q)`, `in_f = AND2(r, qn)`), so when `r`
is low all inputs are neutral and, by monotonicity, all outputs are neutral.
When `r` rises the inputs become valid, the logic evaluates, and the outputs
become valid in whatever time the gates take.

## Registers and write ports

Each variable bit is a set/reset latch (`AL_SRL`). A write port drives
`S = d.t`, `R = d.f`. Completion of a write is detected per bit by
`wc = (d.t AND q) OR (d.f AND qn)` -- the latch now holds the value being
written -- and combined over all bits with a tree of C-elements. That
`done` signal rises only after every bit is stored and falls only after the
data has returned to neutral. Several write ports to one variable are
OR-merged; this is safe because the control guarantees they are never
active together (full handshake per statement, spec D3).

## Constants

A constant output bit has rails `(r, 0)` for 1 or `(0, r)` for 0: it goes
valid with the activation request and neutral when it drops, exactly like a
computed bit. Constant-0 nets are not built; the builder simplifies gates
with a constant-0 input (spec 8.7) and only instantiates a tie-low cell
when a 0 must reach a port.
