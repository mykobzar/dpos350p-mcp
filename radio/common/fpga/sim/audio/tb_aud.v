// fnirsi-fm R3-v: rad_aud audio testbench (common/fpga/rad/rad_audio.v). PC only (iverilog -g2012).
// The CPU is a single sequential process (like the real one): writes and reads follow the mcb_bus rules (wr — 2 cycles after
// wa/wd; ra and rd_stb — on one edge, the rq reply — 4 cycles later). The SCLK and clk_dac clocks are unrelated: periods, initial
// phase, clk_dac jitter (±jit of a half period) come from the run parameters; the testbench can stop both clocks.
//
// Parameters: +scen=1…8 +seed=N +ts=<SCLK ns> +td=<clk_dac ns> +jit=<fraction> +np=<play periods> +nit=<S8 steps>
//            +odir=<log dir> +sdir=<dir of the aud_model.py gen sample streams>
// Logs for the reference (aud_model.py check): dac.log — on every clk_dac edge the values BEFORE the edge: en_s clrx res_d wb
// dac_code state rptr (RESUME — the res_d copy in the DAC domain, rptr — binary); acc.log — every sample write: raw int16 (hex) and whether it was accepted into the queue.
//
// In-place checks (on every edge, in all scenarios):
//   window: 5192 ≤ code ≤ 11192; RF-9/watchdog: after load, after writing 0x0900 bit 0 = 0 (8 cycles later) and after
//   the watchdog fires, |code − 8192| does not grow until the CPU writes 0x0900 bit 0 = 1 (the output does not switch on by itself);
//   S1 — code = 8192 and state OFF all the time; clock crossings: the write pointer as seen by the DAC does not decrease and does not overtake
//   the real one, rptr does not overtake it; a queue write happens only if unread < 2048 (no overwrite);
//   fill level 0x0902/03 — within [the real value at the snapshot cycle, the same + 2]; counters 0x0904…0x0909 — exact.
`timescale 1ns/1ps
module tb_aud;
    integer scen = 2, seed = 1, np = 14, nit = 250;
    real ts = 16.0, td = 520.8, jit = 0.2;
    string odir = ".", sdir = ".";
    reg sclk = 1'b0, clk_dac = 1'b0, sclk_on = 1'b1, dac_on = 1'b1, cfg = 1'b0;
    reg wr = 1'b0, rd_stb = 1'b0; reg [15:0] wa = 16'd0, ra = 16'd0; reg [7:0] wd = 8'd0;
    wire [7:0] rq; wire [13:0] p_dac;

    rad_aud dut(.sclk(sclk), .clk_dac(clk_dac), .wr(wr), .wa(wa), .wd(wd), .ra(ra), .rd_stb(rd_stb), .rq(rq), .p_dac(p_dac));

    reg [15:0] strm_sine [0:65535], strm_win [0:65535], strm_rnd [0:65535];
    integer k = 0, fsrc = 0, fmode = 0; reg [15:0] fval = 16'd0;
    integer errs = 0, fdac, facc;
    integer ndac = 0, sdc = 3, sdb = 5, sdx = 7;
    integer wptr_un = 0, rptr_un = 0, wb_un = 0; reg [11:0] wptr_p = 0, rptr_p = 0, wb_p = 0;
    integer exp_drop = 0, exp_clamp = 0, nund_d = 0, nund_s = 0, nund_s0 = 0, nfire = 0, t_fire = 0, t_acc = 0, t_clr = -100;
    integer nacc = 0, nwr = 0, maxabs = 0, absv, pabsv = 0, lgr = 0;
    integer snap_d = 0;                  // real fill level at the 0x0902 snapshot cycle
    reg lock = 1'b1, must_off = 1'b0;

    task fail(input string m);
        begin
            errs = errs + 1;
            if (errs <= 25) $display("ERROR [t=%0.0f ns, DAC clock %0d, S%0d]: %s", $realtime, ndac, scen, m);
        end
    endtask

    // ---------------------------------------------------------------- clocks
    initial begin : ck_s
        real ph0;
        wait (cfg);
        ph0 = ts * (($random(sdx) & 1023) / 1024.0);
        #(ph0);
        forever begin #(ts / 2.0); if (sclk_on) sclk = ~sclk; end
    end
    initial begin : ck_d
        real hp;
        wait (cfg);
        #(td * (($random(sdx) & 1023) / 1024.0));
        forever begin
            hp = td / 2.0 * (1.0 + jit * (($random(sdc) % 1000) / 1000.0));
            #(hp);
            if (dac_on) clk_dac = ~clk_dac;
        end
    end

    // ---------------------------------------------------------------- log and checks on the clk_dac edge (values before the edge)
    always @(posedge clk_dac) begin
        ndac = ndac + 1;
        $fwrite(fdac, "%0d %0d %0d %0d %0d %0d %0d\n", dut.en_s, dut.clrx, dut.res_d, dut.wb, p_dac, dut.st, dut.rbin);
        if (p_dac < 14'd5192 || p_dac > 14'd11192) fail($sformatf("DAC code %0d outside the window 0x2000 ± 3000", p_dac));
        if (must_off && (p_dac != 14'd8192 || dut.st != 2'd0)) fail($sformatf("RF-9: code %0d, state %0d without a write 0x0900 = 1", p_dac, dut.st));
        absv = (p_dac > 14'd8192) ? p_dac - 8192 : 8192 - p_dac;
        if (absv > maxabs) maxabs = absv;
        if (lock) begin
            if (lgr > 0) lgr = lgr - 1;
            else if (absv > pabsv) fail($sformatf("output grows without a write 0x0900 = 1: |v| %0d → %0d", pabsv, absv));
        end
        pabsv = absv;
        if (dut.fire) begin lock = 1'b1; lgr = 2; nfire = nfire + 1; t_fire = ndac; end
        if (dut.st == 2'd1 && dut.st_n == 2'd2) nund_d = nund_d + 1;
    end
    // pointers after the edge
    always @(posedge clk_dac) begin : trk_d
        reg [11:0] d;
        #0.001;
        d = dut.rbin - rptr_p; rptr_un = rptr_un + d; rptr_p = dut.rbin;
        d = dut.wb - wb_p;
        if (d >= 12'd2048) fail($sformatf("write pointer in the DAC domain went backwards: %0d → %0d", wb_p, dut.wb));
        wb_un = wb_un + d; wb_p = dut.wb;
        if (wb_un > wptr_un) fail($sformatf("DAC domain sees %0d samples, %0d written (failure of the pointer crossing)", wb_un, wptr_un));
        if (rptr_un > wb_un) fail("rptr overtook the write pointer");
    end
    always @(posedge sclk) begin : trk_s
        reg [11:0] d;
        if (dut.w_smp) begin
            $fwrite(facc, "%04x %0d\n", {dut.wd, dut.lo}, dut.q_we);
            nwr = nwr + 1;
            if ($signed({dut.wd, dut.lo}) > 3000 || $signed({dut.wd, dut.lo}) < -3000) exp_clamp = exp_clamp + 1;
            if (!dut.q_we) exp_drop = exp_drop + 1;
            else begin
                nacc = nacc + 1; t_acc = ndac;
                if (wptr_un - rptr_un >= 2048) fail($sformatf("write into a full queue: unread %0d", wptr_un - rptr_un));
            end
        end
        if (dut.rd_stb && dut.ra == 16'h0902) snap_d = wptr_un - rptr_un;
        if (dut.ue_ev) nund_s = nund_s + 1;
        if (dut.cclr) begin exp_drop = 0; exp_clamp = 0; nund_s0 = nund_s; end     // CLR takes precedence over an event on the same edge
        #0.001;
        d = dut.wbin - wptr_p; wptr_un = wptr_un + d; wptr_p = dut.wbin;
    end

    // ---------------------------------------------------------------- bus (CPU)
    task bw(input [15:0] a, input [7:0] d);
        begin
            @(posedge sclk); wa <= a; wd <= d;
            @(posedge sclk); @(posedge sclk); wr <= 1'b1;
            @(posedge sclk); wr <= 1'b0;
            if (a == 16'h0900) begin
                if (d[0]) lock = 1'b0; else if (!lock) begin lock = 1'b1; lgr = 8; end
                if (d[1]) t_clr = ndac;
            end
            repeat (1 + ($random(sdb) & 7)) @(posedge sclk);
        end
    endtask
    task br(input [15:0] a, output [7:0] d);
        begin
            @(posedge sclk); ra <= a; rd_stb <= 1'b1;
            @(posedge sclk); rd_stb <= 1'b0;
            repeat (4) @(posedge sclk);
            d = rq;
            repeat (1 + ($random(sdb) & 3)) @(posedge sclk);
        end
    endtask
    task br16(input [15:0] a, output [15:0] v);
        reg [7:0] l, h;
        begin br(a, l); br(a + 16'd1, h); v = {h, l}; end
    endtask
    task ex8(input [15:0] a, input [7:0] mask, input [7:0] val, input string m);
        reg [7:0] d;
        begin br(a, d); if ((d & mask) !== (val & mask)) fail($sformatf("%s: 0x%04h = 0x%02h, expected 0x%02h (mask 0x%02h)", m, a, d, val, mask)); end
    endtask
    task ex16(input [15:0] a, input [15:0] val, input string m);
        reg [15:0] v;
        begin br16(a, v); if (v !== val) fail($sformatf("%s: 0x%04h = %0d, expected %0d", m, a, v, val)); end
    endtask
    task w900(input [7:0] d); bw(16'h0900, d); endtask
    task wres(input [11:0] r); begin bw(16'h090C, r[7:0]); bw(16'h090D, {4'd0, r[11:8]}); end endtask
    task wait_dac(input integer n); repeat (n) @(posedge clk_dac); endtask
    task wait_st(input [1:0] s, input integer tmax, input string m);
        integer i;
        begin
            i = 0;
            while (dut.st != s && i < tmax) begin @(posedge clk_dac); i = i + 1; end
            if (dut.st != s) fail($sformatf("%s: no state %0d within %0d clocks", m, s, tmax));
        end
    endtask
    function [15:0] nxt(input integer dummy);
        begin
            case (fsrc) 1: nxt = strm_win[k & 16'hFFFF]; 2: nxt = strm_rnd[k & 16'hFFFF]; default: nxt = strm_sine[k & 16'hFFFF]; endcase
        end
    endfunction
    task feed(input integer n);       // series from 0x1000 (§5.2): sample i — 0x1000 + 2i, 0x1001 + 2i
        integer i; reg [15:0] s, ad;
        begin
            for (i = 0; i < n; i = i + 1) begin
                if (fmode) s = fval; else begin s = nxt(0); k = k + 1; end
                ad = 16'h1000 + 2 * (i % 2048);
                bw(ad, s[7:0]); bw(ad + 16'd1, s[15:8]);
            end
        end
    endtask
    task chk_fill(input [15:0] f);       // snapshot: not less than the real value at the snapshot cycle and not more than it + 2 takes (rptr lag)
        begin
            if (ndac - t_clr > 12 && (f < snap_d || f > snap_d + 2))
                fail($sformatf("fill 0x0902 = %0d, actual at the snapshot clock %0d (+0…2)", f, snap_d));
        end
    endtask
    task topup(input integer target);
        reg [15:0] f;
        begin br16(16'h0902, f); chk_fill(f); if (f < target) feed(target - f); end
    endtask
    task play(input integer nper, input integer target);   // nper periods of 10 ms (1 920 clk_dac cycles)
        integer i, t0;
        begin for (i = 0; i < nper; i = i + 1) begin t0 = ndac; topup(target); wait (ndac >= t0 + 1920); end end
    endtask
    task chk_cnt(input string m);
        reg [15:0] v;
        begin
            // 8-bit counters saturating at 255, high byte 0
            ex16(16'h0906, (exp_drop > 255) ? 255 : exp_drop, {m, ": dropped"});
            ex16(16'h0908, (exp_clamp > 255) ? 255 : exp_clamp, {m, ": clamped"});
            ex16(16'h0904, (nund_s - nund_s0 > 255) ? 255 : nund_s - nund_s0, {m, ": underruns"});
        end
    endtask
    task chk_meter(input string m);
        reg [15:0] v; real e;
        begin
            br16(16'h090A, v); e = 16.0 * td / ts;
            if (v < e * 0.95 - 2 || v > e * 1.05 + 2) fail($sformatf("%s: 0x090A = %0d, expected ≈ %0.1f", m, v, e));
            ex8(16'h0901, 8'h10, 8'h10, {m, ": clk_dac present"});
        end
    endtask

    // ---------------------------------------------------------------- scenarios
    integer i, r, n; reg [15:0] v16; reg [7:0] d8; reg [15:0] a16;

    initial begin : cpu
        if ($value$plusargs("scen=%d", scen)) ;
        if ($value$plusargs("seed=%d", seed)) ;
        if ($value$plusargs("np=%d", np)) ;
        if ($value$plusargs("nit=%d", nit)) ;
        if ($value$plusargs("ts=%f", ts)) ;
        if ($value$plusargs("td=%f", td)) ;
        if ($value$plusargs("jit=%f", jit)) ;
        if ($value$plusargs("odir=%s", odir)) ;
        if ($value$plusargs("sdir=%s", sdir)) ;
        sdc = seed * 3 + 1; sdb = seed * 7 + 2; sdx = seed * 11 + 3;
        $readmemh({sdir, "/sine.hex"}, strm_sine); $readmemh({sdir, "/win.hex"}, strm_win); $readmemh({sdir, "/rnd.hex"}, strm_rnd);
        fdac = $fopen({odir, "/dac.log"}, "w"); facc = $fopen({odir, "/acc.log"}, "w");
        $display("S%0d seed %0d: SCLK %0.3f ns, clk_dac %0.3f ns (ratio %0.2f), jitter ±%0.2f", scen, seed, ts, td, td / ts, jit);
        cfg = 1'b1;
        wait_dac(8);
        case (scen)
        // ---- (1) RF-9: after load OFF and 0x2000; no writes other than 0x0900 bit 0 = 1 switch the output on
        1: begin
            must_off = 1'b1;
            ex8(16'h0900, 8'hFF, 8'h00, "after load");
            ex8(16'h0901, 8'h2F, 8'h00, "after load");
            ex16(16'h090C, 240, "RESUME after load"); ex16(16'h090E, 3000, "L"); ex8(16'h0910, 8'hFF, 8'h32, "interpolation");
            ex16(16'h0902, 0, "fill after load");
            fsrc = 0; feed(1500);
            wres(10);
            wait_dac(3000);
            for (i = 0; i < 1200; i = i + 1) begin
                r = $random(sdb) & 3;
                a16 = (r == 0) ? ($random(sdb) & 16'h08FF) : (r == 1) ? (16'h0900 | ($random(sdb) & 16'h00FF)) : (16'h1000 | ($random(sdb) & 16'h0FFF));
                d8 = $random(sdb);
                if (a16 == 16'h0900) d8[0] = 1'b0;
                bw(a16, d8);
            end
            feed(2048); wres(0);
            wait_dac(21000);                                   // longer than the watchdog
            w900(8'h02); wait_dac(20); feed(300); w900(8'h04); w900(8'h06);
            wait_dac(2000);
            ex8(16'h0900, 8'hFF, 8'h00, "end of S1"); ex8(16'h0901, 8'h3D, 8'h10, "end of S1 (OFF, clk_dac present)");
            must_off = 1'b0;
        end
        // ---- (2) switch on → sine bit for bit
        2: begin
            fsrc = 0; k = 0;
            w900(8'h02); wait_dac(20);
            feed(960);
            ex8(16'h0901, 8'h01, 8'h00, "before switch-on");
            w900(8'h01);
            wait_dac(10); ex8(16'h0901, 8'h01, 8'h01, "after switch-on");
            play(np, 1200);
            w900(8'h00); wait_st(2'd0, 4000, "switch-off");
            wait_dac(5);
            if (p_dac != 14'd8192) fail("not 0x2000 after switch-off");
            ex8(16'h0901, 8'h01, 8'h00, "after switch-off");
            if (maxabs < 2000) fail($sformatf("the sine did not play: largest |v| %0d", maxabs));
            chk_cnt("S2"); chk_meter("S2");
        end
        // ---- (3) window: samples outside ±3000, output window when resuming across the scale
        3: begin
            fsrc = 1; k = 0;
            w900(8'h02); wres(100); wait_dac(20);
            feed(400); w900(8'h01);
            play(np / 2, 1000);
            for (n = 0; n < 2; n = n + 1) begin
                fmode = 1; fval = n ? 16'd3000 : -16'sd3000; feed(300);
                wait_st(2'd2, 12000, "underrun S3"); wait_dac(1300);
                fval = n ? -16'sd3000 : 16'd3000; feed(400);
                wait_dac(800);
                fval = n ? 16'd32767 : -16'sd32768; feed(200);
                wait_dac(400);
            end
            fmode = 0;
            play(np / 2, 1000);
            w900(8'h00); wait_st(2'd0, 4000, "switch-off S3");
            chk_cnt("S3");
        end
        // ---- (4) underrun → ramp down to mid-scale; resume; counter
        4: begin
            fsrc = 0; k = 0;
            w900(8'h02); wait_dac(20); feed(960); w900(8'h01);
            play(np / 2, 1200);
            wait_st(2'd2, 12000, "underrun");
            wait_dac(1000);
            ex8(16'h0901, 8'h25, 8'h05, "UNDER, ramp-down finished");
            if (p_dac != 14'd8192) fail($sformatf("code after ramp-down %0d", p_dac));
            ex16(16'h0904, 1, "underruns");
            feed(600); wait_dac(40);
            ex8(16'h0901, 8'h05, 8'h01, "resume");
            play(4, 1200);
            wait_st(2'd2, 12000, "underrun 2");
            wait_dac(150);                                     // resume in the middle of a ramp-down
            feed(500); play(1, 1200);
            // RESUME outside OFF is not accepted: bit 6, the old value is read back, it does not change in the DAC domain
            wres(12'd500); wait_dac(10);
            ex16(16'h090C, 240, "RESUME, write in PLAY"); ex8(16'h0901, 8'h40, 8'h40, "RESUME dropped");
            play(2, 1200);
            ex16(16'h0904, 2, "underruns 2");
            w900(8'h05); wait_dac(10); ex16(16'h0904, 0, "CLR");
            w900(8'h00); wait_st(2'd0, 4000, "switch-off S4"); wait_dac(3);
            wres(12'd300); wait_dac(10);
            ex16(16'h090C, 300, "RESUME in OFF"); ex8(16'h0901, 8'h40, 8'h00, "RESUME accepted");
            if (dut.res_d != 12'd300) fail($sformatf("RESUME in the DAC domain %0d, expected 300", dut.res_d));
            chk_cnt("S4");
        end
        // ---- (5) watchdog → ramp down → OFF; on again only by writing 0x0900 = 1; the same with SCLK stopped
        5: begin
            fsrc = 0; k = 0;
            w900(8'h02); wait_dac(20); feed(960); w900(8'h01);
            play(4, 1200);
            n = nfire;
            i = 0; while (nfire == n && i < 30000) begin @(posedge clk_dac); i = i + 1; end
            if (nfire == n) fail("watchdog did not fire");
            else if (t_fire - t_acc < 19180 || t_fire - t_acc > 19210)
                fail($sformatf("watchdog %0d clocks after the last accepted sample (19 185…19 200 + synchronizer)", t_fire - t_acc));
            wait_st(2'd0, 4000, "OFF after the watchdog"); wait_dac(3);
            ex8(16'h0900, 8'h01, 8'h00, "watchdog reset 0x0900"); ex8(16'h0901, 8'h0D, 8'h08, "watchdog: OFF, bit 3");
            feed(1500); wait_dac(6000);
            if (dut.st != 2'd0) fail("left OFF after the watchdog without a write 0x0900 = 1");
            ex8(16'h0901, 8'h09, 8'h08, "after the watchdog and sample writes");
            w900(8'h01); wait_dac(30);
            ex8(16'h0901, 8'h09, 8'h01, "switched on again, bit 3 cleared");
            play(3, 1200);
            // SCLK stops in the middle of playback (ADC clock failure, base reset)
            sclk_on = 1'b0; n = nfire;
            wait_dac(19200 + 8000);
            if (nfire == n || dut.st != 2'd0 || p_dac != 14'd8192) fail("SCLK stopped: the watchdog did not switch the output off");
            sclk_on = 1'b1; repeat (120) @(posedge sclk);     // bus BLANK after the clock starts (mcb_bus)
            ex8(16'h0900, 8'h01, 8'h00, "after SCLK restart 0x0900"); ex8(16'h0901, 8'h09, 8'h08, "after SCLK restart");
            feed(1500); wait_dac(3000);
            if (dut.st != 2'd0) fail("left OFF by itself after the watchdog (SCLK was stopped)");
            w900(8'h01); play(2, 1200);
            w900(8'h00); wait_st(2'd0, 4000, "switch-off S5");
            chk_cnt("S5");
        end
        // ---- (6) switch off during playback → ramp down ≈ 15 ms → OFF; switching on during the ramp-down — only via OFF
        6: begin
            fsrc = 0; k = 0;
            w900(8'h02); wait_dac(20); feed(960); w900(8'h01);
            play(np / 2, 1200);
            for (n = 0; n < 3; n = n + 1) begin
                wait_dac($random(sdb) & 2047);
                w900(8'h00);
                r = pabsv; wait_dac(10);
                if (r > 300) ex8(16'h0901, 8'h21, 8'h21, "ramp-down in progress");
                if (n == 2) begin wait_dac(300); w900(8'h01); end    // switch on in the middle of the ramp-down
                else begin
                    wait_st(2'd0, 4000, "OFF after switch-off"); wait_dac(3);
                    ex8(16'h0901, 8'h21, 8'h00, "after ramp-down");
                    w900(8'h01);
                end
                play(2, 1200);
            end
            w900(8'h00); wait_st(2'd0, 4000, "switch-off S6");
            chk_cnt("S6");
        end
        // ---- (7) queue full, dropping, clearing, fill level during playback, clk_dac meter
        7: begin
            fsrc = 2; k = 0;
            w900(8'h02); w900(8'h04); wait_dac(20);
            ex16(16'h0902, 0, "empty");
            feed(2100);
            if (exp_drop != 52) fail($sformatf("dropped %0d, expected 52", exp_drop));
            ex16(16'h0902, 2048, "full"); ex16(16'h0906, 52, "dropped");
            w900(8'h02); wait_dac(20); ex16(16'h0902, 0, "cleared in OFF");
            feed(1500); w900(8'h01); wait_dac(40);
            w900(8'h03); wait_dac(20);                         // clear outside OFF is not executed
            br16(16'h0902, v16); if (v16 < 1000) fail($sformatf("clear executed outside OFF: %0d", v16));
            chk_fill(v16);
            for (i = 0; i < 6; i = i + 1) begin feed(700); br16(16'h0902, v16); chk_fill(v16); wait_dac($random(sdb) & 1023); end
            for (i = 0; i < 150; i = i + 1) begin
                br16(16'h0902, v16); chk_fill(v16);
                if (($random(sdb) & 7) == 0) feed($random(sdb) & 255);
                if (($random(sdb) & 15) == 0) wait_dac($random(sdb) & 255);
            end
            chk_meter("S7");
            dac_on = 1'b0; repeat (70000) @(posedge sclk);
            ex8(16'h0901, 8'h10, 8'h00, "clk_dac stopped"); ex16(16'h090A, 16'hFFFF, "clk_dac stopped");
            dac_on = 1'b1; wait_dac(64);
            chk_meter("S7 after clk_dac restart");
            chk_cnt("S7");
            w900(8'h00); wait_st(2'd0, 4000, "switch-off S7");
        end
        // ---- (8) random mix: refills, pauses, on/off, RESUME, clear, reads, clock stops
        8: begin
            fsrc = 2; k = $random(sdb) & 16'hFFFF;
            for (i = 0; i < nit; i = i + 1) begin
                r = ($random(sdb) & 32'h7FFFFFFF) % 100;
                if (r < 35) feed(($random(sdb) & 32'h7FFFFFFF) % 900);
                else if (r < 55) wait_dac(($random(sdb) & 32'h7FFFFFFF) % 4000);
                else if (r < 63) begin d8 = $random(sdb) & 8'h07; if (($random(sdb) & 3) != 0) d8[0] = 1'b1; w900(d8); end
                else if (r < 68) wres(($random(sdb) & 32'h7FFFFFFF) % 1500);
                else if (r < 85) begin br16(16'h0902, v16); chk_fill(v16); end
                else if (r < 90) chk_cnt("S8");
                else if (r < 93) begin dac_on = 1'b0; repeat (($random(sdb) & 32'h7FFFFFFF) % 3000) @(posedge sclk); dac_on = 1'b1; end
                else if (r < 95) begin sclk_on = 1'b0; wait_dac(($random(sdb) & 32'h7FFFFFFF) % 3000); sclk_on = 1'b1; repeat (120) @(posedge sclk); end
                else begin a16 = 16'h0901 | ($random(sdb) & 16'h001F); bw(a16, $random(sdb)); end
            end
            w900(8'h00); wait_st(2'd0, 4000, "switch-off S8");
            chk_cnt("S8");
        end
        default: fail("no such scenario");
        endcase
        wait_dac(50);
        if (nund_d != nund_s) fail($sformatf("underruns in the DAC domain %0d, reached SCLK %0d", nund_d, nund_s));
        $display("summary S%0d: clk_dac clocks %0d, samples written %0d (accepted %0d, dropped since the last CLR %0d, clamped %0d), underruns %0d, watchdog %0d, largest |v| %0d",
                 scen, ndac, nwr, nacc, exp_drop, exp_clamp, nund_d, nfire, maxabs);
        if (errs) $display("RESULT: ERRORS (errors %0d)", errs); else $display("RESULT: PASS");
        $fclose(fdac); $fclose(facc);
        $finish;
    end
endmodule
