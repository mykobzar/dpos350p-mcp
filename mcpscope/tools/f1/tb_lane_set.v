// F1.4-B: setting the edge (0x0100) and the data line position (0x0103, 0x0110+L) of each lane ON THE FLY, as the app will
// do it from calibration (the values are the device calibration, not the build's). mcb_rx (RTL) + models models_f1.v
// (IODELAY per UG289, step `IODELAY_STEP_PS; IDDR per UG289 fig. 4-3: Q0 — two flip-flops on the rising edge, Q1 — on the falling and on the rising edge).
// On lane L — a word counter that changes T + τ_L after the PCLK rising edge (τ_L is per lane, T — the lane clock = the PCLK clock).
// Checks (each is printed; "RESULT: OK" — all without errors):
//  1. setting "as the app does": read 0x0110+L, send |target − counter| steps in chunks of ≤ 16 bytes, wait for 0x0106 = 0,
//     read again; counter = target = line (all 8 bits of the lane); the setting time is in the output;
//  2. whole word shift from the edge and the delay: received word − clock number versus the calculation floor((x + e·T/2 − d)/T)
//     (x — time from the data change to the Q0 sample at d = 0); for each lane, two edges and four positions;
//  3. queue overflow: 20 bytes in a row on every SCLK cycle — fewer than 20 are executed (16 + those taken during the write), counter = line
//     (extra bytes are lost, the counter does not lie);
//  4. "clock change": the clocks stop in the middle of the step queue for 3 us (as on loss of PLL lock), restart with another
//     period; the queue completes, counter = line, 0x0100 has not changed; check 2 on the new clock.
`timescale 1ps/1ps
module tb_lane_set;
    integer T = 8000;                       // lane clock, ps (1000 MS/s); 850 — 9412
    reg run = 1;
    reg pclk = 0, sclk = 0, fclk = 0;
    integer ph = 0;
    always begin
        if (run) begin #(T / 8) fclk = ~fclk; ph = ph + 1; if (ph % 4 == 0) pclk = ~pclk; if (ph % 8 == 0) sclk = ~sclk; end
        else begin @(posedge run); end
    end
    reg wr = 0; reg [15:0] wa = 0, ra = 0; reg [7:0] wd = 0; wire [7:0] rq;
    wire pk_dyn, pk_dir, pk_val; wire [7:0] adc_clk; wire [63:0] raw;
    reg [63:0] adc = 0;
    mcb_rx rx(.fclk(fclk), .pclk(pclk), .sclk(sclk), .rst(1'b0), .adc_clk(adc_clk), .adc(adc), .raw(raw),
        .wr(wr), .wa(wa), .wd(wd), .ra(ra), .rq(rq), .pk_dyn(pk_dyn), .pk_dir(pk_dir), .pk_val(pk_val));
    wire [6:0] dd [0:63];
    genvar g;
    generate for (g = 0; g < 64; g = g + 1) begin : gd assign dd[g] = rx.rx[g].d.dly; end endgenerate

    // ---- lane data: the word counter of lane L changes at tp + τ_L (tp — PCLK rising edge, τ_L < T)
    integer tau [0:7];
    reg [7:0] cnt [0:7];
    integer m = 0;                           // PCLK rising edge number
    integer k;
    always @(posedge pclk) m = m + 1;
    generate for (g = 0; g < 8; g = g + 1) begin : dg
        integer mm;
        always @(posedge pclk) begin mm = m + 1; #(tau[g] * T / 1000); cnt[g] = mm[7:0]; adc[8*g +: 8] = mm[7:0]; end
    end endgenerate

    integer err = 0;
    task bus_w(input [15:0] a, input [7:0] d); begin @(posedge sclk); #1 wr = 1; wa = a; wd = d; @(posedge sclk); #1 wr = 0; end endtask
    task bus_w_burst(input [15:0] a, input [7:0] d); begin @(posedge sclk); #1 wr = 1; wa = a; wd = d; end endtask   // write on every SCLK cycle
    task bus_r(input [15:0] a, output [7:0] d); begin @(posedge sclk); #1 ra = a; @(posedge sclk); @(posedge sclk); #1 d = rq; end endtask
    reg [7:0] v, q;
    integer L, n, s, cur, tgt, ch, t0, tmax, b;

    // 1. setting "as the app does"
    task set_lane(input integer l, input integer target);
        begin
            bus_r(16'h0110 + l, v); cur = v[6:0]; tgt = target; n = tgt - cur;
            while (n != 0) begin
                ch = (n > 0 ? n : -n); if (ch > 16) ch = 16;
                for (s = 0; s < ch; s = s + 1) bus_w_burst(16'h0103, {n > 0 ? 1'b1 : 1'b0, 4'b0000, l[2:0]});
                @(posedge sclk); #1 wr = 0;
                q = 1; while (q[0]) bus_r(16'h0106, q);
                n = n > 0 ? n - ch : n + ch;
            end
            bus_r(16'h0110 + l, v);
            if (v[6:0] != target) begin err = err + 1; $display("ERROR: lane %0d counter %0d, target %0d", l, v[6:0], target); end
            for (b = 0; b < 8; b = b + 1) if (dd[8*l + b] != target) begin err = err + 1;
                $display("ERROR: lane %0d bit %0d line %0d, target %0d", l, b, dd[8*l + b], target); end
        end
    endtask
    task set_all(input [7:0] edge_mask, input integer p0, p1, p2, p3, p4, p5, p6, p7);
        integer pp [0:7]; time ts;
        begin
            pp[0] = p0; pp[1] = p1; pp[2] = p2; pp[3] = p3; pp[4] = p4; pp[5] = p5; pp[6] = p6; pp[7] = p7;
            ts = $time;
            bus_w(16'h0100, edge_mask);
            for (L = 0; L < 8; L = L + 1) set_lane(L, pp[L]);
            bus_r(16'h0100, v);
            if (v != edge_mask) begin err = err + 1; $display("ERROR: 0x0100 = %h, written %h", v, edge_mask); end
            $display("setting: edges %h, positions %0d %0d %0d %0d %0d %0d %0d %0d — %0d ns (SCLK %0d ps)", edge_mask,
                     p0, p1, p2, p3, p4, p5, p6, p7, ($time - ts) / 1000, 2 * T);
        end
    endtask

    // 2. whole word shift
    integer base [0:7];
    function integer fdiv(input integer a, input integer bb); fdiv = (a >= 0) ? a / bb : -((-a + bb - 1) / bb); endfunction
    task measure(output integer off0, input integer l);
        integer mm0, vv; begin
            @(posedge pclk); #1 mm0 = m; vv = raw[8*l +: 8];
            off0 = ((vv - mm0) % 256 + 256 + 128) % 256 - 128;
        end
    endtask
    integer o, e, d, x, exp_sh, got_sh, nchk;
    task check_shift(input [7:0] edge_mask, input integer p);   // all lanes: edge per mask, position p
        begin
            set_all(edge_mask, p, p, p, p, p, p, p, p);
            repeat (4) @(posedge pclk);
            for (L = 0; L < 8; L = L + 1) begin
                measure(o, L);
                e = edge_mask[L]; d = p * `IODELAY_STEP_PS;
                // Q0 sample at d = 0 is on the rising edge; data changes τ_L·T/1000 after the edge → x = T − τ_L·T/1000
                x = T - tau[L] * T / 1000;
                exp_sh = fdiv(x + e * (T / 2) - d, T);
                got_sh = o - base[L];
                if (x + e * (T / 2) - d == fdiv(x + e * (T / 2) - d, T) * T) $display("  lane %0d: exactly on the boundary — not judged", L);
                else begin nchk = nchk + 1; if (got_sh != exp_sh) begin err = err + 1;
                    $display("SHIFT ERROR: T %0d, lane %0d, edge %0d, position %0d: shift %0d, expected %0d (x %0d ps)", T, L, e, p, got_sh, exp_sh, x); end end
            end
        end
    endtask
    task shift_suite; integer pi; integer plist [0:3]; begin
        plist[0] = 0; plist[1] = 40; plist[2] = 90; plist[3] = 127;
        set_all(8'h00, 0, 0, 0, 0, 0, 0, 0, 0); repeat (4) @(posedge pclk);
        for (L = 0; L < 8; L = L + 1) begin measure(o, L); base[L] = o; end
        for (pi = 0; pi < 4; pi = pi + 1) begin check_shift(8'h00, plist[pi]); check_shift(8'hFF, plist[pi]); check_shift(8'h5A, plist[pi]); end
    end endtask

    initial begin
        // τ_L — fractions of T (in thousandths): different per lane, lane 2 is close to the edge, lane 5 near the middle
        tau[0] = 100; tau[1] = 230; tau[2] = 20; tau[3] = 370; tau[4] = 480; tau[5] = 610; tau[6] = 750; tau[7] = 905;
        for (k = 0; k < 8; k = k + 1) cnt[k] = 0;
        nchk = 0;
        repeat (16) @(posedge sclk);
        $display("== 1000 MS/s (T = %0d ps), IODELAY step %0d ps", T, `IODELAY_STEP_PS);
        set_all(8'hA5, 63, 92, 11, 43, 68, 112, 72, 47);
        set_all(8'h3C, 0, 127, 64, 1, 126, 5, 120, 30);
        shift_suite;
        // 3. queue overflow
        set_lane(3, 10);
        for (s = 0; s < 20; s = s + 1) bus_w_burst(16'h0103, 8'h83);
        @(posedge sclk); #1 wr = 0; q = 1; while (q[0]) bus_r(16'h0106, q);
        bus_r(16'h0113, v);
        $display("queue: 20 bytes in a row -> counter %0d (%0d steps executed), line %0d", v[6:0], v[6:0] - 10, dd[24]);
        // queue of 16 + what the state machine managed to take during the write (a step is 11 SCLK cycles): some bytes are lost, counter = line
        if (v[6:0] != dd[24] || v[6:0] - 10 >= 20 || v[6:0] - 10 < 16) begin err = err + 1; $display("ERROR: counter/line/number of steps"); end
        // 4. clock change in the middle of the queue
        bus_w(16'h0100, 8'hC3);
        set_lane(6, 20);
        for (s = 0; s < 16; s = s + 1) bus_w_burst(16'h0103, 8'h86);
        @(posedge sclk); #1 wr = 0;
        repeat (40) @(posedge sclk);
        bus_r(16'h0116, v);
        $display("clocks stopped at lane 6 counter = %0d (queue not empty)", v[6:0]);
        run = 0; #3000000; T = 9412; run = 1;          // 850 MS/s
        q = 1; while (q[0]) bus_r(16'h0106, q);
        bus_r(16'h0116, v);
        $display("after restart with T = %0d: lane 6 counter = %0d, line %0d", T, v[6:0], dd[48]);
        if (v[6:0] != 36 || dd[48] != 36) begin err = err + 1; $display("ERROR: expected 36"); end
        bus_r(16'h0100, v);
        if (v != 8'hC3) begin err = err + 1; $display("ERROR: 0x0100 after the clock change %h", v); end
        else $display("0x0100 after the clock change = c3 (not reset)");
        $display("== 850 MS/s (T = %0d ps)", T);
        set_all(8'h0F, 63, 92, 11, 43, 68, 112, 72, 47);
        shift_suite;
        $display("shift checks: %0d", nchk);
        if (err == 0) $display("RESULT: OK"); else $display("RESULT: ERRORS %0d", err);
        $finish;
    end
endmodule
