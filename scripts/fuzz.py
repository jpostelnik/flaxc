#!/usr/bin/env python3
"""fuzz.py -- random-program test of flaxc: compile, simulate, compare with
the reference interpreter (which runs on the AST, so it is independent of
lowering, the optimizer and the netlist builder).

  fuzz.py [--flaxc build/flaxc] [-n 200] [--seed 1] [-j 6] [--keep DIR]
          [--tight]

Each program is built as dr -O1, dr -O0 and dims -O1 and simulated with
random gate delays (1..1, 1..20, 1..300). Outputs and consumed-token counts
must match. Exit code 1 and the failing programs' paths on any mismatch.

Every third program (all of them with --tight) is a "tight" one: it sends an
expression and at once overwrites the registers the expression read. That is
the worst case for gates that are still settling when a statement ends, and
such failures are rare per run, so these get many more simulations each.
"""
import argparse, os, random, re, shutil, subprocess, sys, tempfile
from concurrent.futures import ThreadPoolExecutor

CONFIGS = [('dr', '-O1'), ('dr', '-O0'), ('dims', '-O1')]
DELAYS = [(1, 1), (1, 20), (1, 300)]
TIGHT_CONFIGS = [('dr', '-O1'), ('dr', '-O0')]
TIGHT_DELAYS = [(1, 5), (10, 20), (1, 300)]
TIGHT_SEEDS = 12


class Gen:
    """Generates one well-typed, race-free, terminating program."""
    def __init__(self, rng):
        self.r = rng
        self.vars, self.ins, self.sel, self.outs, self.loops = {}, {}, {}, {}, 0

    def lit(self, w):
        v = self.r.choice([0, 1, (1 << w) - 1, self.r.randrange(1 << w)]) & ((1 << w) - 1)
        return f'u{w}({v})'

    def expr(self, w, rd, d=0):
        """An expression of width exactly w over readable variables rd."""
        r = self.r
        if d >= 3 or r.random() < 0.2:
            same = [v for v in rd if self.vars[v] == w]
            wide = [v for v in rd if self.vars[v] > w]
            if same and r.random() < 0.8: return r.choice(same)
            if wide and r.random() < 0.7:
                v = r.choice(wide); lo = r.randrange(self.vars[v] - w + 1)
                return f'{v}[{lo}]' if w == 1 else f'{v}[{lo + w - 1}:{lo}]'
            if rd and r.random() < 0.8: return f'u{w}({r.choice(rd)})'
            return self.lit(w)
        if w == 1 and r.random() < 0.6:
            k = r.randrange(5)
            if k < 3:
                cw = r.randint(1, 8)
                return f'({self.expr(cw, rd, d + 1)} {r.choice(["==", "!=", "<", "<=", ">", ">="])} {self.expr(cw, rd, d + 1)})'
            if k == 3: return f'({self.expr(1, rd, d + 1)} {r.choice(["&&", "||"])} {self.expr(1, rd, d + 1)})'
            return f'(!{self.expr(1, rd, d + 1)})'
        k = r.randrange(12)
        if k < 4: return f'({self.expr(w, rd, d + 1)} {r.choice("+-")} {self.expr(w, rd, d + 1)})'
        if k < 7: return f'({self.expr(w, rd, d + 1)} {r.choice("&|^")} {self.expr(w, rd, d + 1)})'
        if k == 7 and w <= 6: return f'({self.expr(w, rd, d + 1)} * {self.expr(w, rd, d + 1)})'
        if k == 8: return f'({self.expr(1, rd, d + 1)} ? {self.expr(w, rd, d + 1)} : {self.expr(w, rd, d + 1)})'
        if k == 9: return f'({r.choice("~-")}{self.expr(w, rd, d + 1)})'
        if k == 10: return f'({self.expr(w, rd, d + 1)} {r.choice(["<<", ">>"])} {r.randrange(w + 1)})'
        if w >= 2:
            a = r.randint(1, w - 1)
            return f'{{{self.expr(a, rd, d + 1)}, {self.expr(w - a, rd, d + 1)}}}'
        return self.expr(w, rd, d + 1)

    def stmts(self, n, rd, wr, ci, co, depth):
        return ' '.join(self.stmt(rd, wr, ci, co, depth) for _ in range(n))

    def stmt(self, rd, wr, ci, co, depth):
        r = self.r
        k = r.random()
        if k < 0.30 and wr:
            v = r.choice(wr); return f'{v} = {self.expr(self.vars[v], rd)};'
        if k < 0.48 and co:
            c = r.choice(co); w = self.outs[c]
            return f'{c} ! {self.expr(w, rd, r.randint(0, 3))};' if w else f'{c} !;'
        if k < 0.62 and ci:
            c = r.choice(ci); w = self.ins[c]
            t = [v for v in wr if self.vars[v] == w]
            return f'{c} ? {r.choice(t)};' if w and t and r.random() < 0.9 else f'{c} ?;'
        if depth >= 3: return 'skip;'
        if k < 0.80:
            n = r.choice([1, 1, 2, 3])
            # sometimes the same body in two branches, to exercise site sharing
            bodies = [self.stmts(r.randint(1, 2), rd, wr, ci, co, depth + 1) for _ in range(n + 1)]
            if r.random() < 0.3: bodies[-1] = bodies[0]
            s = f'if ({self.expr(1, rd, 1)}) {{ {bodies[0]} }}'
            for i in range(1, n): s += f' elif ({self.expr(1, rd, 1)}) {{ {bodies[i]} }}'
            return s + (f' else {{ {bodies[-1]} }}' if r.random() < 0.7 else '')
        if k < 0.88 and self.loops < 2:
            i = f'i{self.loops}'; self.loops += 1; self.vars[i] = 2
            body = self.stmts(r.randint(1, 2), rd + [i], wr, ci, co, depth + 1)
            n = r.randint(1, 3)
            if r.random() < 0.7: return f'{i} = {n}; while ({i} != 0) {{ {body} {i} = {i} - 1; }}'
            return f'{i} = {n}; do {{ {body} {i} = {i} - 1; }} while ({i} != 0);'
        # par: split writable variables and channels between branches
        wr, ci, co = wr[:], ci[:], co[:]
        r.shuffle(wr); r.shuffle(ci); r.shuffle(co)
        split = lambda l: (l[:len(l) // 2], l[len(l) // 2:])
        (w1, w2), (i1, i2), (o1, o2) = split(wr), split(ci), split(co)
        shared = [v for v in rd if v not in wr]
        b1 = self.stmts(r.randint(1, 2), shared + [v for v in w1 if v in rd], w1, i1, o1, depth + 1)
        b2 = self.stmts(r.randint(1, 2), shared + [v for v in w2 if v in rd], w2, i2, o2, depth + 1)
        return f'par {{ {{ {b1} }} {{ {b2} }} }}'

    def program(self):
        r = self.r
        widths = [r.randint(1, 8) for _ in range(2)]
        self.ins = {f'I{k}': widths[k] for k in range(r.randint(1, 2))}
        self.outs = {f'O{k}': r.choice(widths + [r.randint(1, 9)]) for k in range(r.randint(1, 2))}
        if r.random() < 0.2: self.outs['T'] = 0
        for k in range(r.randint(2, 4)): self.vars[f'v{k}'] = r.choice(widths + [r.randint(1, 8)])
        vs = list(self.vars)
        const = 'c'; self.vars[const] = r.randint(1, 8)   # never written: a constant
        rd = vs + [const]
        ci, co = list(self.ins), list(self.outs)
        init = self.stmts(r.randint(0, 2), rd, vs, [], co, 2) if r.random() < 0.4 else ''
        first = [v for v in vs if self.vars[v] == self.ins['I0']]
        recv = f'I0 ? {first[0]};' if first else 'I0 ?;'
        sel = ''
        if r.random() < 0.25:            # select; S1 never gets a token, so it is deterministic
            sw = [r.choice(widths), r.choice(widths)]
            self.sel = {'S0': sw[0], 'S1': sw[1]}
            arms = ''
            for c, w in self.sel.items():
                t = [v for v in vs if self.vars[v] == w]
                arms += f'case {c} ?{" " + r.choice(t) if t else ""}: {{ {self.stmts(r.randint(1, 2), rd, vs, ci, co, 2)} }} '
            sel = f'select {{ {arms}}}'
        else: self.sel = {}
        body = f'{recv} {self.stmts(r.randint(2, 5), rd, vs, ci, co, 0)} {sel} O0 ! {self.expr(self.outs["O0"], rd, 1)};'
        ports = [f'in {c}: chan<u{w}>' for c, w in {**self.ins, **self.sel}.items()]
        ports += [f'out {c}: chan<u{w}>' if w else f'out {c}: chan' for c, w in self.outs.items()]
        decl = ' '.join(f'var {v}: u{w}' + (f' = {r.randrange(1 << w)}' if v == const or r.random() < 0.3 else '') + ';'
                        for v, w in self.vars.items())
        names = ', '.join([*self.ins, *self.sel, *self.outs])
        return (f'process P({", ".join(ports)}) {{\n  {decl}\n  {init}\n  loop {{ {body} }}\n}}\n'
                f'top Top({", ".join(ports)}) {{ inst p = P({names}); }}\n')

    def tight(self):
        """Sends expressions and overwrites their registers straight after."""
        r = self.r
        vs = [f'v{i}' for i in range(r.randint(2, 4))]
        for v in vs: self.vars[v] = r.randint(1, 6)
        self.ins = {f'I{i}': self.vars[v] for i, v in enumerate(vs)}
        self.outs = {'O0': r.randint(1, 6)}
        def write(i):
            v, w = vs[i], self.vars[vs[i]]
            return r.choice([f'I{i} ? {v};', f'I{i} ? {v};', f'{v} = {self.lit(w)};', f'{v} = ~{v};'])
        body = ' '.join(f'I{i} ? {v};' for i, v in enumerate(vs))
        for _ in range(r.randint(2, 3)):
            body += f' O0 ! {self.expr(self.outs["O0"], vs, 0)};'
            pick = r.sample(range(len(vs)), r.randint(1, len(vs)))
            body += ' par { ' + ' '.join(f'{{ {write(i)} }}' for i in pick) + ' }' if len(pick) > 1 else ' ' + write(pick[0])
        ports = [f'in {c}: chan<u{w}>' for c, w in self.ins.items()] + [f'out {c}: chan<u{w}>' for c, w in self.outs.items()]
        decl = ' '.join(f'var {v}: u{w};' for v, w in self.vars.items())
        return (f'process P({", ".join(ports)}) {{\n  {decl}\n  loop {{ {body} }}\n}}\n'
                f'top Top({", ".join(ports)}) {{ inst p = P({", ".join([*self.ins, *self.outs])}); }}\n')


def run(cmd, timeout=60):
    try:
        p = subprocess.run(cmd, capture_output=True, text=True, timeout=timeout, errors='replace')
        return p.returncode, p.stdout + p.stderr
    except subprocess.TimeoutExpired:
        return 124, 'timeout'


def one(args, seed):
    rng = random.Random(seed)
    g = Gen(rng)
    tight = args.tight or seed % 3 == 0
    src = g.tight() if tight else g.program()
    d = os.path.join(args.keep, f's{seed}'); shutil.rmtree(d, ignore_errors=True)
    os.makedirs(d + '/in'); os.makedirs(d + '/ref')
    f = d + '/p.flx'; open(f, 'w').write(src)
    for c, w in {**g.ins, **g.sel}.items():
        n = 0 if c == 'S1' else 24 if tight else rng.randint(3, 6)
        open(f'{d}/in/{c}.in', 'w').write(''.join(f'{rng.randrange(1 << w):x}\n' for _ in range(n)))
    rc, out = run([args.flaxc, f, '--interp', '--in-dir', d + '/in', '--out-dir', d + '/ref', '--max-steps', '20000'])
    if rc != 0:
        shutil.rmtree(d); return ('skip' if 'FLX-INTERP-LIMIT' in out else 'reject'), seed, out[:200]
    sims = 0
    for style, opt in TIGHT_CONFIGS if tight else CONFIGS:
        o = f'{d}/{style}{opt}'; os.makedirs(o)
        rc, out = run([args.flaxc, f, '-o', o, '--eval-style', style, opt, '--emit-tb'])
        if rc != 0: return 'FAIL', seed, f'{style} {opt}: compile: {out[-300:]}'
        rc, out = run(['iverilog', '-g2012', '-o', o + '/s.vvp', o + '/al_cells.v', o + '/Top.v', o + '/tb_Top.v'])
        if rc != 0: return 'FAIL', seed, f'{style} {opt}: iverilog: {out[-300:]}'
        runs = [(lo, hi, k) for lo, hi in TIGHT_DELAYS for k in range(1, TIGHT_SEEDS + 1)] if tight else \
               [(lo, hi, seed % 1000 + 1) for lo, hi in DELAYS]
        for lo, hi, sim_seed in runs:
            s = f'{o}/{hi}'; os.makedirs(s, exist_ok=True); sims += 1
            rc, out = run(['vvp', '-n', o + '/s.vvp', '+flx_in=' + d + '/in', '+flx_out=' + s, f'+flx_seed={sim_seed}',
                           f'+flx_dmin={lo}', f'+flx_dmax={hi}', '+flx_timeout=20000000'])
            why = ''
            if 'FLX-DONE' not in out: why = 'no FLX-DONE'
            elif 'FLX-PROTOCOL' in out: why = 'protocol'
            else:
                for r in os.listdir(d + '/ref'):
                    if r.endswith('.out') and open(f'{d}/ref/{r}').read() != open(f'{s}/{r}').read(): why = r + ' differs'
                # The testbench counts a token when its handshake has closed. In a par
                # whose other branch starves, the last one stays open: allow one less.
                got = dict(l.split()[1:3] for l in out.splitlines() if l.startswith('FLX-CONSUMED '))
                ref = dict(l.split() for l in open(d + '/ref/consumed.txt'))
                if any(int(ref[c]) - int(got[c]) not in (0, 1) for c in ref): why = why or 'consumed counts differ'
            if why: return 'FAIL', seed, f'{style} {opt} delay {lo}..{hi} seed {sim_seed}: {why}  ({f})'
    shutil.rmtree(d)
    return 'ok', seed, sims


if __name__ == '__main__':
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--flaxc', default='build/flaxc'); ap.add_argument('-n', type=int, default=200)
    ap.add_argument('--seed', type=int, default=1); ap.add_argument('-j', type=int, default=6)
    ap.add_argument('--keep', default=None, help='directory for failing programs (default: a temp dir)')
    ap.add_argument('--tight', action='store_true', help='only tight programs')
    a = ap.parse_args()
    a.keep = a.keep or tempfile.mkdtemp(prefix='flxfuzz')
    count, sims = {}, 0
    with ThreadPoolExecutor(a.j) as ex:
        for st, seed, info in ex.map(lambda s: one(a, s), range(a.seed, a.seed + a.n)):
            count[st] = count.get(st, 0) + 1
            if st == 'ok': sims += info
            if st in ('FAIL', 'reject'): print(st, 'seed', seed, info)
    print(f'fuzz: {count.get("ok", 0)} programs ok ({sims} simulations), {count.get("FAIL", 0)} failed, '
          f'{count.get("skip", 0)} skipped (interpreter step limit), {count.get("reject", 0)} rejected')
    sys.exit(1 if count.get('FAIL') else 0)
