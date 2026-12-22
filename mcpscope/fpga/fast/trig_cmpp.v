// mcpscope K2 (FAST), F2-T (Ch-019): comparator with hysteresis with per-position thresholds — trig_cmp.v (a copy of
// patch/fpga/scope9/blk/trig_cmp.v, F2-A) with one change in cycle 1: instead of the common level lvl and lo = max(lvl − hyst, 0) —
// thresholds of position j mod 8 from registers 0x0460… (fst_trig; 9 bits, 256 — "never"): "above" when x ≥ thi, "below" when x < tlo.
// Thresholds thi = lvl, tlo = lo at all positions give the old comparator; thresholds from the lane correction give the same as the
// old comparator on corrected samples (the correction is monotonic). Cycles 2–4 and clr are unchanged.
// trig_cmp — comparator with hysteresis (Schmitt trigger) on N samples per cycle.
// State of sample n: 1 if x(n) >= lvl; 0 if x(n) < lo = max(lvl - hyst, 0); otherwise as for n-1. Before the first one — 0.
// rise/fall — a state change at the sample. Sample 0 of a word is the earliest. w8: only samples 0..N/2-1 are used (2 channels).
// clr: treat the "before the word" state as 0 (frame start for measurements). Latency: x on cycle k → st/rise/fall on k+4.
// The "last deciding sample" chain is split: groups of 4 (cycle 2), carry between groups (cycle 3, the only loop).
module trig_cmpp #(parameter N = 16) (
    input              clk,
    input              w8,
    input              clr,          // together with x: the state before this word = 0
    input  [8*N-1:0]   x,
    input  [143:0]     th,           // 0x0460…: [9p +: 9] — thi of position p, [9(p + 8) +: 9] — tlo of position p
    output reg [N-1:0] st = 0, rise = 0, fall = 0
);
    localparam G = N / 4;

    // cycle 1: deciding samples
    reg [N-1:0] s1 = 0, c1 = 0; reg clr1 = 0;
    integer j, g, k;
    always @(posedge clk) begin
        for (j = 0; j < N; j = j + 1) begin
            s1[j] <= ~(w8 && j >= N/2) && !th[9*(j%8) + 8] && (x[8*j +: 8] >= th[9*(j%8) +: 8]);
            c1[j] <= ~(w8 && j >= N/2) && (th[9*(j%8+8) + 8] || (x[8*j +: 8] < th[9*(j%8+8) +: 8]));
        end
        clr1 <= clr;
    end

    // cycle 2: within a group — whether there was a deciding sample up to and including j, and its value; group result
    reg [N-1:0] ld = 0, lv = 0; reg [G-1:0] gd = 0, gv = 0; reg clr2 = 0;
    reg d_, v_;
    always @(posedge clk) begin
        for (g = 0; g < G; g = g + 1) begin
            d_ = 0; v_ = 0;
            for (k = 0; k < 4; k = k + 1) begin
                if (s1[4*g+k] | c1[4*g+k]) begin d_ = 1; v_ = s1[4*g+k]; end
                ld[4*g+k] <= d_; lv[4*g+k] <= v_;
            end
            gd[g] <= d_; gv[g] <= v_;
        end
        clr2 <= clr1;
    end

    // cycle 3: carry between groups (loop through st[N-1] of the previous word)
    reg [N-1:0] s3 = 0; reg [G:0] cin; reg p3 = 0;
    always @(*) begin
        cin[0] = clr2 ? 1'b0 : s3[N-1];
        for (g = 0; g < G; g = g + 1) cin[g+1] = gd[g] ? gv[g] : cin[g];
    end
    always @(posedge clk) begin
        for (j = 0; j < N; j = j + 1) s3[j] <= ld[j] ? lv[j] : cin[j/4];
        p3 <= cin[0];                                   // state before this word
    end

    // cycle 4: edges
    always @(posedge clk) begin
        st <= s3;
        rise[0] <= s3[0] & ~p3; fall[0] <= ~s3[0] & p3;
        for (j = 1; j < N; j = j + 1) begin rise[j] <= s3[j] & ~s3[j-1]; fall[j] <= ~s3[j] & s3[j-1]; end
    end
endmodule
