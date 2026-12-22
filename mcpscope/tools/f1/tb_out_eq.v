// K1-A (No. 305): cycle-by-cycle equivalence of mcb_out — the new module against the previous one (commit $OLD, names mcb_out_old/mcb_fifo_old,
// out_eq.sh). The same input into both; on each rising and falling edge of m3s and on each rising edge of PCLK/SCLK all outputs are compared:
// pe_q, hs_q, vs_q, the PE0 clock (ck before IODELAY and pe0_o after the IODELAY model), rq, out_en.
// Clocks: +ASYNC=0 — as in the FPGA design (FCLK 2 ns: PCLK 8, SCLK 16 with a common rising edge, m3s 6 ns from the same FCLK); +ASYNC=1 — m3s with
// period and phase from +SEED (5…8 ns). Input: lanes r0 and the private-part frame (frm_*) — random on every PCLK cycle; PE1 — long
// enables of 4…80 us and pauses; register writes 0x0A00…0x0A31 — random (stream, counter, private-part frame, lane, lines
// 0…4, header, 0x55, pause 0…63 and 0), read — every SCLK cycle; sel_a (OSC) and the number of starts ph_g — occasionally; wcnt — like
// mcb_word (0 from the start, +1 on each SCLK rising edge). Parameter FRM — define FRM (0 or 1).
// Result: "RESULT: OK" if there are no differences; the number of frames (vs_q falling edges) and bytes with PE0 that passed is printed — coverage.
`timescale 1ps/1ps
`ifndef FRM
`define FRM 0
`endif
module tb;
    integer seed = 1, n_us = 3000, errs = 0, cmp = 0, nfr = 0, nby = 0, async = 0, mper = 6000, mph = 0, i;
    reg fclk = 0, pclk = 0, sclk = 0, m3s = 0;
    reg [1:0] c4 = 0; reg [2:0] c8 = 0; reg [1:0] c3 = 0;
    reg [63:0] r0 = 0; reg [47:0] wcnt = 0;
    reg frm_we = 0, frm_end = 1; reg [7:0] frm_din = 0;
    reg pe1 = 0, wr = 0, rd_cap = 0, sel_a = 1; reg [15:0] wa = 0, ra = 0; reg [7:0] wd = 0, bus_rd = 0, osc_rq = 0;
    reg [3:0] ph_g = 0; reg pk_dyn = 0, pk_dir = 0, pk_val = 0;
    wire [7:0] rq_n, rq_o, pq_n, pq_o; wire hs_n, hs_o, vs_n, vs_o, p0_n, p0_o, oe_n, oe_o;
    mcb_out #(.FRM(`FRM)) n(.pclk(pclk), .sclk(sclk), .m3s(m3s), .r0(r0), .wcnt(wcnt), .frm_we(frm_we), .frm_din(frm_din),
        .frm_end(frm_end), .pe1(pe1), .wr(wr), .wa(wa), .wd(wd), .ra(ra), .rd_cap(rd_cap), .rq(rq_n), .bus_rd(bus_rd), .osc_rq(osc_rq),
        .sel_a(sel_a), .ph_g(ph_g), .pk_dyn(pk_dyn), .pk_dir(pk_dir), .pk_val(pk_val), .pe_q(pq_n), .hs_q(hs_n), .vs_q(vs_n),
        .pe0_o(p0_n), .out_en(oe_n));
    mcb_out_old #(.FRM(`FRM)) o(.pclk(pclk), .sclk(sclk), .m3s(m3s), .r0(r0), .wcnt(wcnt), .frm_we(frm_we), .frm_din(frm_din),
        .frm_end(frm_end), .pe1(pe1), .wr(wr), .wa(wa), .wd(wd), .ra(ra), .rd_cap(rd_cap), .rq(rq_o), .bus_rd(bus_rd), .osc_rq(osc_rq),
        .sel_a(sel_a), .ph_g(ph_g), .pk_dyn(pk_dyn), .pk_dir(pk_dir), .pk_val(pk_val), .pe_q(pq_o), .hs_q(hs_o), .vs_q(vs_o),
        .pe0_o(p0_o), .out_en(oe_o));
    initial begin
        if (!$value$plusargs("SEED=%d", seed)) seed = 1;
        if (!$value$plusargs("US=%d", n_us)) n_us = 3000;
        if (!$value$plusargs("ASYNC=%d", async)) async = 0;
        i = seed; i = $urandom(i);
        mper = async ? 5000 + 2 * ($urandom % 1500) : 6000; mph = $urandom % mper;
        $display("SEED %0d FRM %0d ASYNC %0d m3s %0d ps", seed, `FRM, async, mper);
    end
    // clocks from FCLK: PCLK = FCLK/4, SCLK = FCLK/8 (common rising edge), m3s = FCLK/3 (ASYNC = 0)
    always #1000 fclk = ~fclk;
    always @(posedge fclk) begin
        c4 <= c4 + 1; c8 <= c8 + 1; c3 <= (c3 == 2) ? 0 : c3 + 1;
        if (c4 == 1) pclk <= 1; if (c4 == 3) pclk <= 0;
        if (c8 == 1) sclk <= 1; if (c8 == 5) sclk <= 0;      // SCLK rising edge — on every second PCLK rising edge (like CLKDIV in the FPGA design)
    end
    // m3s: FCLK/3 (duty cycle 1/3 — like DCS from CLKOUTD3, does not matter for the logic: both modules on the same clock) or its own
    always @(posedge fclk) if (!async) begin if (c3 == 0) m3s <= 1; if (c3 == 1) m3s <= 0; end
    initial begin #(mph); forever begin #(mper / 2); if (async) m3s = ~m3s; end end
    // ---- input
    integer on_left = 2000, pk_cnt = 0, fgap = 0;
    // F2-T4 (F2-T3 review): with an even SEED the bytes of the private-part frame come in bursts with pauses of 1…600 cycles — the read FIFO is often almost
    // empty, including in a line pause (il = 0 with ne = 1, one byte in the FIFO at the exit from the pause); with an odd one — as before.
    always @(posedge pclk) begin
        r0 <= {$urandom, $urandom};
        if (fgap > 0) begin frm_we <= 0; fgap = fgap - 1; end
        else begin frm_we <= ($urandom % 4) != 0; if (seed % 2 == 0 && ($urandom % 100) == 0) fgap = 1 + $urandom % 600; end frm_din <= $urandom; if (($urandom % 500) == 0) frm_end <= ~frm_end;
        if (on_left > 0) on_left = on_left - 1;
        else begin pe1 <= ~pe1; on_left = pe1 ? 50 + $urandom % 3000 : 500 + $urandom % 10000; end
        if (($urandom % 3000) == 0) ph_g <= ph_g ^ (4'd1 << ($urandom % 4));
        if (($urandom % 60000) == 0) sel_a <= ~sel_a; else if (!sel_a && ($urandom % 2000) == 0) sel_a <= 1;
        pk_cnt = pk_cnt + 1; if (pk_cnt % 1000 == 0) begin pk_dyn <= $urandom; pk_dir <= $urandom; pk_val <= $urandom; end
    end
    reg [7:0] rv; integer wgap = 0;
    always @(posedge sclk) begin
        wcnt <= wcnt + 1'b1;
        bus_rd <= $urandom; osc_rq <= $urandom; rd_cap <= $urandom;
        case ($urandom % 12)
            0, 1, 2, 3: ra <= 16'h0A32; 4: ra <= 16'h0A33; 5: ra <= 16'h0A00 + ($urandom % 4); 6: ra <= 16'h0A07;
            7: ra <= 16'h0A30 + ($urandom % 2); default: ra <= $urandom;
        endcase
        // write — like mcb_bus: wa/wd 2 SCLK cycles before the wr pulse (1 cycle), the next write not earlier than 4 cycles later
        // (strobe not shorter than 2 + 2 SCLK cycles, per the S1 spec)
        wr <= (wgap == 3); if (wgap > 0) wgap = wgap - 1;
        if (wgap == 0 && ($urandom % 1500) == 0) begin
            wgap = 4; rv = $urandom;
            case ($urandom % 10)
                8: begin wa <= 16'h0A00; wd <= {6'd1, rv[1] & rv[5], 1'b1}; end   // output of the private-part frame
                0, 1: begin wa <= 16'h0A00; wd <= {4'd0, rv[3:2] == 2'd3 ? 2'd0 : rv[3:2], rv[1] & rv[5], rv[0] | rv[4] | rv[6]}; end
                2: begin wa <= 16'h0A01; wd <= rv; end
                3: begin wa <= 16'h0A02; wd <= rv % 5; end
                4: begin wa <= 16'h0A03; wd <= (rv[7:4] == 0) ? rv : 8'h00; end
                5: begin wa <= 16'h0A07; wd <= (rv[7:6] != 0) ? (rv | 8'h01) : rv; end   // header enabled more often
                6: begin wa <= 16'h0A30; wd <= (rv[7:5] == 0) ? 8'h00 : rv % 64; end
                7: begin wa <= 16'h0A31; wd <= (rv[7:2] == 0) ? rv : 8'h00; end
                default: begin wa <= 16'h0A00 + ($urandom % 64); wd <= rv; end   // 9 — any address 0x0A00…0x0A3F
            endcase
        end
    end
    // ---- comparison
    task chk(input [255:0] what);
        begin
            cmp = cmp + 1;
            if ({pq_n, hs_n, vs_n, n.ck, p0_n} !== {pq_o, hs_o, vs_o, o.ck, p0_o}) begin
                errs = errs + 1;
                if (errs <= 12) $display("[t = %0t] DIFFERENCE (%0s) pe_q %h/%h hs %b/%b vs %b/%b ck %b/%b pe0 %b/%b", $time, what,
                    pq_n, pq_o, hs_n, hs_o, vs_n, vs_o, n.ck, o.ck, p0_n, p0_o);
            end
        end
    endtask
    always @(posedge m3s) #1 chk("m3s rise");
    always @(negedge m3s) #1 chk("m3s fall");
    always @(posedge pclk) #1 chk("pclk");
    always @(posedge sclk) #1 begin
        if ({rq_n, oe_n} !== {rq_o, oe_o}) begin
            errs = errs + 1; if (errs <= 12) $display("[t = %0t] DIFFERENCE rq %h/%h out_en %b/%b", $time, rq_n, rq_o, oe_n, oe_o);
        end
    end
    always @(negedge vs_o) nfr = nfr + 1;
    integer nhd = 0, nfrm = 0, nsx = 0;                     // coverage: headers, private-part frame bytes, frames with counter/0x55
    always @(posedge o.ldh) nhd = nhd + 1;
    integer nsf = 0;
    always @(posedge pclk) begin if (o.sf && o.fw_r) nfrm = nfrm + 1; if (o.sf && o.st_p) nsf = nsf + 1; end
    always @(posedge o.start) if (o.st_cnt || o.x55) nsx = nsx + 1;
    always @(posedge m3s) if (o.ff.v1) nby = nby + 1;
    initial begin
        #1;
        for (i = 0; i < n_us; i = i + 1) #1000000;
        $display("compared %0d times; frames (vs falling edges) %0d, bytes with PE0 %0d, frames by the previous 0x0A32 count %0d; headers %0d, private-part frame bytes %0d, starts with counter or 0x55 %0d, cycles of \"private-part frame, PE1\" %0d; differences %0d",
                 cmp, nfr, nby, o.fc, nhd, nfrm, nsx, nsf, errs);
        if (errs == 0 && (nby == 0 || nhd == 0 || (`FRM != 0 && nfrm == 0))) $display("RESULT: LOW COVERAGE (bytes %0d, headers %0d, private-part frame %0d)", nby, nhd, nfrm);
        else if (errs == 0) $display("RESULT: OK");
        else $display("RESULT: ERRORS %0d", errs);
        $finish;
    end
endmodule
