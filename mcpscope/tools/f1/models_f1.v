`timescale 1ps/1ps
// Models of Gowin primitives for simulating the F1 FPGA designs (logic and clocks only). Based on patch/fpga/scope/models.v and
// patch/fpga/scope9/models.v (CLKDIV, OSER8, IDDR, SDPB, ODDR, DHCEN — no logic changes; IODELAY — F1.2-B, UG289 sign), plus:
//  * rPLL — frequency from the input: FCLK = 5 × CLKIN (FBDIV_SEL 4, IDIV_SEL 0 — as in the FPGA design), LOCK after 20 stable periods
//    of the input; input lost (no edge for 3 periods) — LOCK = 0 and FCLK stops. Needed for the scenarios "no ADC clock", "clock
//    appeared / disappeared in the middle of an exchange" (per the S1 spec);
//  * OSC — the internal oscillator: half-period `OSC_HALF ps (default 8 000 — 62.5 MHz; the scenarios also run ±5 %);
//  * DCS — mode without protection (SELFORCE = 1): a multiplexer by CLKSEL (UG286 §3.2, "acts like a multiplexer").
`ifndef OSC_HALF
`define OSC_HALF 8000
`endif
module rPLL(output CLKOUT, CLKOUTP, CLKOUTD, CLKOUTD3, output LOCK, input CLKIN, CLKFB, input [5:0] FBDSEL, IDSEL, ODSEL,
            input [3:0] DUTYDA, PSDA, FDLY, input RESET, RESET_P);
    parameter FCLKIN="", DYN_IDIV_SEL="", IDIV_SEL=0, DYN_FBDIV_SEL="", FBDIV_SEL=0, DYN_ODIV_SEL="", ODIV_SEL=0,
      PSDA_SEL="", DYN_DA_EN="", DUTYDA_SEL="", CLKOUT_FT_DIR=0, CLKOUTP_FT_DIR=0, CLKOUT_DLY_STEP=0, CLKOUTP_DLY_STEP=0,
      CLKFB_SEL="", CLKOUT_BYPASS="", CLKOUTP_BYPASS="", CLKOUTD_BYPASS="", DYN_SDIV_SEL=2, CLKOUTD_SRC="", CLKOUTD3_SRC="", DEVICE="";
    time last = 0, per = 0, prev = 0; integer good = 0; reg l = 0, run = 0; reg f = 0;
    always @(posedge CLKIN) begin
        prev = per; per = $time - last; last = $time;
        if (prev != 0 && per > prev - 20 && per < prev + 20) begin if (good < 1000) good = good + 1; end else good = 0;
        if (good >= 20) begin l <= 1; run = 1; end
    end
    // watchdog: input lost (no edge for 3 periods); without lock — wait for lock, do not poll
    always begin
        if (run) begin #(per); if ($time - last > 3 * per) begin l <= 0; run = 0; good = 0; end end
        else @(posedge l);
    end
    // FCLK = 5 × input, half-period per/10
    always begin
        if (run) begin #(per / 10); f = ~f; end
        else begin f = 0; @(posedge l); end
    end
    assign CLKOUT = f; assign CLKOUTP = f; assign CLKOUTD = 1'b0;
    reg d3 = 0; integer dc = 0; always @(f) begin dc = dc + 1; if (dc == 3) begin dc = 0; d3 <= ~d3; end end
    assign CLKOUTD3 = d3; assign LOCK = l;
endmodule
module OSC(output OSCOUT);
    parameter FREQ_DIV = 4, DEVICE = "";
    reg o = 0; always #(`OSC_HALF) o = ~o;
    assign OSCOUT = o;
endmodule
module DCS(input CLK0, CLK1, CLK2, CLK3, input [3:0] CLKSEL, input SELFORCE, output CLKOUT);
    parameter DCS_MODE = "RISING";
    assign CLKOUT = CLKSEL[0] ? CLK0 : CLKSEL[1] ? CLK1 : CLKSEL[2] ? CLK2 : CLKSEL[3] ? CLK3 : 1'b0;
endmodule
module CLKDIV(input HCLKIN, RESETN, CALIB, output reg CLKOUT = 0);
    parameter DIV_MODE="2", GSREN="false";
    integer n = 0, N;
    initial N = (DIV_MODE == "4") ? 2 : 4;
    always @(posedge HCLKIN or negedge RESETN) if (!RESETN) begin n = 0; CLKOUT <= 0; end
                                               else begin n = n + 1; if (n == N) begin n = 0; CLKOUT <= ~CLKOUT; end end
endmodule
module OSER8(output reg Q0, output Q1, input D0, D1, D2, D3, D4, D5, D6, D7, TX0, TX1, TX2, TX3, PCLK, FCLK, RESET);
    parameter GSREN="false", LSREN="true";
    integer i = 0; reg [7:0] w = 0; assign Q1 = 0;
    always @(posedge PCLK) begin w <= {D7,D6,D5,D4,D3,D2,D1,D0}; i <= 0; end
    always @(FCLK) begin Q0 <= w[i & 7]; i <= (i + 1) & 7; end
endmodule
`ifndef IODELAY_STEP_PS
`define IODELAY_STEP_PS 30
`endif
// F1.2-B: IODELAY per UG289-2.2.1E §4.4.1 (tables 4-49, 4-50; UG289E.txt:5160-5205):
//  * 128 positions 0…127, GW1N step "about 30ps" — `IODELAY_STEP_PS (default 30) ✅ source, step accuracy ❓;
//  * SDTAP = 0 — the static delay C_STATIC_DLY is loaded; SDTAP = 1 — dynamic adjustment;
//  * SETN = 0 — delay MORE, SETN = 1 — LESS (so in UG289; the previous F1/F1.1 model assumed the opposite — refuted
//    by the device, F1.1 analysis, problem 1);
//  * one step per VALUE falling edge; at the edge (0 or 127) the line stays — limits 0/127 (UG289: "128 (0~127) delays");
//  * DF — "under-flow or over-flow": in the model 1 after an attempt to step past the edge, 0 after a step inside (the waveform is not described in UG289 ❓).
module IODELAY(input DI, SDTAP, SETN, VALUE, output DO, output DF);
    parameter C_STATIC_DLY = 0;
    integer dly = C_STATIC_DLY; reg df = 1'b0; assign DF = df;
    always @(SDTAP) if (SDTAP === 1'b0) dly = C_STATIC_DLY;
    always @(negedge VALUE) if (SDTAP === 1'b1) begin
        if (SETN) begin if (dly > 0) begin dly = dly - 1; df = 1'b0; end else df = 1'b1; end
        else begin if (dly < 127) begin dly = dly + 1; df = 1'b0; end else df = 1'b1; end
    end
    reg o = 0; assign DO = o;
    always @(DI) o <= #(dly * `IODELAY_STEP_PS) DI;
endmodule
module IDDR(input D, CLK, output reg Q0, output reg Q1);
    reg r, f;
    always @(negedge CLK) f <= D;
    always @(posedge CLK) begin r <= D; Q0 <= r; Q1 <= f; end
endmodule
module SDPB(input CLKA, CEA, RESETA, CLKB, CEB, RESETB, OCE, input [2:0] BLKSELA, BLKSELB,
            input [13:0] ADA, ADB, input [31:0] DI, output reg [31:0] DO);
    parameter READ_MODE=0, BIT_WIDTH_0=32, BIT_WIDTH_1=32, RESET_MODE="SYNC", BLK_SEL_0=0, BLK_SEL_1=0;
    // F1-S return 1 (F1 review B-1): memory — zeros, as in Gowin without INIT_RAM_xx (UG285E:683-687; previously — x)
    reg [31:0] mem [0:1023]; reg [31:0] p = 0; integer mi; initial begin DO = 0; for (mi = 0; mi < 1024; mi = mi + 1) mem[mi] = 0; end
    wire [9:0] wa = (BIT_WIDTH_0 == 32) ? ADA[13:5] : ADA[13:4];
    wire [9:0] ra = (BIT_WIDTH_1 == 32) ? ADB[13:5] : ADB[13:4];
    always @(posedge CLKA) if (CEA) mem[wa] <= DI;
    always @(posedge CLKB) if (CEB) begin p <= mem[ra]; DO <= p; end
endmodule
module ODDR(output Q0, output Q1, input D0, D1, TX, CLK);
    parameter TXCLK_POL=0, INIT=0;
    reg a, b; assign Q1 = 0; assign Q0 = CLK ? a : b;
    always @(negedge CLK) a <= D0;
    always @(posedge CLK) b <= D1;
endmodule
// F1.4-I2 (taken into K1-G2 from the mcpscope/F14-i branch): ODDRC (ODDR with asynchronous reset, UG289 §4.3.2, fig. 4-19) — pipeline as in IDE/simlib/gw1n/prim_sim.v: D → 2 flip-flops
// on the rising edge → a third (D1 — on the rising edge, D0 — on the falling edge), Q0 = CLK ? D0 branch : D1 branch; CLEAR = 1 clears all stages.
module ODDRC(output Q0, output Q1, input D0, D1, TX, CLK, CLEAR);
    parameter TXCLK_POL=0, INIT=0;
    reg a0 = 1'b0, a1 = 1'b0, a2 = 1'b0, b0 = 1'b0, b1 = 1'b0, b2 = 1'b0;
    always @(posedge CLK or posedge CLEAR) if (CLEAR) begin a0 <= 0; a1 <= 0; b0 <= 0; b1 <= 0; b2 <= 0; end
        else begin a0 <= D0; a1 <= a0; b0 <= D1; b1 <= b0; b2 <= b1; end
    always @(negedge CLK or posedge CLEAR) if (CLEAR) a2 <= 0; else a2 <= a1;
    assign Q0 = CLK ? a2 : b2; assign Q1 = 0;
endmodule
module DHCEN(output CLKOUT, input CLKIN, CE);   // CE = 1 stops the clock, resynchronization by 4 CLKIN falling edges (patch/fpga/scope/models.v)
    reg [3:0] e = 4'b0000;
    always @(negedge CLKIN) e <= {e[2:0], ~CE};
    assign CLKOUT = CLKIN & e[3];
endmodule
// F2-Z: LUT4, MUX2_LUT5, MUX2_LUT6 — as Gowin prim_sim.v (F = INIT[{I3,I2,I1,I0}]; O = S0 ? I1 : I0); selection of r1 in mcb_word with R1_MUX = 1
module LUT4 #(parameter [15:0] INIT = 16'h0000) (output F, input I0, I1, I2, I3);
    assign F = INIT[{I3, I2, I1, I0}];
endmodule
module MUX2_LUT5(output O, input I0, I1, S0); assign O = S0 ? I1 : I0; endmodule
module MUX2_LUT6(output O, input I0, I1, S0); assign O = S0 ? I1 : I0; endmodule
