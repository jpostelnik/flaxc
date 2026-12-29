# 04 -- Lowering to Core IR

Files: `lower.cpp`, `core_ir.cpp`, `core_ir.h`. Spec: section 5.

## What Core IR is

A small tree with eight node kinds:

```
Skip | Assign(var, expr) | Send(chan, expr?) | Recv(chan, var?)
Seq(children) | Par(children) | Case(selector, mode, children) | WhileC(cond, child)
```

Every expression is fully typed (explicit widths, explicit `zext`/`trunc`).
The point of this form is that each node maps one-to-one onto a hardware
template in `build_netlist.cpp`: a Seq becomes a chain of sequencers, a
Case becomes a request demultiplexer, and so on. Nothing in Core IR
requires evaluating an expression to decide control flow at
elaboration time; every decision is a register the hardware reads.

## The rewrites (rules L1-L9)

- **Blocks** flatten into `Seq`; `par` becomes `Par`.
- **`x = e` where e reads x** becomes two steps through a temp
  `_tN`: a register cannot be read and written by the same action, because
  the write would change the value the evaluator is still reading.
- **`if`** becomes `Assign(_sN, guards)` followed by `Case(_sN, ...)`.
  With two branches `_sN` is one bit; with more it is a one-hot vector
  where bit k means "guard k is the first true one". Evaluating all guards
  into a register first is what makes the selection stable during the
  Case handshake.
- **`while (G) B`** becomes `Assign(_cN, G); WhileC(_cN, Seq(B, Assign(_cN,
  G)))`. The condition register is re-evaluated as the last action of
  every iteration, so the loop control only ever reads a settled value.
- **`do B while (G)`** is the same with `_cN` initially true.
- **`select`** with n arms becomes a receive from an internal channel
  `_KM`, produced by an arbiter tree (spec 11), followed by a one-hot
  `Case` on the tag bits. The received temp `_kN` holds `n` tag bits plus
  the widest payload.
- **Constant guards** are folded: `if (false)` branches disappear, `while
  (true)` is marked (W004).

Temporaries are numbered in allocation order (`_t0`, `_c1`, ...), which is
pre-order over the source. This makes the dump reproducible.

## E018 lives here

After lowering, a loop body with no `Send`/`Recv` node is rejected. The
check is on Core IR rather than source so that `loop { if (false) { C ! 1; } }`
is caught: it lowers to `Skip`, and a Skip loop body would make the LOOP
template a ring oscillator.

## The dump (`--dump=core`)

`core_ir.cpp` prints the normative S-expression form from spec 5.5. It is
byte-exact and used by the golden tests. Example:

```
(process Acc
  (ports (in X 8) (out S 8))
  (vars (a 8 0) (x 8 0) (_t0 8 0))
  (chans)
  (arbs)
  (init none)
  (body
    (seq
      (recv X x)
      (assign _t0 (+ a x))
      (assign a _t0)
      (send S a))))
```

## Optimization (`src/opt.cpp`, spec 5.6)

After lowering, four passes rewrite the Core IR (`-O1`, the default;
`-O0` turns them off). None of them changes what the outside world sees:
every channel carries the same values, and channel actions keep their
order.

- **Constants.** A variable that is never written becomes its reset value,
  an expression whose logic folds to a constant becomes that constant, and
  an `if` whose condition is then known keeps only the branch it takes.
- **Copy propagation.** After `v = e` where `e` is free wiring (a variable,
  a slice, a constant), later statements read `e` instead of `v`, until a
  statement that writes `v` or `e`'s source. Example: a select arm's
  `v = _k[5:2]; R ! {0, v}` becomes `R ! {0, _k[5:2]}`.
- **Dead code.** Liveness analysis (including values carried around loops)
  deletes assignments nobody reads, so the example above also loses `v`'s
  register. A receive into an unused variable keeps the channel action but
  needs no register.
- **Parallelization.** Neighbouring statements that touch disjoint
  variables run in a `par`, with at most one channel action per group. A
  channel action is never grouped with a loop: if the loop never ends, a
  send or receive after it must not happen.
  Example: the accumulator's copy-back `a = _t0` now runs alongside
  `S ! _t0` instead of before it.

`--dump=core` shows the optimized IR; add `-O0` to see the raw lowering.
