// F1.4-A (addition after the F1.3-2 analysis, No. 248): direction of the step of the lane DATA delay lines (0x0103) and of the ADC CLOCK
// (0x0104, bit 3 = 0) and the limits of the counters 0x0110+L / 0x0118+L against the line. mcb_rx (RTL) + IODELAY from models_f1.v (UG289E table
// 4-49: SETN = 0 — more, 1 — less; limits 0/127; F1.2-B). For each of the 8 lanes and each line kind: 140 "later" steps
// (bit 7 = 1), 140 "earlier", 140 "later", 30 "earlier"; after each step the counter is compared with the line delay (for data —
// with all 8 bits of the lane). "RESULT: OK" — 0 mismatches, bit 7 = 1 increased the delay, both limits were reached,
// end = start + 140 − 140 + 140 − 30 with the limits (data 0 → 97; clock CLK_DLY → 97).
// In the output lines the line kind is in Latin letters: dat — data (0x0103), clk — ADC clock (0x0104, bit 3 = 0).
`timescale 1ps/1ps
module tb_lane_dir;
    reg sclk = 0, pclk = 0, fclk = 0;
    always #8000 sclk = ~sclk;
    always #4000 pclk = ~pclk;
    always #1000 fclk = ~fclk;
    reg wr = 0; reg [15:0] wa = 0, ra = 0; reg [7:0] wd = 0; wire [7:0] rq;
    wire pk_dyn, pk_dir, pk_val; wire [7:0] adc_clk; wire [63:0] raw;
    // F1.4-B: values after load — as in the build (osnova.v: DAT_DLY, CLK_DLY; lane_dir.sh writes them to ldir_par.vh); without the file — the mcb_rx defaults
`ifdef LD_DAT
    localparam [55:0] DAT0 = `LD_DAT, CLK0 = `LD_CLK;
    mcb_rx #(.DAT_DLY(DAT0), .CLK_DLY(CLK0)) rx(.fclk(fclk), .pclk(pclk), .sclk(sclk), .rst(1'b0), .adc_clk(adc_clk), .adc(64'd0), .raw(raw),
        .wr(wr), .wa(wa), .wd(wd), .ra(ra), .rq(rq), .pk_dyn(pk_dyn), .pk_dir(pk_dir), .pk_val(pk_val));
`else
    localparam [55:0] DAT0 = {8{7'd0}}, CLK0 = {7'd62, 7'd72, 7'd74, 7'd77, 7'd79, 7'd84, 7'd84, 7'd78};
    mcb_rx rx(.fclk(fclk), .pclk(pclk), .sclk(sclk), .rst(1'b0), .adc_clk(adc_clk), .adc(64'd0), .raw(raw),
        .wr(wr), .wa(wa), .wd(wd), .ra(ra), .rq(rq), .pk_dyn(pk_dyn), .pk_dir(pk_dir), .pk_val(pk_val));
`endif
    // line delay: data of lane L — 8 bits (must match), clock of lane L
    wire [6:0] dd [0:63]; wire [6:0] cd [0:7];
    genvar g;
    generate for (g = 0; g < 64; g = g + 1) begin : gd assign dd[g] = rx.rx[g].d.dly; end
             for (g = 0; g < 8; g = g + 1) begin : gc assign cd[g] = rx.ck[g].d.dly; end endgenerate
    integer err = 0, errk, n, L, kind, k, hi, lo, up_ok, prev, cur, nbad = 0;
    function integer line(input integer kd, input integer l); line = kd ? cd[l] : dd[8*l]; endfunction
    task step(input integer kd, input integer l, input later);
        begin
            @(posedge sclk); #1 wr = 1; wa = kd ? 16'h0104 : 16'h0103; wd = {later, 4'b0000, l[2:0]};
            @(posedge sclk); #1 wr = 0;
            repeat (14) @(posedge sclk);
            #1 ra = (kd ? 16'h0118 : 16'h0110) + l; @(posedge sclk); @(posedge sclk); #1;
            cur = line(kd, l);
            if (rq[6:0] !== cur[6:0]) begin errk = errk + 1;
                if (errk < 4) $display("MISMATCH %0s lane %0d: counter %0d, line %0d (bit 7 = %0d)", kd ? "clk" : "dat", l, rq[6:0], cur, later); end
            if (!kd) for (k = 1; k < 8; k = k + 1) if (dd[8*l+k] !== dd[8*l]) begin errk = errk + 1;
                if (errk < 4) $display("data lane %0d: bit %0d line %0d against %0d", l, k, dd[8*l+k], dd[8*l]); end
            if (cur == 127) hi = 1;
            if (cur == 0) lo = 1;
        end
    endtask
    initial begin
        repeat (8) @(posedge sclk);
        for (kind = 0; kind < 2; kind = kind + 1) for (L = 0; L < 8; L = L + 1) begin
            errk = 0; hi = 0; lo = 0; up_ok = 1;
            #1 ra = (kind ? 16'h0118 : 16'h0110) + L; @(posedge sclk); @(posedge sclk); #1;
            if (rq[6:0] !== line(kind, L)) begin errk = errk + 1; $display("%0s lane %0d: after load counter %0d, line %0d", kind ? "clk" : "dat", L, rq[6:0], line(kind, L)); end
            // F1.4-B: the line after load — the build value (DAT_DLY / CLK_DLY of lane L), the counter shows the same
            if (line(kind, L) != (kind ? CLK0[7*L +: 7] : DAT0[7*L +: 7])) begin errk = errk + 1; $display("%0s lane %0d: after load line %0d, in the build %0d", kind ? "clk" : "dat", L, line(kind, L), kind ? CLK0[7*L +: 7] : DAT0[7*L +: 7]); end
            else $display("%0s lane %0d: after load line %0d = the build value", kind ? "clk" : "dat", L, line(kind, L));
            prev = line(kind, L);
            step(kind, L, 1);
            if (line(kind, L) != (prev == 127 ? 127 : prev + 1)) begin up_ok = 0; $display("%0s lane %0d: bit 7 = 1 did not increase the delay: %0d -> %0d", kind ? "clk" : "dat", L, prev, line(kind, L)); end
            for (n = 1; n < 140; n = n + 1) step(kind, L, 1);
            for (n = 0; n < 140; n = n + 1) step(kind, L, 0);
            for (n = 0; n < 140; n = n + 1) step(kind, L, 1);
            for (n = 0; n < 30; n = n + 1) step(kind, L, 0);
            if (errk || !up_ok || !hi || !lo || line(kind, L) != 97) begin nbad = nbad + 1;
                $display("%0s lane %0d: ERRORS (mismatches %0d, \"later\" increases %0d, limits %0d/%0d, line end %0d, counter %0d)",
                         kind ? "clk" : "dat", L, errk, up_ok, hi, lo, line(kind, L), rq[6:0]); end
            else $display("%0s lane %0d: correct (450 steps, limits 127 and 0, end 97)", kind ? "clk" : "dat", L);
            err = err + errk;
        end
        if (nbad == 0) $display("RESULT: OK"); else $display("RESULT: ERRORS (lines with errors %0d of 16)", nbad);
        $finish;
    end
endmodule
