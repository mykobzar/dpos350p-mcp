// F1.1 (No. 207): equivalence of mcb_fifo (mem in registers, read in two stages) to the previous mcb_fifo (mem[rp] in one cycle).
// The previous module — from the commit before F1.1 under the name mcb_fifo_old (fifo_eq.sh). The clocks are asynchronous: pclk 8 ns, rclk (m3s) with period
// and phase from +SEED; random writes with density +WP (of 256), end of frame fls, toggles of on and sel_a, asel — random.
// On each rclk rising edge d1, hs1, vs1 and ck are compared. A difference with a fill > 30 bytes on this or the three previous edges is an
// overflow (the writer writes to the cell being read: both modules corrupt the data, differently) — counted separately.
`timescale 1ps/1ps
module tb;
    integer seed = 1, wp = 64, n_cyc = 400000, errs = 0, ovf = 0, cmp = 0, i;
    reg pclk = 0, rclk = 0;
    integer rper, rph;
    reg on = 0, we = 0, fls = 0, sel_a = 1, asel = 0; reg [7:0] din = 0, am = 8'h11, ao = 8'h22; reg [12:0] fl = 13'd3;
    wire ck_n, hs_n, vs_n, ck_o, hs_o, vs_o; wire [7:0] d_n, d_o;
    mcb_fifo     n(.wclk(pclk), .on(on), .we(we), .din(din), .rclk(rclk), .fl(fl), .fls(fls), .sel_a(sel_a), .asel(asel),
                   .alt_m(am), .alt_o(ao), .ck(ck_n), .hs1(hs_n), .vs1(vs_n), .d1(d_n));
    mcb_fifo_old o(.wclk(pclk), .on(on), .we(we), .din(din), .rclk(rclk), .fl(fl), .fls(fls), .sel_a(sel_a), .asel(asel),
                   .alt_m(am), .alt_o(ao), .ck(ck_o), .hs1(hs_o), .vs1(vs_o), .d1(d_o));
    initial begin
        if (!$value$plusargs("SEED=%d", seed)) seed = 1;
        if (!$value$plusargs("WP=%d", wp)) wp = 64;
        if (!$value$plusargs("N=%d", n_cyc)) n_cyc = 400000;
        rper = 5000 + ($urandom(seed) % 3000); rph = $urandom % rper;
        $display("SEED %0d WP %0d rclk %0d ps", seed, wp, rper);
    end
    always #4000 pclk = ~pclk;
    initial begin #(rph); forever #(rper / 2) rclk = ~rclk; end
    // write and control — on the pclk clock (as in mcb_out: fw_r, fd_r — pclk registers)
    always @(posedge pclk) begin
        we <= on && (($urandom % 256) < wp); din <= $urandom;
        if (($urandom % 20000) == 0) on <= ~on; else if (!on && ($urandom % 50) == 0) on <= 1;
        fls <= (($urandom % 3000) == 0); if (($urandom % 5000) == 0) fl <= $urandom % 8;
        if (($urandom % 40000) == 0) sel_a <= ~sel_a; if (($urandom % 7) == 0) asel <= $urandom; am <= $urandom; ao <= $urandom;
    end
    integer occ, occ1 = 0, occ2 = 0, occ3 = 0, omax, errs_ovf = 0;
    always @(posedge rclk) begin
        occ = (o.wp - o.rp) & 63;
        if (!(on && o.on2) || occ >= 60) occ = 0;                 // with the FIFO off the pointers are reset at different times
        omax = occ; if (occ1 > omax) omax = occ1; if (occ2 > omax) omax = occ2; if (occ3 > omax) omax = occ3;
        occ3 = occ2; occ2 = occ1; occ1 = occ;
        if (occ > 30) ovf = ovf + 1;
        cmp = cmp + 1;
        if ({d_n, hs_n, vs_n} !== {d_o, hs_o, vs_o} && omax > 30) errs_ovf = errs_ovf + 1;   // the writer caught up with the reader: both corrupt
        else if ({d_n, hs_n, vs_n} !== {d_o, hs_o, vs_o}) begin
            errs = errs + 1;
            if (errs <= 10) $display("[t = %0t] DIFFERENCE d %h/%h hs %b/%b vs %b/%b fill %0d on %b on1 %b on2 %b asel %b ne %b il %b", $time, d_n, d_o, hs_n, hs_o, vs_n, vs_o, occ, on, o.on1, o.on2, asel, o.ne, o.il);
        end
    end
    // F1.2-A: +CKSH — the PE0 clock of the new module is half a cycle earlier than the previous one (pulse from the falling to the rising edge, the previous — from the rising to the
    // falling edge): right after the falling edge the new ck = the previous one right after the next rising edge; after the rising edge the new ck = 0, after the falling edge the previous = 0.
    reg cksh = 0, ckn_neg = 0;
    initial cksh = $test$plusargs("CKSH");
    always @(negedge rclk) #1 begin
        if (!cksh && ck_n !== ck_o) begin errs = errs + 1; if (errs <= 10) $display("[t = %0t] DIFFERENCE ck", $time); end
        if (cksh) begin
            ckn_neg = ck_n;
            if (ck_o !== 1'b0) begin errs = errs + 1; if (errs <= 10) $display("[t = %0t] previous ck after the falling edge is not 0", $time); end
        end
    end
    always @(posedge rclk) #1 if (cksh) begin
        if (ck_n !== 1'b0) begin errs = errs + 1; if (errs <= 10) $display("[t = %0t] new ck after the rising edge is not 0", $time); end
        if (ck_o !== ckn_neg) begin errs = errs + 1; if (errs <= 10) $display("[t = %0t] DIFFERENCE ck (half-cycle shift)", $time); end
    end
    initial begin
        #1;
        for (i = 0; i < n_cyc; i = i + 1) @(posedge pclk);
        $display("rclk edges compared %0d, differences outside overflow %0d, edges with overflow %0d (differences in them %0d)", cmp, errs, ovf, errs_ovf);
        if (errs == 0) $display("RESULT: OK");
        else $display("RESULT: ERRORS %0d", errs);
        $finish;
    end
endmodule
