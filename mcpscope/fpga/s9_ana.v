// scope9: channel input 0x0300–0x03FF: V/div relays, divider, coupling, bandwidth, routing by channel mode, 4 PWMs, pin 41.
// Pin tables are from scope8 (determined experimentally), unchanged. SCLK clock.
//   0x0300 RW CH1 V/div, index 0…11 (20 V … 5 mV/div; 2 mV is done digitally by the core); default 0 — the coarsest
//   0x0301 RW CH1 bandwidth: 0 full, 1 150 MHz, 2 20 MHz;   0x0302 RW CH1 coupling: 1 = AC, 0 = DC
//   0x0304 RW CH2 V/div;   0x0305 RW CH2 bandwidth;   0x0306 RW CH2 coupling
//   0x0308 RW channel mode (like stock 0x2E): 0 two channels, 1 and 2 — one (routing route_a/route_b)
//   0x0309 RW pin 41 (hold_b): 0 for sine, 1 for waveforms 1–5; 1 after load
//   0x0310 + 2n RW PWM n (0 CH1, 1 CH2, 2 generator offset, 3 generator amplitude): 12 bits LE, writing the high byte applies.
//              Period 2^12 SCLK cycles = 14.5 kHz, all four start together (as in scope8).
module s9_ana (
    input             clk,
    input             wr, input [15:0] wa, input [7:0] wd, input [15:0] ra,
    output reg [7:0]  rq = 0,
    output     [2:0]  ch1_gain, output ch1_div, ch1_ac, ch1_bw20, ch1_bw150,
    output     [2:0]  ch2_gain, output ch2_div, ch2_ac, ch2_bw20, ch2_bw150,
    output            route_a, route_b,
    output     [3:0]  pwm,                  // {gen. amplitude, gen. offset, CH2, CH1}
    output reg        hold_b = 1'b1
);
    reg [3:0] vdiv1 = 4'd0, vdiv2 = 4'd0;
    reg [1:0] bw1 = 2'd0, bw2 = 2'd0, chmode = 2'd1;
    reg ac1 = 1'b0, ac2 = 1'b0;
    reg [11:0] duty [0:3]; reg [7:0] duty_lo [0:3] /* synthesis syn_ramstyle = "registers" */;   // F1.1 (No. 207): memory as registers, not SSRAM: in an SSRAM block Gowin does not set the RESET bit on neighbouring flip-flops, so they come up as 1
    initial begin duty[0] = 12'd1400; duty[1] = 12'd1400; duty[2] = 12'd2600; duty[3] = 12'd3600;
                  duty_lo[0] = 0; duty_lo[1] = 0; duty_lo[2] = 0; duty_lo[3] = 0; end
    function [2:0] gain1(input [3:0] i);
        case (i % 6) 0: gain1 = 3'b011; 1: gain1 = 3'b100; 2: gain1 = 3'b110; 3: gain1 = 3'b010; 4: gain1 = 3'b001; default: gain1 = 3'b000; endcase
    endfunction
    function [2:0] gain2(input [3:0] i);
        case (i) 0: gain2 = 3'b010; 1: gain2 = 3'b110; 2: gain2 = 3'b100; 3: gain2 = 3'b011; 4: gain2 = 3'b000; 5: gain2 = 3'b001;
                 6: gain2 = 3'b010; 7: gain2 = 3'b110; 8: gain2 = 3'b100; 9: gain2 = 3'b011; 10: gain2 = 3'b000; default: gain2 = 3'b001; endcase
    endfunction
    wire two = chmode == 2'd0;
    assign ch1_gain = gain1(vdiv1);  assign ch1_div = vdiv1 >= 4'd6;  assign ch1_ac = ~ac1;
    assign ch2_gain = gain2(vdiv2);  assign ch2_div = vdiv2 >= 4'd6;  assign ch2_ac = ~ac2;   // on the pin 1 = DC
    assign ch1_bw20 = bw1 == 2'd2;   assign ch1_bw150 = bw1 == 2'd1 || (two && bw1 == 2'd0);
    assign ch2_bw20 = bw2 == 2'd2;   assign ch2_bw150 = bw2 == 2'd1 || (two && bw2 == 2'd0);
    assign route_a = chmode == 2'd1;
    assign route_b = chmode != 2'd2;

    reg [11:0] pwm_cnt = 0; reg [3:0] pwm_q = 0;
    always @(posedge clk) begin
        pwm_cnt <= pwm_cnt + 1'b1;
        pwm_q <= {pwm_cnt < duty[3], pwm_cnt < duty[2], pwm_cnt < duty[1], pwm_cnt < duty[0]};
    end
    assign pwm = pwm_q;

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
                if (wa[0]) duty[wa[2:1]] <= {wd[3:0], duty_lo[wa[2:1]]}; else duty_lo[wa[2:1]] <= wd;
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
