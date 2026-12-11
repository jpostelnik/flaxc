#!/usr/bin/env bash
# run_examples.sh -- build flaxc, then compile, interpret, simulate and
# compare every example (or the ones named on the command line).
#
#   scripts/run_examples.sh                 # all examples
#   scripts/run_examples.sh gcd merge2      # some
#   SEEDS="1 2 3" DELAYS="10,10 1,200" scripts/run_examples.sh
#   STYLES="dr dims" scripts/run_examples.sh
#
# For each example it:
#   1. compiles prog.flx to Verilog (+ testbench, + dot diagrams)
#   2. runs the reference interpreter on the .in vectors
#   3. simulates the netlist in Icarus Verilog for each seed and delay range
#   4. compares every <port>.out and the consumed-token counts
#   5. renders the dot diagrams to SVG when Graphviz is installed
# Outputs land in examples/<name>/out/. Exit code 1 if anything failed.
set -u
cd "$(dirname "$0")/.."
ROOT=$(pwd)

SEEDS=${SEEDS:-"1 2 3"}
DELAYS=${DELAYS:-"10,10 1,20 1,200"}
STYLES=${STYLES:-"dr"}

# macOS: use an SDK the linker can read (see README, Troubleshooting).
sdk=$(sh scripts/find_sdk.sh); [ -n "$sdk" ] && export SDKROOT=$sdk

# 1. build
if [ ! -x build/flaxc ] || [ -n "$(find src -newer build/flaxc -name '*.cpp' -o -newer build/flaxc -name '*.h' 2>/dev/null)" ]; then
  echo "== building flaxc"
  if command -v cmake >/dev/null; then
    cmake -S . -B build -DCMAKE_BUILD_TYPE=Release >/dev/null && cmake --build build -j >/dev/null || { echo "build failed"; exit 1; }
  else
    make -s build/flaxc || { echo "build failed"; exit 1; }
  fi
fi
FLAXC=$ROOT/build/flaxc
HAVE_IV=1; command -v iverilog >/dev/null && command -v vvp >/dev/null || HAVE_IV=0
HAVE_DOT=1; command -v dot >/dev/null || HAVE_DOT=0
[ $HAVE_IV = 1 ] || echo "note: iverilog/vvp not found; simulation steps are skipped"
[ $HAVE_DOT = 1 ] || echo "note: graphviz 'dot' not found; diagrams stay as .dot files"

if [ $# -gt 0 ]; then EXAMPLES="$*"; else EXAMPLES=$(ls examples); fi
fail=0; pass=0
printf '%-12s %-6s %-8s %-10s %s\n' EXAMPLE STYLE SEED DELAY RESULT

for ex in $EXAMPLES; do
  dir=examples/$ex
  [ -f $dir/prog.flx ] || { echo "no such example: $ex"; fail=$((fail+1)); continue; }
  for style in $STYLES; do
    out=$dir/out/$style
    rm -rf $out; mkdir -p $out/ref
    # 2. compile
    if ! $FLAXC $dir/prog.flx -o $out --eval-style $style --emit-tb --emit-dot >$out/compile.log 2>&1; then
      printf '%-12s %-6s %-8s %-10s %s\n' $ex $style - - "FAIL (compile; see $out/compile.log)"; fail=$((fail+1)); continue
    fi
    top=$(ls $out/*.stats.json | head -1 | xargs basename | sed 's/\.stats\.json$//')
    # 3. interpreter reference
    if ! $FLAXC $dir/prog.flx --interp --in-dir $dir --out-dir $out/ref >$out/interp.log 2>&1; then
      printf '%-12s %-6s %-8s %-10s %s\n' $ex $style - - "FAIL (interp; see $out/interp.log)"; fail=$((fail+1)); continue
    fi
    # 5. diagrams
    if [ $HAVE_DOT = 1 ]; then
      for d in $out/*.dot; do dot -Tsvg $d -o ${d%.dot}.svg 2>>$out/dot.log || true; done
    fi
    [ $HAVE_IV = 1 ] || { printf '%-12s %-6s %-8s %-10s %s\n' $ex $style - - "PASS (compile+interp only)"; pass=$((pass+1)); continue; }
    # 4. simulate
    if ! iverilog -g2012 -o $out/sim.vvp $out/al_cells.v $out/$top.v $out/tb_$top.v >$out/iverilog.log 2>&1; then
      printf '%-12s %-6s %-8s %-10s %s\n' $ex $style - - "FAIL (iverilog; see $out/iverilog.log)"; fail=$((fail+1)); continue
    fi
    for seed in $SEEDS; do for delay in $DELAYS; do
      dmin=${delay%,*}; dmax=${delay#*,}
      sd=$out/sim_s${seed}_d${dmin}_${dmax}; mkdir -p $sd
      vvp -n $out/sim.vvp +flx_in=$dir +flx_out=$sd +flx_seed=$seed +flx_dmin=$dmin +flx_dmax=$dmax >$sd/sim.log 2>&1
      res="PASS"
      grep -q FLX-DONE $sd/sim.log || res="FAIL (no FLX-DONE; see $sd/sim.log)"
      grep -q FLX-PROTOCOL $sd/sim.log && res="FAIL (protocol violation; see $sd/sim.log)"
      if [ "$res" = PASS ]; then
        if [ -f $dir/check.sh ]; then
          # example-specific check (used for arbitrated programs)
          bash $dir/check.sh $dir $out/ref $sd >$sd/check.log 2>&1 || res="FAIL (check.sh; see $sd/check.log)"
        else
          for f in $out/ref/*.out; do
            b=$(basename $f)
            cmp -s $f $sd/$b || res="FAIL ($b differs from interpreter)"
          done
        fi
        if [ "$res" = PASS ] && [ -f $out/ref/consumed.txt ]; then
          grep FLX-CONSUMED $sd/sim.log | sed 's/FLX-CONSUMED //' > $sd/consumed.txt
          cmp -s $out/ref/consumed.txt $sd/consumed.txt || res="FAIL (consumed counts differ)"
        fi
      fi
      printf '%-12s %-6s %-8s %-10s %s\n' $ex $style $seed "[$dmin,$dmax]" "$res"
      [ "$res" = PASS ] && pass=$((pass+1)) || fail=$((fail+1))
    done; done
  done
done
echo "== $pass passed, $fail failed"
[ $fail = 0 ]
