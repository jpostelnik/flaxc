# 02 -- The Flax language in one page

Normative reference: spec section 4. This page is the intuition.

## Processes and channels

A design is a set of processes connected by channels. A process owns some
registers (`var`), runs an optional one-time init block, then its `loop`
body forever. Processes never share variables; they only communicate by
sending values over channels.

```
process Acc(in X: chan<u8>, out S: chan<u8>) {
  var a: u8 = 0;        // reset value 0
  var x: u8;
  loop {
    X ? x;              // receive into x (blocks until a sender is ready)
    a = a + x;
    S ! a;              // send a (blocks until the receiver takes it)
  }
}
```

A channel has no buffer. `C ! e` in one process and `C ? x` in another
complete at the same moment (a rendezvous). That is what a 4-phase
handshake implements in hardware. A `chan` with no type is dataless: it
carries only the synchronization (`C !;` / `C ?;`).

## Statements

| Statement | Meaning |
|---|---|
| `x = e;` | assign |
| `C ! e;` `C !;` | send value / sync |
| `C ? x;` `C ?;` | receive into x / receive and discard |
| `{ ... }` | sequence |
| `par { S1 S2 }` | run S1 and S2 concurrently, continue when both are done |
| `if (g) {..} elif (g) {..} else {..}` | conditional; guards are evaluated before any branch runs |
| `while (g) {..}`, `do {..} while (g);` | loops |
| `select { case C1 ? x: {..} case C2 ? y: {..} }` | wait for whichever channel has a sender first, receive, run that arm |
| `skip;` | nothing |

`par` branches may not write a variable another branch reads or writes, and
may not use the same channel (the compiler checks this: E014/E015).

`select` is the only non-deterministic construct. In hardware it is an
arbiter; in the interpreter it is a random choice. Everything else is
deterministic, so for programs without `select` the sequence of values on
every channel is independent of timing. That property is what makes the
interpreter-vs-simulation check exact.

## Types and widths

`uN` is an unsigned N-bit value, 1 <= N <= 64; `bool` is `u1`. Arithmetic is
modulo 2^W where W is the result width (the wider operand). Literals take
the width of the thing next to them; to widen a value, cast: `u9(a) + b`.
Bit access `a[i]`, slices `a[h:l]`, concatenation `{a, b}` (first operand
is the MSB), and casts `u4(x)`, `bool(x)` are available. Conditions must be
exactly 1 bit wide: write `x != 0`, not `x`.

## Top level

```
top Sys(in X: chan<u8>, out Y: chan<u8>) {
  chan<u8> mid;
  inst a = Stage(X, mid);
  inst b = Stage(mid, Y);
}
```

Ports of the top are the external channels. Every channel must have exactly
one sender and one receiver.

## Things the language refuses on purpose

- A loop body with no communication (E018): it would spin forever, burning
  static power with no observable effect.
- A variable read and written by the same `par` (E014): a register cannot
  be read while it is being rewritten in a delay-insensitive way.
- Probing a channel without receiving: not expressible. This keeps every
  deterministic program's behaviour timing-independent.
