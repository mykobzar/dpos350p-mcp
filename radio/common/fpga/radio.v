// fnirsi-fm R3-b: RADIO FPGA design (per the RADIO FPGA spec; design kind 6) — a copy of the mcb_base foundation (common/fpga/base, GEN = 2) + the private
// part rad_part (DDC, IQ ring and frames, audio). Top level for GW1N-LV9EQ176 — like mcpscope fast/fast.v (FAST 0xF2FA): the same ports and
// pins, no new pins; the pin file is patch/fpga/scope/scope_eq176_d24.cst unchanged (RF-10: 24 mA on the eight ADC clocks, like
// FAST 0xF2FA; build_radio.sh). PE1 goes to the private part only as an input (port E output conditions are in mcb_base, unchanged).
// Build number (USERCODE, 0x0010/11, signature) — 0xF601: "F, kind 6, build 01"; build_radio.sh passes it to Gowin.
// Lane clocks (CLK_PAT, CLK_DLY, CLK_ODDR, CLK_O4, ODDR_A) — exactly as fast.v 0xF2FA and osnova.v (build_radio.sh compares with osnova.v
// of the foundation copy, like build_f2.sh): the lane order in w128 depends on them (mcpscope/fpga/README.md K1-G).
// Capability table: 0x0031 = 6, 0x0033 = 95 (RF-11: fs ≤ 950 MS/s, CLK0 ≤ 95 MHz), 0x0034 = 0x3C
// (GEN = 2 → bit 0 = 0; C34_EXTRA 0x20 — second channel), 0x0035 = 0x4D (0x0D + bit 6 — raw CH2 snapshot, Ch-R1), 0x0036/37 = 1 920, 0x0038…0x003C = 0; 0x003F is computed by the foundation.
// Values after loading the s9_ana copy: 0x0314 = 2626, 0x0316 = 3990, 0x0309 (pin 41) = 0, GCLAMP windows.
// Variant 0xF602 (round 4) — the same design with a parameter: build_radio.sh V=2 replaces in the copy only USERCODE (F602) and ANA_GPWM_OSC
// (1: generator PWM from OSC, for safety). The per-lane gain correction (rad_part GAIN) in the FPGA was removed
// (it is not used), the RTL stays with GAIN = 0. Without V — 0xF601.
// Variant 0xF603 (analysis V4): build_radio.sh V=3 = variant 2 + CH2ODD 1 — DDC input and CH2 snapshot from the odd slots of the word (CH2 in
// dual-channel mode is slots 1, 3, 5, 7; 0xF601/0xF602 took slots 4…7 = CH1, CH2, CH1, CH2 — a bug). The 0x0030… table is the same.
// Not for the device: PC only (build, author gates); to the device — after an independent re-check of the gates.
module scope_top(input clk_ref, output [7:0] adc_clk, input [63:0] adc, inout [7:0] pe_d, inout pe0, input pe1, inout pe2, inout pe3,
    output [2:0] ch1_gain, output ch1_div, ch1_ac, ch1_bw20, ch1_bw150, output [2:0] ch2_gain, output ch2_div, ch2_ac, ch2_bw20, ch2_bw150,
    output route_a, route_b, power_hold, input power_btn, input clk_dac, output dac_clk, output [13:0] dac_d,
    output pwm_ch1, pwm_ch2, pwm_gen_off, pwm_gen_amp, hold_b, input pin5, pin42, pin170, pin171);
    wire sclk, pclk, p_wr, p_rd_stb, w8, frm_we, frm_end, clk_dac_i; wire [15:0] p_wa, p_ra; wire [7:0] p_wd, p_rq, frm_din;
    wire [127:0] w128; wire [47:0] wcnt; wire [13:0] p_dac;
    mcb_base #(.USERCODE(16'hF601), .BUILD_DATE(32'h20261218), .CLK_ODDR(8'h40), .CLK_O4(8'h00), .ODDR_A(1),
               .CLK_PAT({8'h87, 8'h78, 8'h78, 8'hE1, 8'h0F, 8'h3C, 8'hF0, 8'hC3}),
               .CLK_DLY({7'd62, 7'd46, 7'd74, 7'd77, 7'd79, 7'd84, 7'd84, 7'd78}),
               .GEN(2), .FRM(1), .KIND(8'd6), .PVER(8'd1), .MAXMHZ(8'd95), .C35(8'h4D), .C36(16'd1920), .C38(8'd0), .C39(8'h00),
               .C3B(8'h00), .C3C(8'h00), .C34_EXTRA(8'h20),
               .ANA_DUTY2(12'd2626), .ANA_DUTY3(12'd3990), .ANA_HOLD(1'b0), .ANA_GCLAMP(1), .ANA_GPWM_OSC(0))
    u(.sim_oclk(1'b0), .clk_ref(clk_ref), .adc_clk(adc_clk), .adc(adc), .pe_d(pe_d), .pe0(pe0), .pe1(pe1), .pe2(pe2), .pe3(pe3),
        .ch1_gain(ch1_gain), .ch1_div(ch1_div), .ch1_ac(ch1_ac), .ch1_bw20(ch1_bw20), .ch1_bw150(ch1_bw150),
        .ch2_gain(ch2_gain), .ch2_div(ch2_div), .ch2_ac(ch2_ac), .ch2_bw20(ch2_bw20), .ch2_bw150(ch2_bw150),
        .route_a(route_a), .route_b(route_b), .power_hold(power_hold), .power_btn(power_btn), .clk_dac(clk_dac), .dac_clk(dac_clk),
        .dac_d(dac_d), .pwm_ch1(pwm_ch1), .pwm_ch2(pwm_ch2), .pwm_gen_off(pwm_gen_off), .pwm_gen_amp(pwm_gen_amp), .hold_b(hold_b),
        .probe_in({pin171, pin170, pin42, pin5}),
        .sclk_o(sclk), .pclk_o(pclk), .p_wr(p_wr), .p_wsel(), .p_rd_stb(p_rd_stb), .p_wa(p_wa), .p_ra(p_ra), .p_wd(p_wd),
        .p_rq(p_rq), .w128(w128), .wcnt(wcnt), .w8(w8), .frm_we(frm_we), .frm_din(frm_din), .frm_end(frm_end),
        .clk_dac_o(clk_dac_i), .p_dac(p_dac));
    rad_part #(.CH2ODD(0), .GAIN(0)) r(.sclk(sclk), .pclk(pclk), .clk_dac(clk_dac_i), .w128(w128), .w8(w8), .wr(p_wr), .wa(p_wa), .wd(p_wd), .ra(p_ra),
        .rd_stb(p_rd_stb), .rq(p_rq), .pe1(pe1), .frm_we(frm_we), .frm_din(frm_din), .frm_end(frm_end), .p_dac(p_dac));
endmodule
