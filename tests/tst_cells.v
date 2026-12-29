// tst_cells.v -- wrapper "library" for T-MAP: each TST cell wraps the AL model.
module TST_INV(input A, output Y);    AL_INV u (.A(A), .Y(Y)); endmodule
module TST_NAND2(input A, input B, output Y); AL_NAND2 u (.A(A), .B(B), .Y(Y)); endmodule
module TST_NAND3(input A, input B, input C, output Y); AL_NAND3 u (.A(A), .B(B), .C(C), .Y(Y)); endmodule
module TST_NOR3(input A, input B, input C, output Y); AL_NOR3 u (.A(A), .B(B), .C(C), .Y(Y)); endmodule
module TST_AND2(input A, input B, output Y); AL_AND2 u (.A(A), .B(B), .Y(Y)); endmodule
module TST_OR2(input A, input B, output Y);  AL_OR2 u (.A(A), .B(B), .Y(Y)); endmodule
module TST_NOR2(input A, input B, output Y); AL_NOR2 u (.A(A), .B(B), .Y(Y)); endmodule
module TST_AOI21(input A1, input A2, input B, output Y); AL_AOI21 u (.A1(A1), .A2(A2), .B(B), .Y(Y)); endmodule
module TST_AOI22(input A1, input A2, input B1, input B2, output Y); AL_AOI22 u (.A1(A1), .A2(A2), .B1(B1), .B2(B2), .Y(Y)); endmodule
module TST_TIELO(output Y);           AL_TIELO u (.Y(Y)); endmodule
module TST_MUTEX2(input R1, input R2, output G1, output G2); AL_MUTEX2 u (.R1(R1), .R2(R2), .G1(G1), .G2(G2)); endmodule
