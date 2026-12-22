// fnirsi-fm R3-a: cos / -sin table of variant R — one BSRAM block 1K x 18, two reads per cycle (ports A and B).
// Word a = {COS[a] (9 bits, [17:9]), NSIN[a] (9 bits, [8:0])}, two's complement; contents — rad_lut_init.vh (gen_lut.py,
// from ddc.lo_tables of the reference), read only, set by the bitstream.
// Latency 2 cycles: the address is taken by edge 1, the output comes from the output register (READ_MODE = 1) after edge 2.
// There is no distributed memory (base rule: Gowin SSRAM reset bug) — the design uses only DPX9B.
// `RAD_LUT_BEH` — behavioural model ONLY for simulation (same latency, table from rad_lut.hex); without it the simulation
// needs DPX9B from Gowin prim_sim.v (run_ddc.sh runs both variants).
module rad_lut2 (
    input             clk,
    input      [9:0]  a0, a1,
    output     [17:0] d0, d1
);
`ifdef RAD_LUT_BEH
`ifndef RAD_LUT_HEX
`define RAD_LUT_HEX "rad_lut.hex"
`endif
    reg [17:0] mem [0:1023];
    initial $readmemh(`RAD_LUT_HEX, mem);
    reg [9:0]  ra0 = 0, ra1 = 0;
    reg [17:0] q0 = 0, q1 = 0;
    always @(posedge clk) begin ra0 <= a0; ra1 <= a1; q0 <= mem[ra0]; q1 <= mem[ra1]; end
    assign d0 = q0;
    assign d1 = q1;
`else
    DPX9B #(
`include "rad_lut_init.vh"
        .READ_MODE0(1'b1), .READ_MODE1(1'b1), .WRITE_MODE0(2'b00), .WRITE_MODE1(2'b00),
        .BIT_WIDTH_0(18), .BIT_WIDTH_1(18), .BLK_SEL_0(3'b000), .BLK_SEL_1(3'b000), .RESET_MODE("SYNC")
    ) m (
        .CLKA(clk), .CEA(1'b1), .OCEA(1'b1), .RESETA(1'b0), .WREA(1'b0), .BLKSELA(3'b000), .ADA({a0, 4'b0000}), .DIA(18'd0), .DOA(d0),
        .CLKB(clk), .CEB(1'b1), .OCEB(1'b1), .RESETB(1'b0), .WREB(1'b0), .BLKSELB(3'b000), .ADB({a1, 4'b0000}), .DIB(18'd0), .DOB(d1)
    );
`endif
endmodule
