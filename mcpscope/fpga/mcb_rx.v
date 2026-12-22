// mcpscope K1, common base (part A): receive — lane clocks and delays, registers 0x0100…0x0106, 0x0110…0x0120.
// Copy of patch/fpga/scope9/s9_rx.v (sha256 70f227d8…1003, main 4cfdb40) with one change — like f0_rx of the F0 draft (M2 = 0):
// input rst — OSER8 reset by the common clock start (ported from scope8 0xC2DC; requirement: "the clock phase order
// of the eight lanes is the same after every lock"). Everything else is unchanged.
// scope9: block A "receive" 0x0100–0x01FF. ADC clocks (8 lines with OSER8 patterns, a CLK_ODDR line — ODDR), receive of
// 64 inputs (IODELAY → IDDR → edge select), on-the-fly delay tuning. Clock and receive logic — scope8 0xC2DA unchanged.
//   0x0100 RW  receive edge per lane (lane bit: 0 — Q0 IDDR, 1 — Q1)
//   0x0101 RW  ADC clock duty: 0 = 4/4, 1 = 5/3, 2 = 3/5 (default)
//              P-6 Z2: duty moves the clock falling edge; the rising edge (ADC sampling) stays put for any 0x0101
//   0x0102 RW  clock pattern shift by 0…7 slots of 1.05 ns (scope8 0x7C bits 6:4)
//   0x0103 W   port: lane data delay step, byte {bit 7 direction (1 = +1, later; 0 = −1), bits 2:0 lane}; each byte is one step
//              F1.4-A: sign per UG289 (bit 7 = 1 → SETN = 0 → delay grows, counter grows); the earlier note "on the device
//              opposite to UG289" for the data lines was disproved on the device.
//   0x0104 W   port: ADC clock or stream PCLK delay step, byte {bit 7 direction, bit 3 = PCLK, bits 2:0 line}
//              F1.2-A: for the stream PCLK (PE0 output clock, bit 3 = 1) the sign is per UG289 (UG289E table 4-49: SETN = 0 increases
//              the delay): bit 7 = 1 ("later") → SETN = 0, delay grows, counter 0x0120 grows; the counter and the line
//              hit the same ends (127 — "later", 0 — "earlier"). Basis — the F1.1 analysis
//              (problem 1: on the device bit 7 = 1 decreased the PE0 delay). The sign of the ADC lines (0x0103 and 0x0104 without bit 3) — unchanged
//              (open question (b) of the analysis, until checked on the device). F1.4-A: ADC lines (data and clock) — also per UG289 (analysis F1.3-2).
//   0x0106 R   bit 0 = step queue not empty
//   0x0110+n R data delay position of lane n (0…127), 0x0118+n — clock of line n, 0x0120 — stream PCLK
// Steps go through a queue (16): VALUE pulse 4 cycles, pause 4 — each byte gives exactly one step even with fast core writes
// (~6 cycles per byte). At the edge (0 or 127) no step is issued — the position counter matches the IODELAY.
module mcb_rx #(
    parameter [63:0] CLK_PAT = {8'hE1, 8'h87, 8'h1E, 8'h78, 8'hC3, 8'h0F, 8'h3C, 8'hF0},
    parameter [55:0] CLK_DLY = {7'd62, 7'd72, 7'd74, 7'd77, 7'd79, 7'd84, 7'd84, 7'd78},
    parameter [55:0] DAT_DLY = {8{7'd0}},
    parameter [7:0]  DAT_EDGE = 8'h00,
    parameter [7:0]  CLK_ODDR = 8'h00,
    parameter [7:0]  CLK_O4 = 8'h00,        // F2-N: lanes whose clock is OSER4 from FCLK (OSER4 PCLK — h2 = FCLK/2); 0 — as before
    parameter [6:0]  PCK_DLY = 7'd60,
    parameter integer N_ADC = 64
)(
    input             fclk, pclk, sclk, rst,
    input             h2,                  // F2-N: FCLK/2 (CLKDIV 2 in mcb_base, same ph_rst start); unused when CLK_O4 = 0
    output     [7:0]  adc_clk,
    input      [63:0] adc,
    output reg [63:0] raw = 0,              // on PCLK: 8 lanes × 8 bits, lane n = raw[8n +: 8]
    input             wr, input [15:0] wa, input [7:0] wd, input [15:0] ra,
    output reg [7:0]  rq = 0,
    output reg        pk_dyn = 0, pk_dir = 0, pk_val = 0,  // IODELAY of the stream PCLK output
    output     [1:0]  duty_o,              // K1-G: 0x0101 and 0x0102 — for the lane order (mcb_word)
    output     [2:0]  rot_o
);
    wire gnd = 1'b0;
    reg [7:0] dat_edge = DAT_EDGE; reg [1:0] clk_duty = 2'd2; reg [2:0] clk_rot = 3'd0;
    reg dl_dyn = 0, dl_dir = 0, cl_dyn = 0, cl_dir = 0; reg [7:0] dl_val = 0, cl_val = 0;
    assign duty_o = clk_duty; assign rot_o = clk_rot;

    // ---- ADC clocks
    generate if ((CLK_O4 & CLK_ODDR) != 8'h00) begin : bad
        mcb_rx_lane_both_oddr_and_oser4 stop();   // F2-N: deliberately nonexistent module — a lane is either ODDR or OSER4
    end endgenerate
    genvar g;
    generate for (g = 0; g < 8; g = g + 1) begin : ck
        wire q;
        wire [7:0] p0 = CLK_PAT[8*g +: 8];
        wire [15:0] p2 = {p0, p0} >> clk_rot;
        wire [7:0] p3 = p2[7:0];
        wire [7:0] pl = {p3[0], p3[7:1]};
        wire [7:0] pe = {p3[6:0], p3[7]};
        // P-6 Z2 (P-5-Z4 §3): duty changes the falling edge, not the rising one — 3/5 = p3 & pl (the last one removed), 5/3 = p3 | pe (a one
        // after the last); the rising edge of an OSER8/OSER4 lane does not depend on 0x0101 and stays where ODDR is (the place of an ODDR lane is correct
        // for any duty). Before (until 0xF2FA): 3/5 = p3 & pe, 5/3 = p3 | pl — rising edge ±1 slot; the build patterns are shifted one slot
        // later (fast.v, osnova.v), so at 3/5 (the reset value) the output is the same as before.
        wire [7:0] p = CLK_ODDR[g] ? p0 : clk_duty == 2'd1 ? (p3 | pe) : clk_duty == 2'd2 ? (p3 & pl) : p3;
        if (CLK_ODDR[g]) begin : od
            // K1-G2: ODDR with asynchronous reset (ODDRC, UG289 §4.3.2), CLEAR = rst — like F1.4-I2/I3 (0xF14B on the device):
            // with a plain ODDR the clock position of lane 6 on the device differs between builds (0xF101/0xF102 and 0xF14B — one, 0xF103 — ≈ 4.6
            // slots off); with the reset — the same as 0xF102 and 0xF14B.
            ODDRC #(.TXCLK_POL(1'b0), .INIT(1'b0)) o(.Q0(q), .Q1(), .D0(p[0]), .D1(p[4]), .TX(gnd), .CLK(pclk), .CLEAR(rst));
        end else if (CLK_O4[g]) begin : o4
            // F2-N (2026-12-04; F2-M: Gowin does not place OSER8 on 117 next to IDDR on 118, CT1094; OSER4 it does place):
            // the lane clock is OSER4 from FCLK, matching OSER8 in phase and slot scale. OSER4 outputs 4 DDR bits per cycle of its PCLK = h2 = FCLK/2
            // (UG289E §4.3.3), so the pattern p (the same as for OSER8: follows 0x0101/0x0102) is fed in halves in turn.
            // The half is selected by hs = ~(rp ^ rn) (below — LUT4): rp — on the PCLK rising edge (pclk = FCLK/4), rn — on the falling edge; h2 edges coincide with the rising and
            // falling edges of PCLK (common start of CLKDIV 4 and 2), and OSER4 takes the value set by the previous PCLK edge: on the PCLK rising edge —
            // the one set by the falling edge (rp = rn, hs = 1, px[7:4]), on the falling edge — the one set by the rising edge (rp ≠ rn, hs = 0, px[3:0]); hold
            // on coinciding edges is checked by the Gowin hold report. There are no logic registers on the h2 clock: at 250 MHz (1000 MS/s) a logic flip-flop fails the Gowin
            // minimum pulse width check (build F2-N v1: −0.131 ns, 1.25 needed); the path rp/rn → LUT → D OSER4 is a crossing
            // pclk → h2 within half a PCLK cycle (4 ns at 1000). hs does not depend on reset: after a PCLK falling edge rn = rp, after a rising edge rp ≠ rn —
            // the half phase is set by the PCLK edges themselves, identical on every load and start; the ph_rst reset
            // (asynchronous: PCLK is stopped during reset) — for an identical beginning. Position relative to OSER8 — per the Gowin prim_sim.v model
            // F2-N2: px is p rotated by 6 slots (px[j] = p[(j + 2) mod 8]; 0xF2E5 had px[j] = p[j − 2] — per the Gowin model
            // prim_sim.v). Device (0xF2E5, f2_lanes ×8 at 850/950/1000): lane 6 is 4 slots off the model prediction, exactly
            // half a PCLK cycle, with no frequency dependence, σ ≤ 0.05 — OSER4 in silicon outputs the half adjacent to the one in the model
            // (h2 phase of OSER4 relative to PCLK, or the OSER4 delay by 2 FCLK cycles, differs from prim_sim).
            // Rotation by 4 slots beyond the model = swapping halves a4 ↔ b4; check — simulation tb_o4.v with the silicon model (SI 1, 2).
            // Then the lane edge lands in the OSER8 slot with the same p, and mcb_word treats it as an OSER8 lane.
            // Selection — one LUT4 element per bit (INIT F960: F = I0 = I1 ? I3 : I2) from four registers: rp, rn and halves a4 = px[3:0],
            // b4 = px[7:4] (registers on the PCLK rising edge; px — from the written 0x0101/0x0102, the path to a4/b4 is false, as for the OSER8 patterns).
            // Build v2 without them (an expression) merged px and the select into a chain of two LUTs: path rp → D OSER4 5.1 ns out of 4 (F2-N §3).
            wire [7:0] px = {p[1:0], p[7:2]};
            reg rp = 1'b0, rn = 1'b0; reg [3:0] a4 = 4'd0, b4 = 4'd0;
            always @(posedge pclk or posedge rst) if (rst) rp <= 1'b0; else rp <= ~rp;
            always @(negedge pclk or posedge rst) if (rst) rn <= 1'b0; else rn <= rp;
            always @(posedge pclk) begin a4 <= px[3:0]; b4 <= px[7:4]; end
            wire [3:0] q4;   // hs = ~(rp ^ rn): 1 — b4, 0 — a4
            genvar k;
            for (k = 0; k < 4; k = k + 1) begin : sl
                LUT4 #(.INIT(16'hF960)) u(.F(q4[k]), .I0(rp), .I1(rn), .I2(a4[k]), .I3(b4[k]));
            end
            OSER4 #(.GSREN("false"), .LSREN("true"), .HWL("false"), .TXCLK_POL(1'b0)) o(.Q0(q), .Q1(), .D0(q4[0]), .D1(q4[1]),
                .D2(q4[2]), .D3(q4[3]), .TX0(gnd), .TX1(gnd), .PCLK(h2), .FCLK(fclk), .RESET(rst));
        end else begin : os
            OSER8 #(.GSREN("false"), .LSREN("true")) o(.Q0(q), .Q1(), .D0(p[0]), .D1(p[1]), .D2(p[2]), .D3(p[3]),
                .D4(p[4]), .D5(p[5]), .D6(p[6]), .D7(p[7]), .TX0(gnd), .TX1(gnd), .TX2(gnd), .TX3(gnd),
                .PCLK(pclk), .FCLK(fclk), .RESET(rst));
        end
        IODELAY #(.C_STATIC_DLY(CLK_DLY[7*g +: 7])) d(.DI(q), .SDTAP(cl_dyn), .SETN(cl_dir), .VALUE(cl_val[g]), .DO(adc_clk[g]), .DF());
    end endgenerate

    // ---- receive
    wire [63:0] dd, q0, q1, al;
    generate for (g = N_ADC; g < 64; g = g + 1) begin : nx assign al[g] = 1'b0; end endgenerate
    generate for (g = 0; g < N_ADC; g = g + 1) begin : rx
        IODELAY #(.C_STATIC_DLY(DAT_DLY[7*(g/8) +: 7])) d(.DI(adc[g]), .SDTAP(dl_dyn), .SETN(dl_dir), .VALUE(dl_val[g/8]), .DO(dd[g]), .DF());
        IDDR u(.D(dd[g]), .CLK(pclk), .Q0(q0[g]), .Q1(q1[g]));
        assign al[g] = dat_edge[g/8] ? q1[g] : q0[g];
    end endgenerate
    always @(posedge pclk) raw <= al;

    // ---- delay step queue: {cycle, direction, PCLK, line[2:0]}
    reg [5:0] qm [0:15] /* synthesis syn_ramstyle = "registers" */;   // F1.1: memory as registers, not SSRAM: in an SSRAM block Gowin does not set the RESET bit on neighbouring flip-flops, they come up as 1
    reg [3:0] qw = 0, qr = 0; reg [4:0] qn = 0;
    reg [6:0] pos_d [0:7] /* synthesis syn_ramstyle = "registers" */; reg [6:0] pos_c [0:7] /* synthesis syn_ramstyle = "registers" */;
    reg [6:0] pos_p = PCK_DLY;
    integer i;
    initial for (i = 0; i < 8; i = i + 1) begin pos_d[i] = DAT_DLY[7*i +: 7]; pos_c[i] = CLK_DLY[7*i +: 7]; end
    reg [1:0] ph = 0; reg [2:0] tc = 0; reg [5:0] cur = 0; reg go = 0;
    wire push = wr && (wa == 16'h0103 || wa == 16'h0104) && qn != 5'd16;
    wire [5:0] pent = wa == 16'h0104 ? {1'b1, wd[7], wd[3], wd[2:0]} : {1'b0, wd[7], 1'b0, wd[2:0]};
    wire [6:0] cpos = cur[5] ? (cur[3] ? pos_p : pos_c[cur[2:0]]) : pos_d[cur[2:0]];
    wire at_edge = cur[4] ? cpos == 7'd127 : cpos == 7'd0;   // direction 1 = +1 (as on the device)
    always @(posedge sclk) begin
        if (push) begin qm[qw] <= pent; qw <= qw + 1'b1; end
        // ph: 0 waiting, 1 direction set (2 cycles), 2 VALUE = 1 (4 cycles), 3 pause (4 cycles)
        tc <= tc + 1'b1;
        case (ph)
            2'd0: if (qn != 0) begin cur <= qm[qr]; qr <= qr + 1'b1; ph <= 2'd1; tc <= 0; end
            2'd1: begin
                // SETN per UG289 (table 4-49: 0 — more) for all lines: PE0 — F1.2-A; ADC data and clock — F1.4-A (analysis F1.3-2:
                // on the device "later" with the old sign drove the data line to 0 while the counter went up)
                if (cur[5]) begin cl_dyn <= 1'b1; cl_dir <= ~cur[4]; if (cur[3]) pk_dyn <= 1'b1; pk_dir <= ~cur[4]; end
                else begin dl_dyn <= 1'b1; dl_dir <= ~cur[4]; end
                go <= ~at_edge;
                if (tc == 3'd1) begin ph <= 2'd2; tc <= 0; end
            end
            2'd2: begin
                if (go) begin
                    if (cur[5]) begin if (cur[3]) pk_val <= 1'b1; else cl_val[cur[2:0]] <= 1'b1; end
                    else dl_val[cur[2:0]] <= 1'b1;
                end
                if (tc == 3'd3) begin
                    ph <= 2'd3; tc <= 0; dl_val <= 0; cl_val <= 0; pk_val <= 1'b0;   // VALUE falling edge = step
                    if (go) begin
                        if (cur[5]) begin
                            if (cur[3]) pos_p <= cur[4] ? pos_p + 1'b1 : pos_p - 1'b1;
                            else pos_c[cur[2:0]] <= cur[4] ? pos_c[cur[2:0]] + 1'b1 : pos_c[cur[2:0]] - 1'b1;
                        end else pos_d[cur[2:0]] <= cur[4] ? pos_d[cur[2:0]] + 1'b1 : pos_d[cur[2:0]] - 1'b1;
                    end
                end
            end
            default: if (tc == 3'd3) ph <= 2'd0;
        endcase
        qn <= qn + (push ? 5'd1 : 5'd0) - ((ph == 2'd0 && qn != 0) ? 5'd1 : 5'd0);
        if (wr) case (wa)
            16'h0100: dat_edge <= wd;
            16'h0101: clk_duty <= wd[1:0];
            16'h0102: clk_rot <= wd[2:0];
            default: ;
        endcase
        casez (ra)
            16'h0100: rq <= dat_edge;
            16'h0101: rq <= {6'd0, clk_duty};
            16'h0102: rq <= {5'd0, clk_rot};
            16'h0106: rq <= {7'd0, qn != 0 || ph != 0};
            16'b0000_0001_0001_0???: rq <= {1'b0, pos_d[ra[2:0]]};
            16'b0000_0001_0001_1???: rq <= {1'b0, pos_c[ra[2:0]]};
            16'h0120: rq <= {1'b0, pos_p};
            default: rq <= 8'h00;
        endcase
    end
endmodule
