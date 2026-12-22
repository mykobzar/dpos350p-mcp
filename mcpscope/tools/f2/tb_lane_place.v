// P-6 Z2: lane positions in time at every duty cycle (bench for the fix "duty changes the fall, not the rise", P-5-Z4).
// Gowin primitive models (IDE/simlib/gw1n/prim_sim.v: OSER8, ODDRC, CLKDIV, DHCEN), run — like K1-G tb_order.v (ref/k1g/sim).
// The new mcb_rx/mcb_word (of this branch, PAT patterns from fast.v, +define PAT_V) and the previous one (mcb_rx_old/mcb_word_old — main before P-6 Z2,
// patterns PAT_OLD = 0xF2F9) in one bench, on the same clocks. For all 0x0101 (0…3) × 0x0102 (0…7):
//   M1 rise of each lane on scale A (as tb_order: A = edge after PCLK − 4, for ODDR + OA) = model: OSER8 — (b − r) mod 8
//      (b — rise bit of the pattern), ODDR — OA (+4 if p[0] = 1); does not depend on 0x0101;
//   M2 at 0x0102 = 0 — 8 lanes at 8 different positions 0…7 ("each lane at its own position"; previously at 4/4 lane 6 shared a position with another);
//   M3 the length of a lane "one" of OSER8 = 3 / 4 / 5 slots at 0x0101 = 2 / 0 (and 3) / 1 (the meaning of 0x0101 is the same), ODDR — 4;
//   M4 order 0x0108… = order of rises (positions by ascending A, ODDR earlier on a tie — as tb_order);
//   M5 at 0x0101 = 2 (reset value) the clock output (before IODELAY) of the new one = the previous one on every rising and falling FCLK edge, order 0x0108…
//      and the word w128 (raw input — shared, random) of the new one = the previous one on every SCLK cycle. At 0x0101 = 0, 1 differences of the clock
//      output are printed (expected: the rise of seven OSER8 lanes one slot later than in the previous one).
// Output: "RESULT: OK" or "RESULT: MISMATCH n". +define OLD_ONLY — checks M1…M4 on the previous one (mutant: must fail on M1/M2).
`timescale 1ps/1ps
`ifndef OA
`define OA 1
`endif
module tb_lane_place;
    GSR GSR(.GSRI(1'b1));
    integer T = 8000;
    reg fpll = 0; always #(T / 8) fpll = ~fpll;
    reg stop = 1, rst = 1;
    wire fclk, pclk, sclk;
    DHCEN fg(.CLKOUT(fclk), .CLKIN(fpll), .CE(stop));
    CLKDIV #(.DIV_MODE("4"), .GSREN("false")) d4(.CLKOUT(pclk), .HCLKIN(fclk), .RESETN(~rst), .CALIB(1'b0));
    CLKDIV #(.DIV_MODE("8"), .GSREN("false")) d8(.CLKOUT(sclk), .HCLKIN(fclk), .RESETN(~rst), .CALIB(1'b0));
    localparam [63:0] PAT = `PAT_V;
    localparam [63:0] PAT_OLD = {8'hC3, 8'h78, 8'h3C, 8'hF0, 8'h87, 8'h1E, 8'h78, 8'hE1};   // 0xF2F9 (fast.v before P-6 Z2)
`ifdef OLD_ONLY
    localparam [63:0] PM = PAT_OLD;     // model M1 — by the patterns of the checked one
`else
    localparam [63:0] PM = PAT;
`endif
    localparam [55:0] CDL = {7'd62, 7'd46, 7'd74, 7'd77, 7'd79, 7'd84, 7'd84, 7'd78};
    wire [7:0] ck, cko, rq, rqo, rqw, rqwo; wire [63:0] raw, rawo; wire a, b2, c, ao, bo, co; wire [1:0] du, duo; wire [2:0] ro, roo;
    wire [127:0] w128, w128o; wire [47:0] wcnt, wcnto; wire w8, w8o; wire [7:0] early, earlyo;
    reg wr = 0; reg [15:0] wa = 0, ra = 0; reg [7:0] wd = 0;
    reg [63:0] adc = 0; integer seed = 7;
    always @(posedge pclk) adc <= {$random(seed), $random(seed)};
    mcb_rx #(.CLK_PAT(PAT), .CLK_DLY(CDL), .CLK_ODDR(8'h40)) n(.fclk(fclk), .pclk(pclk), .sclk(sclk), .rst(rst), .h2(1'b0), .adc_clk(ck),
        .adc(adc), .raw(raw), .wr(wr), .wa(wa), .wd(wd), .ra(ra), .rq(rq), .pk_dyn(a), .pk_dir(b2), .pk_val(c), .duty_o(du), .rot_o(ro));
    mcb_word #(.CLK_PAT(PAT), .CLK_ODDR(8'h40), .ODDR_A(`OA)) w(.pclk(pclk), .sclk(sclk), .r0(raw), .duty(du), .rot(ro), .w128(w128),
        .wcnt(wcnt), .w8(w8), .early(early), .wr(wr), .wa(wa), .wd(wd), .ra(ra), .rq(rqw));
    mcb_rx_old #(.CLK_PAT(PAT_OLD), .CLK_DLY(CDL), .CLK_ODDR(8'h40)) o(.fclk(fclk), .pclk(pclk), .sclk(sclk), .rst(rst), .h2(1'b0), .adc_clk(cko),
        .adc(adc), .raw(rawo), .wr(wr), .wa(wa), .wd(wd), .ra(ra), .rq(rqo), .pk_dyn(ao), .pk_dir(bo), .pk_val(co), .duty_o(duo), .rot_o(roo));
    mcb_word_old #(.CLK_PAT(PAT_OLD), .CLK_ODDR(8'h40), .ODDR_A(`OA)) wo(.pclk(pclk), .sclk(sclk), .r0(raw), .duty(duo), .rot(roo), .w128(w128o),
        .wcnt(wcnto), .w8(w8o), .early(earlyo), .wr(wr), .wa(wa), .wd(wd), .ra(ra), .rq(rqwo));
    // the checked one (new or, with OLD_ONLY, previous) — its clock outputs and the 0x0108… readout
    wire [7:0] q8;
    genvar g;
    generate for (g = 0; g < 8; g = g + 1) begin : m
`ifdef OLD_ONLY
        assign q8[g] = o.ck[g].q;
`else
        assign q8[g] = n.ck[g].q;
`endif
    end endgenerate
    time tp = 0, tr [0:7]; real e [0:7], hi [0:7];
    always @(posedge pclk) tp = $time;
    generate for (g = 0; g < 8; g = g + 1) begin : me
        always @(posedge q8[g]) begin e[g] = ($time - tp) * 8.0 / T; tr[g] = $time; end
        always @(negedge q8[g]) hi[g] = ($time - tr[g]) * 8.0 / T;
    end endgenerate
    // M5: clock output of the new one = the previous one on every rising and falling FCLK edge; w128 — on every SCLK (counted only when cmp = 1)
    reg cmp = 0; integer dck = 0, dw = 0;
    wire [7:0] qn, qo;
    generate for (g = 0; g < 8; g = g + 1) begin : mq
        assign qn[g] = n.ck[g].q; assign qo[g] = o.ck[g].q;
    end endgenerate
    always @(fpll) if (cmp && qn !== qo) dck = dck + 1;
    always @(posedge sclk) if (cmp && w128 !== w128o) dw = dw + 1;
    task wreg(input [15:0] ad, input [7:0] v); begin
        @(posedge sclk); wa <= ad; wd <= v; @(posedge sclk); @(posedge sclk); wr <= 1; @(posedge sclk); wr <= 0;
        repeat (4) @(posedge sclk);
    end endtask
    reg [7:0] rd8, rd8o;
    task rreg(input [15:0] ad); begin @(posedge sclk); ra <= ad; repeat (3) @(posedge sclk); rd8 = rqw; rd8o = rqwo; end endtask
    function integer rise_bit(input [7:0] p);
        integer i; begin rise_bit = -1; for (i = 0; i < 8; i = i + 1) if (p[i] && !p[(i + 7) % 8]) rise_bit = i; end
    endfunction
    integer i, j, du_i, ro_i, bad = 0, rk, ms, hexp, diffs_other;
    real A [0:7]; integer Ai [0:7], key [0:7], exp_ [0:7], got [0:7], seen [0:7];
    initial begin
        if (!$value$plusargs("T=%d", T)) T = 8000;
        stop = 1; #(T * 3); rst = 1; #(T * 4); rst = 0; #(T * 2); stop = 0; #(T * 20);
        // after load (0x0101 = 2, 0x0102 = 0 — reset): order of the new one = the previous one
        for (i = 0; i < 8; i = i + 1) begin rreg(16'h0108 + i); if (rd8 !== rd8o) begin bad = bad + 1; $display("M5 after load: position %0d — %0d, previous %0d", i, rd8, rd8o); end end
        for (du_i = 0; du_i < 4; du_i = du_i + 1) for (ro_i = 0; ro_i < 8; ro_i = ro_i + 1) begin
            wreg(16'h0101, du_i); wreg(16'h0102, ro_i);
            #(T * 6);
            dck = 0; dw = 0; cmp = 1; #(T * 24); cmp = 0;
            hexp = du_i == 2 ? 3 : du_i == 1 ? 5 : 4;
            for (i = 0; i < 8; i = i + 1) seen[i] = 0;
            for (i = 0; i < 8; i = i + 1) begin
                A[i] = e[i] - 4.0 + ((i == 6) ? `OA : 0);
                while (A[i] < -0.5) A[i] = A[i] + 8.0; while (A[i] >= 7.5) A[i] = A[i] - 8.0;
                Ai[i] = $rtoi(A[i] + 8.5) - 8;
                ms = (i == 6) ? ((`OA + (PM[8*i] ? 4 : 0)) % 8) : ((rise_bit(PM[8*i +: 8]) - ro_i + 8) % 8);
                if (Ai[i] != ms || (A[i] - Ai[i]) > 0.01 || (Ai[i] - A[i]) > 0.01) begin
                    bad = bad + 1; $display("M1 0x0101=%0d 0x0102=%0d: lane %0d rise A = %0.2f, model %0d", du_i, ro_i, i, A[i], ms);
                end
                if ((i == 6 ? 4 : hexp) != $rtoi(hi[i] + 0.5) || hi[i] - $rtoi(hi[i] + 0.5) > 0.01 || $rtoi(hi[i] + 0.5) - hi[i] > 0.01) begin
                    bad = bad + 1; $display("M3 0x0101=%0d 0x0102=%0d: lane %0d one %0.2f slots, expected %0d", du_i, ro_i, i, hi[i], i == 6 ? 4 : hexp);
                end
                key[i] = 2 * Ai[i] + ((i == 6) ? 0 : 1);
                seen[Ai[i]] = seen[Ai[i]] + 1;
            end
            if (ro_i == 0) for (i = 0; i < 8; i = i + 1) if (seen[i] != 1) begin
                bad = bad + 1; $display("M2 0x0101=%0d 0x0102=0: at position %0d lanes %0d (one needed)", du_i, i, seen[i]);
            end
            for (i = 0; i < 8; i = i + 1) begin
                rk = 0;
                for (j = 0; j < 8; j = j + 1) if (key[j] < key[i] || (key[j] == key[i] && j < i)) rk = rk + 1;
                exp_[rk] = i;
            end
            $write("0x0101=%0d 0x0102=%0d | A of lanes 0…7:", du_i, ro_i);
            for (i = 0; i < 8; i = i + 1) $write(" %0.2f", A[i]);
            $write(" | one:");
            for (i = 0; i < 8; i = i + 1) $write(" %0.1f", hi[i]);
            $write(" | 0x0108…:");
            diffs_other = 0;
            for (i = 0; i < 8; i = i + 1) begin
                rreg(16'h0108 + i);
`ifdef OLD_ONLY
                got[i] = rd8o;
`else
                got[i] = rd8;
`endif
                $write(" %0d", got[i]);
                if (got[i] != exp_[i]) begin bad = bad + 1; $write("(M4: by edges %0d)", exp_[i]); end
                if (rd8 !== rd8o) diffs_other = diffs_other + 1;
            end
            $write(" | vs previous: clocks %0d, w128 %0d, positions 0x0108 %0d", dck, dw, diffs_other);
            if (du_i == 2 && (dck != 0 || dw != 0 || diffs_other != 0)) begin bad = bad + 1; $write(" (M5: at 3/5 must match)"); end
            $display("");
        end
        if (bad == 0) $display("RESULT: OK — 32 combinations 0x0101 × 0x0102, M1…M5");
        else $display("RESULT: MISMATCH %0d", bad);
        $finish;
    end
endmodule
