// fnirsi-fm R3-a: rad_ddc testbench against the model vectors (common/model/vectors, reference ddc.run_R) bit for bit.
// Set configuration — cfg.vh (cfg2vh.py) from the -I directory; files via plus-arguments +in= +stage= +out=.
// Two passes of one set: pass 1, pause (i_en = 0, garbage on the input), pass 2 with a new start — the start must clear all
// state (CIC1, CIC2, R2 counter, phase), otherwise pass 2 diverges. Compared: CIC1 output (y1), after rounding (v) —
// on every word, and the output (oI, oQ) — on every sample; the count of each kind must match the set exactly.
// Result — a final line reporting "correct" or "errors", and the first mismatch.
`timescale 1ns/1ps
module tb;
`include "cfg.vh"
    localparam integer GAP = 64;
    reg clk = 0;
    always #8 clk = ~clk;                                     // 62.5 MHz (irrelevant for simulation)

    reg [127:0] win [0:NW-1];
    integer ey1i [0:NW-1], ey1q [0:NW-1], evi [0:NW-1], evq [0:NW-1];
    integer eoi [0:NO-1], eoq [0:NO-1];
    reg [8*512:1] fin, fst, fout, line;
    integer fd, r, n, t, a, b, c2, d;

    reg [127:0] w128 = 0; reg en = 0, st = 0, sclr = 0;
    wire signed [15:0] oi, oq; wire ov; wire [1:0] osat, ohold;
    wire [23:0] y1i, y1q; wire y1v; wire [13:0] vi, vq; wire vv;
    rad_ddc #(.P(P), .GAIN(GAIN)) dut (.clk(clk), .w128(w128), .i_en(en), .i_start(st), .i_ftw(FTW), .i_phi0(PHI0), .i_k(KV), .i_dg(DG),
        .i_r2(R2[6:0]), .i_s(S[5:0]), .i_sat_clr(sclr), .o_i(oi), .o_q(oq), .o_valid(ov), .o_sat(osat), .o_sat_hold(ohold),
        .d_y1i(y1i), .d_y1q(y1q), .d_y1v(y1v), .d_vi(vi), .d_vq(vq), .d_vv(vv));

    integer err = 0, ny = 0, nv = 0, no = 0, nsat = 0, cyc = 0, c_start = 0, lat_y = -1, lat_v = -1, lat_o = -1;
    integer pass, i;
    task bad(input integer what, input integer pas, input integer idx, input integer got1, input integer got2, input integer exp1, input integer exp2);
        begin
            if (err < 5) case (what)
                0: $display("MISMATCH y1 (CIC1) # %0d (pass %0d): design %0d %0d, reference %0d %0d", idx, pas, got1, got2, exp1, exp2);
                1: $display("MISMATCH v (S5) # %0d (pass %0d): design %0d %0d, reference %0d %0d", idx, pas, got1, got2, exp1, exp2);
                2: $display("MISMATCH output # %0d (pass %0d): design %0d %0d, reference %0d %0d", idx, pas, got1, got2, exp1, exp2);
                default: $display("EXTRA output # %0d: %0d %0d", idx, got1, got2);
            endcase
            err = err + 1;
        end
    endtask

    initial begin
        if (!$value$plusargs("in=%s", fin) || !$value$plusargs("stage=%s", fst) || !$value$plusargs("out=%s", fout)) begin
            $display("required: +in= +stage= +out="); $finish;
        end
        $readmemh(fin, win);
        fd = $fopen(fst, "r"); r = $fgets(line, fd);
        for (i = 0; i < NW; i = i + 1) begin
            r = $fscanf(fd, "%d %d %d %d %d\n", t, a, b, c2, d);
            if (r != 5 || t != i) begin $display("bad stage, line %0d", i); $finish; end
            ey1i[i] = a; ey1q[i] = b; evi[i] = c2; evq[i] = d;
        end
        $fclose(fd);
        fd = $fopen(fout, "r"); r = $fgets(line, fd);
        for (i = 0; i < NO; i = i + 1) begin
            r = $fscanf(fd, "%d %d %d %d\n", n, t, a, b);
            if (r != 4 || n != i || t != R2 * i + R2 - 1) begin $display("bad out, line %0d", i); $finish; end
            eoi[i] = a; eoq[i] = b;
        end
        $fclose(fd);
    end

    // compare on the falling edge (design outputs are already registered); the next input is applied there too
    always @(negedge clk) begin
        if (y1v) begin
            if (lat_y < 0) lat_y = cyc - c_start;
            if ($signed(y1i) != ey1i[ny % NW] || $signed(y1q) != ey1q[ny % NW])
                bad(0, ny / NW + 1, ny % NW, $signed(y1i), $signed(y1q), ey1i[ny % NW], ey1q[ny % NW]);
            ny = ny + 1;
        end
        if (vv) begin
            if (lat_v < 0) lat_v = cyc - c_start;
            if ($signed(vi) != evi[nv % NW] || $signed(vq) != evq[nv % NW])
                bad(1, nv / NW + 1, nv % NW, $signed(vi), $signed(vq), evi[nv % NW], evq[nv % NW]);
            nv = nv + 1;
        end
        if (ov) begin
            if (lat_o < 0) lat_o = cyc - c_start;
            if (no >= 2 * NO) bad(3, 0, no, oi, oq, 0, 0);
            else if (oi != eoi[no % NO] || oq != eoq[no % NO]) bad(2, no / NO + 1, no % NO, oi, oq, eoi[no % NO], eoq[no % NO]);
            if (osat != 2'b00) nsat = nsat + 1;
            no = no + 1;
        end
    end
    always @(posedge clk) cyc <= cyc + 1;

    initial begin
        #1;
        repeat (4) @(negedge clk);
        for (pass = 0; pass < 2; pass = pass + 1) begin
            for (i = 0; i < NW; i = i + 1) begin
                @(negedge clk);
                w128 = win[i]; en = 1; st = (i == 0);
                if (i == 0 && pass == 0) c_start = cyc;      // word 0 is taken by rising edge number cyc + 1
            end
            for (i = 0; i < GAP; i = i + 1) begin
                @(negedge clk);
                en = 0; st = 0; w128 = {$random, $random, $random, $random};
            end
        end
        repeat (GAP) @(negedge clk);
        if (ny != 2 * NW || nv != 2 * NW || no != 2 * NO) begin
            $display("COUNT: y1 %0d, v %0d, outputs %0d; expected %0d, %0d, %0d", ny, nv, no, 2 * NW, 2 * NW, 2 * NO);
            err = err + 1;
        end
        $display("words %0d x2, outputs %0d x2; latency (edges from word to value): y1 %0d, v %0d, sample output t=R2-1: %0d (from t=0: %0d)",
                 NW, NO, lat_y, lat_v, lat_o - (R2 - 1), lat_o);
        $display("saturated samples: %0d, sticky flag {Q,I} = %b", nsat, ohold);
        if (err == 0) $display("RESULT: PASS"); else $display("RESULT: ERRORS (%0d)", err);
        $finish;
    end
endmodule
