// al_cells_v.cpp -- simulation models of the abstract cells (spec 7.4, 7.5,
// 14.3), embedded as text and written out as al_cells.v.
//
// Every instance draws its own propagation delay once at time 0 from a
// shared, seeded PRNG (package flx_rng) and uses transport delays, so
// glitches propagate. Plusargs: +flx_seed=<n> +flx_dmin=<n> +flx_dmax=<n>.
#include "verilog.h"

namespace flax {

const char* alCellsVerilog() {
    return R"V(// al_cells.v -- behavioural models of the flaxc abstract cells (spec 14.3)
//
// Plusargs:
//   +flx_seed=<n>   PRNG seed (default 1); same seed => same delays
//   +flx_dmin=<n>   minimum per-instance delay (default 10)
//   +flx_dmax=<n>   maximum per-instance delay (default 10)
// Each cell instance samples one delay d in [dmin, dmax] at time 0 and
// drives its output through a transport delay (`<= #d`), so every input
// glitch reaches the output. Requires Icarus Verilog with -g2012.
`timescale 1ns/1ns

package flx_rng;
  integer seed = 0;
  integer dmin = 10;
  integer dmax = 10;
  integer inited = 0;
  // Bumped by every cell output transition. The testbench watchdog uses it
  // to tell "quiet" from "busy with internal work" (spec 16.2).
  integer activity = 0;

  function automatic void init();
    integer k;
    if (!inited) begin
      inited = 1;
      if (!$value$plusargs("flx_seed=%d", seed)) seed = 1;
      if (!$value$plusargs("flx_dmin=%d", dmin)) dmin = 10;
      if (!$value$plusargs("flx_dmax=%d", dmax)) dmax = 10;
      if (dmin < 1) dmin = 1;
      if (dmax < dmin) dmax = dmin;
      seed = (seed * 7919 + 104729) & 32'h7fffffff;
      for (k = 0; k < 8; k = k + 1) seed = (seed * 1103515245 + 12345) & 32'h7fffffff;
    end
  endfunction

  // 31-bit LCG; returns a non-negative integer.
  function automatic integer nextRand();
    init();
    seed = (seed * 1103515245 + 12345) & 32'h7fffffff;
    return (seed >> 8) & 32'h007fffff;
  endfunction

  function automatic integer randDelay();
    integer r;
    r = nextRand();
    return dmin + (r % (dmax - dmin + 1));
  endfunction
endpackage

module AL_INV(input A, output reg Y);
  import flx_rng::*;
  integer d;
  initial begin d = randDelay(); Y = 1'bx; end
  always @(A) begin activity = activity + 1; Y <= #d ~A; end
endmodule

module AL_AND2(input A, input B, output reg Y);
  import flx_rng::*;
  integer d;
  initial begin d = randDelay(); Y = 1'bx; end
  always @(A or B) begin activity = activity + 1; Y <= #d (A & B); end
endmodule

module AL_OR2(input A, input B, output reg Y);
  import flx_rng::*;
  integer d;
  initial begin d = randDelay(); Y = 1'bx; end
  always @(A or B) begin activity = activity + 1; Y <= #d (A | B); end
endmodule

module AL_NOR2(input A, input B, output reg Y);
  import flx_rng::*;
  integer d;
  initial begin d = randDelay(); Y = 1'bx; end
  always @(A or B) begin activity = activity + 1; Y <= #d ~(A | B); end
endmodule

module AL_NAND2(input A, input B, output reg Y);
  import flx_rng::*;
  integer d;
  initial begin d = randDelay(); Y = 1'bx; end
  always @(A or B) begin activity = activity + 1; Y <= #d ~(A & B); end
endmodule

module AL_NAND3(input A, input B, input C, output reg Y);
  import flx_rng::*;
  integer d;
  initial begin d = randDelay(); Y = 1'bx; end
  always @(A or B or C) begin activity = activity + 1; Y <= #d ~(A & B & C); end
endmodule

module AL_NOR3(input A, input B, input C, output reg Y);
  import flx_rng::*;
  integer d;
  initial begin d = randDelay(); Y = 1'bx; end
  always @(A or B or C) begin activity = activity + 1; Y <= #d ~(A | B | C); end
endmodule

// And-or-invert: Y = ~((A1 & A2) | B).
module AL_AOI21(input A1, input A2, input B, output reg Y);
  import flx_rng::*;
  integer d;
  initial begin d = randDelay(); Y = 1'bx; end
  always @(A1 or A2 or B) begin activity = activity + 1; Y <= #d ~((A1 & A2) | B); end
endmodule

// And-or-invert: Y = ~((A1 & A2) | (B1 & B2)).
module AL_AOI22(input A1, input A2, input B1, input B2, output reg Y);
  import flx_rng::*;
  integer d;
  initial begin d = randDelay(); Y = 1'bx; end
  always @(A1 or A2 or B1 or B2) begin activity = activity + 1; Y <= #d ~((A1 & A2) | (B1 & B2)); end
endmodule

// Muller C-element with asynchronous reset to 0.
module AL_C2(input A, input B, input RST, output reg Y);
  import flx_rng::*;
  integer d;
  reg q;
  initial begin d = randDelay(); Y = 1'bx; q = 1'bx; end
  always @(A or B or RST) begin
    if (RST === 1'b1) q = 1'b0;
    else if (A === 1'b1 && B === 1'b1) q = 1'b1;
    else if (A === 1'b0 && B === 1'b0) q = 1'b0;
    // otherwise hold
  end
  always @(q) begin activity = activity + 1; Y <= #d q; end
endmodule

// 3-input Muller C-element with asynchronous reset to 0.
module AL_C3(input A, input B, input C, input RST, output reg Y);
  import flx_rng::*;
  integer d;
  reg q;
  initial begin d = randDelay(); Y = 1'bx; q = 1'bx; end
  always @(A or B or C or RST) begin
    if (RST === 1'b1) q = 1'b0;
    else if (A === 1'b1 && B === 1'b1 && C === 1'b1) q = 1'b1;
    else if (A === 1'b0 && B === 1'b0 && C === 1'b0) q = 1'b0;
    // otherwise hold
  end
  always @(q) begin activity = activity + 1; Y <= #d q; end
endmodule

// Asymmetric C-element: Y rises when A and B are both 1 and falls when B
// falls, whatever A does. YN is the complement and switches first. No reset:
// B is a channel rail, which is 0 during reset.
module AL_AC2(input A, input B, output reg Y, output reg YN);
  import flx_rng::*;
  integer d, dy;
  reg q;
  initial begin d = randDelay(); dy = randDelay(); Y = 1'bx; YN = 1'bx; q = 1'bx; end
  always @(A or B) begin
    if (B === 1'b0) q = 1'b0;
    else if (A === 1'b1 && B === 1'b1) q = 1'b1;
    // otherwise hold
  end
  always @(q) begin activity = activity + 1; YN <= #d ~q; end
  always @(YN) begin activity = activity + 1; Y <= #dy ~YN; end
endmodule

// Set/reset latch with active-low inputs: two cross-coupled NAND gates, each
// with its own delay. SN and RN are never low together. RSTN is the inverted
// reset; SN and RN are high while it is low.
module AL_SRN #(parameter INIT = 0) (input SN, input RN, input RSTN, output reg Q, output reg QN);
  import flx_rng::*;
  integer dq, dqn;
  initial begin dq = randDelay(); dqn = randDelay(); Q = 1'bx; QN = 1'bx; end
  always @(SN or QN or RSTN) begin activity = activity + 1; Q <= #dq ~(SN & QN & (INIT ? RSTN : 1'b1)); end
  always @(RN or Q or RSTN) begin activity = activity + 1; QN <= #dqn ~(RN & Q & (INIT ? 1'b1 : RSTN)); end
endmodule

// Reset-dominant set/reset latch. QN is the complement through its own
// delay, so it may lag Q (spec TA1).
module AL_SRL #(parameter INIT = 0) (input S, input R, input RST, output reg Q, output reg QN);
  import flx_rng::*;
  integer d, d2;
  reg q;
  initial begin d = randDelay(); d2 = randDelay(); Q = 1'bx; QN = 1'bx; q = 1'bx; end
  always @(S or R or RST) begin
    if (RST === 1'b1) q = INIT[0];
    else if (R === 1'b1) q = 1'b0;
    else if (S === 1'b1) q = 1'b1;
    // otherwise hold
  end
  always @(q) begin
    activity = activity + 1;
    Q <= #d q;
    QN <= #d2 ~q;
  end
endmodule

// Mutual exclusion element (spec 7.5). Grants one of two requests; a
// simultaneous arrival is resolved by the shared PRNG. A grant is released
// only after its request falls, and the other request is granted only
// after the first grant has actually fallen.
module AL_MUTEX2(input R1, input R2, output reg G1, output reg G2);
  import flx_rng::*;
  integer d;
  reg g1n, g2n;
  initial begin d = randDelay(); G1 = 1'b0; G2 = 1'b0; g1n = 1'b0; g2n = 1'b0; end
  always @(R1 or R2 or G1 or G2) begin
    if (g1n && R1 !== 1'b1) g1n = 1'b0;
    if (g2n && R2 !== 1'b1) g2n = 1'b0;
    if (!g1n && !g2n && G1 !== 1'b1 && G2 !== 1'b1) begin
      if (R1 === 1'b1 && R2 === 1'b1) begin
        if (nextRand() % 2) g1n = 1'b1; else g2n = 1'b1;
      end else if (R1 === 1'b1) g1n = 1'b1;
      else if (R2 === 1'b1) g2n = 1'b1;
    end
    activity = activity + 1;
    G1 <= #d g1n;
    G2 <= #d g2n;
  end
endmodule

module AL_TIELO(output Y);
  assign Y = 1'b0;
endmodule
)V";
}

}  // namespace flax
