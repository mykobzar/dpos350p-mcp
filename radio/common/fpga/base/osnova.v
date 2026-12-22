// mcpscope, stage F1: test FPGA design OSNOVA (FOUNDATION, design kind 1) — the common foundation (mcb_base) with the generator, without a private part.
// Top level for GW1N-LV9EQ176: ports and pins — as patch/fpga/scope9/scope9_eq176.v; the pin file is patch/fpga/scope/scope_eq176.cst
// unchanged (R-43: do not change the PE1 pull-up). Pins 8, 10 and the ADC clock returns are not described (N2, N4);
// 42, 170, 171 — inputs only (N3, pull-down — in the cst).
// Build number (USERCODE, 0x0010/11, signature) — 0xF104: "F1, kind 1", the fourth foundation (K1-G2: lane 6 clock; earlier ones — 0xF101,
// 0xF102 K1-A, 0xF103 K1-G); build_f1.sh passes the same number to Gowin (-user_code).
// Lane clocks (K1-G2, No. 350, measured on the device): lane 6 — ODDRC (reset, mcb_rx.v), delay 46 — as in 0xF101/0xF102/0xF14B, where its edge
// is at A ≈ 1.2…1.3 (OSER8 pattern scale, mcb_word.v). The OSER8 patterns of seven lanes are 1 slot later than before (scope9_eq176.v:
// F0 3C 0F C3 78 1E · E1 → E1 78 1E 87 F0 3C · C3, cyclic shift of the byte by 1 bit left): the empty slot is A = 1 (ODDR_A = 1).
// Slots (0x0101 = 2, 0x0102 = 0): lanes 0…7 → 6 4 2 0 5 3 1 7, order 0x0108…0x010F = 3 6 2 5 1 4 0 7.
// P-6 Z2 (common foundation: mcb_rx.v — the duty cycle moves the falling edge, not the rising one; mcb_word.v — the lane slot does not depend on 0x0101): the OSER8 patterns of seven
// lanes — one more slot later (E1 78 1E 87 F0 3C · C3 → C3 F0 3C 0F E1 78 · 87, lane 6 — 0x78 ODDR unchanged), so that at
// 0x0101 = 2 (reset value) the output and order are the same as 0xF104 on the device. At 4/4 and 5/3 the clocks differ from 0xF104 (rising edge
// at the slot of lane 6). OSNOVA was not built in P-6 Z2; a build of OSNOVA from this text gets a new number (0xF104 — the old patterns and mcb_rx).
// 0xF103 (patterns +2, delay 72, plain ODDR) on the device put lane 6 at A ≈ 6.6 instead of 2 (K1-G on the device, δ −3.4).
module scope_top(input clk_ref, output [7:0] adc_clk, input [63:0] adc, inout [7:0] pe_d, inout pe0, input pe1, inout pe2, inout pe3,
    output [2:0] ch1_gain, output ch1_div, ch1_ac, ch1_bw20, ch1_bw150, output [2:0] ch2_gain, output ch2_div, ch2_ac, ch2_bw20, ch2_bw150,
    output route_a, route_b, power_hold, input power_btn, input clk_dac, output dac_clk, output [13:0] dac_d,
    output pwm_ch1, pwm_ch2, pwm_gen_off, pwm_gen_amp, hold_b, input pin5, pin42, pin170, pin171);
    mcb_base #(.USERCODE(16'hF104), .BUILD_DATE(32'h20261203), .CLK_ODDR(8'h40), .ODDR_A(1),
               .CLK_PAT({8'h87, 8'h78, 8'h78, 8'hE1, 8'h0F, 8'h3C, 8'hF0, 8'hC3}),
               .CLK_DLY({7'd62, 7'd46, 7'd74, 7'd77, 7'd79, 7'd84, 7'd84, 7'd78}),
               .GEN(1), .FRM(0), .KIND(8'd1), .PVER(8'd1), .MAXMHZ(8'd100), .C3B(8'h01))
    u(.sim_oclk(1'b0), .clk_ref(clk_ref), .adc_clk(adc_clk), .adc(adc), .pe_d(pe_d), .pe0(pe0), .pe1(pe1), .pe2(pe2), .pe3(pe3),
        .ch1_gain(ch1_gain), .ch1_div(ch1_div), .ch1_ac(ch1_ac), .ch1_bw20(ch1_bw20), .ch1_bw150(ch1_bw150),
        .ch2_gain(ch2_gain), .ch2_div(ch2_div), .ch2_ac(ch2_ac), .ch2_bw20(ch2_bw20), .ch2_bw150(ch2_bw150),
        .route_a(route_a), .route_b(route_b), .power_hold(power_hold), .power_btn(power_btn), .clk_dac(clk_dac), .dac_clk(dac_clk),
        .dac_d(dac_d), .pwm_ch1(pwm_ch1), .pwm_ch2(pwm_ch2), .pwm_gen_off(pwm_gen_off), .pwm_gen_amp(pwm_gen_amp), .hold_b(hold_b),
        .probe_in({pin171, pin170, pin42, pin5}),
        .sclk_o(), .pclk_o(), .p_wr(), .p_wsel(), .p_rd_stb(), .p_wa(), .p_ra(), .p_wd(), .p_rq(8'h00),
        .w128(), .wcnt(), .w8(), .frm_we(1'b0), .frm_din(8'h00), .frm_end(1'b1));
endmodule
