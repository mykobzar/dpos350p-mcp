// fnirsi-fm R3-b: COPY of mcpscope/fpga/mcb_base.v.
// Changes of the copy — only those of the RADIO FPGA spec, items B1…B6 (marks "R1 B…" below): GEN = 2 (DAC and read of 0x09xx — from the private part),
// ports clk_dac_o/p_dac, table bits by GEN == 1, parameters of the s9_ana copy. With GEN = 0/1 and default parameters the design is the same
// as the base (proof — a build of OSNOVA from the copy versus the base).
// mcpscope K1 — the common foundation of the family's FPGA designs as one module per the common FPGA spec, stage F1.
// The private part (FAST, STREAM) connects to the "private part" ports below; the OSNOVA design (kind 1) — without it (osnova.v).
//
// Contents and sources:
//   clocks: PLL and common clock start — scope8 0xC2DC (patch/fpga/scope/scope8.v:67-99, worked on the device); the start count 0x0041 —
//          modulo 16 ("low 4 bits"; in scope8 it saturated at 15);
//   register bus — mcb_bus (s9_bus + reset when the clock stops); service — mcb_svc (SCLK clock) and mcb_osc (OSC clock: power,
//          button, exchange without the ADC clock); receive — mcb_rx (s9_rx + OSER8 reset by the common start); word and 0x0130 —
//          mcb_word; channel input — s9_ana unchanged; generator — mcb_gen (GEN = 1); output — mcb_out;
//   port E pins — exactly the two conditions of the spec, as direct functions of pins PE1, PE2, PE3 (below, "bus pins").
// The clock of the D pin registers and flags is the DCS output (UG286 §3.2, mode without glitch protection, SELFORCE = 1):
// FCLK/3 when locked and clocks started (main_ok from mcb_osc), otherwise OSC. Switching happens only on an ADC clock change, when
// there is no output (the app changes the clock without output); a short clock glitch can corrupt only a register read byte —
// losing a started exchange is allowed by the spec. The output conditions do not depend on the clock.
module mcb_base #(
    parameter [15:0]  USERCODE = 16'hF101,
    parameter [31:0]  BUILD_DATE = 32'h20261129,
    parameter [7:0]   MAPV = 8'h10,         // common map version of this revision
    parameter [63:0]  CLK_PAT = {8'hE1, 8'h87, 8'h1E, 8'h78, 8'hC3, 8'h0F, 8'h3C, 8'hF0},
    parameter [55:0]  CLK_DLY = {7'd62, 7'd72, 7'd74, 7'd77, 7'd79, 7'd84, 7'd84, 7'd78},
    parameter [7:0]   CLK_ODDR = 8'h00,
    parameter [7:0]   CLK_O4 = 8'h00,       // F2-N: lanes clocked by OSER4 (mcb_rx.v); non-zero — also CLKDIV 2 (h2 = FCLK/2) started by ph_rst
    parameter integer ODDR_A = 1,           // K1-G2: slot of the lane clock edge on ODDRC on the OSER8 pattern scale (mcb_word.v); measured on the device: 1 at delay 46 (A ≈ 1.2)
    parameter [6:0]   PCK_DLY = 7'd60,      // F1.2-A: delay of the PE0 output clock after load (0x0120) — the middle of the window (window_f12.py)
    parameter [6:0]   DAT_ODLY = 7'd20,     // F1.2-A: fixed IODELAY delay of data and flags to the processor (window — towards the middle of the line)
    parameter [7:0]   BLANK = 8'd119,       // per the spec
    parameter integer GEN = 1,              // generator; R1 B1: 2 — DAC and read of 0x09xx from the private part (p_dac, p_rq), no mcb_gen
    // R1 B6: values after load and windows of the s9_ana copy (default — as the base)
    parameter [11:0]  ANA_DUTY2 = 12'd2600, ANA_DUTY3 = 12'd3600,
    parameter         ANA_HOLD = 1'b1,
    parameter integer ANA_GCLAMP = 0, ANA_GPWM_OSC = 0,
    parameter integer FRM = 0,              // whether the private part has the "frame" source (0x0A00 bits 3:2 = 1)
    // capability table
    parameter [7:0]   KIND = 8'd1, PVER = 8'd1, MAXMHZ = 8'd100,
    parameter [7:0]   C34_EXTRA = 8'h00,    // bits of 0x0034 from the private part (1 — lane correction, 5 — second channel)
    parameter [7:0]   C35 = 8'h00, C38 = 8'h00, C39 = 8'h00, C3B = 8'h01, C3C = 8'h00,
    parameter [15:0]  C36 = 16'h0000,
    parameter integer SIM_OSC = 0
)(
    input         sim_oclk,                 // simulation only (SIM_OSC = 1)
    input         clk_ref,
    output [7:0]  adc_clk,
    input  [63:0] adc,
    inout  [7:0]  pe_d,
    inout         pe0,
    input         pe1,
    inout         pe2,
    inout         pe3,
    output [2:0]  ch1_gain, output ch1_div, ch1_ac, ch1_bw20, ch1_bw150,
    output [2:0]  ch2_gain, output ch2_div, ch2_ac, ch2_bw20, ch2_bw150,
    output        route_a, route_b,
    output        power_hold,
    input         power_btn,
    input         clk_dac,
    output        dac_clk,
    output [13:0] dac_d,
    output        pwm_ch1, pwm_ch2, pwm_gen_off, pwm_gen_amp,
    output        hold_b,
    input  [3:0]  probe_in,                 // {171, 170, 42, 5}: inputs only
    // ---- private part
    output        sclk_o, pclk_o,
    output        p_wr, p_wsel, p_rd_stb,
    output [15:0] p_wa, p_ra,
    output [7:0]  p_wd,
    input  [7:0]  p_rq,                     // private part answer (register; 0x04xx, 0x06xx, 0x0Axx)
    output [127:0] w128, output [47:0] wcnt, output w8,
    input         frm_we, input [7:0] frm_din, input frm_end,
    // R1 B2: DAC from the private part (only GEN = 2): DAC clock (pin 3) out, the DAC code — a private part register in the clk_dac clock
    output        clk_dac_o,
    input  [13:0] p_dac
);
    localparam [7:0] C30 = 8'd1;
    localparam [7:0] C34 = {2'b00, 1'b0, 1'b1, 1'b1, 1'b1, 1'b0, GEN == 1} | C34_EXTRA;   // R1 B5: was GEN != 0   // 4 counter, 3 header, 2 delay positions
    localparam [7:0] C3A = GEN == 1 ? 8'd11 : 8'd0;  // R1 B5: was GEN != 0;                                    // 2 048 points
    localparam [7:0] C3F = C30 ^ KIND ^ PVER ^ MAXMHZ ^ C34 ^ C35 ^ C36[7:0] ^ C36[15:8] ^ C38 ^ C39 ^ C3A ^ C3B ^ C3C;
    localparam [127:0] CAPT = {C3F, 8'd0, 8'd0, C3C, C3B, C3A, C39, C38, C36[15:8], C36[7:0], C35, C34, MAXMHZ, PVER, KIND, C30};

    // ---- clocks (scope8 0xC2DC)
    wire lock, fclk_pll, fclk, pclk, sclk, clk_m3, oclk, m3s;
    wire gnd = 1'b0;
    rPLL #(.FCLKIN("95"), .DYN_IDIV_SEL("false"), .IDIV_SEL(0), .DYN_FBDIV_SEL("false"), .FBDIV_SEL(4),
           .DYN_ODIV_SEL("false"), .ODIV_SEL(2), .PSDA_SEL("0000"), .DYN_DA_EN("false"), .DUTYDA_SEL("1000"),
           .CLKOUT_FT_DIR(1'b1), .CLKOUTP_FT_DIR(1'b1), .CLKOUT_DLY_STEP(0), .CLKOUTP_DLY_STEP(0),
           .CLKFB_SEL("internal"), .CLKOUT_BYPASS("false"), .CLKOUTP_BYPASS("false"), .CLKOUTD_BYPASS("false"),
           .DYN_SDIV_SEL(2), .CLKOUTD_SRC("CLKOUT"), .CLKOUTD3_SRC("CLKOUT"), .DEVICE("GW1N-9C")) pll (
        .CLKIN(clk_ref), .CLKFB(gnd), .FBDSEL(6'd0), .IDSEL(6'd0), .ODSEL(6'd0), .PSDA(4'd0), .DUTYDA(4'd0),
        .FDLY(4'd0), .RESET(gnd), .RESET_P(gnd), .CLKOUT(fclk_pll), .CLKOUTP(), .CLKOUTD(), .CLKOUTD3(clk_m3), .LOCK(lock));
    reg [1:0] ph_lk = 2'b00; reg [9:0] ph_cnt = 10'd0; reg ph_stop = 1'b1, ph_rst = 1'b1, ph_done = 1'b0; reg [3:0] ph_sd = 4'hF;
    always @(posedge clk_ref or negedge lock)
        if (!lock) begin ph_lk <= 2'b00; ph_cnt <= 10'd0; ph_stop <= 1'b1; ph_done <= 1'b0; end
        else begin
            ph_lk <= {ph_lk[0], 1'b1};
            if (ph_lk[1] & ~(ph_cnt[9] & ph_cnt[5])) ph_cnt <= ph_cnt + 1'b1;
            ph_stop <= ~(ph_cnt[9] & ph_cnt[5]);
            ph_done <= ph_cnt[9] & ph_cnt[5];
        end
    always @(posedge clk_ref or negedge lock)
        if (!lock) ph_sd <= 4'h0; else ph_sd <= {ph_sd[2:0], ph_stop};
    always @(posedge clk_ref) ph_rst <= ~ph_cnt[9] & (ph_rst | (&ph_sd));
    reg ph_done_d = 1'b0; reg [3:0] ph_n = 4'd0; reg [3:0] ph_g = 4'd0;
    always @(posedge clk_ref) begin
        ph_done_d <= ph_done;
        if (ph_done & ~ph_done_d) ph_n <= ph_n + 1'b1;          // modulo 16
        ph_g <= ph_n ^ (ph_n >> 1);                              // Gray code for crossing into OSC and PCLK
    end
    DHCEN fg(.CLKOUT(fclk), .CLKIN(fclk_pll), .CE(ph_stop));
    wire ph_rstn = ~ph_rst;
    CLKDIV #(.DIV_MODE("4"), .GSREN("false")) d4(.CLKOUT(pclk), .HCLKIN(fclk), .RESETN(ph_rstn), .CALIB(gnd));
    CLKDIV #(.DIV_MODE("8"), .GSREN("false")) d8(.CLKOUT(sclk), .HCLKIN(fclk), .RESETN(ph_rstn), .CALIB(gnd));
    // F2-N: h2 = FCLK/2 — the PCLK clock of the OSER4 elements (UG289E §4.3.3: PCLK = FCLK/2); started by the same ph_rst reset as d4 and d8
    wire h2;
    generate if (CLK_O4 != 8'h00) begin : h2g
        CLKDIV #(.DIV_MODE("2"), .GSREN("false")) d2(.CLKOUT(h2), .HCLKIN(fclk), .RESETN(ph_rstn), .CALIB(gnd));
    end else begin : h2n
        assign h2 = 1'b0;
    end endgenerate
    assign sclk_o = sclk; assign pclk_o = pclk;

    // ---- register bus (SCLK): held in the initial state while the clock is stopped; release — 2 SCLK cycles
    wire arst_a = ph_rst | ~lock;
    reg [1:0] brs = 2'b11;
    always @(posedge sclk or posedge arst_a) if (arst_a) brs <= 2'b11; else brs <= {brs[0], 1'b0};
    wire wr, wsel, cmd_stb, rd_stb, rd_cap, bus_up; wire [15:0] wa, ra; wire [7:0] wd, bus_rd;
    reg [7:0] rdata = 0;
    mcb_bus #(.BLANK(BLANK)) bus(.clk(sclk), .arst(brs[1]), .pe0(pe0), .pe1(pe1), .pe2(pe2), .pe3(pe3), .pe_d(pe_d), .wr(wr),
        .wsel(wsel), .wa(wa), .wd(wd), .cmd_stb(cmd_stb), .ra(ra), .rd_stb(rd_stb), .rd_cap(rd_cap), .rdata(rdata), .rd(bus_rd), .up(bus_up));
    assign p_wr = wr; assign p_wsel = wsel; assign p_rd_stb = rd_stb; assign p_wa = wa; assign p_ra = ra; assign p_wd = wd;

    // ---- power, button, exchange without the ADC clock (OSC)
    wire main_ok; wire [7:0] st_btn, st40, osc_rq; wire [3:0] ph_n_o; wire out_en, t_off, t_lock, v_lock, t_lclr;
    mcb_osc #(.USERCODE(USERCODE), .MAPV(MAPV), .CAPT(CAPT), .BLANK(BLANK), .SIM_OSC(SIM_OSC)) po(.sim_oclk(sim_oclk),
        .pe0(pe0), .pe1(pe1), .pe2(pe2), .pe3(pe3), .pe_d(pe_d), .power_btn(power_btn), .pins(probe_in), .lock_a(lock),
        .ph_done_a(ph_done & bus_up), .ph_g(ph_g), .out_en_a(out_en), .t_off_a(t_off), .t_lock_a(t_lock), .v_lock_a(v_lock),
        .t_lclr_a(t_lclr), .oclk(oclk), .power_hold(power_hold), .rq(osc_rq), .main_ok(main_ok), .st_btn(st_btn),
        .st40(st40), .ph_n(ph_n_o));
    wire [7:0] rq_svc;
    mcb_svc #(.USERCODE(USERCODE), .MAPV(MAPV), .CAPT(CAPT), .BUILD_DATE(BUILD_DATE)) svc(.clk(sclk), .wr(wr), .wa(wa),
        .wd(wd), .cmd_stb(cmd_stb), .rd_cap(rd_cap), .ra(ra), .rq(rq_svc), .pins(probe_in), .st_btn_a(st_btn),
        .st40_a(st40), .ph_n_a(ph_n_o), .out_en(out_en), .t_off(t_off), .t_lock(t_lock), .v_lock(v_lock), .t_lclr(t_lclr));

    // ---- clock of the D, PE0, PE2, PE3 pin registers and of the FIFO read
    DCS #(.DCS_MODE("RISING")) dcs(.CLK0(clk_m3), .CLK1(oclk), .CLK2(gnd), .CLK3(gnd),
        .CLKSEL(main_ok ? 4'b0001 : 4'b0010), .SELFORCE(1'b1), .CLKOUT(m3s));

    // ---- receive, word
    wire [63:0] raw; wire pk_dyn, pk_dir, pk_val; wire [7:0] rq_rx, rq_word; wire [7:0] early; wire [1:0] clk_duty; wire [2:0] clk_rot;
    mcb_rx #(.CLK_PAT(CLK_PAT), .CLK_DLY(CLK_DLY), .CLK_ODDR(CLK_ODDR), .CLK_O4(CLK_O4), .PCK_DLY(PCK_DLY)) rx(.fclk(fclk), .pclk(pclk), .sclk(sclk), .rst(ph_rst), .h2(h2),
        .adc_clk(adc_clk), .adc(adc), .raw(raw), .wr(wr), .wa(wa), .wd(wd), .ra(ra), .rq(rq_rx), .pk_dyn(pk_dyn), .pk_dir(pk_dir),
        .pk_val(pk_val), .duty_o(clk_duty), .rot_o(clk_rot));
    mcb_word #(.CLK_PAT(CLK_PAT), .CLK_ODDR(CLK_ODDR), .ODDR_A(ODDR_A), .R1_MUX(FRM != 0 ? 1 : 0)) word(.pclk(pclk), .sclk(sclk), .r0(raw), .duty(clk_duty), .rot(clk_rot), .w128(w128), .wcnt(wcnt), .w8(w8), .early(early), .wr(wr), .wa(wa),
        .wd(wd), .ra(ra), .rq(rq_word));

    // ---- channel input (s9_ana unchanged)
    wire [7:0] rq_ana; wire [3:0] pwm;
    s9_ana #(.DUTY2_RST(ANA_DUTY2), .DUTY3_RST(ANA_DUTY3), .HOLD_RST(ANA_HOLD), .GCLAMP(ANA_GCLAMP), .GPWM_OSC(ANA_GPWM_OSC))   // R1 B6
        ana(.clk(sclk), .oclk(oclk), .wr(wr),     // R3-b round 4: oclk — for ANA_GPWM_OSC = 1
            .wa(wa), .wd(wd), .ra(ra), .rq(rq_ana),
        .ch1_gain(ch1_gain), .ch1_div(ch1_div), .ch1_ac(ch1_ac), .ch1_bw20(ch1_bw20), .ch1_bw150(ch1_bw150),
        .ch2_gain(ch2_gain), .ch2_div(ch2_div), .ch2_ac(ch2_ac), .ch2_bw20(ch2_bw20), .ch2_bw150(ch2_bw150),
        .route_a(route_a), .route_b(route_b), .pwm(pwm), .hold_b(hold_b));
    assign {pwm_gen_amp, pwm_gen_off, pwm_ch2, pwm_ch1} = pwm;

    // ---- generator
    wire [7:0] rq_gen;
    generate if (GEN == 2) begin : gp        // R1 B3: the DAC register (initial 8192) is in the private part, clk_dac clock; no logic here
        assign rq_gen = 8'h00; assign dac_d = p_dac;
    end else if (GEN != 0) begin : gn
        mcb_gen g(.sclk(sclk), .clk_dac(clk_dac), .wr(wr), .wa(wa), .wd(wd), .ra(ra), .rq(rq_gen), .dac_d(dac_d));
    end else begin : ngn
        assign rq_gen = 8'h00; assign dac_d = 14'd8192;
    end endgenerate
    assign dac_clk = ~clk_dac;              // like scope8/scope9: data changes on the rising edge, the DAC samples in the middle
    assign clk_dac_o = clk_dac;             // R1 B2

    // ---- output
    wire [7:0] pe_qr, pe_q, rq_out; wire hs_qr, vs_qr, hs_q, vs_q, pe0_o;
    mcb_out #(.FRM(FRM), .PCK_DLY(PCK_DLY)) out(.pclk(pclk), .sclk(sclk), .m3s(m3s), .r0(raw), .wcnt(wcnt), .frm_we(frm_we), .frm_din(frm_din),
        .frm_end(frm_end), .pe1(pe1), .wr(wr), .wa(wa), .wd(wd), .ra(ra), .rd_cap(rd_cap), .rq(rq_out), .bus_rd(bus_rd),
        .osc_rq(osc_rq), .sel_a(main_ok), .ph_g(ph_g), .pk_dyn(pk_dyn), .pk_dir(pk_dir), .pk_val(pk_val), .pe_q(pe_qr),
        .hs_q(hs_qr), .vs_q(vs_qr), .pe0_o(pe0_o), .out_en(out_en));
    // F1.2-A: data and flags to the processor go through the pin IODELAY with a fixed delay DAT_ODLY (like the PE0 clock, mcb_out): for
    // PE0 and data the IODELAY insertion delay is the same, and DAT_ODLY steps shift the receive window towards the middle of the PE0 line
    // (tools/f1/window_f12.py: without them the middle of the window at 1000 is near the lower edge, the window hits the upper one). Pin register →
    // IODELAY → buffer — UG289E §4.1 (an FF in the pin can drive Buffer/IODELAY); IODELAY only on the output (§4.4.1: input and output at the same time are not allowed; the D, PE2, PE3 input to the logic bypasses it).
    // The output conditions (below) do not change.
    genvar gi;
    generate for (gi = 0; gi < 10; gi = gi + 1) begin : odl
        wire dq;
        wire di = gi < 8 ? pe_qr[gi] : gi == 8 ? hs_qr : vs_qr;
        IODELAY #(.C_STATIC_DLY(DAT_ODLY)) d(.DI(di), .SDTAP(1'b0), .SETN(1'b0), .VALUE(1'b0), .DO(dq), .DF());
        if (gi < 8) begin : dd assign pe_q[gi] = dq; end
        else if (gi == 8) begin : dh assign hs_q = dq; end
        else begin : dv assign vs_q = dq; end
    end endgenerate

    // ---- block select for read (like scope9.v): the blocks deliver a register, here one more cycle; the bus takes the byte on the CAP-th cycle
    always @(posedge sclk) case (ra[15:8])
        8'h00, 8'h0B: rdata <= rq_svc;
        8'h01: rdata <= rq_rx | rq_word;
        8'h03: rdata <= rq_ana;
        8'h09: rdata <= (GEN == 2) ? p_rq : rq_gen;          // R1 B4
        8'h0A: rdata <= rq_out | p_rq;
        8'h04, 8'h05, 8'h06: rdata <= p_rq;
        default: rdata <= 8'h00;
    endcase

    // ---- bus pins (per the spec): the FPGA drives PE0, PE2, PE3 only when PE1 = 1; D — when PE1 = 1 and when PE1 = PE2 = PE3 = 0.
    // This is the only place in the design where port E lines get an output.
    wire drive_csi = pe1;
    wire pe_oe = drive_csi | (~pe2 & ~pe3);
    assign pe_d = pe_oe ? pe_q : 8'hZZ;
    assign pe0 = drive_csi ? pe0_o : 1'bZ;
    assign pe2 = drive_csi ? hs_q : 1'bZ;
    assign pe3 = drive_csi ? vs_q : 1'bZ;
endmodule
