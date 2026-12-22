// fnirsi-fm R3-b: RADIO IQ frame ring (per the RADIO FPGA spec) — 16 BSRAM SDPB 2048 × 8.
// A ring word is 128 bits = 16 bytes; block j stores byte j of every word (one byte "lane" each), so there is no selection between blocks
// on read: all 16 blocks read one address, the output is 128 bits at once. 2 048 words in total; 5 slots × 384 = 1 920 are used.
// Write (SCLK clock): we[j] — write byte j at address wa (an IQ sample = 4 bytes of one quarter of a word; header — all 16 at once).
// Read (SCLK clock): address ra is the unload register; output q is the block register (READ_MODE = 1): q at the address that was on ra two cycles
// ago; while ra does not change, q holds (the unload keeps the address for 8 cycles). There is no distributed memory (base README, No. 207).
module rad_ring (
    input          clk,
    input  [15:0]  we,
    input  [10:0]  wa,
    input  [127:0] di,
    input  [10:0]  ra,
    output [127:0] q
);
    genvar j;
    generate for (j = 0; j < 16; j = j + 1) begin : gb
        wire [31:0] dq;
        SDPB #(.READ_MODE(1'b1), .BIT_WIDTH_0(8), .BIT_WIDTH_1(8), .RESET_MODE("SYNC"), .BLK_SEL_0(3'b000), .BLK_SEL_1(3'b000)) m (
            .CLKA(clk), .CEA(we[j]), .RESETA(1'b0), .CLKB(clk), .CEB(1'b1), .RESETB(1'b0), .OCE(1'b1),
            .BLKSELA(3'b000), .BLKSELB(3'b000), .ADA({wa, 3'b000}), .ADB({ra, 3'b000}),
            .DI({24'd0, di[8*j +: 8]}), .DO(dq));
        assign q[8*j +: 8] = dq[7:0];
    end endgenerate
endmodule
