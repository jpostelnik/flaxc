#!/usr/bin/env bash
# perf_report.sh -- speed of flaxc netlists, in gate delays.
#
# Compiles each example, simulates it with every gate and every testbench
# step set to delay 1 (+flx_dmin=1 +flx_dmax=1), and reports the time from
# reset release to the last output token, and that time per output token.
# With unit delays the numbers count gate delays on the critical path, so
# they compare compiler versions, not real FlexIC timing. Outputs are also
# checked against the interpreter, so a fast but wrong netlist is flagged.
#
#   scripts/perf_report.sh                 # all examples with a prog.flx
#   scripts/perf_report.sh gcd dot.local-untracked
#   STYLE=dims FLAXC_FLAGS=-O0 scripts/perf_report.sh gcd
set -u
cd "$(dirname "$0")/.."
FLAXC=${FLAXC:-build/flaxc}
STYLE=${STYLE:-dr}
FLAGS=${FLAXC_FLAGS:-}
OUT=${OUT:-$(mktemp -d)}
if [ $# -gt 0 ]; then EX="$*"; else EX=$(for d in examples/*/; do [ -f $d/prog.flx ] && basename $d; done); fi
printf '%-20s %8s %12s %10s  %s\n' EXAMPLE OUTPUTS LAST_OUTPUT PER_TOKEN CHECK
for ex in $EX; do
  d=examples/$ex; o=$OUT/$ex; rm -rf $o; mkdir -p $o/ref $o/sim
  $FLAXC $d/prog.flx -o $o --eval-style $STYLE --emit-tb $FLAGS >$o/compile.log 2>&1 || { printf '%-20s compile failed (%s)\n' $ex $o/compile.log; continue; }
  $FLAXC $d/prog.flx --interp --in-dir $d --out-dir $o/ref >/dev/null 2>&1
  top=$(ls $o/*.stats.json | xargs basename | sed 's/\.stats\.json$//')
  iverilog -g2012 -o $o/sim.vvp $o/al_cells.v $o/$top.v $o/tb_$top.v >$o/iverilog.log 2>&1 || { printf '%-20s iverilog failed\n' $ex; continue; }
  vvp -n $o/sim.vvp +flx_in=$d +flx_out=$o/sim +flx_seed=1 +flx_dmin=1 +flx_dmax=1 >$o/sim.log 2>&1
  read -r n t < <(grep -m1 FLX-PERF $o/sim.log | awk '{print $3, $5}')
  chk=ok
  grep -q FLX-DONE $o/sim.log || chk="no FLX-DONE"
  if [ -f $d/check.sh ]; then   # arbitrated designs: order-independent check
    bash $d/check.sh $d $o/ref $o/sim >$o/check.log 2>&1 || chk="WRONG OUTPUT"
  else
    for f in $o/ref/*.out; do cmp -s $f $o/sim/$(basename $f) || chk="WRONG OUTPUT"; done
  fi
  if [ -n "${n:-}" ] && [ "${n:-0}" -gt 0 ]; then
    printf '%-20s %8d %12d %10.1f  %s\n' $ex $n $t "$(echo "$t / $n" | bc -l)" "$chk"
  else
    printf '%-20s %8s %12s %10s  %s\n' $ex - - - "$chk"
  fi
done
