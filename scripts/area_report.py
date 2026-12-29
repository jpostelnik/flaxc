#!/usr/bin/env python3
"""area_report.py <netlist.v>... -- estimated FlexIC (G3SC_T5) area of flaxc
netlists, attributed to the template that created each cell.

Each abstract cell is priced as the sum of the G3SC_T5 X1 cells that
flow/al_cells_g3sc.v builds it from (areas from the G3SC_T5 v1.0.1 liberty
file, typ corner). Keep COST in step with that file. The category comes from
the origin comment flaxc writes after every cell instance, so the report
shows where area goes: expression logic, write completion, receive gating,
read ports, control, registers, and so on.

  scripts/area_report.py examples/gcd/out/dr/GcdTop.v
  scripts/area_report.py out/*/*.v
"""
import collections
import re
import sys

COST = {
    'AL_INV': 240,                          # INV_X1RL
    'AL_NAND2': 240,                        # NAND2_X1RL
    'AL_NAND3': 320,                        # NAND3_X1RL
    'AL_NOR2': 240,                         # NOR2_X1RL
    'AL_NOR3': 320,                         # NOR3_X1RL
    'AL_AOI21': 320,                        # AOI21_X1RL
    'AL_AOI22': 320,                        # AOI22_X1RL
    'AL_AND2': 480,                         # AND2_X1RL
    'AL_OR2': 480,                          # OR2_X1RL
    'AL_C2': 480 + 320 + 240,               # OR2 + AOI22 + NOR2
    'AL_C3': 480 + 480 + 320 + 240,         # OR3 + AND2 + AOI22 + NOR2
    'AL_AC2': 320 + 240,                    # AOI22 + INV
    'AL_SRN0': 240 + 320,                   # NAND2 + NAND3 (either INIT)
    'AL_SRN1': 240 + 320,
    'AL_SRL0': 240 + 320 + 240,             # NOR2 + NOR3 + INV   (INIT=0)
    'AL_SRL1': 240 + 240 + 480 + 240,       # NOR2 + NOR2 + OR2 + INV (INIT=1)
    'AL_TIELO': 80,                         # TIELO
    'AL_MUTEX2': 0,                         # not in G3SC_T5 (needs an analog cell)
}

CELL = re.compile(r'^\s*(AL_\w+)(\s*#\(\.INIT\((\d)\)\))?\s+u\d+\s*\(.*?\);(?:\s*//\s*(.*))?$')


def category(o):
    if 'tielo' in o:
        return 'tie'
    if ' wc' in o or o.endswith(' done') or o.endswith(' wack'):
        return 'completion'
    if ' read ' in o:
        return 'read ports'
    if o.endswith(' and') or o.endswith(' dims') or o.endswith(' pol'):
        return 'eval logic'
    if o.startswith('reg '):
        return 'reg latch' if '[' in o else 'reg merge'
    if o.startswith('valid'):
        return 'validity'
    if o.startswith('chan'):
        return 'chan merge'
    if o.startswith('arb'):
        return 'arbiter'
    if ' recv ' in o:
        return 'recv gating'
    return 'control'


def analyze(path):
    """Returns (area by category, cell count by type) for one netlist,
    multiplying each process module by its instance count in the top."""
    per_mod, insts, mod = {}, collections.Counter(), None
    for line in open(path):
        m = re.match(r'^module (\w+)', line)
        if m:
            mod = m.group(1)
            per_mod[mod] = collections.Counter()
            continue
        m = re.match(r'^\s*(flx_\w+)\s+i_\w+', line)
        if m:
            insts[m.group(1)] += 1
            continue
        m = CELL.match(line)
        if not m or mod is None:
            continue
        t = m.group(1)
        if t in ('AL_SRL', 'AL_SRN'):
            t += m.group(3) or '0'
        if t not in COST:
            sys.exit(f'{path}: no cost for cell {t}; add it to COST')
        per_mod[mod][(category(m.group(4) or ''), t)] += 1
    by_cat, by_type = collections.Counter(), collections.Counter()
    for mod, cells in per_mod.items():
        n = insts.get(mod, 0)
        for (cat, t), k in cells.items():
            by_cat[cat] += k * n * COST[t]
            by_type[t] += k * n
    return by_cat, by_type


def main(paths):
    total = collections.Counter()
    for p in paths:
        cat, _ = analyze(p)
        area = sum(cat.values())
        total.update(cat)
        parts = '  '.join(f'{k}={100 * v / area:.0f}%' for k, v in cat.most_common())
        print(f'{p.split("/")[-1]:16s} area {area:9d}  {parts}')
    if len(paths) > 1:
        area = sum(total.values())
        parts = '  '.join(f'{k}={100 * v / area:.0f}%' for k, v in total.most_common())
        print(f'{"TOTAL":16s} area {area:9d}  {parts}')


if __name__ == '__main__':
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    main(sys.argv[1:])
