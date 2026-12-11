# ============================================================================
# genus_flex_ic.tcl  -- logic synthesis (Cadence Genus) for flaxc output
#   flaxc dual-rail netlist  ->  G3SC_T5 gate-level netlist + SDC + SDF
#   run (from flow/):  genus -batch -files genus_flex_ic.tcl
#
#   Inputs come from a flaxc output directory (default: the acc example):
#       FLX_DIR=../examples/acc/out/dr   directory holding <Top>.v
#       FLX_TOP=acc                      top module (default: read from
#                                             <Top>.stats.json in FLX_DIR)
#   e.g.  FLX_DIR=../examples/gcd/out/dr genus -batch -files genus_flex_ic.tcl
# ----------------------------------------------------------------------------
# The flaxc netlist is already structural: it instantiates the abstract AL_*
# cells (spec 14.3). This script swaps the behavioural al_cells.v for
# al_cells_g3sc.v, which builds each AL cell from G3SC_T5 gates, and then
# keeps every one of those gates (preserve size_ok). The circuit is
# quasi-delay-insensitive and has no clock: Genus is only allowed to size
# cells and buffer nets, never to restructure logic -- removing an "useless"
# inverter pair or folding a C-element's feedback would break the handshake.
#
# All input collateral (.lib / .lef / RTL) is staged into a tmpfs RAM-backed
# directory before synthesis, so Genus never touches AFS/NFS on the hot path.
# ============================================================================

# ---------------- user paths (originals, on AFS) ----------------
set FLX_DIR [expr {[info exists ::env(FLX_DIR)] ? $::env(FLX_DIR) : "../examples/pipeline/out/dr"}]
if {[info exists ::env(FLX_TOP)]} {
    set TOP $::env(FLX_TOP)
} else {
    set stats [glob -nocomplain $FLX_DIR/*.stats.json]
    if {[llength $stats] != 1} {
        error "cannot infer top from $FLX_DIR (found [llength $stats] *.stats.json); set FLX_TOP"
    }
    set TOP [file rootname [file rootname [file tail [lindex $stats 0]]]]
}
set OUT  ./out
file mkdir $OUT
puts "INFO: flaxc design '$TOP' from $FLX_DIR"

set LIB_PATH  /opt/PDK/PragmaticPDK/G3SC_T5_v1.0.1/std_cells/G3SC_T5_v1.0.1/liberty
set LEF_PATH  /opt/PDK/PragmaticPDK/G3SC_T5_v1.0.1/std_cells/G3SC_T5_v1.0.1/lef
set TLEF_PATH /opt/PDK/PragmaticPDK/G3SC_T5_v1.0.1/routing_kit/4lm_vhvh-w1p4_v1.0.1/techlef

# Exact files we need (staging copies only these, not the whole kit dirs)
# LIB corner: typ_nom_1p50v_25c is the 1.5V-domain nominal (typical) corner. The
# kit also ships a 3.0V-domain set (typ_nom_3p00v_25c / slo_max_2p70v_-10c /
# fas_min_3p30v_55c) -- switch LIB_FILES (and the mmmc.tcl corners) together if
# this design targets the high-voltage rail instead (DRM Table 2: max VDD 3.3V+10%).
set LIB_FILES  { G3SC_T5_typ_nom_1p50v_25c_nldm.lib }
set TLEF_FILES { tech.lef }
set LEF_FILES  { G3SC_T5.lef G3SC_T5_sites.lef }
set RTL_FILES  [list $TOP.v]          ;# from FLX_DIR (never its al_cells.v)
set MAP_FILES  { al_cells_g3sc.v }    ;# from this flow/ directory


# ============================================================================
# tmpfs staging: copy inputs into RAM-backed storage
# ============================================================================
# /dev/shm is guaranteed tmpfs on Linux; /tmp usually is too but not always.
if {[file isdirectory /dev/shm] && [file writable /dev/shm]} {
    set STAGE_ROOT /dev/shm
} else {
    set STAGE_ROOT /tmp
}
set STAGE $STAGE_ROOT/genus_stage_$::env(USER)_[pid]
file mkdir $STAGE/lib $STAGE/lef $STAGE/rtl
puts "INFO: staging input collateral to tmpfs: $STAGE"

proc stage_files {src_dir files dst_dir} {
    foreach f $files {
        set src [file join $src_dir $f]
        if {![file exists $src]} {
            error "staging failed: $src does not exist"
        }
        file copy -force $src $dst_dir
    }
}

set t0 [clock seconds]
stage_files $LIB_PATH  $LIB_FILES  $STAGE/lib
stage_files $TLEF_PATH $TLEF_FILES $STAGE/lef
stage_files $LEF_PATH  $LEF_FILES  $STAGE/lef
stage_files $FLX_DIR   $RTL_FILES  $STAGE/rtl
stage_files [pwd]      $MAP_FILES  $STAGE/rtl
puts "INFO: staging done in [expr {[clock seconds] - $t0}] s"

# From here on, ONLY the staged copies are used.
set LIB_PATH  $STAGE/lib
set LEF_PATH  $STAGE/lef
set TLEF_PATH $STAGE/lef
set RTL       $STAGE/rtl

# ============================================================================
# multi-CPU
# ============================================================================
# Use all cores on this machine (cap if you share the box; license permitting).
if {[catch {exec nproc} NCPU]} { set NCPU 8 }
set_db max_cpus_per_server $NCPU
puts "INFO: using $NCPU CPUs for synthesis"

# ---------------- libraries ----------------
set_db init_lib_search_path $LIB_PATH
set_db init_hdl_search_path $RTL

# Timing library used to DRIVE optimization (worst-case / setup corner).
read_libs $LIB_FILES                              ;# -> timing_initialized

# Physical LEF -> enables physically-aware synthesis (better corr. with P&R).
# Tech LEF must be read alongside the cell LEF (defines SD/GATE/MT1/MT2 routing
# layers + via rules); without it Genus has no layer stack for placement blockages.
read_physical -lef [list $STAGE/lef/tech.lef $STAGE/lef/G3SC_T5.lef $STAGE/lef/G3SC_T5_sites.lef]

proc try_set_db {attr val} {
    if {[catch {set_db $attr $val} err]} {
        puts "WARN: set_db $attr $val failed on this Genus version -- $err"
        return 0
    }
    return 1
}

# Keep the process hierarchy (flx_<Proc> modules, one hinst per `inst` in the
# .flx top): innovus_pnr_new.tcl groups placement by those instances.
try_set_db auto_ungroup none

# ---------------- read & elaborate ----------------
read_hdl -sv [concat $MAP_FILES $RTL_FILES]
elaborate $TOP
current_design $TOP

# An unresolved AL_* cell means the design uses a cell al_cells_g3sc.v does
# not provide (AL_MUTEX2 has no gate-level G3SC_T5 equivalent).
check_design -unresolved > $OUT/${TOP}_unresolved.rpt
set fh [open $OUT/${TOP}_unresolved.rpt r]
set unres_rpt [read $fh]
close $fh
if {![string match "*No unresolved references*" $unres_rpt]} {
    error "unresolved references in $TOP -- see $OUT/${TOP}_unresolved.rpt"
}

# ---------------- freeze the asynchronous structure ----------------
# Every leaf instance at this point is a G3SC_T5 gate that came out of an AL
# cell wrapper. size_ok lets Genus up/down-size them (same function, so the
# handshake is unaffected) but forbids deleting, merging or restructuring.
set leaf [get_db insts]
set_db $leaf .preserve size_ok
puts "INFO: preserved [llength $leaf] G3SC_T5 instances (size_ok)"

# ---------------- constraints ----------------
read_sdc ./constraints.sdc

# Checkpoint: re-runs iterating on effort/constraints can start from here
# with `read_db $OUT/${TOP}_elab.db` instead of re-reading libs + elaborating.
write_db $OUT/${TOP}_elab.db

# ---------------- effort knobs ----------------
set_db syn_generic_effort high
set_db syn_map_effort     high
set_db syn_opt_effort     high

# ---------------- synthesize ----------------
# The netlist is mapped already at elaboration (syn_map refuses to run on it,
# SYNTH-27); these passes only resolve the port-alias assigns and fix DRVs
# (fanout/transition/cap) by sizing and buffering.
syn_generic
write_db $OUT/${TOP}_generic.db     ;# checkpoint after generic mapping
syn_opt

# Handshake rings are combinational loops; Genus breaks the ones the SDC has
# not already broken with cdn_loop_breaker pseudo-cells. Those must not end
# up in the netlist Innovus reads (nor in the count below).
catch { remove_cdn_loop_breaker }

# ---------------- structure sanity check ----------------
# The cell count must be at least the flaxc decomposition of the AL cells
# (buffers may be added, nothing may be removed).
if {[catch {
    set n_final [llength [get_db insts]]
    puts "INFO: leaf instances after synthesis: $n_final (elaborated: [llength $leaf])"
    if {$n_final < [llength $leaf]} {
        puts "WARN: synthesis removed cells from the asynchronous netlist -- check preserve."
    }
} err]} {
    puts "WARN: could not count instances -- $err"
}

# ---------------- reports ----------------
report_timing -nworst 10 > $OUT/${TOP}_syn_timing.rpt
report_area              > $OUT/${TOP}_syn_area.rpt
report_gates             > $OUT/${TOP}_syn_gates.rpt
report_power             > $OUT/${TOP}_syn_power.rpt
report_qor               > $OUT/${TOP}_syn_qor.rpt
check_design             > $OUT/${TOP}_syn_check.rpt
check_timing_intent      > $OUT/${TOP}_syn_timing_intent.rpt

# ---------------- handoff to Innovus ----------------
write_hdl                  > $OUT/${TOP}_syn.v        ;# gate netlist
write_sdc                  > $OUT/${TOP}_syn.sdc      ;# propagated constraints
write_sdf -timescale ns    > $OUT/${TOP}_syn.sdf      ;# (optional) gate-level sim

# ---------------- cleanup staged tmpfs copies ----------------
# Comment this out if you want to reuse the staged files across runs
# (e.g. keep libs hot in RAM while iterating on RTL/constraints).
file delete -force $STAGE
puts "INFO: removed tmpfs staging dir $STAGE"

puts "SYNTHESIS DONE -> $OUT/${TOP}_syn.v"

# ---------------- clean up genus.log* / genus.cmd* ----------------
# Genus drops a numbered genus.log<N>/.cmd<N> into the run directory every
# run. Copy this run's (the newest of each kind) to $OUT/logs, then delete
# them all so flow/ stays clean. The live log is still being written, so the
# copy misses only the tool's exit banner. Set CLEAN_TOOL_LOGS 0 to keep them.
set CLEAN_TOOL_LOGS 1
proc clean_tool_logs {tool keep_dir} {
    array set newest {}
    set all {}
    foreach f [glob -nocomplain -types f $tool.*] {
        if {![regexp "^$tool\\.(log|logv|cmd)\\d*\$" $f -> kind]} continue
        lappend all $f
        if {![info exists newest($kind)] || [file mtime $f] > [file mtime $newest($kind)]} {
            set newest($kind) $f
        }
    }
    if {![llength $all]} return
    file mkdir $keep_dir
    foreach kind [array names newest] {
        file copy -force $newest($kind) [file join $keep_dir $tool.$kind]
    }
    file delete -force {*}$all
    puts "INFO: kept this run's $tool logs in $keep_dir, removed [llength $all] files from [pwd]"
}
if {$CLEAN_TOOL_LOGS} { clean_tool_logs genus $OUT/logs }
