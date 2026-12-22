// mcpscope K2 (FAST), F2-A: SCLK byte pairs → output FIFO write on PCLK — the frm_pclk module from patch/fpga/scope9/blk/frm_csi.v
// unchanged (lines 102-124 of the source).
// frm_pclk — byte pairs from SCLK into s9_fifo writes on PCLK (SCLK = PCLK / 2, edges coincide): the same technique as the Rice
// encoder in s9_stream (scope8 0xC2D9): the PCLK phase within an SCLK cycle via the PCLK falling edge and a register; the second
// byte goes into a PCLK register.
module frm_pclk (
    input        sclk, pclk,
    input        v,                      // SCLK: byte pair
    input  [7:0] b0, b1,
    output       we,                     // PCLK: byte write into s9_fifo
    output [7:0] din
);
    // tg — a dedicated register next to tg_n (the SCLK → PCLK falling edge path is half a PCLK cycle): Gowin merged it with wcnt[0] of s9_word (fc_p4, 4.0 ns)
    reg tg /* synthesis syn_preserve = 1 */ = 0;
    reg tg_n = 0, tg_p = 0, fr = 0;
    always @(posedge sclk) tg <= ~tg;
    always @(negedge pclk) tg_n <= tg;
    always @(posedge pclk) begin tg_p <= tg_n; fr <= tg_n ~^ tg_p; end
    reg [7:0] b1p = 0; reg vp = 0;
    always @(posedge pclk) if (fr) begin b1p <= b1; vp <= v; end
    // the output is a register (one PCLK cycle later): the fr → FIFO write (wp/wg) path through the stream source select was 8.9 ns against 8.4
    reg we_r = 0; reg [7:0] din_r = 0;
    always @(posedge pclk) begin we_r <= fr ? v : vp; din_r <= fr ? b0 : b1p; end
    assign we = we_r;
    assign din = din_r;
endmodule
