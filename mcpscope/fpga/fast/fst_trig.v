// mcpscope K2 (FAST), stage F2-A: edge event, kind 0 "edge" ↑ / ↓ / either.
// Based on: the comparator with hysteresis trig_cmp (patch/fpga/scope9/blk, unchanged) on the time-ordered word (mcb_word);
// the first edge in a word — as in trig_blk / f0_edge8 (groups of 4 samples). Definitions:
//   "above" when x ≥ level; "below" when x < level − hysteresis (not less than 0); with several edges in a word — the first one.
// F2-T (Ch-019): comparator trig_cmpp — per-position thresholds 0x0460…0x047F (written by the processor: level, hysteresis and
// the lane offset and gain correction → thresholds for the raw samples of each position); 0x0414/0x0416 are stored and read
// back, but the comparator does not use them. 0x0450 bit 2 = 1.
// Output — ONE record per word, with a constant latency TLAT = 6 SCLK cycles from word d: tq_word — word number
// (the running count wcnt), tq_ev — this word has an edge of the selected direction and the event is enabled and accepted,
// tq_idx — sample number of the first edge in the word. The frame memory (fst_ring) uses these records to decide
// "event / auto" in word-number order.
// Registers (address — low byte, block 0x04xx):
//   0x00 RW bit 0 — event enabled; bits 5:4 — source (0 — trigger condition; this build has no timer or generator source)
//   0x10…0x1F RW kind, edge and subtype, width condition, logic, levels, hysteresis, second channel level, T1, T2 — all
//            16 bytes are stored (write and read); executed: 0x10 kind (0 only), 0x11 bits 2:1 edge (0 ↑, 1 ↓, 2 and 3 either),
//            bit 5 channel (0 only), 0x14 level, 0x16 hysteresis
//   0x40…0x43 R number of events since load (snapshot on read of 0x40; 0x40 also comes from the snapshot)
//   0x48 R fraction of the last event (0: this build has no fractional time); 0x49…0x4E R sample of the last event (48 bits,
//            word × 16 + number; × 8 with two channels), snapshot on read of 0x48
//   0x4F R flags: bit 0 — fraction present (0), bit 1 — the last event was a manual start (snapshot on read of 0x48); bit 7 —
//            settings not accepted (kind ≠ 0, source ≠ 0 or channel 2): the event is disabled
//   0x50 R capabilities: bit 0 — block A
//   0x38 W any byte — manual start (F2-B; mode 5): as in trig_blk.v:113, 131, 144 — the start waits and fires on the
//            nearest word that has no event of its own (an event takes precedence), regardless of "event enabled"; a record with
//            tq_fo = 1, sample number 0; it counts in the event count 0x40 and in "last event" 0x48 (trig_blk.v:177, 186).
//   0x30…0x33 RW repeat delay H (hold-off after an event, mode 7; F2-R, V-8: right away, in
//            F2), in input words, 32 bits: H = 0 — off (modes 1–5 as before); H ≥ 1 — after an event in word w the
//            next event (an own edge or a manual start) is no earlier than word w + max(H + 1, 12) (trig_blk.v:99,
//            142: gapT = max(hold + 1, DEAD), DEAD = 12). An edge during hold-off is not an event: it does not go to frame memory,
//            and is not counted in 0x40 or in the 0x0650 misses; a manual start during hold-off waits for its end
//            (trig_blk.v:113 `accf … && ok_z`). Written while the event is disabled. F2-R2: writing any byte of 0x30…0x33
//            cancels the running hold-off immediately (word of the write − 3 and later — not in hold-off); the new H applies
//            from the event after the write (word of the write − 2 and later).
module fst_trig (
    input              clk,
    input              w8,
    input  [127:0]     d,
    input  [47:0]      wcnt,
    input              wr, input [15:0] wa, input [7:0] wd, input [15:0] ra, input rd_stb,
    output reg [7:0]   rq = 0,
    output reg         tq_ev = 0,
    output reg [3:0]   tq_idx = 0,
    output reg [47:0]  tq_word = 0,
    output reg         tq_fo = 0
);
    localparam integer TLAT = 6;
    // ---- registers (write is one cycle later: the bus address and data are held longer than a cycle)
    reg en = 0; reg [1:0] src = 0;
    reg [7:0] cfg [0:15] /* synthesis syn_ramstyle = "registers" */;   // No. 207: not SSRAM
    integer i;
    initial for (i = 0; i < 16; i = i + 1) cfg[i] = 8'h00;
    reg w0q = 0, wcq = 0, wfq = 0, whq = 0; reg [3:0] wcn = 0; reg [7:0] wdq = 0;
    reg [31:0] hold = 0;
    always @(posedge clk) begin
        wdq <= wd; w0q <= wr && wa == 16'h0400; wcq <= wr && wa[15:4] == 12'h041; wcn <= wa[3:0]; wfq <= wr && wa == 16'h0438;
        whq <= wr && wa[15:2] == 14'h010C;                                  // 0x0430…0x0433
        if (w0q) begin en <= wdq[0]; src <= wdq[5:4]; end
        if (wcq) cfg[wcn] <= wdq;
        if (whq) hold[8*wcn[1:0] +: 8] <= wdq;
    end
    // hold-off: precomputed values in registers (hold is stable while the event is disabled)
    reg hon = 0; reg [31:0] gm1 = 32'd11;               // gm1 = max(H, 11) = max(H + 1, 12) − 1
    always @(posedge clk) begin
        hon <= hold != 32'd0;
        gm1 <= (hold > 32'd11) ? hold : 32'd11;
    end
    wire [7:0] typ = cfg[0], ef = cfg[1], lvl = cfg[4], hyst = cfg[6];
    reg acc_ok = 1'b1, en_ok = 1'b0; reg [1:0] esel = 0;
    always @(posedge clk) begin
        acc_ok <= typ == 8'd0 && src == 2'd0 && !ef[5];
        en_ok <= en && typ == 8'd0 && src == 2'd0 && !ef[5];
        esel <= ef[2:1];
    end

    // ---- F2-T (Ch-019): per-position comparator thresholds — 0x0460 + 2s, s = 0…7 "above" of position s, s = 8…15 "below" of
    // position s − 8: +0 threshold 0…255, +1 bit 0 — "256" ("never": the position is never "above" / always "below"). Written by
    // the processor (lane offset and gain correction plus the set level 0x0414 and hysteresis 0x0416 → raw-sample thresholds)
    // while the event is disabled; applied from the next cycle, there is no window or recomputation in the design. The FAST
    // comparator does not read 0x0414/0x0416. After load "above" is 256 at all positions and "below" is 0: no events until the
    // processor has written the thresholds.
    reg [8:0] tr [0:15] /* synthesis syn_ramstyle = "registers" */;
    initial for (i = 0; i < 16; i = i + 1) tr[i] = i < 8 ? 9'd256 : 9'd0;
    reg wtq = 0; reg [4:0] wtn = 0;
    always @(posedge clk) begin
        wtq <= wr && wa[15:5] == 11'b0000_0100_011;                        // 0x0460…0x047F
        wtn <= wa[4:0];
        if (wtq) begin
            if (wtn[0]) tr[wtn[4:1]][8] <= wdq[0];
            else tr[wtn[4:1]][7:0] <= wdq;
        end
    end
    wire [143:0] th;
    genvar q;
    generate for (q = 0; q < 16; q = q + 1) begin : thf
        assign th[9*q +: 9] = tr[q];
    end endgenerate
    wire [8:0] trd = tr[ra[4:1]];                                          // read of 0x0460…

    // ---- comparator: word of cycle k → st/rise/fall on cycle k + 4
    wire [15:0] st, rise, fall;
    trig_cmpp #(.N(16)) cmp(.clk(clk), .w8(w8), .clr(1'b0), .x(d), .th(th), .st(st), .rise(rise), .fall(fall));
    wire [15:0] ed = esel == 2'd0 ? rise : esel == 2'd1 ? fall : (rise | fall);
    // cycle k + 5: groups of 4; cycle k + 6: the first edge of the word
    reg [3:0] g_any = 0; reg [7:0] g_idx = 0;
    reg fp = 0;                         // manual start pending
    wire ev_e = en_ok & (|g_any);
    // hold-off (mode 7): hz = 1 — the word of this cycle may be an event; after an accepted event in word w, load
    // hc = max(H, 11), hz = 0 — words w + 1 … w + max(H + 1, 12) − 1 are not events (count down with a registered zero flag)
    reg hz = 1'b1; reg [31:0] hc = 0;
    wire acc_any = (ev_e | fp) & hz;
    integer j;
    always @(posedge clk) begin
        if (whq) begin hc <= 32'd0; hz <= 1'b1; end     // F2-R2: a write of 0x0430…0x0433 cancels the running hold-off
        else if (acc_any && hon) begin hc <= gm1; hz <= 1'b0; end
        else if (!hz) begin hc <= hc - 1'b1; hz <= hc == 32'd1; end
        if (fp && !ev_e && hz) fp <= 1'b0;
        if (wfq) fp <= 1'b1;
        for (j = 0; j < 4; j = j + 1) begin
            g_any[j] <= |ed[4*j +: 4];
            g_idx[2*j +: 2] <= ed[4*j] ? 2'd0 : ed[4*j+1] ? 2'd1 : ed[4*j+2] ? 2'd2 : 2'd3;
        end
        tq_ev <= acc_any;
        tq_fo <= !ev_e & fp & hz;
        tq_idx <= !ev_e ? 4'd0 : g_any[0] ? {2'd0, g_idx[1:0]} : g_any[1] ? {2'd1, g_idx[3:2]} : g_any[2] ? {2'd2, g_idx[5:4]} : {2'd3, g_idx[7:6]};
        tq_word <= wcnt - (TLAT - 1);       // on cycle k + 6 wcnt = n + 6: the record refers to word n
    end

    // ---- event count, last event
    reg [31:0] ecnt = 0; reg [47:0] lsamp = 0; reg lfo = 0;
    always @(posedge clk) if (tq_ev) begin
        ecnt <= ecnt + 1'b1; lfo <= tq_fo;
        lsamp <= w8 ? {tq_word[44:0], 3'd0} + tq_idx : {tq_word[43:0], 4'd0} + tq_idx;
    end
    reg [31:0] cnt_s = 0; reg [47:0] samp_s = 0; reg fo_s = 0;
    always @(posedge clk) begin
        if (rd_stb && ra == 16'h0440) cnt_s <= ecnt;
        if (rd_stb && ra == 16'h0448) begin samp_s <= lsamp; fo_s <= lfo; end
        if (ra[15:8] != 8'h04) rq <= 8'h00;
        else casez (ra[7:0])
            8'h00: rq <= {2'd0, src, 3'd0, en};
            8'b0001_????: rq <= cfg[ra[3:0]];
            8'h30, 8'h31, 8'h32, 8'h33: rq <= hold[8*ra[1:0] +: 8];
            8'h40, 8'h41, 8'h42, 8'h43: rq <= cnt_s[8*ra[1:0] +: 8];
            8'h48: rq <= 8'h00;
            8'h49, 8'h4A, 8'h4B, 8'h4C, 8'h4D, 8'h4E: rq <= samp_s[8*(ra[2:0]-1) +: 8];
            8'h4F: rq <= {~acc_ok, 5'd0, fo_s, 1'b0};
            8'h50: rq <= 8'h05;                       // bit 0 — block A, bit 2 — per-position thresholds 0x0460… (Ch-019)
            8'b011?_???0: rq <= trd[7:0];
            8'b011?_???1: rq <= {7'd0, trd[8]};
            default: rq <= 8'h00;
        endcase
    end
endmodule
