# ============================================================================
# constraints.sdc  -- shared by Genus (synthesis) and Innovus (P&R via MMMC)
#
# Target: flaxc output (quasi-delay-insensitive, dual-rail, 4-phase). The
# design has NO clock: every channel carries its own completion (x_t/x_f rails
# + x_a acknowledge), so correctness does not depend on any path delay except
# isochronic forks. There is nothing for a clock period to constrain, and the
# old create_clock / set_input_delay / set_output_delay are gone. What the
# tools still need is:
#   1) a drive/load environment and design-rule limits, so placement and
#      routing fix fanout/transition/cap (the only "timing" QDI cares about:
#      a weak RL driver on a long net is slow, not wrong, but a huge slew
#      makes the next stage draw static current for longer);
#   2) the local feedback loops of the C-elements and latches broken at a
#      known pin, so the timers do not break them at an arbitrary place;
#   3) a loose max_delay so timing-driven placement has something to rank
#      paths by (forward latency port -> port).
# ============================================================================

# Forward-latency budget per port-to-port path. Not a correctness limit --
# only a placement objective. IGZO RL gates are ~0.1-1 us each, and a
# pipeline stage is a few tens of gates deep.
set FLX_MAX_DELAY 75000.0

# drive / load environment (G3SC_T5 cell names, see Standard Cell Library
# Guide Sec. 4 -- BUF_X2RL_T5 is a resistive-load buffer, unity+1 drive step)
set_driving_cell -lib_cell BUF_X2RL_T5 [all_inputs]
set_load 0.02 [all_outputs]

# design rules
# Isochronic forks fan out by construction (e.g. a request rail gating all 16
# rails of a word); 8 keeps most of those unbuffered while still splitting
# the reset tree and the very wide forks.
set_max_fanout    8   [current_design]
# 0.15ns (150ps) was an ARM-22nm value nothing in G3SC_T5 can hit: its
# resistive-load (RL) drivers are, by spec, only as fast as a 27 MOhm pull-up
# resistor (Standard Cell Library Guide Sec. 4.2.2), and even the strongest
# pseudo-CMOS cells (CLKBUF_X8PC_T5, INV_X4PC_T5) read 300-700ns in their own
# liberty rise/fall_transition tables at 0.5-2pF loads. The library's own
# max_transition / max_capacitance pin limits apply; tighten here once
# post-route STA shows the real achievable transitions.
# set_max_transition 2000 [current_design]

# ---------------- break the cell-local loops ----------------
# al_cells_g3sc.v names the gate that closes each storage loop:
#   AL_C2  : c_fb/A2   (Y -> majority term)
#   AL_C3, AL_AC2 : c_fb/A2   (same gate name, so the loop below covers them)
#   AL_SRL : l_fb/A2   (Q -> hold term)
#   AL_SRN : l_fb/A2   (Q -> QN gate)
# Disabling exactly those input arcs leaves every forward arc timed. The
# larger handshake rings (req -> ... -> ack -> req) remain combinational
# loops by nature; the tools break those themselves and report it.
foreach fb {c_fb/A2 l_fb/A2} {
    set p [get_pins -hierarchical $fb]
    if {[sizeof_collection $p] > 0} {
        set_disable_timing $p
    }
}

# ---------------- path budgets ----------------
# rst is a global asynchronous reset (forces every C-element / latch); it is
# not part of any handshake, so it is not timed -- only DRV-fixed.
set_false_path -from [get_ports rst]
set FLX_IN [remove_from_collection [all_inputs] [get_ports rst]]
set_max_delay $FLX_MAX_DELAY -from $FLX_IN -to [all_outputs]
