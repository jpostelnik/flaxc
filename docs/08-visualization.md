# 08 -- Visualization

File: `dot.cpp`. Enabled with `--emit-dot`. `run_examples.sh` renders the
results to SVG when Graphviz is installed.

Two views are produced per design:

## System view: `<Top>.system.dot`

One box per process instance (labelled with the instance and process
names), one arrow per channel from sender to receiver, labelled with the
channel name and width (`req : u8`, `go : sync`). Environment ports appear
as plain nodes. This is the block diagram: it shows who talks to whom.

## Process view: `<Top>.<Process>.dot`

A flowchart of the process's Core IR, which is also exactly the control
circuit's structure:

- START (circle) -> init block (if any) -> LOOP (double circle) -> body,
  with an edge from the end of the body back to LOOP.
- Actions are boxes: `A ? x`, `B ! x + 1`, `x = a + b`.
- `Seq` is a vertical chain.
- `Par` is a fork point fanning out to the branches and a join point
  collecting them.
- `Case` (from `if`) is a diamond labelled with the selector; edges are
  labelled `1`/`0` or `bit 0`..`bit n-1`; branches rejoin at a merge point.
- `WhileC` is a diamond with edge `1` into the body, the body's end
  returning to the diamond, and edge `0` leaving the loop.

Because every box corresponds to one handshake component in the netlist,
the diagram doubles as a map of the control hardware: count the boxes and
you have counted the sequencer elements.

## Rendering

```bash
dot -Tsvg out/MyTop.system.dot -o system.svg
dot -Tpng out/MyTop.Gcd.dot -o gcd.png
```

Without Graphviz, the `.dot` files are plain text and can be pasted into
any online Graphviz viewer.
