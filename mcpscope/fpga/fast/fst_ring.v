// mcpscope K2 (FAST), stage F2-A: frame memory (one full-depth segment), table row and frame header.
// Based on: patch/fpga/scope9/blk/ring_blk.v (a ring in block memory in banks of 1,024 words, pre/post trigger, "auto", frame
// start by trigger age) and the F0 draft mcpscope/ref/f0/src/f0_ring.v (header from the table row).
// What differs from ring_blk (and why):
//  * the "event / auto" decision is made from trigger records in word-NUMBER order (fst_trig outputs a record for every word
//    with a constant latency TLAT): event — the first word x ≥ A + pre with an edge; "auto" — word A + pre + wait if there was
//    no edge up to and including it. A is the first word written after arming. This way the event position does not depend on
//    the trigger latency ("the latency … is constant and accounted for in the design"), and "auto" does not override an event
//    that came earlier in time;
//  * the "pre" and wait counts use down-counters with a registered zero flag (instead of 48-bit comparisons);
//  * one segment (F2-A): 0x0602/03 is stored, N = 1 is executed; 0x061A = 1;
//  * there is no bypass for measurements (not used in this family).
// Frame: input words [x − pre, x + post], L = pre + post + 1. Constraints (checked by the app, 8 bits):
//   pre + post + 1 + 32 ≤ segment length ≤ 3,072; segment length ≥ 4; pre + "auto" wait ≥ 1.
// Registers (address — low byte, block 0x06xx):
//   0x00 W bit 0 arm, bit 2 stop; RW bit 1 "auto"      0x02/03 N (stored)      0x04/05 segment length
//   0x06/07 pre, 0x08/09 post (input words)   0x0C…0x0F "auto" wait (input words)
//   0x10 R status: 0 writing, 1 series ready, 2 an event occurred (since arming), 4 stopped by command, 5 upload in progress
//   0x12/13 R segments written since arming (snapshot on read of 0x12)   0x18/19 R depth 3,072   0x1A R largest N = 1
//   0x20 W segment select   0x28…0x39 R row fields (0x28/29 frame start in memory, 0x2A flags {auto, manual, fraction},
//   0x2B fraction, 0x2C…0x31 event sample 48 bits, 0x34…0x39 frame start word 48 bits)   0x40…0x4F R the row in header
//   format — the same bytes that go out during upload   0x50/51 R missed events (F2-I, Ch-016 V-1 — below; snapshot
//   on read of 0x50)   0x52 R resolution 8.  0x58…0x5B (F15) — absent (read as 0).
//   0x54/55 RW series of N frames (F2-R, mode 6; 2026-12-04, V-11): write — N (0 — unlimited)
//            and the remainder; read — the remainder "how many more frames to write", decreases with each written frame;
//            arming by command (0x0600 bit 0) sets remainder = N (on every arm — the previous N again), re-arm after upload
//            does not; after the N-th frame: "series ready" (0x0610 bit 1) and "stopped by counter" (bit 4), the frame is
//            uploaded as usual, there is no re-arm after upload — only by command; events after the N-th frame are not misses
//            (0x0650): the design waits for no more frames (as without re-arm, Ch-016). F2-R2: a write (of any byte) sets
//            remainder = the whole new N, counting runs only when N ≠ 0: writing 0 mid-series — "unlimited" immediately;
//            writing N ≠ 0 — count N frames from this point. "Series ready" from the counter is not cleared by a write
//            (arming by command clears it).
//   0x01 RW bit 0 — re-arm after the series upload (F2-B): when the series upload (one segment) has finished
//            (fst_frm up_done) and the series is ready, the design arms itself, as with a write of 0x0600 bit 0 (same
//            settings); after "stop" the series is not ready — no re-arm. Bit 1 (continuous series) is stored and read back,
//            not executed (one segment).
// F2-I (Ch-016, V-1): with re-arm enabled (0x0601 bit 0), an event that arrives while the written segment is waiting for
// upload is missed because the memory is busy: 0x0650 + 1 (up to 0xFFFF, then it holds), and the next written frame has
// header flag 3 (bit 3 of byte 3). The window is the words after the last word of the frame (x + post) up to the first word
// of the new arm A: trigger records lag by TLAT words, so the window is the "ready" state delayed by mz (the remaining
// records of the frame's own words) plus TLAT more records after re-arm (mt: words A − 6 … A − 1). The count and the flag
// are reset only by arming by command (0x0600 bit 0); re-arm after upload does not reset them (otherwise the count would be
// lost before it is read). Without re-arm (mode 3: the design stops after a frame) there are no misses. "Event" — a trigger
// record tq_ev: an own edge or a manual start.
// Manual start (fst_trig tq_fo): an event by the same rule (word ≥ A + pre), flag "manual": bit 1 of 0x062A and bit 1
// of the header flags, sample number 0.
// Arming: a write of 0x0600 on cycle k (word number W) → the first written word A = W + ARM_LAT (3); re-arm — from the end
// of upload (the reference's RLAT constant).
module fst_ring #(parameter integer DEPTH = 3072, parameter integer AW = 12, parameter integer TLAT = 6) (
    input              clk,
    input              w8,
    input  [127:0]     d,
    input              tq_ev, input [3:0] tq_idx, input [47:0] tq_word, input tq_fo,
    input              up_done,             // segment upload finished (fst_frm, pulse)
    input              wr, input [15:0] wa, input [7:0] wd, input [15:0] ra, input rd_stb,
    output reg [7:0]   rq = 0,
    input              up_busy,
    // upload port: rd_en with a word number from the frame start → rd_q 4 cycles later (rd_qv); rd_q holds until the next read
    input              rd_en,
    input  [AW-1:0]    rd_idx,
    output reg [127:0] rd_q = 0,
    output reg         rd_qv = 0,
    output     [127:0] hdr,                 // frame header of the written segment (held while the segment is ready)
    output reg [15:0]  flen = 0,            // segment L (table row)
    output             seg_rdy,             // segment written and row ready
    output reg         arm_o = 0
);
    localparam [15:0] DEP16 = DEPTH;
    localparam [2:0] TL3 = TLAT;
    // ---- registers (write is one cycle later)
    reg wq = 0; reg [7:0] waq = 0, wdq = 0;
    reg auto_on = 0; reg [15:0] nseg = 16'd1, seg = DEPTH, pre = 16'd1024, post = 16'd1024; reg [31:0] auto_w = 32'd65536;
    reg [7:0] sel = 0;
    reg arm_w = 0, stop_p = 0, rearm = 0, cont = 0;
    reg [15:0] nser = 0, nrem = 0; reg ncnt = 0, cstop = 0;   // mode 6: N, remainder, counting, stopped by counter
    wire arm_p;
    always @(posedge clk) begin
        wq <= wr && wa[15:8] == 8'h06; waq <= wa[7:0]; wdq <= wd;
        arm_w <= wq && waq == 8'h00 && wdq[0];
        stop_p <= wq && waq == 8'h00 && wdq[2];
        arm_o <= arm_p;
        if (wq) case (waq)
            8'h00: auto_on <= wdq[1];
            8'h01: begin rearm <= wdq[0]; cont <= wdq[1]; end
            8'h02: nseg[7:0] <= wdq;  8'h03: nseg[15:8] <= wdq;
            8'h04: seg[7:0] <= wdq;   8'h05: seg[15:8] <= wdq;
            8'h06: pre[7:0] <= wdq;   8'h07: pre[15:8] <= wdq;
            8'h08: post[7:0] <= wdq;  8'h09: post[15:8] <= wdq;
            8'h0C: auto_w[7:0] <= wdq; 8'h0D: auto_w[15:8] <= wdq; 8'h0E: auto_w[23:16] <= wdq; 8'h0F: auto_w[31:24] <= wdq;
            8'h20: sel <= wdq;
            8'h54: nser[7:0] <= wdq;  8'h55: nser[15:8] <= wdq;
            default: ;
        endcase
    end
    // precomputed values (settings are stable while the design is armed)
    reg [16:0] kk = 0; reg signed [17:0] sk = 0, pm = 0; reg pm_le0 = 1, pm_eq1 = 0, seg_le1 = 0; reg [15:0] flen_n = 0;
    always @(posedge clk) begin
        kk <= {1'b0, pre} + TLAT;
        sk <= $signed({2'b0, seg}) - $signed({1'b0, kk});
        pm <= $signed({2'b0, post}) - TLAT;
        pm_le0 <= $signed(pm) <= 0; pm_eq1 <= pm == 18'sd1;
        seg_le1 <= seg <= 16'd1;
        flen_n <= pre + post + 16'd1;
    end

    // ---- frame memory (BSRAM blocks, banks of 1,024 words: 3,072 — 24 blocks; as a single array Gowin would take 4,096)
    localparam NB = (DEPTH + 1023) / 1024;
    // write — directly with word d at address wrel on the write cycle (fill): the BSRAM block itself latches data and address on
    // the edge, a separate word register (128 bits) is not needed (F2-A: CLS 88 %, common-part timing)
    reg [AW-1:0] ra_m = 0, ra_d = 0;
    wire fill;
    reg [AW-1:0] wrel = 0;
    wire [127:0] bq [0:NB-1];
    genvar bi;
    generate for (bi = 0; bi < NB; bi = bi + 1) begin : bank
        reg [127:0] m [0:1023] /* synthesis syn_ramstyle = "block_ram" */;
        reg [127:0] q = 0;
        always @(posedge clk) begin
            if (fill && wrel[AW-1:10] == bi) m[wrel[9:0]] <= d;
            q <= m[ra_m[9:0]];
        end
        assign bq[bi] = q;
    end endgenerate

    // ---- write and decision
    localparam [1:0] S_IDLE = 2'd0, S_FILL = 2'd1, S_DONE = 2'd2;
    reg [1:0] stt = S_IDLE;
    reg wz = 0;
    reg [16:0] cpre = 0; reg cpz = 0; reg [31:0] caut = 0; reg caz = 0;
    reg trg = 0; reg signed [17:0] rem = 0; reg rz1 = 0;
    reg evs = 0, stopped = 0, segs = 0, fe = 0;
    reg [47:0] x_r = 0; reg [3:0] idx_r = 0; reg fa_r = 0, fo_r = 0; reg [AW-1:0] fs_r = 0;
    reg arm_r = 0;
    always @(posedge clk) arm_r <= rearm && up_done && stt == S_DONE && !cstop;
    assign arm_p = arm_w | arm_r;
    assign fill = stt == S_FILL;
    wire acc_t = fill && !trg && cpz && tq_ev;
    wire acc_a = fill && !trg && cpz && caz && auto_on && !tq_ev;
    wire acc = acc_t | acc_a;
    wire seg_end = fill && ((acc && pm_le0) || (trg && rz1));
    // ---- mode 6 (F2-R): series remainder; the last frame — remainder 1 at the end of the segment
    always @(posedge clk) begin
        if (arm_w) begin nrem <= nser; ncnt <= nser != 16'd0; cstop <= 1'b0; end
        // F2-R2: write — remainder = the whole new N, counting only when N ≠ 0 (writing 0 — "unlimited" immediately)
        else if (wq && waq == 8'h54) begin nrem <= {nser[15:8], wdq}; ncnt <= {nser[15:8], wdq} != 16'd0; end
        else if (wq && waq == 8'h55) begin nrem <= {wdq, nser[7:0]}; ncnt <= {wdq, nser[7:0]} != 16'd0; end
        else if (seg_end && ncnt) begin
            nrem <= nrem - 1'b1;
            if (nrem == 16'd1) begin cstop <= 1'b1; ncnt <= 1'b0; end
        end
    end
    wire [AW:0] wrel_k = {1'b0, wrel} - kk[AW:0];
    always @(posedge clk) begin
        fe <= 1'b0;
        if (arm_p) begin
            stt <= S_FILL; wrel <= 0; wz <= seg_le1; trg <= 1'b0; evs <= 1'b0; stopped <= 1'b0;
            cpre <= kk; cpz <= 1'b0; caut <= auto_w; caz <= auto_w == 32'd0;
        end else if (stop_p) begin
            if (stt != S_IDLE) stopped <= 1'b1;
            stt <= S_IDLE; trg <= 1'b0;
        end else if (fill) begin
            wrel <= wz ? {AW{1'b0}} : wrel + 1'b1;
            wz <= wz ? seg_le1 : ({{(16-AW){1'b0}}, wrel} + 16'd2 >= seg);
            if (!cpz) begin cpre <= cpre - 1'b1; cpz <= cpre == 17'd1; end
            else if (!trg && !caz) begin caut <= caut - 1'b1; caz <= caut == 32'd1; end
            if (acc) begin
                trg <= 1'b1; evs <= 1'b1; x_r <= tq_word; idx_r <= acc_t ? tq_idx : 4'd0; fa_r <= acc_a; fo_r <= acc_t & tq_fo;
                // frame start in memory: word x was written TLAT cycles ago, the start is "pre" more earlier (modulo the segment length)
                fs_r <= wrel_k[AW] ? wrel + sk[AW-1:0] : wrel_k[AW-1:0];
                rem <= pm; rz1 <= pm_eq1;
            end
            if (trg && !rz1) begin rem <= rem - 1'b1; rz1 <= rem == 18'sd2; end
            if (seg_end) begin stt <= S_DONE; trg <= 1'b0; fe <= 1'b1; end
        end
    end

    // ---- F2-I (Ch-016, V-1): missed events while the written segment waits for upload (re-arm 0x0601 bit 0)
    reg [2:0] mz = 0, mt = 0; reg [15:0] miss = 0; reg mf = 0;
    wire mev = ((stt == S_DONE && mz == 3'd0 && !cstop) || mt != 3'd0) && rearm && tq_ev;
    always @(posedge clk) begin
        if (seg_end) mz <= pm_le0 ? post[2:0] : TL3;          // records of frame words after the end of the segment
        else if (stt == S_DONE && mz != 3'd0) mz <= mz - 1'b1;
        if (arm_w || stop_p) mt <= 3'd0;
        else if (arm_r) mt <= TL3;                              // records of words A − 6 … A − 1 (before the new arm)
        else if (mt != 3'd0) mt <= mt - 1'b1;
        if (arm_w) begin miss <= 16'd0; mf <= 1'b0; end
        else begin
            if (mev && miss != 16'hFFFF) miss <= miss + 1'b1;
            if (mev) mf <= 1'b1; else if (fe) mf <= 1'b0;
        end
    end

    // ---- table row (one segment — registers): on the cycle after the end of the segment
    reg [47:0] r_w0 = 0, r_samp = 0; reg [AW-1:0] r_fs = 0; reg [3:0] r_idx = 0; reg r_fa = 0, r_fo = 0, r_w8 = 0, r_mf = 0;
    reg [15:0] r_no = 0, r_pre = 0, fcount = 0;
    always @(posedge clk) begin
        if (arm_p) segs <= 1'b0;
        if (fe) begin
            r_fs <= fs_r; r_fa <= fa_r; r_fo <= fo_r; r_mf <= mf; r_idx <= idx_r; r_w8 <= w8; r_pre <= pre; flen <= flen_n;
            r_w0 <= x_r - {32'd0, pre};
            r_samp <= w8 ? {x_r[44:0], 3'd0} + idx_r : {x_r[43:0], 4'd0} + idx_r;
            r_no <= fcount; fcount <= fcount + 1'b1;          // number — running count of segments written since load
            segs <= 1'b1;
        end
    end
    assign seg_rdy = segs;
    wire done = stt == S_DONE && segs;
    // header: 46 23 | 0x13 (version 1, kind 3) | flags | number | start word 40 bits | {s = 0, sample number} |
    // event position = pre | fraction 0 | checksum
    wire [7:0] hfl = {2'b00, r_w8, 1'b0, r_mf, r_fa, r_fo, 1'b0};   // bit 3 — a miss before the frame (F2-I, V-1)
    wire [119:0] h15 = {8'h00, r_pre, 4'd0, r_idx, r_w0[39:0], r_no, hfl, 8'h13, 8'h23, 8'h46};
    // checksum in a register (the cycle after the table row; upload starts no earlier than 2 cycles after "segment written"):
    // without it the 15-byte checksum sat in the read path of 0x064F and the header output (F2-A, timing)
    reg [7:0] hx = 8'h00; reg [7:0] hxc; integer hi;
    always @(*) begin hxc = 8'h00; for (hi = 0; hi < 15; hi = hi + 1) hxc = hxc ^ h15[8*hi +: 8]; end
    always @(posedge clk) hx <= hxc;
    assign hdr = {hx, h15};

    // ---- upload port: address = frame start + word number (modulo the segment length)
    reg p1 = 0, p2 = 0, p3 = 0; reg [AW:0] sa = 0; reg signed [AW+1:0] sb = 0;
    always @(posedge clk) begin
        p1 <= rd_en;
        sa <= {1'b0, r_fs} + {1'b0, rd_idx};
        sb <= $signed({2'b00, r_fs}) + $signed({2'b00, rd_idx}) - $signed({1'b0, seg[AW:0]});
        p2 <= p1; ra_m <= sb[AW+1] ? sa[AW-1:0] : sb[AW-1:0];
        p3 <= p2; ra_d <= ra_m;
        rd_qv <= p3; if (p3) rd_q <= bq[ra_d[AW-1:10]];
    end

    // ---- register read
    reg [15:0] sd_s = 0, ms_s = 0;
    wire s0 = sel == 8'd0;
    always @(posedge clk) begin
        if (rd_stb && ra == 16'h0612) sd_s <= {15'd0, segs};
        if (rd_stb && ra == 16'h0650) ms_s <= miss;
        if (ra[15:8] != 8'h06) rq <= 8'h00;
        else casez (ra[7:0])
            8'h00: rq <= {6'd0, auto_on, 1'b0};
            8'h01: rq <= {6'd0, cont, rearm};
            8'h02: rq <= nseg[7:0];  8'h03: rq <= nseg[15:8];
            8'h04: rq <= seg[7:0];   8'h05: rq <= seg[15:8];
            8'h06: rq <= pre[7:0];   8'h07: rq <= pre[15:8];
            8'h08: rq <= post[7:0];  8'h09: rq <= post[15:8];
            8'h0C: rq <= auto_w[7:0]; 8'h0D: rq <= auto_w[15:8]; 8'h0E: rq <= auto_w[23:16]; 8'h0F: rq <= auto_w[31:24];
            8'h10: rq <= {2'd0, up_busy, stopped | cstop, 1'b0, evs, done, fill};
            8'h12: rq <= sd_s[7:0];  8'h13: rq <= sd_s[15:8];
            8'h18: rq <= DEP16[7:0]; 8'h19: rq <= DEP16[15:8]; 8'h1A: rq <= 8'd1;
            8'h28: rq <= s0 ? r_fs[7:0] : 8'h00;
            8'h29: rq <= s0 ? {{(16-AW){1'b0}}, r_fs[AW-1:8]} : 8'h00;
            8'h2A: rq <= s0 ? {5'd0, r_fa, r_fo, 1'b0} : 8'h00;
            8'h2C, 8'h2D, 8'h2E, 8'h2F, 8'h30, 8'h31: rq <= s0 ? r_samp[8*(ra[7:0] - 8'h2C) +: 8] : 8'h00;
            8'h34, 8'h35, 8'h36, 8'h37, 8'h38, 8'h39: rq <= s0 ? r_w0[8*(ra[7:0] - 8'h34) +: 8] : 8'h00;
            8'b0100_????: rq <= s0 ? hdr[8*ra[3:0] +: 8] : 8'h00;
            8'h50: rq <= ms_s[7:0];  8'h51: rq <= ms_s[15:8];
            8'h52: rq <= 8'd8;
            8'h54: rq <= nrem[7:0];  8'h55: rq <= nrem[15:8];
            default: rq <= 8'h00;
        endcase
    end
endmodule
