# 06 -- Control: handshake templates, select, module assembly

Files: the control half of `build_netlist.cpp`, `netlist.cpp`. Spec: 9-12.

## Activation ports

Every Core IR node becomes a component with one activation port: a request
`P.r` coming from its parent and an acknowledge `P.a` going back. The
protocol is 4-phase: `P.r` rises, the component does its work, `P.a` rises,
`P.r` falls, the component resets, `P.a` falls. A component only starts
when it is told to and only reports done when it really is. Delays never
matter.

## Templates

- **Seq**: a chain of sequencer elements (one C-element plus three gates
  each). Element k starts child k, waits for the child's full handshake,
  then passes the token to element k+1. The last child needs no element:
  nothing in the Seq waits for it, so its acknowledge is the Seq's.
- **Par**: fan the request out; join the acknowledges with a C-element
  tree.
- **Case**: AND the request with the selector register's bits so only the
  chosen branch sees it; OR the acknowledges.
- **WhileC**: a latch issues one body handshake per iteration while the
  condition register is 1; when it is 0 and the body is idle, acknowledge.
- **Actions**: Assign activates an expression site and a write port; Send
  activates a site whose outputs are the channel rails and waits for the
  channel acknowledge; Recv gates the incoming rails with its request
  into a write port, and the write's completion is the channel
  acknowledge. The gate is an asymmetric C-element (`AL_AC2`): it rises
  when request and rail are up and falls when the rail falls.
- **LOOP / START**: `B.r = NOR(B.a, rst)` restarts the body whenever the
  previous iteration has fully reset. With an init block, a latch
  remembers that the init handshake finished.

## The ordering rule (spec 9.0)

Three of the templates feed a signal and its own inverse into one gate.
If the C-element is faster than the inverter, the gate glitches. The fix
is to derive the later signal from the earlier one (`INV(INV(a))`), so the
order is forced. These inverter pairs are deliberate; a mapper must not
remove them. Random-delay simulation found all three hazards before the
compiler existed (spec Appendix D).

## Select: arbitration

A `select` over channels C1..Cn builds a tree of two-input arbitrated
merges. Each merge holds a mutex (`AL_MUTEX2`): a hardware element that
grants exactly one of two requests even if they arrive at the same instant.
The granted input's rails pass through to the output, tagged with which
input won. The grant is held until the output handshake completes, so
handshakes on the merged channel never overlap. The process then receives
the merged bundle like any data channel and does a one-hot `Case` on the
tag bits. The mutex is the one cell in the library that needs analog care
(metastability filtering), so `select` is the construct to avoid if the
target library has no proven mutex.

## Module assembly and naming

One Verilog module per process (`flx_<Name>`), ports named `<C>_t`,
`<C>_f`, `<C>_a` for data channels and `<C>_r`, `<C>_a` for dataless ones,
plus `rst`. Internal nets are `n<N>`, cells `u<N>`, numbered in a fixed
construction order (registers, validity detectors and arbiters, start/loop,
control tree in pre-order, expression sites, register cells, channel
merges). Cells that cannot reach an output are then removed, which leaves
gaps in the numbering. The top module
contains only wires (`ch_<c>_*`) and instances (`i_<name>`).

## The checker (`netlist.cpp`)

Runs on every compile: each net has exactly one driver, every cell input
is connected, and every cycle passes through a state cell (C-element,
latch or mutex). A combinational loop is an internal error, never a
silent oscillator.
