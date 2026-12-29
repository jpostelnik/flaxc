# 05 -- Datapath: AIGs, dual-rail logic, registers

Files: `aig.cpp`, `railmap.cpp`, the datapath half of `build_netlist.cpp`. Spec: 6, 7, 8.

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
constants and `x & ~x` are simplified away. Different expressions share
nothing, because that would need extra control; identical statements do
(see "Shared sites").

## From AIG to gates (`dr` and `dims`)

`railmap.cpp` covers the AIG with three gate shapes. An XOR would take three
AND nodes and a full adder nine; as XOR and MUX gates an adder bit is two
XORs and one MUX (the carry: "if a and b differ, the carry passes through,
else it is a"). Complement edges cost nothing: they swap `t` and `f`.

In `dr` (default), with x the operand that settles last:

| Gate | `n.t` | `n.f` | cells |
|---|---|---|---|
| AND | `x.t y.t` | `x.f + x.t y.f` | NAND2, AOI21 |
| XOR | `x.t y.f + x.f y.t` | `x.t y.t + x.f y.f` | 2 AOI22 |
| MUX (x ? y : z) | `x.t y.t + x.f z.t` | `x.t y.f + x.f z.f` | 2 AOI22 |

FlexIC gates invert, so a gate with active-high inputs has active-low
outputs and the other way round (AND then becomes NOR2 and AOI22). Levels
alternate, and an inverter is needed only where a signal is wanted in the
polarity it does not have. A small search picks each gate's polarity to
avoid inverters; it uses fixed seeds, so the netlist is reproducible.

`dims` uses AND and XOR only, with one C-element per operand combination
(`n.t = p11`, `n.f = p00 + p01 + p10` for AND). Every transition is
acknowledged. The C-elements make it 3-4x larger; use it when robustness
matters more than area.

### Why the `dr` gates do not glitch

A `dr` gate can answer before all its operands have arrived: `0 AND y` is 0
whatever y is. The late operand still arrives, possibly after the outputs
have reset. With the plain gates `x.t y.t` and `x.f + y.f` (used before),
a late `y.f` then pulses the output a second time, and the receiver sees a
token that was never sent. `examples/earlyout` failed that way in about one
random-delay run in three.

In the table above, every product term includes the operand it depends on:
`y.f` counts only together with `x.t`. For given operand values at most one
term can fire, and a late operand that did not matter cannot fire any. What
remains is spec assumption TA4: a gate still settling (an "orphan") must be
done before the same site is used again, at least a full handshake later.

## Reading registers

A site is activated by a request `r`. Read ports gate the register outputs
with `r`: `NAND2(r, q)` / `NAND2(r, qn)` in `dr` (active-low rails), `AND2`
in `dims`. While `r` is low all inputs, and so all outputs, are neutral.

In `dr`, one operand that is gated is enough to keep a gate neutral, so the
other one may be `q`/`qn` directly, with no read port. That operand then
changes as soon as the next statement writes the register, while the gate
may still be resetting. The gate's result can flip, which would matter if
it decides an AND or selects a MUX further on. `RailGate::steady` marks the
gates that can reach such a place; they keep all their read ports.

## Registers and write ports

Each variable bit is a latch with active-low inputs (`AL_SRN`, two
cross-coupled NANDs). Several write sites of one variable are merged by
alternating NOR/NAND gates. This is safe because the control guarantees
they are never active together (full handshake per statement, spec D3).

Completion is computed once per variable, on the merged `SN`/`RN`. Per bit
it is one AOI22, `wc = ~(SN q + RN qn)`: 0 when idle, 1 once the addressed
side of the latch has switched. A tree of C-elements over all bits gives
the variable's `done`, which rises only after every bit is stored and falls
only after the data has returned to neutral.

A variable written from one place uses `done` directly as that action's
acknowledge. Otherwise each site claims it with one C-element,
`C2(P.r, done)`, so only the active site sees the acknowledge.

## Shared sites

Identical statements (same target, same expression) share one circuit,
started by the OR of their requests; each use takes its own acknowledge
through a C-element. They never run at the same time (spec 8.5).

A shared receive needs one more thing. Its gates stay open until the channel
data is gone, so nothing else shows that the OR of the requests has fallen.
The acknowledge therefore waits for that OR as well (`AL_C3`); without it the
gates could still be open when the next token arrives, and swallow it.

## Constants

A constant output bit has rails `(r, 0)` for 1 or `(0, r)` for 0: it goes
valid with the activation request and neutral when it drops, exactly like a
computed bit. Constant-0 nets are not built; the builder simplifies gates
with a constant-0 input (spec 8.7) and only instantiates a tie-low cell
when a 0 must reach a port.
