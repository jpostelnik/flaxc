// tst_cells.v -- wrapper "library" for T-MAP: each TST cell wraps the AL model.
module TST_INV(input A, output Y);    AL_INV u (.A(A), .Y(Y)); endmodule
module TST_AND2(input A, input B, output Y); AL_AND2 u (.A(A), .B(B), .Y(Y)); endmodule
module TST_OR2(input A, input B, output Y);  AL_OR2 u (.A(A), .B(B), .Y(Y)); endmodule
module TST_NOR2(input A, input B, output Y); AL_NOR2 u (.A(A), .B(B), .Y(Y)); endmodule
module TST_TIELO(output Y);           AL_TIELO u (.Y(Y)); endmodule
module TST_MUTEX2(input R1, input R2, output G1, output G2); AL_MUTEX2 u (.R1(R1), .R2(R2), .G1(G1), .G2(G2)); endmodule
