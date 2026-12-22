// mcpscope K2, stage F2-A: the FAST design (kind 2) — the common base mcb_base unchanged + the specific part fst_part
// (edge event, frame memory of one segment of 3,072 words, frame upload with a header) and the generator.
// Top level for GW1N-LV9EQ176 — as osnova.v (F1): the same ports and pins, pin file patch/fpga/scope/scope_eq176.cst
// unchanged; no new pins. PE1 goes to the specific part only as an input (the port E output conditions are in mcb_base, unchanged).
// Build number (USERCODE, 0x0010/11, signature) — 0xF2EE: "F2-T4" (writer start — a register with look-ahead, "read enabled" — a register tree); 0xF2ED: "F2-T" (output FIFO byte availability without a per-step select before the register, mcb_out.v; before that 0xF2EC — per-position trigger thresholds 0x0460…, Ch-019; there is no lane correction in the design — 0x0034 bit 1 = 0); earlier 0xF2EA "F2-R3" (20 % slack on the output FIFO read paths in the m3s clock, build_f2.sh); earlier 0xF2E9 F2-R2, 0xF2E8 F2-R, 0xF2E6 F2-N2, 0xF2E5 F2-N, 0xF2A1 F2-A, 0xF2D1 F2-D, 0xF2E1 F2-E, 0xF2E2 F2-Z, 0xF2E3 F2-I); build_f2.sh passes the same number to Gowin (-user_code).
// P-5 Z1 (2026-12-12: 12 mA allowed; experiment O5): number 0xF2F9 —
// the next free one (0xF2EF…0xF2F8 are taken: F2-t, F2-U, F2-E5). The only difference from 0xF2EE is the lane 6 clock: ODDRC again, as
// OSNOVA 0xF104 (osnova.v:16-18): CLK_ODDR = 0x40, CLK_O4 = 0, pattern 0x78, delay 46 (ODDR_A = 1 — unchanged); reason — RXCAL failure
// at 800 on lane 6 with OSER4 (P-3) and OSER4 being outside the datasheet. The 12 mA drive strength on the eight ADC clocks is in the
// pin file patch/fpga/scope/scope_eq176_d12.cst (build_f2.sh), not here. The F2-N paragraph below is the history of 0xF2E5…0xF2EE.
// P-6 Z2 (2026-12-12): number 0xF2FA — the next free one after 0xF2F9.
// Differences from 0xF2F9: (1) ADC clock 24 mA on the eight clocks — pin file patch/fpga/scope/scope_eq176_d24.cst (build_f2.sh), not here;
// (2) lane 6 on ODDR in its own position at 4/4: the 0x0101 duty cycle moves the falling edge, not the rising one (mcb_rx.v, mcb_word.v),
// patterns of the seven OSER8 lanes are one more slot later (lanes 0…5 · 7: E1 78 1E 87 F0 3C · C3 → C3 F0 3C 0F E1 78 · 87; lane 6 —
// 0x78 ODDR unchanged), likewise in osnova.v.
// BUILD_DATE 0x20261211 — the pick of the placement sweep: of 24 builds dated 20261212 and 16 dated 20261205/20261211, only one passed
// the FAST gate — p4r1m2 with 20261211 (the date is only a constant of the signature register; GFREQ gave the same s.bin).
// At 0x0101 = 2 (3/5, the reset value — from load until the app writes it) the clocks on the pins are the same as in 0xF2F9; at 4/4 and
// 5/3 the rising edge of the seven OSER8 lanes is a slot later than in 0xF2F9 (at the position of lane 6); the 0x0108… order does not
// depend on 0x0101: 3 6 2 5 1 4 0 7 at 0x0102 = 0.
// F2-N (2026-12-04, Fable review, F2-M): lane 6 clock (pin 117) — OSER4 from FCLK (CLK_O4 = 0x40, mcb_rx.v), ODDRC
// removed (CLK_ODDR = 0): lane 6 pattern — 0x0F (rising edge at bit 0 → slot A = 1 at 0x0101 = 2, 0x0102 = 0, the same as with
// ODDR_A = 1 before; the 0x0108… order is the same: 3 6 2 5 1 4 0 7), lane 6 follows 0x0101/0x0102 like the OSER8 lanes (No. 344).
// Lane 6 clock delay at load — 72: the value from the stock firmware table for 950, as for the seven OSER8 lanes (they use the
// same table; 46 was chosen for ODDR on PCLK, No. 343/350). The other patterns and delays are as in OSNOVA 0xF104 (osnova.v).
// F2-E (No. 345): lane clocks as in OSNOVA 0xF104 (osnova.v, K1-G2): OSER8 patterns +1 slot, ODDR_A = 1; the lane order 0x0108… and
// the time-ordered word w128 come from the common mcb_word.v with the same parameters. Since F2-N build_f2.sh checks the patterns and
// delays of the seven OSER8 lanes (all except lane 6) against osnova.v and requires OSER4 on lane 6 (CLK_O4 = 0x40, CLK_ODDR = 0);
// since P-5 Z1 — all eight lanes as in osnova.v (lane 6 — ODDR).
// Capability table: 0x0035 bit 0 (pre and post lengths in registers); depth 3,072 words; 1 segment; trigger kind — edge;
// resolution 8; event source — the trigger condition.
// F2-A: does not go to the device (F2 comes after F1 acceptance; the "pins" gate applies).
module scope_top(input clk_ref, output [7:0] adc_clk, input [63:0] adc, inout [7:0] pe_d, inout pe0, input pe1, inout pe2, inout pe3,
    output [2:0] ch1_gain, output ch1_div, ch1_ac, ch1_bw20, ch1_bw150, output [2:0] ch2_gain, output ch2_div, ch2_ac, ch2_bw20, ch2_bw150,
    output route_a, route_b, power_hold, input power_btn, input clk_dac, output dac_clk, output [13:0] dac_d,
    output pwm_ch1, pwm_ch2, pwm_gen_off, pwm_gen_amp, hold_b, input pin5, pin42, pin170, pin171);
    wire sclk, pclk, p_wr, p_rd_stb, w8, frm_we, frm_end; wire [15:0] p_wa, p_ra; wire [7:0] p_wd, p_rq, frm_din;
    wire [127:0] w128; wire [47:0] wcnt;
    mcb_base #(.USERCODE(16'hF2FA), .BUILD_DATE(32'h20261211), .CLK_ODDR(8'h40), .CLK_O4(8'h00), .ODDR_A(1),
               .CLK_PAT({8'h87, 8'h78, 8'h78, 8'hE1, 8'h0F, 8'h3C, 8'hF0, 8'hC3}),
               .CLK_DLY({7'd62, 7'd46, 7'd74, 7'd77, 7'd79, 7'd84, 7'd84, 7'd78}),
               .GEN(1), .FRM(1), .KIND(8'd2), .PVER(8'd1), .MAXMHZ(8'd100), .C35(8'h01), .C36(16'd3072), .C38(8'd1), .C39(8'h01),
               .C3B(8'h01), .C3C(8'h01), .C34_EXTRA(8'h00))
    u(.sim_oclk(1'b0), .clk_ref(clk_ref), .adc_clk(adc_clk), .adc(adc), .pe_d(pe_d), .pe0(pe0), .pe1(pe1), .pe2(pe2), .pe3(pe3),
        .ch1_gain(ch1_gain), .ch1_div(ch1_div), .ch1_ac(ch1_ac), .ch1_bw20(ch1_bw20), .ch1_bw150(ch1_bw150),
        .ch2_gain(ch2_gain), .ch2_div(ch2_div), .ch2_ac(ch2_ac), .ch2_bw20(ch2_bw20), .ch2_bw150(ch2_bw150),
        .route_a(route_a), .route_b(route_b), .power_hold(power_hold), .power_btn(power_btn), .clk_dac(clk_dac), .dac_clk(dac_clk),
        .dac_d(dac_d), .pwm_ch1(pwm_ch1), .pwm_ch2(pwm_ch2), .pwm_gen_off(pwm_gen_off), .pwm_gen_amp(pwm_gen_amp), .hold_b(hold_b),
        .probe_in({pin171, pin170, pin42, pin5}),
        .sclk_o(sclk), .pclk_o(pclk), .p_wr(p_wr), .p_wsel(), .p_rd_stb(p_rd_stb), .p_wa(p_wa), .p_ra(p_ra), .p_wd(p_wd),
        .p_rq(p_rq), .w128(w128), .wcnt(wcnt), .w8(w8), .frm_we(frm_we), .frm_din(frm_din), .frm_end(frm_end));
    fst_part #(.DEPTH(3072), .AW(12)) f(.sclk(sclk), .pclk(pclk), .w128(w128), .w8(w8), .wr(p_wr), .wa(p_wa),
        .wd(p_wd), .ra(p_ra), .rd_stb(p_rd_stb), .rq(p_rq), .pe1(pe1), .frm_we(frm_we), .frm_din(frm_din), .frm_end(frm_end));
endmodule
