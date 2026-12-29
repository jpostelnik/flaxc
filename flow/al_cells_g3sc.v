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
//   AL_C3  : c_fb/A2   (same)
//   AL_AC2 : c_fb/A2   (same)
//   AL_SRL : l_fb/A2   (Q fed back into the hold term)
//   AL_SRN : l_fb/A2   (Q fed back into the QN gate)
//
// AL_MUTEX2 is deliberately NOT provided: a mutex needs an analog
// metastability filter that G3SC_T5 does not have (docs/09-cellmap.md).
// A design that uses one fails check_design -unresolved in Genus.
// ============================================================================

module AL_INV(input A, output Y);
  INV_X1RL_T5 u (.A(A), .Y(Y));
endmodule

module AL_NAND2(input A, input B, output Y);
  NAND2_X1RL_T5 u (.A1(A), .A2(B), .Y(Y));
endmodule

module AL_NAND3(input A, input B, input C, output Y);
  NAND3_X1RL_T5 u (.A1(A), .A2(B), .A3(C), .Y(Y));
endmodule

module AL_NOR3(input A, input B, input C, output Y);
  NOR3_X1RL_T5 u (.A1(A), .A2(B), .A3(C), .Y(Y));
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

module AL_AOI21(input A1, input A2, input B, output Y);
  AOI21_X1RL_T5 u (.A1(A1), .A2(A2), .B(B), .Y(Y));
endmodule

module AL_AOI22(input A1, input A2, input B1, input B2, output Y);
  AOI22_X1RL_T5 u (.A1(A1), .A2(A2), .B1(B1), .B2(B2), .Y(Y));
endmodule

// Muller C-element, asynchronous reset to 0:
//   Y+ = !RST & (A&B | (A|B)&Y)
// The AOI22 takes A and B directly, so no separate AND gate is needed.
module AL_C2(input A, input B, input RST, output Y);
  wire any, nxt_n;
  OR2_X1RL_T5   c_or  (.A1(A),   .A2(B),  .Y(any));
  AOI22_X1RL_T5 c_fb  (.A1(any), .A2(Y),  .B1(A), .B2(B), .Y(nxt_n));
  NOR2_X1RL_T5  c_out (.A1(nxt_n), .A2(RST), .Y(Y));
endmodule

// 3-input Muller C-element, asynchronous reset to 0:
//   Y+ = !RST & (A&B&C | (A|B|C)&Y)
// Same structure as AL_C2; the feedback gate keeps the name c_fb so the
// constraints.sdc loop break (c_fb/A2) covers it too.
module AL_C3(input A, input B, input C, input RST, output Y);
  wire any, ab, nxt_n;
  OR3_X1RL_T5   c_or  (.A1(A),   .A2(B),  .A3(C), .Y(any));
  AND2_X1RL_T5  c_and (.A1(A),   .A2(B),  .Y(ab));
  AOI22_X1RL_T5 c_fb  (.A1(any), .A2(Y),  .B1(ab), .B2(C), .Y(nxt_n));
  NOR2_X1RL_T5  c_out (.A1(nxt_n), .A2(RST), .Y(Y));
endmodule

// Asymmetric C-element for receives (A = request, B = channel rail):
//   Y+ = B & (A | Y)
// It needs no reset: B is 0 during reset (spec 7.3), which forces Y to 0.
module AL_AC2(input A, input B, output Y, output YN);
  AOI22_X1RL_T5 c_fb  (.A1(B), .A2(Y), .B1(B), .B2(A), .Y(YN));
  INV_X1RL_T5   c_out (.A(YN), .Y(Y));
endmodule

// Set/reset latch with active-low inputs, cross-coupled NANDs. SN and RN are
// both 1 while RSTN is 0. Q and QN are both observed by the write-completion
// gate, so this latch needs no timing assumption of its own.
module AL_SRN #(parameter INIT = 0) (input SN, input RN, input RSTN, output Q, output QN);
  generate
    if (INIT == 0) begin : g_init0
      NAND2_X1RL_T5 l_q  (.A1(SN), .A2(QN), .Y(Q));
      NAND3_X1RL_T5 l_fb (.A1(RN), .A2(Q),  .A3(RSTN), .Y(QN));
    end else begin : g_init1
      NAND3_X1RL_T5 l_q  (.A1(SN), .A2(QN), .A3(RSTN), .Y(Q));
      NAND2_X1RL_T5 l_fb (.A1(RN), .A2(Q),  .Y(QN));
    end
  endgenerate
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
