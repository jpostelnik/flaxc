# 03 -- Front end: lexer, parser, semantic analysis

Files: `lexer.cpp`, `parser.cpp`, `consteval.cpp`, `sema.cpp`, `ast.h`,
`diag.cpp`. Spec: 4.1-4.9.

## Lexer (`lexer.cpp`)

Turns the source into a token vector. Identifiers are read by maximal munch
and then classified: keyword, `uN` type name (N checked to 1..64, E005), or
plain identifier. Identifiers starting with `_` are rejected (E001) because
the compiler uses that prefix for temporaries. Integer literals accept
decimal, `0x`, `0b` and `_` separators. The lexer also exports
`isReservedVerilogWord()`, used by sema to refuse names that would collide
with Verilog keywords in the generated netlist (E024).

## Parser (`parser.cpp`)

A hand-written recursive-descent parser for the grammar in spec 4.2. It
stops at the first syntax error (E002). Two details worth knowing:

- A process body is `var` declarations, then init statements, then exactly
  one `loop { ... }`, then `}`. The parser knows `loop` is not a statement
  and reports E017 if it appears inside a nested block.
- Expressions are parsed with one function per precedence level. The
  ternary is right-associative; comparisons do not chain.

The result is the AST in `ast.h`. Every node carries a source location.

## Constant evaluation (`consteval.cpp`)

Evaluates expressions made only of literals and `const` names, exactly in
64 bits, with E006 on overflow or division by zero. Sema uses it for
`const` declarations, variable initializers, shift amounts, slice bounds and
every all-constant subexpression.

## Semantic analysis (`sema.cpp`)

Resolves names, checks every rule, and annotates the AST in place:

- `Expr::width` -- the final width of every expression. Inference is
  bottom-up (variables have declared widths; operators take the wider
  operand), then a top-down pass pushes the context width (assignment
  target, channel width, or 1 for a condition) into literals and constants,
  which are "unsized" until then. A literal that does not fit is E008.
- `Expr::isConst/constVal` -- folded value for constant subtrees.
- `Expr::shiftAmt`, `hi`, `lo` -- evaluated constant operands of shifts,
  bit selects and slices.
- `Expr::ref` -- whether an identifier is a variable, a constant, or (an
  error) a port.
- `VarDecl::resetValue`, `isWritten`, `isRead`.
- `ProcessDecl::instantiated`, `File::selectedTop`.

Statement rules: channel direction (E011), data vs dataless (E012),
receive width must equal the channel width (E023), `par` races (E014,
E015), `select` rules (E016), top-level binding (E019: every channel has
exactly one sender and one receiver, types match).

All errors in a file are reported, not just the first. Warnings W001-W006
cover unused or never-written variables and uninstantiated processes.

## Diagnostics format

```
<file>:<line>:<col>: error: <message> [E0xx]
```

The full code table is spec 4.9. Tests check both the code and the
position, so messages can be improved freely but codes cannot change.
