// fnirsi-fm R3-b round 4: testbench of the s9_ana copy with GPWM_OSC = 1 (generator PWM from OSC; variant 0xF602) and GCLAMP = 1, RADIO parameters.
// Clocks: SCLK 16.84 ns (950 MS/s), OSC 15.2…16.8 ns (+SCL… — plus-argument +osc=half_period_ps), unrelated.
// Checks (duty of PWM 2 and 3 — count of ones over a whole period of 4 096 OSC cycles against the expected value):
//   1. after load: 2626 and 3990 (before any write), pin 41 = 0;
//   2. write 0x0314/15 = 2700, 0x0316/17 = 3700 → OSC PWM = 2700 / 3700; write outside the window (0x0314 = 100, 0x0316 = 4095) → 2448 / 4000;
//   3. SCLK STOPPED (ADC clock failure): PWM 2 and 3 keep running with the last duty for ≥ 8 periods (do not freeze at 0 or 1);
//   4. SCLK runs again, write 0x0314 = 2626 → accepted.
// Result: a final line reporting "correct" or "errors (n)".
`timescale 1ns/1ps
module tb;
    integer oh = 8000;                        // OSC half period, ps
    reg sclk = 0, oclk = 0, s_run = 1;
    always #8.421 if (s_run) sclk = ~sclk;
    initial begin if (!$value$plusargs("osc=%d", oh)) oh = 8000; forever begin #(oh / 1000.0); oclk = ~oclk; end end
    reg wr = 0; reg [15:0] wa = 0, ra = 0; reg [7:0] wd = 0;
    wire [7:0] rq; wire [3:0] pwm; wire hb;
    wire [2:0] g1, g2; wire d1, a1, b20a, b150a, d2, a2, b20b, b150b, ra_, rb_;
    s9_ana #(.DUTY2_RST(12'd2626), .DUTY3_RST(12'd3990), .HOLD_RST(1'b0), .GCLAMP(1), .GPWM_OSC(1)) dut (.clk(sclk), .oclk(oclk),
        .wr(wr), .wa(wa), .wd(wd), .ra(ra), .rq(rq), .ch1_gain(g1), .ch1_div(d1), .ch1_ac(a1), .ch1_bw20(b20a), .ch1_bw150(b150a),
        .ch2_gain(g2), .ch2_div(d2), .ch2_ac(a2), .ch2_bw20(b20b), .ch2_bw150(b150b), .route_a(ra_), .route_b(rb_), .pwm(pwm), .hold_b(hb));
    integer err = 0;
    task w(input [15:0] a, input [7:0] d); begin @(negedge sclk); wr = 1; wa = a; wd = d; @(negedge sclk); wr = 0; end endtask
    // duty of PWM n (2 or 3) over one full period: wait for the period start (OSC counter = 0), count ones over 4 096 cycles
    integer c2, c3, k;
    task duty(output integer d2o, output integer d3o);
        begin
            @(posedge oclk); while (dut.gpo.ocnt != 12'd1) @(posedge oclk);   // oq is one cycle after the counter: the PWM period starts at ocnt = 1
            d2o = 0; d3o = 0;
            for (k = 0; k < 4096; k = k + 1) begin @(negedge oclk); d2o = d2o + pwm[2]; d3o = d3o + pwm[3]; end
        end
    endtask
    task chk(input integer e2, input integer e3, input string what);
        begin
            duty(c2, c3);
            if (c2 != e2 || c3 != e3) begin err = err + 1; $display("ERROR %s: PWM2 %0d (expected %0d), PWM3 %0d (expected %0d)", what, c2, e2, c3, e3); end
            else $display("%s: PWM2 %0d, PWM3 %0d — correct", what, c2, c3);
        end
    endtask
    integer per;
    initial begin
        #200;
        if (hb !== 1'b0) begin err = err + 1; $display("ERROR: pin 41 after load = %b", hb); end
        chk(2626, 3990, "after load");
        w(16'h0314, 8'hDC); w(16'h0315, 8'h0A);          // 2780
        w(16'h0316, 8'h74); w(16'h0317, 8'h0E);          // 3700
        chk(2780, 3700, "write 2780/3700");
        w(16'h0314, 8'h64); w(16'h0315, 8'h00);          // 100 → window 2448
        w(16'h0316, 8'hFF); w(16'h0317, 8'h0F);          // 4095 → window 4000
        chk(2448, 4000, "GCLAMP windows");
        w(16'h0314, 8'h42); w(16'h0315, 8'h0A);          // 2626
        w(16'h0316, 8'h96); w(16'h0317, 8'h0F);          // 3990
        chk(2626, 3990, "write 2626/3990");
        #50; s_run = 0;                                   // SCLK stopped
        $display("SCLK stopped");
        for (per = 0; per < 8; per = per + 1) chk(2626, 3990, "SCLK idle");
        s_run = 1; #100;
        w(16'h0314, 8'hDC); w(16'h0315, 8'h0A);
        chk(2780, 3990, "SCLK again, write 2780");
        if (err == 0) $display("RESULT: PASS"); else $display("RESULT: ERRORS (%0d)", err);
        $finish;
    end
endmodule
