// fnirsi-fm R3-b: delay of the sample word by 2 SCLK cycles in BSRAM (instead of 2 × 64 flip-flops x1, x2 in rad_ddc; RADIO resources).
// SDPB 512 × 32 in bypass mode (READ_MODE 0): edge k writes d at address a and reads address a − 1 (written by edge k − 1),
// after edge k the output holds d taken by edge k − 1: exactly like two registers in a row. Write and read addresses never coincide.
// Before the first writes the output is 0 (like the initial value of flip-flops). `RAD_LUT_BEH` — behavioural model (two registers) only for
// simulation without Gowin prim_sim.v. There is no distributed memory.
module rad_dly2 #(parameter integer W = 64) (
    input            clk,
    input  [W-1:0]   d,
    output [W-1:0]   q
);
`ifdef RAD_LUT_BEH
    reg [W-1:0] r1 = 0, r2 = 0;
    always @(posedge clk) begin r1 <= d; r2 <= r1; end
    assign q = r2;
`else
    reg [8:0] wa = 9'd0, ra = 9'd511;
    always @(posedge clk) begin wa <= wa + 1'b1; ra <= wa; end
    genvar j;
    generate for (j = 0; j < W / 32; j = j + 1) begin : gb
        SDPB #(.READ_MODE(1'b0), .BIT_WIDTH_0(32), .BIT_WIDTH_1(32), .RESET_MODE("SYNC"), .BLK_SEL_0(3'b000), .BLK_SEL_1(3'b000)) m (
            .CLKA(clk), .CEA(1'b1), .RESETA(1'b0), .CLKB(clk), .CEB(1'b1), .RESETB(1'b0), .OCE(1'b1),
            .BLKSELA(3'b000), .BLKSELB(3'b000), .ADA({wa, 1'b0, 4'b1111}), .ADB({ra, 5'b00000}),
            .DI(d[32*j +: 32]), .DO(q[32*j +: 32]));
    end endgenerate
`endif
endmodule
