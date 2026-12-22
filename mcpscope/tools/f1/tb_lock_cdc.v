`timescale 1ps/1ps
// F1-S return 1 (F1 review S-1): transfer of the button lock 0x006C from the SCLK clock to the OSC clock (mcb_osc: t_lock_a — the toggle,
// v_lock_a — the value). Worst case of the paths: the value arrives in the OSC domain LATER than the toggle by d = 0…15 ns (less than the
// OSC cycle of 16 ns; paths between asynchronous groups are not time-constrained — review S-1), the event phase against the OSC clock — 0…15 ns with
// a 1 ns step; the value alternates 1/0/1/0… Requirement: after each event btn_off_dis = the written value.
// Result: the final verdict line (RESULT: PASS or RESULT: ERRORS n). On the previous mcb_osc (flag tlk[2]^tlk[1], value vlk[1]) — errors (the bench catches it).
module tb;
    reg oc = 0; always #8000 oc = ~oc;                // OSC 62.5 MHz
    reg tl = 0, vl = 0;
    wire [7:0] rq, sb, s40; wire [3:0] pn; wire hold, mok, oclk;
    mcb_osc #(.SIM_OSC(1)) u(.sim_oclk(oc), .pe0(1'b1), .pe1(1'b0), .pe2(1'b0), .pe3(1'b0), .pe_d(8'h00), .power_btn(1'b1),
        .pins(4'h0), .lock_a(1'b0), .ph_done_a(1'b0), .ph_g(4'h0), .out_en_a(1'b0), .t_off_a(1'b0), .t_lock_a(tl), .v_lock_a(vl),
        .t_lclr_a(1'b0), .oclk(oclk), .power_hold(hold), .rq(rq), .main_ok(mok), .st_btn(sb), .st40(s40), .ph_n(pn));
    integer d, ph, errs = 0, n = 0; reg want = 0;
    initial begin
        #1000000;
        for (d = 0; d <= 15; d = d + 1)
            for (ph = 0; ph <= 15; ph = ph + 1) begin
                @(posedge oc); #(ph * 1000);
                want = ~want;
                tl = ~tl;                             // the toggle arrives first
                #(d * 1000) vl = want;                // the value — d ns later
                #400000;
                n = n + 1;
                if (u.btn_off_dis !== want) begin errs = errs + 1;
                    if (errs <= 10) $display("LOCK: skew %0d ns, phase %0d ns: btn_off_dis = %b, written %b", d, ph, u.btn_off_dis, want); end
            end
        $display("events %0d, wrong %0d; hold %b", n, errs, hold);
        if (errs == 0) $display("RESULT: PASS"); else $display("RESULT: ERRORS %0d", errs);
        $finish;
    end
endmodule
