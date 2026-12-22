// mcpscope K1, common base (part A): generator (a common block; not present in every design: parameter GEN in mcb_base).
// Based on the scope8 0xC2DC generator (patch/fpga/scope/scope8.v:518-548, worked on the device) and f0_gen of the F0 draft (GEN = 1):
// a 2,048-point waveform in 2 memory blocks, played back in a loop on the DAC clock (input clk_dac, pin 3), output dac_d 14 bits.
//   0x0900 W  bit 0 — output enabled; bit 1 — reset of the waveform read address (pulse); R bit 0
//   0x0901 R  bit 0 — output enabled (as seen by the DAC clock), bit 1 — waveform loaded: the last address (0x0903) was written,
//             then a sample at that last address (F1-S return 1: previously "at least one sample"); writing 0x0903 clears the flag
//   0x0902/03 RW last waveform address (low byte first; applied on the write of the high byte)
//   0x1000…0x1FFF W waveform: sample i — 2 bytes at addresses 0x1000 + 2i (low), 0x1001 + 2i (high, 6 bits; applies the sample)
// Before enabling and before a waveform is loaded, the DAC gets mid-scale 8192 (s8:545); after the design loads the output is off.
// F1-S return 1 (F1 review B-1): the DAC is driven only when "output enabled" AND "waveform loaded" (the flag is transferred
// to the DAC clock domain by two registers, like "output enabled"); previously with 0x0900 = 1 and no waveform the waveform
// memory was played — on Gowin that is zeros (UG285E:683-687), DAC code 0.
module mcb_gen (
    input             sclk, clk_dac,
    input             wr, input [15:0] wa, input [7:0] wd, input [15:0] ra,
    output reg [7:0]  rq = 0,
    output     [13:0] dac_d
);
    localparam integer AWG = 11;
    reg on = 0, rrst = 0, loaded = 0, got_last = 0; reg [7:0] lo = 0, ll_lo = 0; reg [AWG-1:0] last = {AWG{1'b1}};
    reg gwr = 0; reg [AWG-1:0] gwa = 0; reg [13:0] gwd = 0;
    reg [1:0] on_d1 = 0;
    wire [15:0] lastx = {{(16-AWG){1'b0}}, last};
    reg on_dac = 1'b0;                      // copy of "output enabled" from the DAC domain (for 0x0901)
    always @(posedge sclk) begin
        gwr <= 0; rrst <= 0;
        if (wr) begin
            if (wa == 16'h0900) begin on <= wd[0]; rrst <= wd[1]; end
            if (wa == 16'h0902) ll_lo <= wd;
            if (wa == 16'h0903) begin last <= {wd[AWG-9:0], ll_lo}; got_last <= 1; loaded <= 1'b0; end
            if (wa[15:12] == 4'h1) begin
                if (!wa[0]) lo <= wd;
                else begin gwd <= {wd[5:0], lo}; gwa <= wa[AWG:1]; gwr <= 1; if (got_last && wa[AWG:1] == last) loaded <= 1'b1; end
            end
        end
        on_d1 <= {on_d1[0], on_dac};
        case (ra)
            16'h0900: rq <= {7'd0, on};
            16'h0901: rq <= {6'd0, loaded, on_d1[1]};
            16'h0902: rq <= lastx[7:0];
            16'h0903: rq <= lastx[15:8];
            default: rq <= 8'h00;
        endcase
    end
    // ---- waveform memory: 2 blocks of 1,024 samples (as in scope8)
    reg [AWG-1:0] gra = 0;
    wire [31:0] gdo [0:1];
    genvar gb;
    generate for (gb = 0; gb < 2; gb = gb + 1) begin : gm
        SDPB #(.READ_MODE(1'b1), .BIT_WIDTH_0(16), .BIT_WIDTH_1(16), .RESET_MODE("SYNC"), .BLK_SEL_0(3'b000), .BLK_SEL_1(3'b000)) m (
            .CLKA(sclk), .CEA(gwr & (gwa[10] == gb[0])), .RESETA(1'b0), .CLKB(clk_dac), .CEB(1'b1), .RESETB(1'b0), .OCE(1'b1),
            .BLKSELA(3'b000), .BLKSELB(3'b000), .ADA({gwa[9:0], 2'b00, 2'b11}), .ADB({gra[9:0], 4'b0}),
            .DI({18'd0, gwd}), .DO(gdo[gb]));
    end endgenerate
    // ---- playback (DAC clock), as in scope8 0xC2DC: "address = last" as a precomputed flag
    reg [AWG-1:0] last_s = 0, lm1 = {AWG{1'b1}}; reg [1:0] on_s = 0, rr_s = 0, ld_s = 0; reg eq = 1, lz = 1, on_s2 = 0, rrp = 0;
    reg [13:0] q0 = 0, q1 = 0, qm = 0; reg [2:0] hb = 0;
    reg [13:0] dac_r = 14'd8192;
    reg rr_t = 0;
    always @(posedge sclk) if (rrst) rr_t <= ~rr_t;
    always @(posedge clk_dac) begin
        last_s <= last; lm1 <= last_s - 1'b1; lz <= last_s == 0;
        on_s <= {on_s[0], on}; ld_s <= {ld_s[0], loaded}; rr_s <= {rr_s[0], rr_t}; rrp <= rr_s[1];
        eq <= (rr_s[1] ^ rrp) ? lz : eq ? lz : (gra == lm1);
        gra <= ((rr_s[1] ^ rrp) || eq) ? {AWG{1'b0}} : gra + 1'b1;
        hb <= {hb[1:0], gra[10]}; q0 <= gdo[0][13:0]; q1 <= gdo[1][13:0]; qm <= hb[2] ? q1 : q0;
        on_s2 <= on_s[1];
        dac_r <= (on_s2 && ld_s[1]) ? qm : 14'd8192;        // B-1: no waveform loaded — mid-scale
        on_dac <= on_s2;
    end
    assign dac_d = dac_r;
endmodule
