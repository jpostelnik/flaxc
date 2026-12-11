// ============================================================================
// al_cells_g3sc.v  -- flaxc abstract cells (AL_*) mapped onto G3SC_T5 cells
//
// The flaxc netlist (e.g. examples/pipeline/out/dr/Pipeline.v) instantiates
// the eight abstract cells of spec 14.3. out/<x>/al_cells.v holds their
// *behavioural* models (random delays, packages) and cannot be synthesized,
// so genus_flex_ic.tcl reads this file in its place. Every module here is a
// purely structural wrapper around G3SC_T5 library cells; Genus marks all of
// them preserve (size_ok), so no hazard-relevant structure is restructured
// away (inverter pairs in the control templates, C-element feedback, ...).
//
// Feedback gates have fixed instance names that constraints.sdc keys on to
// break the local timing loops:
//   AL_C2  : c_fb/A2   (Y fed back into the majority term)
//   AL_SRL : l_fb/A2   (Q fed back into the hold term)
//
// AL_MUTEX2 is deliberately NOT provided: a mutex needs an analog
// metastability filter that G3SC_T5 does not have (docs/09-cellmap.md).
// A design that uses one fails check_design -unresolved in Genus.
// ============================================================================

module AL_INV(input A, output Y);
  INV_X1RL_T5 u (.A(A), .Y(Y));
endmodule

module AL_AND2(input A, input B, output Y);
  AND2_X1RL_T5 u (.A1(A), .A2(B), .Y(Y));
endmodule

module AL_OR2(input A, input B, output Y);
  OR2_X1RL_T5 u (.A1(A), .A2(B), .Y(Y));
endmodule

module AL_NOR2(input A, input B, output Y);
  NOR2_X1RL_T5 u (.A1(A), .A2(B), .Y(Y));
endmodule

module AL_TIELO(output Y);
  TIELO_T5 u (.Y(Y));
endmodule

// Muller C-element, asynchronous reset to 0:
//   Y+ = !RST & (A&B | (A|B)&Y)
module AL_C2(input A, input B, input RST, output Y);
  wire any, all, nxt_n;
  OR2_X1RL_T5   c_or  (.A1(A),   .A2(B),  .Y(any));
  AND2_X1RL_T5  c_and (.A1(A),   .A2(B),  .Y(all));
  AOI21_X1RL_T5 c_fb  (.A1(any), .A2(Y),  .B(all), .Y(nxt_n));
  NOR2_X1RL_T5  c_out (.A1(nxt_n), .A2(RST), .Y(Y));
endmodule

// Reset-dominant set/reset latch (R beats S, RST forces INIT):
//   q+ = RST ? INIT : !R & (S | q)
// QN goes through its own inverter, so it may lag Q (spec TA1).
module AL_SRL #(parameter INIT = 0) (input S, input R, input RST, output Q, output QN);
  wire hold_n;
  NOR2_X1RL_T5 l_fb (.A1(S), .A2(Q), .Y(hold_n));       // !(S | q)
  generate
    if (INIT == 0) begin : g_init0
      NOR3_X1RL_T5 l_out (.A1(RST), .A2(R), .A3(hold_n), .Y(Q));
    end else begin : g_init1
      wire keep;
      NOR2_X1RL_T5 l_keep (.A1(R),   .A2(hold_n), .Y(keep));
      OR2_X1RL_T5  l_out  (.A1(RST), .A2(keep),   .Y(Q));
    end
  endgenerate
  INV_X1RL_T5 l_qn (.A(Q), .Y(QN));
endmodule
