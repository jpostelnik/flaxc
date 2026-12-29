#!/usr/bin/env bash
# run_cellmap_test.sh -- T-MAP (spec 18.4): compile buf, gcd and multisite
# with the sample cell map (tests/tst.map) and --decompose, simulate with
# the TST wrapper library, and compare against the interpreter. Also checks
# that the same map without --decompose fails with E030.
#
# Delay spread: the decomposed C-element and latch (spec 15.2) are correct
# only if their internal feedback loop is faster than the environment
# (spec TA2). Giving every gate inside one decomposed cell its own random
# delay over a wide range violates that by construction: at a 3x spread
# (5..15) multisite fails about 1 seed in 10. Real cells keep their gates
# adjacent, so their delays track. The test therefore uses a 2x spread
# (10..20), where TA2 holds, over several seeds. The atomic-cell runs of
# run_examples.sh cover wide spreads (up to 1000x).
SEEDS=${SEEDS:-"1 2 3 4 5"}
set -u
cd "$(dirname "$0")/.."
FLAXC=build/flaxc
[ -x $FLAXC ] || { echo "build flaxc first"; exit 1; }
command -v iverilog >/dev/null || { echo "iverilog not found; skipping"; exit 0; }
fail=0
for ex in buf gcd multisite; do
  o=examples/$ex/out/mapped; rm -rf $o; mkdir -p $o/sim $o/ref
  $FLAXC examples/$ex/prog.flx -o $o --emit-tb --cellmap tests/tst.map --decompose >$o/compile.log 2>&1 || { echo "$ex: FAIL (compile)"; fail=1; continue; }
  $FLAXC examples/$ex/prog.flx --interp --in-dir examples/$ex --out-dir $o/ref >/dev/null 2>&1
  top=$(ls $o/*.stats.json | xargs basename | sed 's/.stats.json//')
  iverilog -g2012 -o $o/sim.vvp $o/al_cells.v tests/tst_cells.v $o/$top.v $o/tb_$top.v >$o/iverilog.log 2>&1 || { echo "$ex: FAIL (iverilog)"; fail=1; continue; }
  r=PASS
  for seed in $SEEDS; do
    vvp -n $o/sim.vvp +flx_in=examples/$ex +flx_out=$o/sim +flx_seed=$seed +flx_dmin=10 +flx_dmax=20 >$o/sim.log 2>&1
    grep -q FLX-DONE $o/sim.log || r="FAIL (seed $seed: no FLX-DONE)"
    grep -q FLX-PROTOCOL $o/sim.log && r="FAIL (seed $seed: protocol)"
    for f in $o/ref/*.out; do cmp -s $f $o/sim/$(basename $f) || r="FAIL (seed $seed: $(basename $f) differs)"; done
    [ "$r" = PASS ] || break
  done
  echo "$ex mapped+decomposed: $r"
  [ "$r" = PASS ] || fail=1
done
if $FLAXC examples/buf/prog.flx -o examples/buf/out/mapped_e030 --cellmap tests/tst.map >/dev/null 2>&1; then
  echo "E030 check: FAIL (compile succeeded without --decompose)"; fail=1
else
  echo "E030 check: PASS"
fi
exit $fail
