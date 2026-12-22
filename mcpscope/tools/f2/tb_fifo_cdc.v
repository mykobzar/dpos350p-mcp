// F2-R3: the crossing "FIFO output cell (PCLK) -> read stage 1 (m3s)" of mcb_fifo (FRM != 0) "as in the chip": two instances
// of one module with one input; in the checked one (fifo_cdc.v — a copy of mcb_fifo made by cdc_sim.sh) the path mem -> stage 1
// is delayed by +D ps (transport delay), the path wg -> wg1 by +DWG ps. Reference — the same module without delays. On every
// rclk edge d1, hs1, vs1 are compared. Clocks: pclk 8 ns (1000 MS/s), rclk = m3s 6 ns (FCLK/3) with phase +PH ps.
// Writing is done in lines (+LINE bytes in a row, one per pclk cycle, then a pause of +GAP cycles) — like the stream of one lane 0x0A01.
`timescale 1ps/1ps
module tb;
    integer ph = 0, line = 6136, gap = 40, n_cyc = 60000, errs = 0, cmp = 0, k = 0, lim = 0, nz = 0, seq = 0, ci; reg [7:0] dprev = 0, wcnt = 0;
    integer ecell [0:31]; integer ek [0:255]; integer ebit [0:7];
    initial begin for (ci = 0; ci < 32; ci = ci + 1) ecell[ci] = 0; for (ci = 0; ci < 256; ci = ci + 1) ek[ci] = 0; for (ci = 0; ci < 8; ci = ci + 1) ebit[ci] = 0; end
    reg pclk = 0, rclk = 0;
    reg on = 0, we = 0, fls = 0; reg [7:0] din = 0; reg [12:0] fl = 13'd0;
    wire ck_n, hs_n, vs_n, ck_o, hs_o, vs_o; wire [7:0] d_n, d_o;
    mcb_fifo #(.FRM(1)) o(.wclk(pclk), .on(on), .onq({8{on}}), .weq({9{we}}), .dinq({4{din}}), .rclk(rclk), .fl(fl), .fls(fls),
                          .sel_a(1'b1), .asel(1'b1), .alt_m(8'h11), .alt_o(8'h22), .ck(ck_o), .hs1(hs_o), .vs1(vs_o), .d1(d_o));
    mcb_fifo_cdc #(.FRM(1)) n(.wclk(pclk), .on(on), .onq({8{on}}), .weq({9{we}}), .dinq({4{din}}), .rclk(rclk), .fl(fl), .fls(fls),
                          .sel_a(1'b1), .asel(1'b1), .alt_m(8'h11), .alt_o(8'h22), .ck(ck_n), .hs1(hs_n), .vs1(vs_n), .d1(d_n));
    initial begin
        if (!$value$plusargs("PH=%d", ph)) ph = 0;
        if (!$value$plusargs("LINE=%d", line)) line = 6136;
        if (!$value$plusargs("GAP=%d", gap)) gap = 40;
        if (!$value$plusargs("N=%d", n_cyc)) n_cyc = 60000;
        if (!$value$plusargs("SEQ=%d", seq)) seq = 0;
    end
    always #4000 pclk = ~pclk;
    initial begin #(ph); forever #3000 rclk = ~rclk; end
    always @(posedge pclk) begin
        if (k == 40) on <= 1;
        if (k > 60) begin
            lim = (k - 61) % (line + gap);
            we <= lim < line; din <= seq ? wcnt : $urandom; if (lim < line) wcnt = wcnt + 1;
            fls <= lim == line;
        end
        k = k + 1;
    end
    always @(posedge rclk) if (o.on2) begin
        cmp = cmp + 1; if (d_o != dprev) nz = nz + 1; dprev = d_o;
        if ({d_n, hs_n, vs_n} !== {d_o, hs_o, vs_o}) begin
            errs = errs + 1;
            ecell[d_o % 32] = ecell[d_o % 32] + 1; ek[(d_o - d_n) & 255] = ek[(d_o - d_n) & 255] + 1;
            for (ci = 0; ci < 8; ci = ci + 1) if ((d_o ^ d_n) >> ci & 1) ebit[ci] = ebit[ci] + 1;
            if (errs <= 4) $display("[t = %0t] DIFF d %h/%h", $time, d_n, d_o);
        end
    end
    initial begin
        #1;
        while (k < n_cyc) @(posedge pclk);
        $display("PH %0d cmp %0d nz %0d err %0d", ph, cmp, nz, errs);   // ASCII: the output goes through xargs and sort
        if (seq && errs) begin
            $write("PH %0d cells:", ph); for (ci = 0; ci < 32; ci = ci + 1) if (ecell[ci]) $write(" %0d:%0d", ci, ecell[ci]); $write("\n");
            $write("PH %0d k:", ph); for (ci = 0; ci < 256; ci = ci + 1) if (ek[ci]) $write(" %0d:%0d", ci, ek[ci]); $write("\n");
            $write("PH %0d bits:", ph); for (ci = 0; ci < 8; ci = ci + 1) $write(" %0d:%0d", ci, ebit[ci]); $write("\n");
        end
        $finish;
    end
endmodule
