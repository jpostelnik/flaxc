# 09 -- Targeting a real cell library

File: `cellmap.cpp`. Spec: 15.

The compiler emits sixteen abstract cells (`AL_INV`, `AL_NAND2`, `AL_NAND3`,
`AL_AND2`, `AL_OR2`, `AL_NOR2`, `AL_NOR3`, `AL_AOI21`, `AL_AOI22`, `AL_C2`,
`AL_C3`, `AL_AC2`, `AL_SRL`, `AL_SRN`, `AL_MUTEX2`, `AL_TIELO`) so that the netlist does not depend on one vendor's cell names.
`flow/al_cells_g3sc.v` maps them onto the FlexIC G3SC_T5 library, and
`scripts/area_report.py` prices a netlist with that mapping. To target a real library, write a map file:

```
# AL cell  = target cell   pin map (AL pin = target pin[:inv])
AL_INV     = PRAG_INV      A=A Y=Y
AL_AND2    = PRAG_AND2     A=A B=B Y=Y
AL_C2      = PRAG_CEL2     A=A B=B RST=RN:inv Y=Y
```

`:inv` inserts an inverter when the target pin has the opposite polarity.
Then:

```bash
build/flaxc design.flx -o out --cellmap prag.map
```

A cell with no entry is an error (E030), unless `--decompose` is given, in
which case C-elements and latches are built from simple gates using the
decompositions in spec 15.2 (a majority gate with feedback for the
C-element, cross-coupled gates for the latch). The mutex has no
decomposition: a metastability filter needs analog sizing and must come
from the library.

## Guidance for n-type-only (R-NMOS) IGZO

- Natural gates are INV, NAND, NOR and AOI. AND/OR cost an extra inverter.
  The current mapper does not absorb inverter pairs; that is listed as
  future work. The inverter pairs in the control templates (spec 9.0) must
  never be absorbed anyway.
- Static current flows wherever a pull-down is on. In the idle state all
  handshake wires are 0, so gate polarities that make idle outputs high
  cut idle power. This is a library decision.
- A C-element as one complex gate (majority with feedback, then an
  inverter) beats the 5-gate decomposition in both area and robustness.
- Nothing in the literature reports a unipolar IGZO C-element or mutex.
  Those two cells are the first things to prove in SPICE on a real PDK.
