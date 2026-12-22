// fnirsi-fm R3-b: COPY of mcpscope/fpga/s9_ana.v. Changes — only those of the RADIO FPGA spec (marks "R1"):
// parameters of the values after load DUTY2_RST (0x0314), DUTY3_RST (0x0316), HOLD_RST (0x0309, pin 41) and the GCLAMP write windows
// (0x0314 → 2448…2856, 0x0316 → 3600…4000, applied to the assembled 12-bit value). By default — as the base (2600, 3600, 1, no windows).
// GPWM_OSC (R3-b round 4, variant 0xF602): 1 — PWM 2 and 3 (generator offset and amplitude) are clocked by oclk (OSC
// mcb_osc, 62.5 MHz ± 5 %) instead of SCLK: when SCLK stops, the PWM keeps running with the last duty cycle instead of freezing at 0 or 1
// (generator output safety). Crossing SCLK → OSC (round 4, saving flip-flops):
// a write of the high byte of 0x0315/0x0317 (it applies the duty cycle) toggles the flag gt (SCLK); in the OSC clock it goes through 2 registers,
// and on a change of the synchronised flag c2/c3 take duty[2]/duty[3] directly from the SCLK registers — by that moment they have been stable for ≥ 2 OSC cycles
// (the next applying write comes no earlier than 2 bus bytes later ≈ 200 ns > 3 OSC cycles ≈ 50 ns). After load —
// DUTY2_RST/DUTY3_RST in both domains.
// Period 2^12 OSC cycles ≈ 65.5 us (15.3 kHz) — the same order as before (2^12 SCLK). PWM 0, 1 (CH1, CH2) — as the base. GPWM_OSC = 0 — as the base.
// scope9: channel input 0x0300–0x03FF: V/div relays, divider, coupling, bandwidth, routing by channel mode, 4 PWM, pin 41.
// Pin tables — scope8 (found experimentally), unchanged. SCLK clock.
//   0x0300 RW V/div CH1, index 0…11 (20 V … 5 mV/div; 2 mV is done digitally by the core); default 0 — the coarsest
//   0x0301 RW bandwidth CH1: 0 full, 1 150 MHz, 2 20 MHz;   0x0302 RW coupling CH1: 1 = AC, 0 = DC
//   0x0304 RW V/div CH2;   0x0305 RW bandwidth CH2;   0x0306 RW coupling CH2
//   0x0308 RW channel mode (like stock 0x2E): 0 two channels, 1 and 2 — one (routing route_a/route_b)
//   0x0309 RW pin 41 (hold_b): 0 on sine, 1 on waveforms 1–5; after load 1
//   0x0310 + 2n RW PWM n (0 CH1, 1 CH2, 2 generator offset, 3 generator amplitude): 12 bits LE, a write of the high byte applies.
//              Period 2^12 SCLK cycles = 14.5 kHz, all four start together (like scope8).
module s9_ana #(
    parameter [11:0]  DUTY2_RST = 12'd2600, DUTY3_RST = 12'd3600,   // R1 §2.3
    parameter         HOLD_RST = 1'b1,
    parameter integer GCLAMP = 0, GPWM_OSC = 0
)(
    input             clk,
    input             oclk,                 // OSC clock (only GPWM_OSC = 1)
    input             wr, input [15:0] wa, input [7:0] wd, input [15:0] ra,
    output reg [7:0]  rq = 0,
    output     [2:0]  ch1_gain, output ch1_div, ch1_ac, ch1_bw20, ch1_bw150,
    output     [2:0]  ch2_gain, output ch2_div, ch2_ac, ch2_bw20, ch2_bw150,
    output            route_a, route_b,
    output     [3:0]  pwm,                  // {gen. amplitude, gen. offset, CH2, CH1}
    output reg        hold_b = HOLD_RST
);
    reg [3:0] vdiv1 = 4'd0, vdiv2 = 4'd0;
    reg [1:0] bw1 = 2'd0, bw2 = 2'd0, chmode = 2'd1;
    reg ac1 = 1'b0, ac2 = 1'b0;
    reg [11:0] duty [0:3]; reg [7:0] duty_lo [0:3] /* synthesis syn_ramstyle = "registers" */;   // F1.1 (No. 207): memory as registers, not SSRAM: in an SSRAM block Gowin does not set the RESET bit on neighbouring flip-flops, they come up as 1
    initial begin duty[0] = 12'd1400; duty[1] = 12'd1400; duty[2] = DUTY2_RST; duty[3] = DUTY3_RST;
                  duty_lo[0] = 0; duty_lo[1] = 0; duty_lo[2] = 0; duty_lo[3] = 0; end
    function [2:0] gain1(input [3:0] i);
        case (i % 6) 0: gain1 = 3'b011; 1: gain1 = 3'b100; 2: gain1 = 3'b110; 3: gain1 = 3'b010; 4: gain1 = 3'b001; default: gain1 = 3'b000; endcase
    endfunction
    function [2:0] gain2(input [3:0] i);
        case (i) 0: gain2 = 3'b010; 1: gain2 = 3'b110; 2: gain2 = 3'b100; 3: gain2 = 3'b011; 4: gain2 = 3'b000; 5: gain2 = 3'b001;
                 6: gain2 = 3'b010; 7: gain2 = 3'b110; 8: gain2 = 3'b100; 9: gain2 = 3'b011; 10: gain2 = 3'b000; default: gain2 = 3'b001; endcase
    endfunction
    // R1 GCLAMP: core windows — 0x0314 (n = 2) 2448…2856, 0x0316 (n = 3) 3600…4000; n 0, 1 — as is
    function [11:0] gclamp(input [1:0] n, input [11:0] v);
        case (n)
            2'd2: gclamp = (v < 12'd2448) ? 12'd2448 : (v > 12'd2856) ? 12'd2856 : v;
            2'd3: gclamp = (v < 12'd3600) ? 12'd3600 : (v > 12'd4000) ? 12'd4000 : v;
            default: gclamp = v;
        endcase
    endfunction
    wire two = chmode == 2'd0;
    assign ch1_gain = gain1(vdiv1);  assign ch1_div = vdiv1 >= 4'd6;  assign ch1_ac = ~ac1;
    assign ch2_gain = gain2(vdiv2);  assign ch2_div = vdiv2 >= 4'd6;  assign ch2_ac = ~ac2;   // 1 on the pin = DC
    assign ch1_bw20 = bw1 == 2'd2;   assign ch1_bw150 = bw1 == 2'd1 || (two && bw1 == 2'd0);
    assign ch2_bw20 = bw2 == 2'd2;   assign ch2_bw150 = bw2 == 2'd1 || (two && bw2 == 2'd0);
    assign route_a = chmode == 2'd1;
    assign route_b = chmode != 2'd2;

    reg [11:0] pwm_cnt = 0; reg [3:0] pwm_q = 0;
    always @(posedge clk) begin
        pwm_cnt <= pwm_cnt + 1'b1;
        pwm_q <= {pwm_cnt < duty[3], pwm_cnt < duty[2], pwm_cnt < duty[1], pwm_cnt < duty[0]};
    end
    wire [1:0] pwm_o;                       // GPWM_OSC: PWM 2, 3 from the OSC domain
    generate if (GPWM_OSC != 0) begin : gpo
        // flag "duty cycle 2/3 applied" (SCLK clock): a write of the high byte of 0x0315/0x0317 — the same one that applies duty[2]/duty[3]
        // (the whole block only when GPWM_OSC ≠ 0: at 0 the design is the same as the base — OSNOVA byte for byte, base_eq.sh)
        reg gt = 1'b0;
        always @(posedge clk) if (wr && wa[15:3] == 13'b0000_0011_0001_0 && wa[0] && wa[2]) gt <= ~gt;
        reg [11:0] c2 = DUTY2_RST, c3 = DUTY3_RST;
        reg [2:0] gs = 3'b000;              // gt through 2 OSC registers + the previous synchronised value
        reg [11:0] ocnt = 12'd0; reg [1:0] oq = 2'b00;
        always @(posedge oclk) begin
            gs <= {gs[1:0], gt};
            if (gs[2] ^ gs[1]) begin c2 <= duty[2]; c3 <= duty[3]; end                       // MUT_GPWM
            ocnt <= ocnt + 1'b1;
            oq <= {ocnt < c3, ocnt < c2};
        end
        assign pwm_o = oq;
    end else begin : gps
        assign pwm_o = 2'b00;
    end endgenerate
    assign pwm = (GPWM_OSC != 0) ? {pwm_o, pwm_q[1:0]} : pwm_q;   // GPWM_OSC = 0 — as the base (assign pwm = pwm_q)   MUT_SCLK

    always @(posedge clk) begin
        if (wr) begin
            case (wa)
                16'h0300: vdiv1 <= (wd[3:0] > 4'd11) ? 4'd11 : wd[3:0];
                16'h0301: bw1 <= wd[1:0];
                16'h0302: ac1 <= wd[0];
                16'h0304: vdiv2 <= (wd[3:0] > 4'd11) ? 4'd11 : wd[3:0];
                16'h0305: bw2 <= wd[1:0];
                16'h0306: ac2 <= wd[0];
                16'h0308: chmode <= wd[1:0];
                16'h0309: hold_b <= wd[0];
                default: ;
            endcase
            if (wa[15:3] == 13'b0000_0011_0001_0) begin   // 0x0310…0x0317
                if (wa[0]) duty[wa[2:1]] <= (GCLAMP != 0) ? gclamp(wa[2:1], {wd[3:0], duty_lo[wa[2:1]]}) : {wd[3:0], duty_lo[wa[2:1]]};
                else duty_lo[wa[2:1]] <= wd;
            end
        end
        case (ra)
            16'h0300: rq <= {4'd0, vdiv1};
            16'h0301: rq <= {6'd0, bw1};
            16'h0302: rq <= {7'd0, ac1};
            16'h0304: rq <= {4'd0, vdiv2};
            16'h0305: rq <= {6'd0, bw2};
            16'h0306: rq <= {7'd0, ac2};
            16'h0308: rq <= {6'd0, chmode};
            16'h0309: rq <= {7'd0, hold_b};
            16'h0310, 16'h0312, 16'h0314, 16'h0316: rq <= duty[ra[2:1]][7:0];
            16'h0311, 16'h0313, 16'h0315, 16'h0317: rq <= {4'd0, duty[ra[2:1]][11:8]};
            default: rq <= 8'h00;
        endcase
    end
endmodule
