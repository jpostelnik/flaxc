#!/usr/bin/env bash
# merge2 check: output order between P and Q is timing-dependent, so instead
# of a byte comparison with the interpreter we check (spec 18.4 T-SELECT):
#   * the number of outputs equals the number of inputs
#   * outputs tagged 0 (bit 4 clear), in order, equal P.in
#   * outputs tagged 1 (bit 4 set),   in order, equal Q.in
#   usage: check.sh <example dir> <interp out dir> <sim out dir>
set -u
dir=$1; sim=$3
python3 - "$dir" "$sim" <<'EOF'
import sys
d, s = sys.argv[1], sys.argv[2]
def toks(p): return [l.strip() for l in open(p) if l.strip() and not l.startswith('#')]
P, Q = [int(t, 16) for t in toks(f'{d}/P.in')], [int(t, 16) for t in toks(f'{d}/Q.in')]
R = [int(t, 16) for t in toks(f'{s}/R.out')]
gp = [v & 0xf for v in R if not v >> 4]
gq = [v & 0xf for v in R if v >> 4]
ok = (gp == P and gq == Q and len(R) == len(P) + len(Q))
print('P', gp, P); print('Q', gq, Q); print('PASS' if ok else 'FAIL')
sys.exit(0 if ok else 1)
EOF
