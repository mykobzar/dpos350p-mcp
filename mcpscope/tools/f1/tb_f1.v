// K1-A: the byte and the write strobe of the output FIFO — in the K1-A copies of mcb_out (wq[0].fw_r, wq[0].dd.fd_r); OUT_FLAT — the previous mcb_out
// (single fw_r, fd_r: run half_old on mcb_out 291a93a)
`ifdef OUT_FLAT
`define OUT_FW dut.u.out.fw_r
`define OUT_FD dut.u.out.fd_r
`else
`define OUT_FW dut.u.out.wq[0].fw_r
`define OUT_FD dut.u.out.wq[0].dd.fd_r
`endif
`timescale 1ps/1ps
// Simulation bench of the OSNOVA (base) FPGA design (F1-A): the scope_top top (mcpscope/fpga/osnova.v) as a whole, primitive models — models_f1.v.
// Processor — the C1 model with the S1 bus timings and port E rules (tools/c1/sim/cpu_s1.vh, `include only);
// CSI controller — the C1 model (tools/c1/sim/csi_s1.v) + our own recording of frame bytes and flags.
// Scenario — +SCEN=…: vec (exchange, reset values, output on/off), noclk (no ADC clock), offfast, offslow (Pwr-5),
// clkchg (the clock disappears and appears in the middle of an exchange), btn (button: Pwr-1…Pwr-4), btnclk (lock and power-off with the clock),
// ldr (loader code trace; F1-S: the same bench — trace of the real code of the C1TEST app and of the stock firmware, lines C, K),
// frm (frames on the bus), gen (generator), oscfast (F1-S, F1-A N-7: the OSC decoder does not execute fast strobes). Frequency — +MSPS=850|950|1000; without a clock — +NOCLK.
// In all scenarios — a monitor of output contention on port E (per the safety spec). Result: the final verdict line (RESULT: PASS or RESULT: ERRORS n).
module tb;
    // ---- clocks and inputs
    integer HALF_REF = 5263; reg clk_on = 1'b1; reg ckr = 1'b0;
    always begin if (clk_on) begin #(HALF_REF) ckr = ~ckr; end else begin ckr = 1'b0; @(posedge clk_on); end end
    reg cd = 0; always #4000 cd = ~cd;     // DAC clock 125 MHz
    reg [63:0] adc_pat = 64'd0; reg pb = 1'b1; reg chg = 1'b0;
    // ---- port E lines
    wire [7:0] d; wire p0, p2, p3, pe1;
    reg [7:0] dr = 0; reg de = 0; reg dp0 = 1, dp2 = 0, dp3 = 0, ctl_in = 0, pe1_r = 0;
    reg rp = 0; reg [3:0] rdrv = 0, rval = 0; reg [1:0] pu0 = 0, pu2 = 0, pu3 = 0; reg [7:0] rddrv = 0, rdval = 0;
    assign d = (!rp && de) ? dr : 8'hZZ;
    genvar gi;
    generate for (gi = 0; gi < 8; gi = gi + 1) begin : dd
        assign d[gi] = (rp && rddrv[gi]) ? rdval[gi] : 1'bZ;
        pullup (d[gi]);                    // pull-up of the FPGA pins (per the safety spec)
    end endgenerate
    assign p0 = rp ? (rdrv[0] ? rval[0] : 1'bZ) : (ctl_in ? 1'bZ : dp0);
    assign p2 = rp ? (rdrv[2] ? rval[2] : 1'bZ) : (ctl_in ? 1'bZ : dp2);
    assign p3 = rp ? (rdrv[3] ? rval[3] : 1'bZ) : (ctl_in ? 1'bZ : dp3);
    assign pe1 = rp ? (rdrv[1] ? rval[1] : 1'bZ) : pe1_r;
    assign (pull1, pull0) p0 = (rp && !rdrv[0] && pu0 != 0) ? (pu0 == 1) : 1'bZ;   // processor pulls (loader trace)
    assign (pull1, pull0) p2 = (rp && !rdrv[2] && pu2 != 0) ? (pu2 == 1) : 1'bZ;
    assign (pull1, pull0) p3 = (rp && !rdrv[3] && pu3 != 0) ? (pu3 == 1) : 1'bZ;
    pullup (p0); pullup (p2); pullup (p3); pullup (pe1);
    wire [7:0] ck8; wire [2:0] g1, g2; wire c1d, c1a, c1b20, c1b150, c2d, c2a, c2b20, c2b150, ra_, rb_, hold, dclk, w1, w2, w3, w4, hb;
    wire [13:0] dac;
    scope_top dut(.clk_ref(ckr), .adc_clk(ck8), .adc(adc_pat), .pe_d(d), .pe0(p0), .pe1(pe1), .pe2(p2), .pe3(p3),
        .ch1_gain(g1), .ch1_div(c1d), .ch1_ac(c1a), .ch1_bw20(c1b20), .ch1_bw150(c1b150),
        .ch2_gain(g2), .ch2_div(c2d), .ch2_ac(c2a), .ch2_bw20(c2b20), .ch2_bw150(c2b150),
        .route_a(ra_), .route_b(rb_), .power_hold(hold), .power_btn(pb), .clk_dac(cd), .dac_clk(dclk), .dac_d(dac),
        .pwm_ch1(w1), .pwm_ch2(w2), .pwm_gen_off(w3), .pwm_gen_amp(w4), .hold_b(hb),
        .pin5(chg), .pin42(1'b0), .pin170(1'b0), .pin171(1'b0));
    csi_s1 csi(.en(pe1), .pclk(p0), .hs(p2), .vs(p3), .d(d));
    `include "cpu_s1.vh"

    // ---- output contention monitor (per the safety spec): a line is driven by both the processor and the FPGA (level x also counts as "drives")
    integer errs = 0; time t_cd = 0, t_cc = 0; reg cd_on = 0, cc_on = 0;
    wire cpu_d = rp ? (rddrv != 8'd0) : de;
    wire cpu_c = rp ? (rdrv[0] | rdrv[2] | rdrv[3]) : ~ctl_in;
    wire c_d = cpu_d & (dut.u.pe_oe !== 1'b0);
    wire c_c = cpu_c & (dut.u.drive_csi !== 1'b0);
    // +STOCKD (F1-S, stock firmware trace): its contention on D after each read (per the safety spec, "stock firmware after reset";
    // in the model — a single write of the port register, ≤ 51 ns; the bench shifts writes after a read by 10 ns) is counted separately, an error — longer than 70 ns
    integer n_cd = 0; time cd_max = 0; reg stockd = 0; initial stockd = $test$plusargs("STOCKD");
    always @(c_d) if (c_d) begin cd_on = 1; t_cd = $time; end
                  else if (cd_on) begin cd_on = 0; if ($time > t_cd) begin
                      if (stockd && $time - t_cd <= 70000) begin n_cd = n_cd + 1; if ($time - t_cd > cd_max) cd_max = $time - t_cd; end
                      else begin errs = errs + 1; $display("CONTENTION D: %0d ps at t = %0t", $time - t_cd, t_cd); end end end
    always @(c_c) if (c_c) begin cc_on = 1; t_cc = $time; end
                  else if (cc_on) begin cc_on = 0; if ($time > t_cc) begin errs = errs + 1;
                      $display("CONTENTION PE0/2/3: %0d ps at t = %0t", $time - t_cc, t_cc); end end
    integer n_drv_chk = 0;
    // output conditions — directly on the pins at each change of them (per the safety spec, item 2)
    always @(pe1 or p2 or p3) begin
        #1;
        n_drv_chk = n_drv_chk + 1;
        if (dut.u.drive_csi !== pe1 || dut.u.pe_oe !== (pe1 | (~p2 & ~p3))) begin
            errs = errs + 1; $display("OUTPUT CONDITION: pe1=%b pe2=%b pe3=%b drive_csi=%b pe_oe=%b", pe1, p2, p3, dut.u.drive_csi, dut.u.pe_oe);
        end
    end

    // ---- recording CSI frames: bytes (at PE2 = 1), "E" — end of frame (PE3 falling edge), duration of PE3 low
    integer cfd = 0, tsf = 0; reg cs_vs = 0; time t_vsf = 0; integer vs_min = 0, vs_n = 0;
    always @(negedge p0) if (pe1 === 1'b1 && cfd != 0) begin
        if (p2 === 1'b1) $fdisplay(cfd, "%h", d);
        if (cs_vs === 1'b1 && p3 === 1'b0) $fdisplay(cfd, "E");
        cs_vs = p3;
    end
    always @(negedge p3) if (pe1 === 1'b1 && csi.total > 0) t_vsf = $time;   // between frames (not the start of a pass)
    always @(posedge p3) if (pe1 === 1'b1 && t_vsf != 0) begin
        if (vs_n == 0 || ($time - t_vsf) < vs_min) vs_min = $time - t_vsf;
        vs_n = vs_n + 1; t_vsf = 0;
    end
    // timestamp: the value of the word count at the cycle of the first data byte after the header (definition — mcb_out, F1-A report)
    reg [1:0] wsp = 0; integer occ_max = 0;
    always @(posedge dut.u.pclk) begin
        if (tsf != 0 && dut.u.out.run && dut.u.out.s_data && wsp[0])
            $fdisplay(tsf, "TS %0d %0d %0d", dut.u.out.wcnt[39:0], dut.u.out.hfn, dut.u.out.hfl);
        wsp = {1'b0, dut.u.out.s_hdr};
        if (`OUT_FW) begin : oc
            integer o; o = (dut.u.out.ff.wp - dut.u.out.ff.rp) & 63;
            if (o > occ_max) occ_max = o;
            if (o >= 32 && dut.u.out.ff.on2) begin errs = errs + 1; $display("FIFO: fill %0d >= 32 - overflow", o); end
        end
    end

    // ---- F1.4-A (F1.3 analysis §1 G1, §3 item 1, appendix A; S1 stream frame header): half of the input word at the start of a stream frame.
    // Scenario half: on all lanes — the PCLK cycle number modulo 256 (changes 1 ns after the PCLK rising edge). Reference — the word
    // mcb_word (w128 at w8 = 0, 0x0130 = 0): place 0 — the lane first in time (K1-G: order by the clock patterns; here all lanes
    // carry the same value, the order does not matter); the low half w128[7:0] (o_old) — the FIRST half
    // of the input word, w128[71:64] (o_now) — the second; the word count wcnt is set together with the word. For each stream frame (bytes
    // of the FIFO write, header 46 23 11): (1) the first data byte is in the first half of the word; (2) timestamp (bytes 6…10) − count
    // of this word — one constant in all PE1 rise phases and in all frames; (3) first byte − 2·timestamp (mod 256) — one
    // constant (the analysis requirement §4 "first byte = 2·timestamp + const").
    reg hm_on = 0; reg [7:0] hcnt = 0;
    always @(posedge dut.u.pclk) if (hm_on) begin #1000; hcnt = hcnt + 1; adc_pat = {8{hcnt}}; end
    reg [1:0] wl_half [0:255]; reg [47:0] wl_cnt [0:255]; time wl_t [0:255];
    always @(posedge dut.u.sclk) if (hm_on) begin #1;
        wl_half[dut.u.word.w128[7:0]] = 2'd1; wl_cnt[dut.u.word.w128[7:0]] = dut.u.word.wcnt; wl_t[dut.u.word.w128[7:0]] = $time;
        wl_half[dut.u.word.w128[71:64]] = 2'd2; wl_cnt[dut.u.word.w128[71:64]] = dut.u.word.wcnt; wl_t[dut.u.word.w128[71:64]] = $time;
    end
    // start delay: PCLK cycles from the appearance of the output start at the writer (st_pw) to run; without the phase condition — 1, with it — 1 or 2
    integer hsw = -1, hdmin = 99, hdmax = 0;
    always @(posedge dut.u.pclk) if (hm_on) begin
        if (dut.u.out.st_pw === 1'b1 && dut.u.out.run === 1'b0 && hsw < 0) hsw = 0;
        if (hsw >= 0) begin hsw = hsw + 1;
            if (dut.u.out.run === 1'b1 || dut.u.out.st_pw !== 1'b1) begin
                if (dut.u.out.run === 1'b1) begin if (hsw - 1 < hdmin) hdmin = hsw - 1; if (hsw - 1 > hdmax) hdmax = hsw - 1; end
                hsw = -1; end end
    end
    reg [7:0] hb0 = 0, hb1 = 0, hb2 = 0; integer hst = 0, hn = 0, hfr = 0, hph = 0, hok = 0, hbad = 0;
    reg [39:0] hts = 0; reg hc_set = 0; reg [39:0] hc = 0; reg [7:0] hd2 = 0;
    always @(posedge dut.u.pclk) if (hm_on && `OUT_FW === 1'b1) begin : hbm
        reg [7:0] b; reg [39:0] dd; reg [7:0] d2; b = `OUT_FD;
        if (hst == 0) begin
            hb0 = hb1; hb1 = hb2; hb2 = b;
            if (hb0 == 8'h46 && hb1 == 8'h23 && hb2 == 8'h11) begin hst = 1; hn = 3; end
        end else begin
            if (hn >= 6 && hn <= 10) hts[8*(hn-6) +: 8] = b;
            if (hn == 16) begin
                dd = hts - wl_cnt[b][39:0]; d2 = b - {hts[6:0], 1'b0};
                if (wl_half[b] !== 2'd1 || $time - wl_t[b] > 500000) begin
                    hbad = hbad + 1; errs = errs + 1;
                    $display("half: phase %0d frame %0d: first byte %0d - word half %0d (2 - second, 0/x - not found), timestamp %0d, byte - 2*timestamp = %0d - NOT THE FIRST",
                             hph, hfr, b, wl_half[b], hts, d2);
                end else begin
                    if (!hc_set) begin hc_set = 1; hc = dd; hd2 = d2; end
                    if (dd !== hc || d2 !== hd2) begin hbad = hbad + 1; errs = errs + 1;
                        $display("half: phase %0d frame %0d: timestamp - word count = %0d (was %0d), byte - 2*timestamp = %0d (was %0d)",
                                 hph, hfr, $signed(dd), $signed(hc), d2, hd2); end
                    else hok = hok + 1;
                    $display("half: phase %0d frame %0d: timestamp %0d, first byte %0d - first half of the word (word count %0d); timestamp - count = %0d; byte - 2*timestamp = %0d",
                             hph, hfr, hts, b, wl_cnt[b][39:0], $signed(dd), d2);
                end
                hfr = hfr + 1; hst = 0; hb0 = 0; hb1 = 0; hb2 = 0;
            end
            hn = hn + 1;
        end
    end

    // ---- vectors (gen_f1.py)
    reg [31:0] vec [0:4095]; integer vi, nrd, nbad, T, lo_min; reg [7:0] v;
    task run_vec(input [8*16:1] what);
        reg [7:0] op, b, e, m; begin
        nrd = 0; nbad = 0; vi = 0;
        while (1) begin
            {op, b, e, m} = vec[vi]; vi = vi + 1;
            if (op == 8'h0F) disable run_vec;
            case (op)
                8'h00: cpu_put(1, b);
                8'h01: cpu_put(0, b);
                8'h02: begin cpu_read(v); nrd = nrd + 1;
                        if ((v & m) !== (e & m)) begin nbad = nbad + 1; errs = errs + 1;
                            $display("%0s: word %0d read %h, expected %h (mask %h) t = %0t", what, vi - 1, v, e, m, $time); end end
                8'h03: cpu_idle;
                8'h04: cpu_stream_pulse(5000000);
                8'h05: #(({e, b}) * 1000000);
                8'h06: begin clk_on = b[0]; if (b[0] && e[0]) begin wait (dut.u.main_ok === 1'b1); #5000000; end end
                8'h07: if (hold !== b[0]) begin errs = errs + 1; $display("%0s: hold %b, expected %b t = %0t", what, hold, b[0], $time); end
                8'h08: begin T_LO = b == 0 ? lo_min : b == 1 ? 1000000 : 51000; T_HI = T_LO; end
            endcase
        end
    end endtask

    // ---- register exchange for the scenarios
    task wr1(input [15:0] a, input [7:0] x); begin cpu_put(1, a[15:8]); cpu_put(1, a[7:0]); cpu_put(0, x); cpu_idle; end endtask
    task rd1(input [15:0] a, output [7:0] x); begin cpu_put(1, a[15:8]); cpu_put(1, a[7:0]); cpu_idle; cpu_read(x); end endtask
    task chk(input [15:0] a, input [7:0] want, input [8*24:1] what); reg [7:0] x; begin
        rd1(a, x); if (x !== want) begin errs = errs + 1; $display("%0s: 0x%h = %h, expected %h", what, a, x, want); end end endtask

    // ---- the DAC stays at mid-scale for n DAC cycles in a row (F1-S return 1, B-1)
    task task_dac_mid(input [8*24:1] what,             // what — in Latin letters (a Verilog string is bytes)
                       input integer n); integer j, nb; begin
        nb = 0; for (j = 0; j < n; j = j + 1) begin @(posedge cd); #100; if (dac !== 14'd8192) nb = nb + 1; end
        if (nb) begin errs = errs + 1; $display("%0s: DAC not 8192 in %0d of %0d cycles (last %0d)", what, nb, n, dac); end
        else $display("%0s: DAC 8192 in all %0d cycles", what, n);
    end endtask

    // ---- loader trace (ldr_trace.py)
    // F1-S: "C t hz" — ADC clock change (MS5351M): the clock disappears for 2 us and returns with a new frequency; "K t lines kind" — frame capture
    // by the app (PE1 = 1 is already in the trace): the bench waits for the end of the frame (frame flag dropped) for no longer than 20 ms, writes the bytes to
    // csi_frm.txt after the line "K lines kind" and shifts all further trace times by the waiting time.
    integer lfd, lr, lt, la, lb, lc, ld, le, lf, lg, nl = 0, nlb = 0, nk = 0, nkbad = 0, nclk = 0, kw; reg [8*4:1] lk; time T0 = 50000000, tk;
    task run_ldr; begin
        lfd = $fopen("ldr_trace.txt", "r");
        cfd = $fopen("csi_frm.txt", "w");
        rp = 1;
        while (!$feof(lfd)) begin
            lr = $fscanf(lfd, "%s", lk);
            if (lr != 1) disable run_ldr;
            if (lk == "P") begin
                lr = $fscanf(lfd, "%d %d %d %d %d %d %d %d", lt, la, lb, lc, ld, le, lf, lg);
                if ($time < T0 + lt * 64'd1000) #(T0 + lt * 64'd1000 - $time);
                rdrv = la; rval = lb; pu0 = lc; pu2 = ld; pu3 = le; rddrv = lf; rdval = lg;
            end else if (lk == "R") begin
                lr = $fscanf(lfd, "%d %d", lt, la);
                // read — 10 ns after the trace moment: the model changes and reads the port in the same instant, RTL needs a delta for
                // propagation (the next trace changes are not earlier than 1 us, except writes of the same instant: they are shifted by 10 ns)
                if ($time < T0 + lt * 64'd1000) #(T0 + lt * 64'd1000 - $time);
                #10000;
                if (la >= 0) begin nl = nl + 1;
                    if (d !== la[7:0]) begin nlb = nlb + 1; errs = errs + 1;
                        $display("LOADER: t = %0d ns, D = %h, model %h", lt, d, la[7:0]); end end
            end else if (lk == "C") begin
                lr = $fscanf(lfd, "%d %d", lt, la);
                if ($time < T0 + lt * 64'd1000) #(T0 + lt * 64'd1000 - $time);
                clk_on = 1'b0; #2000000; HALF_REF = 500000000 / (la / 1000); clk_on = 1'b1; nclk = nclk + 1;
                $display("TRACE: ADC clock %0d Hz (half-period %0d ps) t = %0d ns", la, HALF_REF, lt);
            end else if (lk == "K") begin
                lr = $fscanf(lfd, "%d %d %d", lt, la, lb);
                if ($time < T0 + lt * 64'd1000) #(T0 + lt * 64'd1000 - $time);
                tk = $time; csi.reset; nk = nk + 1;
                $fdisplay(cfd, "K %0d %0d", la, lb);
                kw = 0; while (csi.frames < 1 && kw < 20000) begin #1000000; kw = kw + 1; end
                if (csi.frames < 1 || csi.errs != 0) begin nkbad = nkbad + 1; errs = errs + 1;
                    $display("TRACE: capture %0d (lines %0d, 0x0A00 = %h): frames %0d, receive errors %0d", nk, la, lb, csi.frames, csi.errs); end
                T0 = T0 + ($time - tk);
                $display("TRACE: capture %0d - lines %0d, frame in %0d ns", nk, csi.last_frame_lines, ($time - tk) / 1000);
            end else if (lk == "H") begin
                lr = $fscanf(lfd, "%d %d", lt, la);
                if ($time < T0 + lt * 64'd1000) #(T0 + lt * 64'd1000 - $time);
                #1000000;
                if (hold !== la[0]) begin errs = errs + 1; $display("TRACE: t = %0d ns hold %b, model %b", lt, hold, la[0]); end
                else $display("TRACE: t = %0d ns hold %b - as the model", lt, hold);
            end else if (lk == "X") begin
                lr = $fscanf(lfd, "%d %d", lt, la);
                if ($time < T0 + lt * 64'd1000) #(T0 + lt * 64'd1000 - $time);
                if (hold !== la[0]) begin errs = errs + 1; $display("LOADER: hold %b, model %b", hold, la[0]); end
                disable run_ldr;
            end
        end
    end endtask

    // ---- scenarios
    reg [8*12:1] scen; integer msps, ph, k, i, t_on, nlines; time t0, t1, t_rel, t_arm;
    reg [7:0] x;
`ifdef CSI_TM   // F1.2-B: only in run_tm.sh (-DCSI_TM); run_sim.sh builds the bench without csi_tm.v, as before
    // ---- F1.2-B: CSI receive with timings (csi_tm.v), PE0 delay steps, counter capture like the app's CAPTURE
    csi_tm ct(.en(pe1), .pe0(p0), .hs(p2), .vs(p3), .d(d));
    integer tmf = 0;                                       // table file (tm_table.txt): lines "kind frequency k r errors …"
    // PCLK delay steps like fm_delay_step (fpga_map.c:177): in chunks of 16 bytes to port 0x0104, between chunks — 0x0106 empty
    task dly_steps(input integer n, input later); integer kk, j; reg [7:0] q; begin
        while (n > 0) begin
            kk = n > 16 ? 16 : n;
            cpu_put(1, 8'h01); cpu_put(1, 8'h04);
            for (j = 0; j < kk; j = j + 1) cpu_put(0, later ? 8'h88 : 8'h08);
            cpu_idle; n = n - kk;
            q = 8'h01; while (q[0]) rd1(16'h0106, q);
        end
    end endtask
    function integer pe0_r(input integer u); pe0_r = dut.u.out.pe0_dly.dly; endfunction      // the real line delay (IODELAY model)
    task pclk_pos(output integer p); reg [7:0] q; begin rd1(16'h0120, q); p = q; end endtask
    // capture: CAPTURE mode 3 (fpga_cmds.c:915-967): 0x0A02/03 = lines, 0x0A00 = 3, CSI_CAP = 1, P-E3 and PE1 = 1, wait for the frame,
    // PE1 = 0, 0x0A00 = 0; errors — counter_errors over the buffer lines × 6144. Timeout — 4 ms (a 4-line frame ≈ 0.3 ms): error 10^6
    integer cap_tmo_us = 4000;
    task cap_cnt(input integer lines, output integer ne); integer w; begin
        wr1(16'h0A02, lines[7:0]); wr1(16'h0A03, lines[15:8]); wr1(16'h0A00, 8'h03);
        ct.arm(lines);
        cpu_idle; ctl_in = 1; #(T_P3A); pe1_r = 1;
        w = 0; while (!ct.done && w < cap_tmo_us) begin #1000000; w = w + 1; end
        pe1_r = 0; #(T_P3B); dp0 = 1; dp2 = 0; dp3 = 0; ctl_in = 0;
        if (T_PE1 > T_P3B) #(T_PE1 - T_P3B);
        ct.disarm;
        wr1(16'h0A00, 8'h00);
        ne = ct.done ? ct.counter_errors(lines) : 1000000;
    end endtask
    // ADC clock change like TB_SET (MS5351M): the clock disappears for 2 us and returns with a new frequency; strobe — 2 SCLK cycles
    task set_msps(input integer f); begin
        clk_on = 1'b0; #2000000; HALF_REF = 5000000 / f; clk_on = 1'b1; msps = f;
        #3000000; wait (dut.u.main_ok === 1'b1); repeat (40) @(posedge dut.u.sclk);
        @(posedge dut.u.sclk); t0 = $time; @(posedge dut.u.sclk); T = $time - t0; lo_min = 2 * T; T_LO = lo_min; T_HI = lo_min;
        $display("clock %0d MS/s: SCLK %0d ps", f, T);
    end endtask
    task tm_cap(input [8*4:1] kind, input integer lines, output integer ne); integer p; begin
        pclk_pos(p); cap_cnt(lines, ne);
        $fdisplay(tmf, "%0s %0d %0d %0d %0d %0d %0d %0d", kind, msps, p, pe0_r(0), ne, ct.nviol, ct.nshort, ct.nlong);
        $display("%0s %0d: k %0d r %0d errors %0d (timing violations %0d, short lines %0d, long %0d)", kind, msps, p, pe0_r(0),
                 ne, ct.nviol, ct.nshort, ct.nlong);
        $fflush(tmf);
    end endtask
    // window_sweep (scenarios.py:591-623) + s_window_all (scenarios.py:627-650) one to one
    integer sw_e [0:127], in_e [0:127]; integer bl, bh, w_ok, c18_ok;
    integer dstep, swstep, only_msps;   // coarse mode F1.3-B: +DSTEP, +SWSTEP, +ONLY (default 1, 4, all frequencies — full)
    task window_all(input integer step, input integer lines); integer k2, e2, cl, ch, p, nin, bad; begin
        begin : window_sweep_l
            for (k2 = 0; k2 < 128; k2 = k2 + 1) begin sw_e[k2] = -2; in_e[k2] = -2; end
            dly_steps(128, 0);
            k2 = 0;
            while (1) begin
                tm_cap("SW", lines, e2); sw_e[k2] = e2;
                if (k2 + step > 127) disable window_sweep_l;
                dly_steps(step, 1); k2 = k2 + step;
            end
        end
        bl = -1; bh = -1; cl = -1; ch = -1;
        for (k2 = 0; k2 < 128; k2 = k2 + 1) if (sw_e[k2] != -2) begin
            if (sw_e[k2] == 0) begin
                if (cl >= 0) ch = k2; else begin cl = k2; ch = k2; end
                if (bl < 0 || ch - cl > bh - bl) begin bl = cl; bh = ch; end
            end else begin cl = -1; ch = -1; end
        end
        nin = 0; bad = 0;
        if (bl >= 0) begin
            pclk_pos(p); dly_steps(p - bl, 0);
            begin : inside_l
                for (k2 = bl; k2 <= bh; k2 = k2 + 1) begin
                    pclk_pos(p);
                    if (p != k2) begin in_e[k2] = -1; bad = bad + 1; disable inside_l; end
                    tm_cap("IN", lines, e2); in_e[k2] = e2; nin = nin + 1; if (e2) bad = bad + 1;
                    if (k2 < bh) begin
                        // coarse mode (F1.3-B): +DSTEP=N — every N-th position inside the window (default 1 — full sweep)
                        if (k2 + dstep > bh) begin dly_steps(bh - k2, 1); k2 = bh - 1; end
                        else begin dly_steps(dstep, 1); k2 = k2 + dstep - 1; end
                    end
                end
            end
        end
        w_ok = bl >= 0 && bh - bl >= 2 * step;
        // (lines with non-Latin letters — only in the $display format: iverilog corrupts them in a %s argument)
        if (bl >= 0 && w_ok) $display("WINDOW %0d: %0d…%0d (sweep step %0d)", msps, bl, bh, step);
        else if (bl >= 0) $display("WINDOW %0d: %0d…%0d (sweep step %0d) - narrower than 2 steps", msps, bl, bh, step);
        else $display("WINDOW %0d: NONE (sweep step %0d)", msps, step);
        if (w_ok) begin
            $display("INSIDE %0d: %0d positions, with errors %0d", msps, nin, bad);
            if (bad || nin != (bh - bl + dstep - 1) / dstep + 1) c18_ok = 0;   // at dstep = 1: bh − bl + 1
            pclk_pos(p); dly_steps(p - (bl + bh) / 2, 0);
        end else c18_ok = 0;
    end endtask

`endif
    initial forever begin #100000000; $display("[t = %0t us]", $time / 1000000); $fflush; end
    initial begin
        if (!$value$plusargs("SCEN=%s", scen)) scen = "vec";
        if (!$value$plusargs("MSPS=%d", msps)) msps = 950;
        HALF_REF = 5000000 / msps;         // ADC clock = sample rate / 10
        if ($test$plusargs("NOCLK")) clk_on = 1'b0;
        if (scen == "btn") pb = 1'b0;      // load with the button pressed
        #1;
        // reset values, N7: right after load, before the first command
        if (hold !== 1'b1 || dac !== 14'd8192 || g1 !== 3'b011 || g2 !== 3'b010 || c1d !== 1'b0 || c2d !== 1'b0 || c1a !== 1'b1
            || c2a !== 1'b1 || c1b20 !== 1'b0 || c1b150 !== 1'b0 || c2b20 !== 1'b0 || c2b150 !== 1'b0 || ra_ !== 1'b1 || rb_ !== 1'b1
            || hb !== 1'b1 || p0 !== 1'b1 || p2 !== 1'b0 || p3 !== 1'b0) begin
            errs = errs + 1; $display("AFTER LOAD: hold=%b dac=%0d g1=%b g2=%b div=%b%b ac=%b%b bw=%b%b%b%b route=%b%b hb=%b pe0/2/3=%b%b%b",
                hold, dac, g1, g2, c1d, c2d, c1a, c2a, c1b20, c1b150, c2b20, c2b150, ra_, rb_, hb, p0, p2, p3);
        end
        if (clk_on) begin
            wait (dut.u.main_ok === 1'b1); repeat (40) @(posedge dut.u.sclk);
            @(posedge dut.u.sclk); t0 = $time; @(posedge dut.u.sclk); T = $time - t0;
        end else T = 16000;
        lo_min = 2 * T;
        $display("SCENARIO %0s, %0d MS/s, ADC clock %0d (1 present, 0 absent); SCLK %0d ps; S1-minimum strobe %0d ps; OSC half-period %0d ps",
                 scen, msps, clk_on, T, lo_min, `OSC_HALF);
        if (scen == "vec") begin
            $readmemh("vec_exchange.hex", vec);
            T_LO = lo_min; T_HI = lo_min;
            for (ph = 0; ph < 4; ph = ph + 1) begin
                #(ph * T * 10 / 43);
                run_vec("strobe 2T");
                $display("exchange, strobe %0d/%0d ps, phase %0d: reads %0d, errors %0d", T_LO, T_HI, ph, nrd, nbad);
            end
            T_LO = 51000; T_HI = 51000; run_vec("strobe 51ns");
            $display("exchange, strobe 51 ns: reads %0d, errors %0d", nrd, nbad);
            T_LO = 1000000; T_HI = 1000000; run_vec("strobe 1us");
            $display("exchange, strobe 1 us: reads %0d, errors %0d", nrd, nbad);
            if (hold !== 1'b1) begin errs = errs + 1; $display("ERROR: hold released by non-0xA5"); end
            $display("time since load: %0d us (button arming 2^19 OSC cycles ~ 8 390 us: byte 6 of the signature does not depend on time before that)", $time / 1000000);
        end else if (scen == "noclk" || scen == "offslow" || scen == "offfast") begin
            $readmemh(scen == "noclk" ? "vec_noclock.hex" : scen == "offslow" ? "vec_off_slow.hex" : "vec_off_fast.hex", vec);
            T_LO = scen == "offfast" ? lo_min : 1000000; T_HI = T_LO;
            t0 = $time;
            run_vec(scen);
            $display("%0s: reads %0d, errors %0d; first exchange %0d us after load (S1: answer to 0x0001 <= 100 ms)",
                     scen, nrd, nbad, t0 / 1000000);
        end else if (scen == "clkchg") begin
            $readmemh("vec_clkchg.hex", vec);
            T_LO = lo_min; T_HI = lo_min;
            run_vec("clkchg");
            $display("clkchg: reads %0d, errors %0d; hold %b, lock %b", nrd, nbad, hold, dut.u.po.btn_off_dis);
            if (hold !== 1'b1 || dut.u.po.btn_off_dis !== 1'b0) begin errs = errs + 1; $display("clkchg: a write that did not happen was executed"); end
        end else if (scen == "ldr") begin
            run_ldr;
            $fclose(cfd); cfd = 0;
            $display("loader: bytes compared %0d, mismatches %0d; hold at the end %b; clock changes %0d; captures %0d (failed %0d)",
                     nl, nlb, hold, nclk, nk, nkbad);
            if (stockd) $display("contentions on D (stock firmware, <= 70 ns): %0d, largest %0d ps", n_cd, cd_max);
        end else if (scen == "oscfast") begin
            // F1-A N-7 (F1-S): without the ADC clock the OSC decoder does not execute fast strobes (34…200 ns < 16 OSC cycles) — neither the 0x006C lock
            // nor the power-off 0x0003 = 0xA5; then a slow exchange reads correctly; the positive check — a slow write of 0x006C.
            for (k = 0; k < 5; k = k + 1) begin
                T_LO = k == 0 ? 34000 : k == 1 ? 51000 : k == 2 ? 100000 : k == 3 ? 150000 : 200000; T_HI = T_LO;
                wr1(16'h006C, 8'h01); #3000000;
                if (dut.u.po.btn_off_dis !== 1'b0) begin errs = errs + 1; $display("oscfast: strobe %0d ns - lock 0x006C executed", T_LO / 1000); end
                wr1(16'h0003, 8'hA5); #3000000;
                if (hold !== 1'b1) begin errs = errs + 1; $display("oscfast: strobe %0d ns - power-off 0xA5 executed", T_LO / 1000); end
                wr1(16'h0B00, 8'h01); wr1(16'h0B02, 8'hA5); #3000000;
                if (dut.u.po.btn_off_dis !== 1'b0 || hold !== 1'b1) begin errs = errs + 1; $display("oscfast: strobe %0d ns - 0x0B00/0x0B02 executed", T_LO / 1000); end
            end
            T_LO = 1000000; T_HI = 1000000;
            chk(16'h0001, 8'hA5, "oscfast 0x0001 slow");
            rd1(16'h0040, x); if (x[5] !== 1'b0) begin errs = errs + 1; $display("oscfast: 0x0040 = %h - bit 5 (lock) is set", x); end
            wr1(16'h006C, 8'h01); #3000000;
            if (dut.u.po.btn_off_dis !== 1'b1) begin errs = errs + 1; $display("oscfast: slow write 0x006C = 1 not executed (positive check)"); end
            wr1(16'h006C, 8'h00); #3000000;
            if (dut.u.po.btn_off_dis !== 1'b0) begin errs = errs + 1; $display("oscfast: slow write 0x006C = 0 not executed"); end
            $display("oscfast: hold %b, lock %b", hold, dut.u.po.btn_off_dis);
        end else if (scen == "btn") begin
            // Pwr-1: load with the button pressed — hold 1, power-off by the button is not armed
            #200000000000;
            if (hold !== 1'b1 || dut.u.po.btn_seen_up !== 1'b0) begin errs = errs + 1; $display("btn: pressed since load hold=%b armed=%b", hold, dut.u.po.btn_seen_up); end
            // Pwr-3: release → arming after 2^19 OSC cycles
            pb = 1'b1; t_rel = $time; wait (dut.u.po.btn_seen_up === 1'b1); t_arm = $time - t_rel;
            $display("btn: armed %0d us after release (Pwr-3, norm 5…15 ms)", t_arm / 1000000);
            if (t_arm < 64'd5000000000 || t_arm > 64'd15000000000) begin errs = errs + 1; $display("btn: Pwr-3 out of norm"); end
            // a short press of 30 ms does not power off
            #1000000000; pb = 1'b0; #30000000000; pb = 1'b1; #1000000000;
            if (hold !== 1'b1) begin errs = errs + 1; $display("btn: a 30 ms press powered off"); end
            // Pwr-4: lock by a slow write 0x006C = 1; a 100 ms press does not power off
            T_LO = 1000000; T_HI = 1000000;
            wr1(16'h006C, 8'h01);
            if (dut.u.po.btn_off_dis !== 1'b1 || dut.u.po.btn_seen_up !== 1'b0) begin errs = errs + 1; $display("btn: lock not set"); end
            chk(16'h0B00, 8'h01, "btn 0x0B00");
            pb = 1'b0; #100000000000; pb = 1'b1; #1000000000;
            if (hold !== 1'b1) begin errs = errs + 1; $display("btn: with the lock a 100 ms press powered off"); end
            #10000000000;
            wr1(16'h006C, 8'h00);
            #1000000;
            if (dut.u.po.btn_off_dis !== 1'b0 || dut.u.po.btn_seen_up !== 1'b1) begin errs = errs + 1; $display("btn: lock release: armed %b", dut.u.po.btn_seen_up); end
            // Pwr-2: a press longer than 0x3E0000 OSC cycles — power-off
            pb = 1'b0; t1 = $time; wait (hold === 1'b0); t1 = $time - t1;
            $display("btn: power-off by the button after %0d us of pressing (Pwr-2, norm 50…100 ms)", t1 / 1000000);
            if (t1 < 64'd50000000000 || t1 > 64'd100000000000) begin errs = errs + 1; $display("btn: Pwr-2 out of norm"); end
            pb = 1'b1; #1000000000;
            if (hold !== 1'b0) begin errs = errs + 1; $display("btn: hold came back"); end
        end else if (scen == "btnclk") begin
            // Pwr-4, Pwr-5 with the ADC clock: a fast write goes over the SCLK bus and is passed to the OSC domain
            T_LO = lo_min; T_HI = lo_min;
            wr1(16'h006C, 8'h01); #200000;
            if (dut.u.po.btn_off_dis !== 1'b1) begin errs = errs + 1; $display("btnclk: lock not set"); end
            chk(16'h0B00, 8'h01, "btnclk 0x0B00");
            rd1(16'h0040, x); if (x[5] !== 1'b1) begin errs = errs + 1; $display("btnclk: 0x0040 bit 5 = %b", x[5]); end
            wr1(16'h0B00, 8'h00); #200000;
            if (dut.u.po.btn_off_dis !== 1'b0) begin errs = errs + 1; $display("btnclk: lock not released"); end
            wr1(16'h0B02, 8'h5A); wr1(16'h0003, 8'h01); #200000;
            if (hold !== 1'b1) begin errs = errs + 1; $display("btnclk: non-0xA5 powered off"); end
            wr1(16'h0B02, 8'hA5); #200000;
            if (hold !== 1'b0) begin errs = errs + 1; $display("btnclk: 0xA5 into 0x0B02 did not power off"); end
        end else if (scen == "gen") begin
            T_LO = lo_min; T_HI = lo_min;
            chk(16'h0901, 8'h00, "gen 0x0901 before");
            wr1(16'h0902, 8'h03); wr1(16'h0903, 8'h00);
            cpu_put(1, 8'h10); cpu_put(1, 8'h00);
            cpu_put(0, 8'h00); cpu_put(0, 8'h01); cpu_put(0, 8'h00); cpu_put(0, 8'h02);
            cpu_put(0, 8'hFF); cpu_put(0, 8'h3F); cpu_put(0, 8'h34); cpu_put(0, 8'h12); cpu_idle;
            if (dac !== 14'd8192) begin errs = errs + 1; $display("gen: before enabling DAC %0d, expected 8192", dac); end
            chk(16'h0901, 8'h02, "gen 0x0901 loaded");
            chk(16'h0902, 8'h03, "gen 0x0902");
            wr1(16'h0900, 8'h01); #500000;
            chk(16'h0900, 8'h01, "gen 0x0900");
            chk(16'h0901, 8'h03, "gen 0x0901 on");
            begin : seq
                reg [13:0] s [0:7]; integer j, st;
                for (j = 0; j < 8; j = j + 1) begin @(posedge cd); #100; s[j] = dac; end
                st = -1;
                for (j = 0; j < 4; j = j + 1) if (s[j] == 14'h0100) st = j;
                if (st < 0) begin errs = errs + 1; $display("gen: waveform not found: %h %h %h %h", s[0], s[1], s[2], s[3]); end
                else for (j = 0; j < 4; j = j + 1)
                    if (s[st + j] !== (j == 0 ? 14'h0100 : j == 1 ? 14'h0200 : j == 2 ? 14'h3FFF : 14'h1234)) begin
                        errs = errs + 1; $display("gen: sample %0d = %h", j, s[st + j]); end
                $display("gen: DAC %h %h %h %h %h %h %h %h", s[0], s[1], s[2], s[3], s[4], s[5], s[6], s[7]);
            end
            wr1(16'h0900, 8'h00); #500000;
            if (dac !== 14'd8192) begin errs = errs + 1; $display("gen: after power-off DAC %0d", dac); end
            chk(16'h0901, 8'h02, "gen 0x0901 off");
        end else if (scen == "gen0") begin
            // F1-S return 1 (F1 review B-1; S1: "before the waveform is loaded the DAC is at mid-scale"): the waveform memory is zeros (Gowin).
            // 1) 0x0900 = 1 without a waveform → DAC 8192 all the time; 2) waveform incomplete (last address 3, samples 0, 1 written) → 8192;
            // 3) 2, 3 written → the waveform plays; 4) a write to 0x0903 clears "loaded" → 8192; 5) power-off → 8192.
            T_LO = lo_min; T_HI = lo_min;
            begin : g0
                integer j, bad, nb; reg [13:0] v;
                task_dac_mid("gen0-1 before on", 200);
                wr1(16'h0900, 8'h01); #500000;
                chk(16'h0901, 8'h01, "gen0 0x0901 on no wave");
                task_dac_mid("gen0-2 on, no form", 2000);
                wr1(16'h0902, 8'h03); wr1(16'h0903, 8'h00);
                cpu_put(1, 8'h10); cpu_put(1, 8'h00);
                cpu_put(0, 8'h00); cpu_put(0, 8'h01); cpu_put(0, 8'h00); cpu_put(0, 8'h02); cpu_idle; #500000;
                chk(16'h0901, 8'h01, "gen0 0x0901 incomplete");
                task_dac_mid("gen0-3 form partial", 2000);
                cpu_put(1, 8'h10); cpu_put(1, 8'h04);
                cpu_put(0, 8'hFF); cpu_put(0, 8'h3F); cpu_put(0, 8'h34); cpu_put(0, 8'h12); cpu_idle; #500000;
                chk(16'h0901, 8'h03, "gen0 0x0901 loaded");
                nb = 0; for (j = 0; j < 64; j = j + 1) begin @(posedge cd); #100; if (dac !== 14'd8192) nb = nb + 1; end
                if (nb < 32) begin errs = errs + 1; $display("gen0: waveform loaded, but the DAC is 8192 almost all the time (%0d of 64 not 8192)", nb); end
                wr1(16'h0903, 8'h00); #500000;
                chk(16'h0901, 8'h01, "gen0 0x0901 after 0903");
                task_dac_mid("gen0-5 after 0x0903", 500);
                wr1(16'h0900, 8'h00); #500000;
                task_dac_mid("gen0-6 off", 200);
            end
        end else if (scen == "frm") begin
            T_LO = lo_min; T_HI = lo_min;
            cfd = $fopen("csi_frm.txt", "w"); tsf = $fopen("csi_ts.txt", "w");
            // 1) counter, header, 2 lines per frame, pause of 200 SCLK cycles; 3 frames
            wr1(16'h0020, 8'h5C);
            wr1(16'h0A02, 8'd2); wr1(16'h0A03, 8'd0); wr1(16'h0A30, 8'd200); wr1(16'h0A31, 8'd0); wr1(16'h0A07, 8'h01);
            wr1(16'h0A00, 8'h03);
            $fdisplay(cfd, "S 1"); $fdisplay(tsf, "S 1");
            cpu_idle; ctl_in = 1; #(T_P3A); pe1_r = 1;
            k = 0; while (csi.frames < 3 && k < 600) begin #1000000; k = k + 1; end
            pe1_r = 0; #(T_P3B); dp0 = 1; dp2 = 0; dp3 = 0; ctl_in = 0;
            $display("frm 1: frames %0d, receive errors %0d, PE3 low between frames - at least %0d ns (%0d times); 200 SCLK cycles = %0d ns",
                     csi.frames, csi.errs, vs_min / 1000, vs_n, 200 * T / 1000);
            if (csi.frames < 3 || csi.errs != 0 || vs_min < 200 * T) errs = errs + 1;
            rd1(16'h0A32, x); $display("frm: 0x0A32 = %0d", x); $fdisplay(cfd, "N %0d", x);
            // 2) PE1 falling edge in the middle of a frame and output again (without re-enabling 0x0A00): the frame number continues
            $fdisplay(cfd, "S 2"); $fdisplay(tsf, "S 2"); csi.reset; vs_n = 0;
            cpu_idle; ctl_in = 1; #(T_P3A); pe1_r = 1; #60000000;          // 60 us — middle of the first frame
            pe1_r = 0; #(T_P3B); dp0 = 1; dp2 = 0; dp3 = 0; ctl_in = 0;
            if (T_PE1 > T_P3B) #(T_PE1 - T_P3B);
            chk(16'h0020, 8'h5C, "frm: exchange after PE1 fall");
            $fdisplay(cfd, "S 3"); $fdisplay(tsf, "S 3"); csi.reset;
            cpu_idle; ctl_in = 1; #(T_P3A); pe1_r = 1;
            k = 0; while (csi.frames < 2 && k < 600) begin #1000000; k = k + 1; end
            pe1_r = 0; #(T_P3B); dp0 = 1; dp2 = 0; dp3 = 0; ctl_in = 0;
            $display("frm 3: frames %0d, receive errors %0d", csi.frames, csi.errs);
            if (csi.frames < 2 || csi.errs != 0) errs = errs + 1;
            // 3) lane 3, data XOR 0x55, no header, 1 line, no pause
            wr1(16'h0A00, 8'h00);
            adc_pat = {8'h87, 8'h76, 8'h65, 8'h54, 8'h43, 8'h32, 8'h21, 8'h10};
            wr1(16'h0A01, 8'd3); wr1(16'h0A02, 8'd1); wr1(16'h0A03, 8'd0); wr1(16'h0A30, 8'd0); wr1(16'h0A31, 8'd0); wr1(16'h0A07, 8'h02);
            wr1(16'h0A00, 8'h01);
            $fdisplay(cfd, "S 4"); $fdisplay(tsf, "S 4"); csi.reset;
            cpu_idle; ctl_in = 1; #(T_P3A); pe1_r = 1;
            k = 0; while (csi.frames < 3 && k < 600) begin #1000000; k = k + 1; end
            pe1_r = 0; #(T_P3B); dp0 = 1; dp2 = 0; dp3 = 0; ctl_in = 0;
            $display("frm 4: frames %0d, receive errors %0d", csi.frames, csi.errs);
            if (csi.frames < 3 || csi.errs != 0) errs = errs + 1;
            wr1(16'h0A00, 8'h00);
            chk(16'h0A00, 8'h00, "frm: output off");
            $fclose(cfd); cfd = 0; $fclose(tsf); tsf = 0;
            $display("frm: largest FIFO fill %0d of 32", occ_max);
        end else if (scen == "half") begin
            // F1.4-A: PE1 rise at 8 positions with a step of T/8 within an SCLK cycle (two PCLK phases against SCLK, in each — 4
            // positions: at the edge and further from it); at each — 2 stream frames of lane 0 with a header, 1 line: with pause 0 the second
            // frame starts as "last byte, no pause", with pause 7 — "pause is over" (all three start kinds)
            T_LO = lo_min; T_HI = lo_min;
            hm_on = 1;
            wr1(16'h0A01, 8'd0); wr1(16'h0A02, 8'd1); wr1(16'h0A03, 8'd0); wr1(16'h0A07, 8'h01); wr1(16'h0A00, 8'h01);
            for (ph = 0; ph < 8; ph = ph + 1) begin
                hph = ph;
                wr1(16'h0A30, ph[0] ? 8'd7 : 8'd0); wr1(16'h0A31, 8'd0);
                hfr = 0; hst = 0; hb0 = 0; hb1 = 0; hb2 = 0;
                cpu_idle; ctl_in = 1; #(T_P3A);
                @(posedge dut.u.sclk); #(ph * T / 8 + 300); pe1_r = 1;
                k = 0; while (hfr < 2 && k < 400) begin #1000000; k = k + 1; end
                pe1_r = 0; #(T_P3B); dp0 = 1; dp2 = 0; dp3 = 0; ctl_in = 0;
                if (T_PE1 > T_P3B) #(T_PE1 - T_P3B);
                if (hfr < 2) begin errs = errs + 1; $display("half: phase %0d - frames %0d of 2", ph, hfr); end
            end
            wr1(16'h0A00, 8'h00);
            hm_on = 0;
            $display("half: frames with the first half of the word and one constant %0d, wrong %0d; timestamp - word count = %0d, byte - 2*timestamp = %0d",
                     hok, hbad, $signed(hc), hd2);
            if (hok < 16) begin errs = errs + 1; $display("half: frames checked %0d < 16", hok); end
            $display("half: start after st_pw - from %0d to %0d PCLK cycles (the phase condition adds at most 1)", hdmin, hdmax);
            if (hdmax > 2 || hdmax - hdmin > 1) begin errs = errs + 1; $display("half: start delay longer than one PCLK cycle"); end
`ifdef CSI_TM
        end else if (scen == "win") begin
            // F1.2-B, Ts-18 on the model: s_window_all (850, 950, 1000; step 4; 4 lines) and then s_counter (8 lines at the current
            // position) — the same command sequence as step (4) of F1.1 on the device (the F1.1 device run log)
            tmf = $fopen("tm_table.txt", "w"); c18_ok = 1;
            if (!$value$plusargs("LINES=%d", nlines)) nlines = 4;
            wr1(16'h0A07, 8'h00);
            if (!$value$plusargs("SWSTEP=%d", swstep)) swstep = 4;
            if (!$value$plusargs("DSTEP=%d", dstep)) dstep = 1;
            if (!$value$plusargs("ONLY=%d", only_msps)) only_msps = 0;
            if (swstep != 4 || dstep != 1 || only_msps != 0)
                $display("MODE: COARSE (sweep step %0d, step inside the window %0d, frequencies: %0s) - not full", swstep, dstep,
                         only_msps ? "one" : "all");
            else $display("MODE: full");
            for (ph = 0; ph < 3; ph = ph + 1) if (only_msps == 0 || only_msps == (ph == 0 ? 850 : ph == 1 ? 950 : 1000)) begin
                set_msps(ph == 0 ? 850 : ph == 1 ? 950 : 1000);
                window_all(swstep, nlines);
            end
            tm_cap("CN", 8, k);
            if (c18_ok) $display("Ts-18: PASS"); else $display("Ts-18: FAIL");
            $fclose(tmf); tmf = 0;
        end else if (scen == "udu") begin
            // F1.2-B, "up-down-up" (F1.1 analysis, problem 1): to zero (128 "earlier" steps), one by one "later" 0…127,
            // one by one "earlier" 127…0, again "later" 0…127; at each position — counter capture
            tmf = $fopen("tm_table.txt", "w");
            if (!$value$plusargs("LINES=%d", nlines)) nlines = 4;
            T_LO = lo_min; T_HI = lo_min;
            wr1(16'h0A07, 8'h00);
            dly_steps(128, 0);
            if (!$value$plusargs("DSTEP=%d", dstep)) dstep = 1;
            if (dstep != 1) $display("MODE: COARSE (position step %0d) - not full", dstep); else $display("MODE: full");
            // positions 0, N, 2N, … (up), then the same down and up again; at N = 1 — all 128 as before
            for (k = 0; k < 128; k = k + dstep) begin tm_cap("U1", nlines, i); if (k + dstep < 128) dly_steps(dstep, 1); end
            for (k = ((127 / dstep) * dstep); k >= 0; k = k - dstep) begin tm_cap("D", nlines, i); if (k > 0) dly_steps(dstep, 0); end
            for (k = 0; k < 128; k = k + dstep) begin tm_cap("U2", nlines, i); if (k + dstep < 128) dly_steps(dstep, 1); end
            $fclose(tmf); tmf = 0;
        end else if (scen == "tm1") begin
            // F1.2-B, model check: one capture at the current position (PCK_DLY) — for tuning and negative control
            tmf = $fopen("tm_table.txt", "w");
            if (!$value$plusargs("LINES=%d", nlines)) nlines = 4;
            T_LO = lo_min; T_HI = lo_min;
            wr1(16'h0A07, 8'h00);
            tm_cap("T1", nlines, i);
            $fclose(tmf); tmf = 0;
`endif
        end
        $display("output condition monitor: checks %0d", n_drv_chk);
        if (errs == 0) $display("RESULT: PASS"); else $display("RESULT: ERRORS %0d", errs);
        $finish;
    end
endmodule
