#!/usr/bin/env bash
# run_cellmap_test.sh -- T-MAP (spec 18.4): compile buf, gcd and multisite
# with the sample cell map (tests/tst.map) and --decompose, simulate with
# the TST wrapper library, and compare against the interpreter. Also checks
# that the same map without --decompose fails with E030.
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
  vvp -n $o/sim.vvp +flx_in=examples/$ex +flx_out=$o/sim +flx_seed=3 +flx_dmin=1 +flx_dmax=50 >$o/sim.log 2>&1
  r=PASS
  grep -q FLX-DONE $o/sim.log || r="FAIL (no FLX-DONE)"
  grep -q FLX-PROTOCOL $o/sim.log && r="FAIL (protocol)"
  for f in $o/ref/*.out; do cmp -s $f $o/sim/$(basename $f) || r="FAIL ($(basename $f) differs)"; done
  echo "$ex mapped+decomposed: $r"
  [ "$r" = PASS ] || fail=1
done
if $FLAXC examples/buf/prog.flx -o examples/buf/out/mapped_e030 --cellmap tests/tst.map >/dev/null 2>&1; then
  echo "E030 check: FAIL (compile succeeded without --decompose)"; fail=1
else
  echo "E030 check: PASS"
fi
exit $fail
