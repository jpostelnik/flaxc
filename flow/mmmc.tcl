# ============================================================================
# mmmc.tcl  -- Multi-Mode Multi-Corner view definition for Innovus
#   IMPORTANT: keep each command on ONE line. Line-continuation with '\' breaks
#   if there is any trailing whitespace after the backslash, which makes Innovus
#   see e.g. "create_library_set -name LS" with no -timing (TCLCMD-982).
#
#   This is a minimal single-corner setup (typ_nom, 1.5V/25C) so the flow runs
#   end-to-end with only the library you already have. For signoff, add the
#   slo_max (setup) and fas_min (hold) corners from the same voltage domain --
#   see bottom. The routing kit ships ONE qrcTechFile (no separate cworst/cbest
#   variants), so all delay corners share it and are distinguished by
#   temperature/library only.
# ============================================================================

set PDK  /opt/PDK/PragmaticPDK/G3SC_T5_v1.0.1/std_cells/G3SC_T5_v1.0.1/liberty
set QRC  /opt/PDK/PragmaticPDK/G3SC_T5_v1.0.1/routing_kit/4lm_vhvh-w1p4_v1.0.1/qrcTechFile/qrcTechFile

# ---- timing library set (one PVT corner; typ_nom 1.5V/25C for now) ----
create_library_set -name LS_tt -timing [list $PDK/G3SC_T5_typ_nom_1p50v_25c_nldm.lib]

# ---- constraint mode (the SDC written by Genus) ----
# TOP is set by innovus_pnr_new.tcl before init_design sources this file.
if {![info exists TOP]} { set TOP Pipeline }
create_constraint_mode -name CM_func -sdc_files [list ./out/${TOP}_syn.sdc]

# ---- delay corner ----
create_rc_corner -name default_rc_corner -qx_tech_file $QRC -temperature 25
create_delay_corner -name DC_tt -library_set LS_tt -rc_corner default_rc_corner

# ---- analysis views (reuse the one corner for both setup and hold for now) ----
create_analysis_view -name AV_setup -constraint_mode CM_func -delay_corner DC_tt
create_analysis_view -name AV_hold  -constraint_mode CM_func -delay_corner DC_tt

# ---- activate ----
set_analysis_view -setup {AV_setup} -hold {AV_hold}

# ============================================================================

# SIGNOFF UPGRADE (uncomment once the design is stable -- adds the real
# setup/hold corners from the 1.5V domain; use the _2p70v/_3p30v files instead
# if this design targets the 3.0V domain):

#   create_library_set -name LS_ss -timing [list $PDK/G3SC_T5_slo_max_1p35v_-10c_nldm.lib]

#   create_library_set -name LS_ff -timing [list $PDK/G3SC_T5_fas_min_1p65v_55c_nldm.lib]

#   create_rc_corner -name RC_ss -qx_tech_file $QRC -temperature -10
#   create_rc_corner -name RC_ff -qx_tech_file $QRC -temperature 55

#   create_delay_corner -name DC_slow -library_set LS_ss -rc_corner RC_ss

#   create_delay_corner -name DC_fast -library_set LS_ff -rc_corner RC_ff

#   create_analysis_view -name AV_setup -constraint_mode CM_func -delay_corner DC_slow

#   create_analysis_view -name AV_hold  -constraint_mode CM_func -delay_corner DC_fast

#   set_analysis_view -setup {AV_setup} -hold {AV_hold}

# ============================================================================
