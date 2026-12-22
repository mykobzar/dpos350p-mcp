// mcpscope K1, common foundation: data output to the processor.
// Based on patch/fpga/scope9/s9_stream_f.v (variant F: KODEC = 0; FIFO s9_fifo with FLS; timing fixes T-010 kept).
//   0x0A00 RW bit 0 — output enabled (while PE1 = 1); bit 1 — test counter instead of data; bits 3:2 — source:
//             0 — stream, 1 — private part frame (FRM = 1; without a private part there is no data)
//   0x0A01 RW stream lane 0…7 (scope9 stream register; the spec assigns it to part B — in OSNOVA this is the only stream)
//   0x0A02/03 RW lines per frame, 13 bits (applied on write of the high byte); 0 — one endless frame
//   0x0A07 RW bit 0 — header in stream frames (frame kind 1); bit 1 — stream data XORed with 0x55
//   0x0A30/31 RW pause between frames, SCLK cycles (16 bits, applied on write of the high byte; 6 250 after load)
//   0x0A32/33 R  number of frames started since output was enabled (reading the low byte latches the high one)
// What is new versus s9_stream_f (all per the spec):
//  * the stream frame header (kind 1) — on the FIFO WRITE side (PCLK clock): finding of F0 — on the read side (output clock
//    FCLK/3) it gave −11…−27 % slack. The header occupies the first 16 bytes of the frame; stream samples in those cycles (and in the 4
//    preparation cycles) are not written — the timestamp tells from which input word the data starts;
//  * the pause between frames — on the write side: after the last byte of a frame the writer waits 2·P + 64 PCLK cycles (P — 0x0A30;
//    during the pause the FIFO read is in tail-drain mode (fls): the last 1…3 bytes of the frame are output before the pause, not after;
//    64 cycles cover the FIFO drain, so that there are at least P SCLK cycles on the bus between frames); the frame flag (PE3)
//    stays low until the first byte of the next frame (spec: "end of frame: the frame flag falls in the pause after the last line");
//  * the test counter counts written data bytes (not cycles): the header and pause do not break it;
//  * the clock of the FIFO read and pin registers (m3s) is the DCS output: FCLK/3 when locked, OSC without lock (mcb_base) — so that the register in
//    the D pin (spec: "data and flag outputs — from a register located in the pin") returns the read byte even without the ADC clock.
// F1.2-A (analysis F1.1, problem 2): the PE0 output clock falls on the RISING edge of m3s — the same edge on which the pin register
// sets the byte (previously — on the falling edge: gate `rclk & en`, the m3s clock went into logic as data, and the falling edge reached the pin ≈ 2.6 ns
// after the middle of the byte; the window was at the edge of the line). The processor samples the byte on the PE0 falling edge through X = Δ + r·step after the byte
// change, Δ = (PE0 path) − (data path); both paths go through IODELAY (data — mcb_base, fixed delay DAT_ODLY), so
// Δ is the PE0 logic and routing minus DAT_ODLY steps, and the middle of the window at 850…1000 is in the middle of the line (computed by tools/f1/window_f12.py
// from the build SDF).
// PE0 — DDR from two registers (a on the rising edge, b on the falling edge, PE0 = a ^ b): on each m3s edge exactly one input changes — no
// glitches, the clock does not go into logic as data. An ODDR in the pin is not possible: Gowin requires OEN from its Q1 (CK0011, UG289E
// §4.3.1), and the pin OEN is a direct function of PE1 (per the spec).
// K1-A (timing, No. 305: at FAST density all failing paths are inside u/out and wcnt → ts1). Behaviour on the outputs is cycle for cycle
// the same as before (testbench tools/f1/tb_out_eq.v — the old mcb_out versus the new one on every edge); changes only in the implementation:
//  * timestamp: its own count w10 = wcnt + 10 in the SCLK clock (wcnt — 0 from load, +1 on each SCLK edge, mcb_word.v:37) —
//    path SCLK → PCLK without a 40-bit adder (ts1 <= w10, previously ts1 <= wcnt + 10); wcnt is no longer needed in the module;
//  * frame length and pause: "st_fl − 1", "st_fl ≠ 0", "st_fl = 1", "pause = 0" are computed in the SCLK clock on register write, in PCLK
//    they are only carried over; "change of the clock start count" — one cycle earlier (pchg = pg1 ≠ pg2, previously pg2 ≠ pgp);
//  * writer: three copies of "output enabled" and start (st_pw, st_pw_b, st_pw_c) — control, byte and line count, pause count;
//    header load — eight copies of 16 bits; lane select — a copy per half;
//  * FIFO write: copies of enable, byte and "FIFO enabled" per group of eight cells; the write address is a one-hot ring
//    (oh = 1 << wa) instead of an address compare: a cell is written by the AND of three registers;
//  * FIFO read (m3s): pointer compare — a per-bit difference x_k = rg_k ^ w2c (register, D — the next values of rg_k and w2c),
//    c = OR of six bits x_k (previously a 6-bit compare through a carry chain after a register); for this rg4 = Gray(rp + 4);
//    copies of ne/il for each load group; stage 1 address — a copy for every 4 bits of each of the four groups of eight.
module mcb_out #(parameter integer FRM = 0, parameter [6:0] PCK_DLY = 7'd60)(
    input             pclk, sclk, m3s,
    input      [63:0] r0,                   // lanes on PCLK
    input      [47:0] wcnt,                 // input word count (SCLK); K1-A: unused — own count w10 (see above)
    input             frm_we, input [7:0] frm_din, input frm_end,   // private part frame (PCLK)
    input             pe1,
    input             wr, input [15:0] wa, input [7:0] wd, input [15:0] ra, input rd_cap,
    output reg [7:0]  rq = 0,
    input      [7:0]  bus_rd,               // read byte of the SCLK bus (held between strobes)
    input      [7:0]  osc_rq,               // read byte of the OSC decoder (held between strobes)
    input             sel_a,                // 1 — read byte from the SCLK bus (main_ok, OSC clock)
    input      [3:0]  ph_g,                 // number of clock starts, Gray code (clk_ref) — lock loss flag in the header
    input             pk_dyn, pk_dir, pk_val,
    output     [7:0]  pe_q,
    output            hs_q, vs_q,
    output            pe0_o,
    output            out_en
);
    // ---- registers (SCLK)
    reg st_on = 0, st_cnt = 0; reg [1:0] st_src = 0; reg [2:0] st_lane = 0; reg [12:0] st_fl = 0; reg [7:0] fl_lo = 0;
    reg h_en = 0, x55 = 0; reg [7:0] pl_lo = 0; reg [15:0] pause = 16'd6250;
    reg fc_clr = 0; reg [7:0] fc_hi = 0;
    // K1-A: ready flags of frame length and pause — on register write (values at load — as for st_fl = 0, pause = 6 250)
    reg [12:0] fl_m1_s = 13'h1FFF; reg fl_nz_s = 1'b0, fl_1_s = 1'b0, p2z_s = 1'b0;
    reg [39:0] w10 = 40'd10;                // = wcnt[39:0] + 10 on every cycle
    wire [15:0] fcnt;
    wire [12:0] fl_new = {wd[4:0], fl_lo}; wire [15:0] pl_new = {wd, pl_lo};
    always @(posedge sclk) begin
        w10 <= w10 + 1'b1;
        fc_clr <= 1'b0;
        if (wr) case (wa)
            16'h0A00: begin st_on <= wd[0]; st_cnt <= wd[1]; st_src <= wd[3:2]; if (wd[0] & ~st_on) fc_clr <= 1'b1; end
            16'h0A01: st_lane <= wd[2:0];
            16'h0A02: fl_lo <= wd;
            16'h0A03: begin st_fl <= fl_new; fl_m1_s <= fl_new - 1'b1; fl_nz_s <= fl_new != 13'd0; fl_1_s <= fl_new == 13'd1; end
            16'h0A07: begin h_en <= wd[0]; x55 <= wd[1]; end
            16'h0A30: pl_lo <= wd;
            16'h0A31: begin pause <= pl_new; p2z_s <= pl_new == 16'd0; end
            default: ;
        endcase
        if (rd_cap && ra == 16'h0A32) fc_hi <= fcnt[15:8];
        case (ra)
            16'h0A00: rq <= {4'd0, st_src, st_cnt, st_on};
            16'h0A01: rq <= {5'd0, st_lane};
            16'h0A02: rq <= st_fl[7:0];
            16'h0A03: rq <= {3'd0, st_fl[12:8]};
            16'h0A07: rq <= {6'd0, x55, h_en};
            16'h0A30: rq <= pause[7:0];
            16'h0A31: rq <= pause[15:8];
            16'h0A32: rq <= fcnt[7:0];
            16'h0A33: rq <= fc_hi;
            default: rq <= 8'h00;
        endcase
    end
    assign out_en = st_on;

    // ---- source and writer (PCLK)
    // Copies of the "output enabled" register (one D: p1p[1] & st_on): st_p — source and FIFO pointer reset, st_pw — writer
    // control, st_pw_b — byte and line count, st_pw_c — pause count, on_q[k] — write of group k of eight FIFO cells.
    reg [1:0] p1p = 0; reg st_p = 0; reg [2:0] lane_p = 0;
    reg st_pw /* synthesis syn_preserve = 1 */ = 0, st_pw_b /* synthesis syn_preserve = 1 */ = 0, st_pw_c /* synthesis syn_preserve = 1 */ = 0;
    reg lane_q0 /* synthesis syn_preserve = 1 */ = 0, lane_q1 /* synthesis syn_preserve = 1 */ = 0;   // copies of lane_p[2]
    reg lane_h0 /* synthesis syn_preserve = 1 */ = 0, lane_h1 /* synthesis syn_preserve = 1 */ = 0;   // copies of lane_p[1]
    reg [7:0] st_m = 0; reg [15:0] st_h = 0; reg [31:0] st_q = 0;
    wire on_d = p1p[1] & st_on;
    always @(posedge pclk) begin
        p1p <= {p1p[0], pe1};
        st_p <= on_d; st_pw <= on_d; st_pw_b <= on_d; st_pw_c <= on_d;
        lane_p <= st_lane;                                 // the setting is stable during output: copy into the PCLK domain
        lane_q0 <= st_lane[2]; lane_q1 <= st_lane[2]; lane_h0 <= st_lane[1]; lane_h1 <= st_lane[1];
        st_q[15:0] <= lane_q0 ? r0[47:32] : r0[15:0]; st_q[31:16] <= lane_q1 ? r0[63:48] : r0[31:16];
        st_h[7:0] <= lane_h0 ? st_q[23:16] : st_q[7:0]; st_h[15:8] <= lane_h1 ? st_q[31:24] : st_q[15:8];
        st_m <= st_h[8*lane_p[0] +: 8];
    end
    // Stream frame writer. States — one register each (header preparation, header, data, pause); the flags
    // "last byte of the frame", "pause over", "no pause" — as ready registers (PCLK clock 125 MHz at 100 MHz ADC).
    reg sf = 1'b0, ss = 1'b0, p2z = 1'b1;                  // source — private part frame / stream; pause 0 (stable during operation)
    reg run = 0, s_prep = 0, s_hdr = 0, s_data = 0, s_pause = 0; reg [3:0] wc = 0;
    reg weh = 0;                                           // K1-A: = run & s_hdr (we_h) — the same branches as s_hdr, multiplied by run
    reg [8:0] pcl = 0, pch = 0; reg pz = 0; reg [17:0] pld = 0;   // pause count: {pch, pcl} − 1 per cycle, pz — reached 0
    // F1-S return 1 (timing after fixes B-1/S-1: the worst build path is pcl → pch, +4.9 %): pause count compares — as ready
    // flags one cycle earlier (same function): pl0 — "pcl is now 0", pl1 — "pcl is now 1", ph0 — "pch is now 0"
    reg [15:0] hfn_n = 0; reg start_d = 1'b0;
    reg pl0 = 1'b1, pl1 = 1'b0, ph0 = 1'b1, pld_l0 = 1'b0, pld_l1 = 1'b0, pld_h0 = 1'b0;
    reg [7:0] cnt8 = 0; reg [15:0] fc = 0; reg [15:0] hfn = 0; reg [7:0] hfl = 0;
    reg [39:0] ts1 = 0, ts2 = 0, ts3 = 0; reg [7:0] xa = 0, xb3 = 0; reg fc_inc = 0;
    reg h382 = 0, lcn = 0;
    reg [3:0] lo = 0; reg lo_e = 0; reg [8:0] hi = 0; reg hl = 0; reg [12:0] lc = 0, lc_inc = 13'd1, fl_m1 = 0; reg lcl = 0, fl_nz = 0;
    reg fl_m1z = 1'b1;                                     // K1-A: = (fl_m1 == 0) — fl_m1 is 0 at load
    reg last = 0;                                          // the next written byte is the last byte of the frame
    reg lastz = 0;                                         // F1.4-A: last with pause 0 — a ready start flag "last byte, no pause"
    reg [3:0] pg1 = 0, pg2 = 0; reg pchg = 0, pg_seen = 0, lostf = 0;
    reg [16:0] p2 = 0;
    assign fcnt = fc;
    wire we_h = run & s_hdr;
    wire we_d = run & s_data;
    wire we = we_h | we_d;
    // the last byte of the frame is written in this cycle. Previously fe = we & last; K1-A: last is also cleared by the st_pw falling edge, then last = 1
    // only in the cycle writing the last byte (set by a write with lo = 14 in data, in the next cycle run = s_data = 1 and
    // byte lo = 15 is written; cleared by that write, by start or by the st_pw falling edge) — so we & last = last (testbench tb_out_eq.v).
    wire fe = last;
    // F1.4-A (analysis F1.3 §1 G1, §3 item 1): a frame is started only on a PCLK cycle for which the first data byte is the FIRST
    // half of the input word (the low half of the mcb_word word, the same wcnt count). An input word is 2 PCLK cycles; from start to
    // the first data byte — 21 PCLK cycles with a header and 1 without (both odd), so every second cycle is suitable.
    // PCLK phase versus SCLK — in the PCLK domain from the low bit of the count (SCLK and PCLK come from one FCLK, the SCLK edge coincides with every
    // second PCLK edge; the path SCLK → PCLK is synchronous, like ts1): w10[0] = wcnt[0] (10 is even), taken on PCLK (wq1), changes
    // every other edge; wq1 ^ wq2 alternates every PCLK cycle with a fixed relation to SCLK. Suitable phase — ph_ok = ~(wq1 ^ wq2): testbench
    // tb_f1.v, scenario half — with ph_ok = wq1 ^ wq2 the first byte in all 8 PE1 positions is in the second half of the word, with ~(…) — in
    // the first. A start arriving in an unsuitable cycle (any of the three kinds) waits in st_pend for one PCLK cycle (ph_ok alternates every
    // cycle) — the start delay is at most one PCLK cycle.
    // Timing (start fans out to ~80 registers): start requests — as ready registers. fe & p2z = lastz: last = 1 only in
    // the cycle writing the last byte (set by a write with lo = 14, in the next cycle byte lo = 15 is written and last is cleared by the same
    // write; not set in the header — hl = 0); s_pause & pz = pz: pz is set only in the pause branch and cleared by start, fe and
    // the st_pw falling edge — the same events that clear s_pause.
    // K1-A: start is computed three times — from its own st_pw copy for each register group (start, start_b, start_c); same function.
    reg wq1 = 1'b0, wq2 = 1'b0, ph_ok = 1'b0, st_pend = 1'b0;
    wire st_req = (st_pw & ~run) | lastz | pz;
    // F2-T4 (FRM ≠ 0; FAST gates F2-U: in 0xF2EA the path lastz → start → s_data is three LUT levels to ~80 registers): start as a register
    // computed ahead. sr_* in cycle t + 1 = the old start in cycle t + 1, computed in cycle t from the next values of its inputs:
    //   ph_ok' = ~(wq1 ^ wq2); st_pw' = on_d; with ~st_pw — run' = lastz' = pz' = st_pend' = 0, start' = on_d & ph_ok';
    //   on start (st_pw & start) — run' = 1, lastz' = pz' = 0, st_pend' = 0 (ph_ok = 1): start' = 0;
    //   otherwise run' = run, lastz' = we ? lz14 : lastz, pz' = s_pause ? ph0 & pl1 : fe ? 0 : pz (the pause branch after the fe branch),
    //   st_pend' = ~ph_ok & (st_req | st_pend).
    // The start latency and function are the same (testbenches tb_out_eq.v, ref_blk — bit-exact); three copies (one D) — per register group.
    // With FRM = 0 — the old expressions (the OSNOVA build is the same).
    wire start, start_b, start_c, wec;
    generate if (FRM != 0) begin : srg
        reg a /* synthesis syn_preserve = 1 */ = 1'b0, b /* synthesis syn_preserve = 1 */ = 1'b0, c /* synthesis syn_preserve = 1 */ = 1'b0;
        // ready parts (registers, the same values as the expressions they replace):
        //  phx = ~(wq1 ^ wq2) (D = ~(w10[0] ^ wq1)); fz = fl_nz & p2z (D — their D);
        //  l14 = (lo == 14) & hl & lcl: lo, hl, lcl change only with st_pw_b — by start (to 0) or by a write; on a write with lo = 13
        //  hl and lcl do not change (they are changed by a write with lo_e, i.e. with lo = 15), and not without a write either.
        //  wx = we = run & (s_hdr | s_data): the next value by writer branch — st_pw falling edge: 0; start: s_data' = ss & ~h_en,
        //  s_hdr' = 0, run' = 1; otherwise run' = run, s_hdr' | s_data' = 1 with s_hdr & wc = 15 (into data) and s_prep & wc = 3 (into the header),
        //  otherwise ~fe & (s_hdr | s_data) (fe clears both; the s_prep/s_hdr branches come after the fe branch).
        //  pp = ph0 & pl1 = "pause count {pch, pcl} = 1": the count changes only in the pause block (st_pw_c & ~start_c) — by loading pld
        //  on fe or by a −1 step in the pause (the pause branch after the fe branch), so pp' = s_pause ? "count = 2" : fe ? "pld = 1" : pp, where
        //  "count = 2" = ph0 & pl2, pl2 = "pcl = 2" (pl2' = s_pause ? pcl = 3 : fe ? pld[8:0] = 2 : pl2 — pcl is loaded from pld of the same
        //  cycle), "pld = 1" — register pd1 with the same source as pld_l1 & pld_h0 (ph0, pl1 are loaded from them).
        reg phx = 1'b0, fz = 1'b0, l14 = 1'b0, wx = 1'b0, pp = 1'b0, pl2 = 1'b0, pd1 = 1'b0, pd2 = 1'b0, h15 = 1'b0, p3 = 1'b0;
        always @(posedge pclk) begin
            phx <= ~(w10[0] ^ wq1); fz <= fl_nz_s & p2z_s;
            if (st_pw_b) l14 <= ~start_b & (we ? lo == 4'd13 : lo == 4'd14) & hl & lcl;
            pd1 <= (pld[8:0] == 9'd1) & (pld[17:9] == 9'd0); pd2 <= pld[8:0] == 9'd2;   // F2-T4: pd2 — like pd1 (pld is stable: the pause changes by a write)
            if (st_pw_c & ~start_c) begin
                if (s_pause) begin pp <= ph0 & pl2; pl2 <= pcl == 9'd3; end
                else if (fe) begin pp <= pd1; pl2 <= pd2; end
            end
            wx <= ~st_pw ? 1'b0 : start ? ss & ~h_en : run & (h15 | p3 | (~fe & (s_hdr | s_data)));
            // F2-T4 (FAST gate t4k: wc → wx/wy): h15 = s_hdr & (wc = 15), p3 = s_prep & (wc = 3) — as ready registers: in the header
            // and preparation wc steps +1 every cycle, s_hdr is cleared by fe and wc = 15, s_prep is set at wc = 3 (with wc ← 0); s_prep is cleared by
            // wc = 3, set by start (with wc ← 0) — so h15' = st_pw & ~start & s_hdr & ~fe & (wc = 14), p3' = st_pw & ~start & s_prep & (wc = 2)
            h15 <= st_pw & ~start & s_hdr & ~fe & (wc == 4'd14);
            p3 <= st_pw & ~start & s_prep & (wc == 4'd2);
        end
        // synthesis translate_off
        always @(posedge pclk) if ({h15, p3} !== {s_hdr & (wc == 4'd15), s_prep & (wc == 4'd3)}) $display("DIFFERENCE H15_MISMATCH %t", $time);
        // synthesis translate_on
        // F2-T4 (FAST gate t4j p1: run → we → lo/hi/lc enable, run net 3.3 ns + two LUTs): the byte and line count has its own copy wx
        // (wy: the same D, start — via the copy start_b, equal to start)
        reg wy /* synthesis syn_preserve = 1 */ = 1'b0;
        // F2-T4 (FAST gate t4j p0: run → srg.c, run load 12): start has its own copy of run (rn: run' = ~st_pw ? 0 : start | run,
        // start — via the copy start_c, equal to start)
        reg rn /* synthesis syn_preserve = 1 */ = 1'b0;
        always @(posedge pclk) rn <= st_pw & (start_c | rn);
        // synthesis translate_off
        always @(posedge pclk) if (rn !== run) $display("DIFFERENCE RN_MISMATCH %t", $time);
        // synthesis translate_on
        always @(posedge pclk)
            wy <= ~st_pw ? 1'b0 : start_b ? ss & ~h_en : run & (h15 | p3 | (~fe & (s_hdr | s_data)));
        assign wec = wy;
        // synthesis translate_off
        always @(posedge pclk) if (wy !== we) $display("DIFFERENCE WY_MISMATCH %t", $time);
        // synthesis translate_on
        // start' = phx & (st_pw ? ~a & (X1 | X2 | X3 | on_d & ~run) : on_d) — three LUT4 stages as explicit primitives, only data
        // inputs (without MUX2_LUT5/6: the net to the mux select input in build t4e p3 — 2.0 ns within one cell); p1p[1] (at the pin,
        // net up to 3 ns) — only in the last stage:
        //   X1 = lastz' = wx ? l14 & fz : lastz;
        //   X2 = pz' | ~ph_ok & pz = s_pause & (pp | ~ph_ok & pz) — pz = 1 only in the pause (set in the pause branch, cleared
        //        together with s_pause by start and the st_pw falling edge, and fe sets s_pause and clears pz), then (s_pause ? pp : ~fe & pz) = s_pause & pp;
        //   X3 = st_pend' = ~ph_ok & (~run | st_pend | lastz) (st_pw = 1);
        //   for each copy k: T = phx & st_pw & ~k, S = phx & (~st_pw | ~k & ~run), Q = T & (X1 | X2 | X3),
        //   start' = Q | p1p[1] & st_on & S (with st_pw = 0: phx & on_d; with st_pw = 1: phx & ~k & (X1 | X2 | X3 | on_d & ~run)).
        wire l1 /* synthesis syn_keep = 1 */, l2 /* synthesis syn_keep = 1 */, l3 /* synthesis syn_keep = 1 */;
        LUT4 #(.INIT(16'hD580)) u1(.F(l1), .I0(wx), .I1(l14), .I2(fz), .I3(lastz));
        // F2-T4 (FAST gate t4m p0: ph_ok → srg.a): u2/u3 have their own copy of ph_ok (phy: the same D ~(wq1 ^ wq2), the same initial 0)
        reg phy /* synthesis syn_preserve = 1 */ = 1'b0;
        always @(posedge pclk) phy <= ~(wq1 ^ wq2);
        // synthesis translate_off
        always @(posedge pclk) if (phy !== ph_ok) $display("DIFFERENCE PHY_MISMATCH %t", $time);
        // synthesis translate_on
        LUT4 #(.INIT(16'h8A88)) u2(.F(l2), .I0(s_pause), .I1(pp), .I2(phy), .I3(pz));
        LUT4 #(.INIT(16'h5551)) u3(.F(l3), .I0(phy), .I1(rn), .I2(st_pend), .I3(lastz));
        wire [2:0] snq, qq; assign qq = {c, b, a};
        genvar sk;
        for (sk = 0; sk < 3; sk = sk + 1) begin : sq
            wire t, sv, q;
            LUT4 #(.INIT(16'h0808)) vt(.F(t), .I0(phx), .I1(st_pw), .I2(qq[sk]), .I3(1'b0));
            LUT4 #(.INIT(16'h222A)) vs(.F(sv), .I0(phx), .I1(st_pw), .I2(qq[sk]), .I3(rn));
            LUT4 #(.INIT(16'hAAA8)) vq(.F(q), .I0(t), .I1(l1), .I2(l2), .I3(l3));
            LUT4 #(.INIT(16'hEAAA)) vn(.F(snq[sk]), .I0(q), .I1(p1p[1]), .I2(st_on), .I3(sv));
        end
        // synthesis translate_off
        always @(posedge pclk) if (pz & ~s_pause) $display("DIFFERENCE PZ_NOT_PAUSE %t", $time);
        // synthesis translate_on
        always @(posedge pclk) begin a <= snq[0]; b <= snq[1]; c <= snq[2]; end
        // synthesis translate_off
        always @(posedge pclk) if (l14 !== ((lo == 4'd14) & hl & lcl)) $display("DIFFERENCE L14_MISMATCH %t", $time);
        always @(posedge pclk) if (wx !== we) $display("DIFFERENCE WX_MISMATCH %t", $time);
        always @(posedge pclk) if (pp !== (ph0 & pl1)) $display("DIFFERENCE PP_MISMATCH %t", $time);
        always @(posedge pclk) if (pl2 !== (pcl == 9'd2)) $display("DIFFERENCE PL2_MISMATCH %t", $time);
        // synthesis translate_on
        assign start = a; assign start_b = b; assign start_c = c;
    end else begin : srn
        assign start   = (st_req | st_pend) & ph_ok;
        assign start_b = ((st_pw_b & ~run) | lastz | pz | st_pend) & ph_ok;
        assign start_c = ((st_pw_c & ~run) | lastz | pz | st_pend) & ph_ok;
        assign wec = we;
    end endgenerate
    // synthesis translate_off
    always @(posedge pclk) if (FRM != 0 && start !== ((st_req | st_pend) & ph_ok)) $display("DIFFERENCE START_MISMATCH %t", $time);
    // synthesis translate_on
    wire ld_set = st_pw & ~start & s_prep & (wc == 4'd2);  // header load (ldh) in the next cycle
    always @(posedge pclk) begin
        wq1 <= w10[0]; wq2 <= wq1; ph_ok <= ~(wq1 ^ wq2);
        st_pend <= st_pw & ~ph_ok & (st_req | st_pend);
        sf <= FRM != 0 && st_src == 2'd1; ss <= st_src == 2'd0; p2z <= p2z_s;
        fl_m1 <= fl_m1_s; fl_nz <= fl_nz_s; fl_m1z <= fl_1_s; lc_inc <= lc + 1'b1; p2 <= {pause, 1'b0};
        pg1 <= ph_g; pg2 <= pg1; pchg <= pg1 != pg2;
        if (pchg) begin pg_seen <= 1'b1; if (pg_seen) lostf <= 1'b1; end      // the first transition is the start after load
        fc_inc <= start & ~fc_clr;
        if (fc_clr) fc <= 16'd0; else if (fc_inc) fc <= fc + 1'b1;
        hfn_n <= fc_clr ? 16'd0 : fc;    // F1-S return 1 (timing): the number for the header is ready one cycle before the frame start; fc between
                                         // starts is stable (changes one cycle after start), fc_clr rises one cycle before the first start
        pld <= {1'b0, p2} + 18'd63;
        pld_l0 <= pld[8:0] == 9'd0; pld_l1 <= pld[8:0] == 9'd1; pld_h0 <= pld[17:9] == 9'd0;   // pld is stable (the pause changes by a write)
        h382 <= hi == 9'd382; lcn <= lc_inc == fl_m1;
        // timestamp: ts3 = word count 3 PCLK cycles before the header load + 10; the first data byte is written 17 cycles
        // after the load, i.e. 20 PCLK cycles = exactly 10 SCLK cycles after the count was taken. F1.4-A: start only in a suitable phase
        // (ph_ok), so the first data byte is always the first half of a word, and the stamp = the count of that word (testbench tb_f1.v, scenario
        // half: stamp − word count = 0 in all phases of the PE1 rise). The checksum xb3 — from the same value as ts3.
        ts1 <= w10; ts2 <= ts1; ts3 <= ts2; xb3 <= ts2[7:0] ^ ts2[15:8] ^ ts2[23:16] ^ ts2[31:24] ^ ts2[39:32];
        xa <= 8'h46 ^ 8'h23 ^ 8'h11 ^ hfl ^ hfn[7:0] ^ hfn[15:8];
        // F1-S return 1 (timing): the header number and flags are taken one cycle after the frame start (start_d) — start fanned out to
        // ~80 registers; the header is loaded no earlier than 3 cycles after start (s_prep, wc = 2), fc grows 2 cycles later
        start_d <= st_pw & start;
        if (start_d) begin hfn <= hfn_n; hfl <= {3'b000, lostf, 4'b0000}; lostf <= 1'b0; end
        if (~st_pw) begin run <= 1'b0; cnt8 <= 8'd0; {s_prep, s_hdr, s_data, s_pause} <= 4'b0000; last <= 1'b0; lastz <= 1'b0; pz <= 1'b0; weh <= 1'b0; end
        else if (start) begin
            run <= 1'b1; s_prep <= ss & h_en; s_data <= ss & ~h_en; s_hdr <= 1'b0; s_pause <= 1'b0; wc <= 4'd0; weh <= 1'b0;
            last <= 1'b0; lastz <= 1'b0; pz <= 1'b0;
        end else begin
            if (we) begin
                last <= (lo == 4'd14) & hl & lcl & fl_nz;     // hl, lcl do not change within a group of 16 bytes
                lastz <= (lo == 4'd14) & hl & lcl & fl_nz & p2z;
            end
            if (fe) begin s_data <= 1'b0; s_hdr <= 1'b0; s_pause <= 1'b1; pz <= 1'b0; weh <= 1'b0; end  // 2·P + 64 cycles
            if (s_prep) begin
                wc <= wc + 1'b1;
                if (wc == 4'd3) begin s_prep <= 1'b0; s_hdr <= 1'b1; wc <= 4'd0; weh <= run; end
            end
            if (s_hdr) begin wc <= wc + 1'b1; if (wc == 4'd15) begin s_hdr <= 1'b0; s_data <= 1'b1; weh <= 1'b0; end end
            if (we_d) cnt8 <= cnt8 + 1'b1;
            if (s_pause) pz <= ph0 & pl1;
        end
    end
    // frame byte and line count (copy st_pw_b, start start_b)
    always @(posedge pclk)
        if (st_pw_b) begin
            if (start_b) begin lo <= 4'd0; lo_e <= 1'b0; hi <= 9'd0; hl <= 1'b0; lc <= 13'd0; lcl <= fl_m1z; end
            else if (wec) begin
                lo <= lo + 1'b1; lo_e <= lo == 4'd14;
                if (lo_e) begin
                    hi <= hl ? 9'd0 : hi + 1'b1; hl <= ~hl & h382;
                    if (hl) begin lc <= lcl ? 13'd0 : lc_inc; lcl <= ~lcl & lcn; end
                end
            end
        end
    // pause count 2·P + 64 cycles (copy st_pw_c, start start_c); stable in the start cycle
    always @(posedge pclk)
        if (st_pw_c & ~start_c) begin
            if (fe) begin {pch, pcl} <= pld; pl0 <= pld_l0; pl1 <= pld_l1; ph0 <= pld_h0; end
            if (s_pause) begin
                pcl <= pcl - 1'b1; pl0 <= pcl == 9'd1; pl1 <= pcl == 9'd2;
                if (pl0) begin pch <= pch - 1'b1; ph0 <= pch == 9'd1; end
            end
        end
    // header: 16 bytes shifted by 8 bits; load — eight copies of ldh (16 bits per copy)
    // bytes 0…15: 46 23 | 0x11 (version 1, kind 1) | flags | number | 40-bit stamp | 0 | FFFF | 0 | checksum
    wire [127:0] hld = {xa ^ xb3, 8'h00, 16'hFFFF, 8'h00, ts3[39:16], ts3[15:0], hfn, hfl, 8'h11, 8'h23, 8'h46};
    wire [135:0] hsx; wire [127:0] hsr;
    assign hsx = {8'h00, hsr};
    genvar gi;
    generate for (gi = 0; gi < 8; gi = gi + 1) begin : hs
        reg ldh /* synthesis syn_preserve = 1 */ = 0; reg [15:0] h = 0;
        always @(posedge pclk) begin ldh <= ld_set; h <= ldh ? hld[16*gi +: 16] : hsx[16*gi + 8 +: 16]; end
        assign hsr[16*gi +: 16] = h;
    end endgenerate
    // byte for the FIFO: header, private part frame or stream data
    // K1-A: "counter" (0x0A00 bit 1) and "0x55" (0x0A07 bit 1) — copies in the PCLK clock, equal to st_cnt and x55 on every PCLK edge
    // (path SCLK → PCLK without data logic): the bus write (wr, wa, wd — SCLK registers) is taken on the middle PCLK edge (wq00, wq07,
    // wdq1), the copy changes on the next one — coinciding with the SCLK edge on which the register itself changes (ec — "the next PCLK
    // edge coincides with an SCLK edge": w10[0] changes on SCLK edges, wq1 is its PCLK copy, they are equal before a coinciding edge)
    // The address compare is done in advance, in the SCLK clock (a00, a07): mcb_bus sets wa/wd 2 SCLK cycles before the wr pulse and does not change
    // them until the next strobe, and a strobe is no shorter than 2 + 2 SCLK cycles (spec, lines "low level" and "high level";
    // mcb_bus.v:52, 72) — so in the wr cycle a00 = (wa == 0x0A00) of the same wa. The testbench tb_out_eq.v applies writes the same way.
    reg a00 = 0, a07 = 0, wd1s = 0;
    always @(posedge sclk) begin a00 <= wa == 16'h0A00; a07 <= wa == 16'h0A07; wd1s <= wd[1]; end
    reg wq00 = 0, wq07 = 0, wdq1 = 0, cnt_p = 0, x55_p = 0;
    wire ec = ~(w10[0] ^ wq1);
    always @(posedge pclk) begin
        wq00 <= wr & a00; wq07 <= wr & a07; wdq1 <= wd1s;
        if (ec) begin if (wq00) cnt_p <= wdq1; if (wq07) x55_p <= wdq1; end
    end
    wire [7:0] dsrc = (cnt_p ? cnt8 : st_m) ^ (x55_p ? 8'h55 : 8'h00);   // 0x0A07 bit 1
    wire fw0 = sf ? frm_we & st_p : we;
    wire [7:0] fdc = weh ? hsr[7:0] : dsrc;               // weh = we_h (register)
    // K1-B (FRM ≠ 0, FAST timing): the private part frame byte — in its own register (fdf_r, no logic: the path from the private part is
    // routing only), the sf select — after the registers, by sfd = sf one cycle ago: sfd ? fdf_r : fd_r = the old fd_r (sf ? frm_din : fdc) on every
    // edge (testbench tb_out_eq.v). With FRM = 0 sf = 0 — the old expression (the OSNOVA build is the same). F2-Z: with FRM ≠ 0 fdf_r/sfd
    // are replaced by stage A (sa_f, sa_s; below), fd0 is unused.
    wire [7:0] fd0 = FRM != 0 ? fdc : sf ? frm_din : fdc;
    // K1-A: FIFO write registers — copies: fw_r (enable) — 5 (per group of eight cells and the pointer), on_q ("FIFO enabled",
    // = st_p) — per group of eight cells, fd_r (byte) — per half of the cells (the byte is a complex function: a copy per group of eight would move it
    // away from the logic, builds o2 K1-A −16…−28 %)
    // F2-Z (FRM ≠ 0, defect F2-E2: bit 7 of cell 10 at 1000 MS/s; path fd_r → sfd select (16 loads) → mem, slack 0.762 ns out of 8):
    // the FIFO write input — two PCLK stages later, all at once (byte, enable, "FIFO enabled", "drain").
    //  * stage A (sa_*) — the components of the old fd_r/fw_r, each no deeper than one LUT: sa_d = dsrc, sa_h = header byte,
    //    sa_w = weh, sa_f = frm_din (routing only), sa_s = sf, sa_ff/sa_fs — "frame"/"stream" enable with st_p;
    //  * stage B (sb_*) — one copy: the select (the old byte fd_r/fdf_r by sfd and the old fw_r), st_p and "drain" one cycle ago;
    //  * stage C — copies without logic (routing to the cells only): fd_r (byte) — per group of eight cells (4), fw_r (5), on_q (4), on_p
    //    (write pointer and read side), fls_p.
    // Stage C in cycle t + 2 = the old fdq/fwq/onq/st_p/fls in cycle t: the FIFO gets the same sequence of writes 2 PCLK cycles
    // later; the content and byte order on the bus are the same (testbench tb_out_eq.v, LAT = 2 with FRM 1: the old mcb_out with two stages at the
    // FIFO input versus the new one cycle for cycle). With FRM = 0 — the old expressions (registers sa_*/sb_* are unused and not in the build).
    reg [7:0] sa_d = 0, sa_h = 0, sa_f = 0; reg sa_w = 0, sa_s = 0, sa_ff = 0, sa_fs = 0;
    reg [7:0] sb_d = 0; reg sb_w = 0, sb_on = 0, sb_fl = 0, fls_p = 0; wire on_p;
    always @(posedge pclk) begin
        sa_d <= dsrc; sa_h <= hsr[7:0]; sa_w <= weh; sa_f <= frm_din; sa_s <= sf;
        sa_ff <= frm_we & st_p; sa_fs <= we & st_p;
        sb_d <= sa_s ? sa_f : sa_w ? sa_h : sa_d;      // = the old fd_r / fdf_r by sfd (one cycle ago)
        sb_w <= sa_s ? sa_ff : sa_fs;                  // = the old fw_r
        sb_on <= st_p; sb_fl <= (sf & frm_end) | (ss & s_pause); fls_p <= sb_fl;
    end
    generate if (FRM != 0) begin : onc
        reg q /* synthesis syn_preserve = 1 */ = 0;        // copy of sb_on (the same D as on_q)
        always @(posedge pclk) q <= sb_on;
        assign on_p = q;
    end else begin : onn
        assign on_p = 1'b0;
    end endgenerate
    wire [7:0] fdb = sb_d; wire fwb = sb_w;
    // F2-T4 (review F2-T3: FIFO input PCLK wq.fw_r/on_q → mem 1.052 ns in 0xF2ED; FAST gate t4k p1: on_q → mem): with FRM ≠ 0 each
    // half of a group of eight cells (4 cells) has its own copies of enable and "FIFO enabled" — fwq[5 + k], onq[4 + k] for cells 8k + 4…8k + 7
    // (the same D as fw_r/on_q); with FRM = 0 — the same signals (the OSNOVA build is the same).
    wire [8:0] fwq; wire [31:0] fdq; wire [7:0] onq;
    generate if (FRM != 0) begin : wh
        reg [3:0] f2 /* synthesis syn_preserve = 1 */ = 4'd0, o2 /* synthesis syn_preserve = 1 */ = 4'd0;
        always @(posedge pclk) begin f2 <= {4{fwb}}; o2 <= {4{sb_on}}; end
        assign fwq[8:5] = f2; assign onq[7:4] = o2;
    end else begin : whn
        assign fwq[8:5] = fwq[3:0]; assign onq[7:4] = onq[3:0];
    end endgenerate
    generate for (gi = 0; gi < 5; gi = gi + 1) begin : wq
        reg fw_r /* synthesis syn_preserve = 1 */ = 0;
        always @(posedge pclk) fw_r <= FRM != 0 ? fwb : fw0 & st_p;
        assign fwq[gi] = fw_r;
        if (gi < 4) begin : dq
            reg on_q /* synthesis syn_preserve = 1 */ = 0;
            always @(posedge pclk) on_q <= FRM != 0 ? sb_on : on_d;
            assign onq[gi] = on_q;
        end
        if (gi < (FRM != 0 ? 4 : 2)) begin : dd
            reg [7:0] fd_r /* synthesis syn_preserve = 1 */ = 0;
            always @(posedge pclk) fd_r <= FRM != 0 ? fdb : fd0;
            assign fdq[8*gi +: 8] = fd_r;
        end
    end endgenerate
    generate if (FRM == 0) begin : fq0
        assign fdq[31:16] = 16'd0;
    end endgenerate
    wire on_f = FRM != 0 ? on_p : st_p;
    wire fls_f = FRM != 0 ? fls_p : (sf & frm_end) | (ss & s_pause);
    wire [7:0] nd; wire nhs, nvs, ck;
    reg [1:0] p1m = 0;
    mcb_fifo #(.FRM(FRM)) ff(.wclk(pclk), .on(on_f), .onq(onq), .weq(fwq), .dinq(fdq), .rclk(m3s), .fl(st_fl), .fls(fls_f), .sel_a(sel_a),
        .asel(p1m[0]), .alt_m(bus_rd), .alt_o(osc_rq), .ck(ck), .hs1(nhs), .vs1(nvs), .d1(nd));   // ck — PE0 clock (a ^ b)

    // ---- output: register in the pin (m3s), the select is already in mcb_fifo (d1)
    reg [7:0] pq = 0; reg hq = 0, vq = 0;
    always @(posedge m3s) begin p1m <= {p1m[0], pe1}; pq <= nd; hq <= nhs; vq <= nvs; end
    assign pe_q = pq; assign hs_q = hq; assign vs_q = vq;
    IODELAY #(.C_STATIC_DLY(PCK_DLY)) pe0_dly(.DI(ck), .SDTAP(pk_dyn), .SETN(pk_dir), .VALUE(pk_val), .DO(pe0_o), .DF());
endmodule

// Output FIFO — s9_fifo (FLS = 1, variant F) unchanged, except:
//  * frame flag: after the last line of a frame it stays low until the first byte of the next frame is read (previously —
//    only the 32-cycle line pause); with back-to-back data the behaviour is the same as before;
//  * read is enabled only when the FCLK/3 clock is selected (sel_a, through 2 registers): on the OSC clock the FIFO is in reset;
//  * register read byte with PE1 = 0: from the SCLK bus (alt_m) or the OSC decoder (alt_o) — select before register d1 (sel_a).
// K1-A: write inputs — as copies (onq, weq: group k of eight cells — onq[k], weq[k]; dinq: half h — dinq[8h +: 8]; pointer — on, weq[4]);
// the function is the same as the F1.4 FIFO (testbench tb_out_eq.v).
module mcb_fifo #(parameter integer FRM = 0) (input wclk, input on, input [7:0] onq, input [8:0] weq, input [31:0] dinq, input rclk, input [12:0] fl, input fls,
                 input sel_a, input asel, input [7:0] alt_m, input [7:0] alt_o, output ck,
                 output reg hs1 = 0, output reg vs1 = 0, output reg [7:0] d1 = 0);
    reg hs0 = 0, vs0 = 0; reg v1 = 0;
    reg [12:0] lc = 0, lc_inc = 13'd1, fl_m1 = 0; reg lc_last = 0, vgap = 0;
    reg lc_lv /* synthesis syn_preserve = 1 */ = 0;          // F2-T4: copy of lc_last (the same D) for vgc
    reg [7:0] mem [0:31] /* synthesis syn_ramstyle = "registers" */;   // F1.1 (No. 207): memory as registers, not SSRAM: in an SSRAM block Gowin does not set the RESET bit on neighbouring flip-flops, they come up as 1
    reg [5:0] wp = 0, wg = 0, rp = 0, rg = 0, rgn = 6'd1, rg2 = 6'd3, rg3 = 6'd2, rg4 = 6'd6, wg1 = 0;   // rgN = Gray(rp + N)
    reg [3:0] c = 0;
    // F2-R3 (FRM ≠ 0, m3s path slack ≥ 20 %): a second copy of c (one D) — for ne_y, ne_s, ne_x2, ne_y2 and differences x_2, x_3 (load
    // of bit c — 13 inputs); the first — ne, ne_p, ne_a, ne_x, ne_v, x_0, x_1. With FRM = 0 — c itself (the OSNOVA build is the same).
    wire [3:0] c2;
    reg fs1 = 0, fs2 = 0, rd_p = 0;
    // K1-V (FRM ≠ 0, FAST timing): fs2 — four copies (one D: fs1), a copy per pair of ne copies and per difference x_k; with FRM = 0 —
    // fs2 itself (the OSNOVA build is the same)
    wire [3:0] fsq;
    generate if (FRM != 0) begin : fsc
        reg q0 /* synthesis syn_preserve = 1 */ = 0, q1 /* synthesis syn_preserve = 1 */ = 0,
            q2 /* synthesis syn_preserve = 1 */ = 0, q3 /* synthesis syn_preserve = 1 */ = 0;
        always @(posedge rclk) begin q0 <= fs1; q1 <= fs1; q2 <= fs1; q3 <= fs1; end
        assign fsq = {q3, q2, q1, q0};
    end else begin : fsn
        assign fsq = {4{fs2}};
    end endgenerate
    wire sl2a;                                              // F2-R3: copy of sl2 for altr (FRM ≠ 0)
    wire [5:0] wn = wp + 1'b1, rn = rp + 1'b1, r5 = rp + 3'd5;
    // ---- write: pointer (Gray — for the read side) and the one-hot ring oh = 1 << wp[4:0] (reset and step — the same as wp)
    reg [31:0] oh = 32'd1;
    always @(posedge wclk)
        if (~on) begin wp <= 0; wg <= 0; end
        else if (weq[4]) begin wp <= wn; wg <= wn ^ (wn >> 1); end
    // F2-T4: enable and "enabled" of cell j — the copy of group j >> 3 (low half) or its own copy of the half (FRM ≠ 0)
    wire [31:0] cel_on, cel_we;
    genvar cj;
    generate for (cj = 0; cj < 32; cj = cj + 1) begin : cw
        assign cel_on[cj] = (FRM != 0 && (cj & 4)) ? onq[4 + (cj >> 3)] : onq[cj >> 3];
        assign cel_we[cj] = (FRM != 0 && (cj & 4)) ? weq[5 + (cj >> 3)] : weq[cj >> 3];
    end endgenerate
    integer wj;
    always @(posedge wclk)
        for (wj = 0; wj < 32; wj = wj + 1) begin
            if (~cel_on[wj]) oh[wj] <= wj == 0; else if (cel_we[wj]) oh[wj] <= oh[(wj + 31) & 31];
            if (cel_on[wj] & cel_we[wj] & oh[wj]) mem[wj] <= FRM != 0 ? dinq[8 * (wj >> 3) +: 8] : dinq[8 * (wj >> 4) +: 8];   // F2-Z: with FRM ≠ 0 — byte per group of eight
        end
    // ---- read (rclk = m3s). Copies of on2 (one D: on1 & sl2): on2 — c and ne*, xd[k].g — difference x_k, on2_r — pointers, on2b —
    // byte and line count, on2_v — flags, on2c/on2d — stage 1 (addresses a/b), on2f — byte d0r.
    reg on1 = 0, sl1 = 0, sl2 = 0;
    reg on2 = 0, on2_r /* synthesis syn_preserve = 1 */ = 0,
        on2b /* synthesis syn_preserve = 1 */ = 0, on2_v /* synthesis syn_preserve = 1 */ = 0;
    // F2-T4 (FRM ≠ 0; FAST gates: read resets with loads up to 57 inputs — on2b → vgap_f/lo_last/il, on2d → b2 — net 2…5 ns depending on
    // placement): copies of on2b per register group (on2e — hc and vgc, on2t — stc, on2i — copies of il), each with the same D on1 & sl2.
    // A register tree (copies from the root one cycle later) was checked and rejected: the internal read is enabled one m3s cycle later, and on
    // a start without a header the first byte comes out one cycle later than before (testbench tb_out_eq.v, FRM 1 — 8 of 8 runs differ).
    // F2-T4 (FAST gates: sl2 → rs[k].ac.oc/od, net up to 4 ns at placement p0/p3): the oc/od resets of the halves have their own copies of sl2 (so[0] —
    // groups of eight 0…3, so[1] — 4…7), the same D sl1 (like sl2a for altr, F2-R3); sel_a — clock select, changes only on a mode change.
    wire [4:0] ot; wire [1:0] sow;
    generate if (FRM != 0) begin : soc
        reg [1:0] so /* synthesis syn_preserve = 1 */ = 2'b00;
        always @(posedge rclk) so <= {2{sl1}};
        assign sow = so;
    end else begin : son
        assign sow = {2{sl2}};
    end endgenerate
    assign ot = {on1 & sl2, on1 & sow[1], on1 & sow[0], on1 & sl2, on1 & sl2};
    reg on2e /* synthesis syn_preserve = 1 */ = 0, on2t /* synthesis syn_preserve = 1 */ = 0, on2i /* synthesis syn_preserve = 1 */ = 0;
    // OSNOVA (FRM = 0): no copies — the block only with FRM ≠ 0 (otherwise syn_preserve left extra flip-flops, OSNOVA not byte for byte)
    generate if (FRM != 0) begin : o2c
        always @(posedge rclk) begin on2e <= ot[4]; on2t <= ot[4]; on2i <= ot[4]; end
    end endgenerate
    // F1.4-A / K1-A: copies of ne and il (one D and initial value): ne — flags and d0r, ne_p/il_p — pointers, xd[k].n/il_ck —
    // difference x, ne_a/il_a — byte and line count, ne_x/il_x and ne_y/il_y — stage 1 (addresses a / addresses b), ne_s/il_s — stage 2 select (sel)
    reg ne = 0, ne_p /* synthesis syn_preserve = 1 */ = 0, ne_a /* synthesis syn_preserve = 1 */ = 0,
        ne_x /* synthesis syn_preserve = 1 */ = 0, ne_y /* synthesis syn_preserve = 1 */ = 0, ne_s /* synthesis syn_preserve = 1 */ = 0,
        ne_x2 /* synthesis syn_preserve = 1 */ = 0, ne_y2 /* synthesis syn_preserve = 1 */ = 0;
    reg il_c0 /* synthesis syn_preserve = 1 */ = 1, il_c1 /* synthesis syn_preserve = 1 */ = 1,
        il_c2 /* synthesis syn_preserve = 1 */ = 1, il_c3 /* synthesis syn_preserve = 1 */ = 1;   // copies of il for differences x_k
    wire [3:0] icv = {il_c3, il_c2, il_c1, il_c0};
    reg il = 1, il_p /* synthesis syn_preserve = 1 */ = 1, il_a /* synthesis syn_preserve = 1 */ = 1,
        il_x /* synthesis syn_preserve = 1 */ = 1, il_y /* synthesis syn_preserve = 1 */ = 1, il_s /* synthesis syn_preserve = 1 */ = 1,
        il_x2 /* synthesis syn_preserve = 1 */ = 1, il_y2 /* synthesis syn_preserve = 1 */ = 1;
    reg v = 0, lo_last = 0, h383 = 0, h385 = 0;
    reg [3:0] lo = 0; reg [8:0] hi = 0, hi_inc = 9'd1; reg [1:0] hp383 = 0, hp385 = 0; reg [7:0] lcp = 0; reg [1:0] lq = 0;
    // per-bit pointer difference: x_k = rg_k ^ w2c (w2c — the second register of the Gray write pointer, previously four copies); D —
    // the next values: rg_k — reset / step (rg_{k+1}) / hold, w2c — wg1. Initial values — rg_k at load (w2c = 0).
    // Each difference x_k has its own copies of on2 (g), il (ic) and ne (nc): copy load — 6 bits.
    wire [23:0] rgc = {rg3, rg2, rgn, rg}, rgs = {rg4, rg3, rg2, rgn};   // rg_k and rg_{k+1}
    wire [23:0] xk; localparam [23:0] XI = {6'd2, 6'd3, 6'd1, 6'd0};
    wire [3:0] nc;
    // F2-T (FRM ≠ 0, 0xF2ED): byte availability — without a select by step before the register. Previously x_k = (step ? rg_{k+1} : rg_k) ^ wg1 —
    // six inputs in the D of register x, and the path n → x (n — a copy of ne, step = il & ne) went through two LUTs: the slack depended on placement
    // (in 0xF2EA 0.9 ns — 1 build of 58, in 0xF2EC the best 0.892). Now (same function, cycle for cycle — testbenches tb_out_eq.v, tb_fifo_cdc.v):
    //   stage 1: av.p[m][j] = |(((g ? rg_m : XI_m) ^ wg1)[2j +: 2]) — a pair of difference bits, m = 0…4 (rg4 = Gray(rp + 4) already exists),
    //              j = 0…2: one LUT5 (g, two bits of rg_m, two bits of wg1); st = g & il & ne — the step of this cycle (a copy per group);
    //   stage 2: c_k = on2 & (st ? o_{k+1} : o_k), o_m = |av.p[m] — LUT4 × 2 + MUX2_LUT5 by st in one CLS, reset by on2 (previously
    //              c = on2 & |x_k — two LUTs from x, and x — two LUTs from n). The select by step is after the register: n → st — one LUT.
    // Stages — as explicit primitives (LUT4, MUX2_LUT5; like mcb_word R1_MUX): each register has its own LUTs in its CLS — synthesis does not merge
    // identical LUTs of the copies into one with a distant load (this happened with seln and o_m: net LUT → register up to 2.3 ns).
    // c — its own for each of the four groups of ne copies (group k — copies of its own fsq[k]): load of bit c — 3…4 inputs.
    // FIFO depth and slack as before: c(t+2) equals the old c(t+2) for any inputs (g = 0: st = 0, p — from XI, like the old x).
    // With FRM = 0 — the old x and c (the OSNOVA build is the same).
    wire [15:0] cva; wire [3:0] ildv;
    wire [3:0] llq, h3q, h5q;                               // FRM ≠ 0: copies of lo_last, h383, h385 per group (block hc below)
    wire [14:0] avp;
    wire [29:0] rga = {rg4, rg3, rg2, rgn, rg};
    localparam [29:0] XA = {6'd6, 6'd2, 6'd3, 6'd1, 6'd0};
    generate if (FRM != 0) begin : av
        reg gp /* synthesis syn_preserve = 1 */ = 0;   // copy of g (one D: on1 & sl2) for stage 1
        reg [14:0] p /* synthesis syn_preserve = 1 */ = 0;
        always @(posedge rclk) gp <= ot[1];
        // bit p — as explicit primitives of one CLS (LUT4 × 2 + MUX2_LUT5 by gp): synthesis does not share LUTs between bits and copies
        genvar mj;
        for (mj = 0; mj < 15; mj = mj + 1) begin : q
            localparam integer M = mj / 3, J = mj % 3;
            wire l1, l0, d;
            LUT4 #(.INIT(16'h7BDE)) u1(.F(l1), .I0(rga[6*M + 2*J]), .I1(rga[6*M + 2*J + 1]), .I2(wg1[2*J]), .I3(wg1[2*J + 1]));
            LUT4 #(.INIT(16'h7BDE)) u0(.F(l0), .I0(XA[6*M + 2*J]), .I1(XA[6*M + 2*J + 1]), .I2(wg1[2*J]), .I3(wg1[2*J + 1]));
            MUX2_LUT5 x(.O(d), .I0(l0), .I1(l1), .S0(gp));
            always @(posedge rclk) p[mj] <= d;
        end
        assign avp = p;
    end else begin : avn
        assign avp = 15'd0;
    end endgenerate
    genvar kk;
    generate for (kk = 0; kk < 4; kk = kk + 1) begin : xd
        reg g /* synthesis syn_preserve = 1 */ = 0, n /* synthesis syn_preserve = 1 */ = 0;
        wire ic = icv[kk];
        wire [3:0] cv;
        wire [3:0] cq = FRM != 0 ? cv : kk < 2 ? c : c2;
        wire ndw, ildw;                                     // FRM ≠ 0: the next n and il_c (primitives, mcb_nd / mcb_ild)
        reg [5:0] x = XI[6*kk +: 6];
        always @(posedge rclk) begin
            g <= ot[1];
            n <= ~on2 ? 1'b0 : FRM != 0 ? ndw : fsq[kk] ? (cq[0] & ~n & ~rd_p) : &cq;
            x <= (~g ? XI[6*kk +: 6] : (ic & n) ? rgs[6*kk +: 6] : rgc[6*kk +: 6]) ^ wg1;
        end
        assign xk[6*kk +: 6] = x;
        if (FRM != 0) begin : a
            reg st /* synthesis syn_preserve = 1 */ = 0;
            reg [3:0] c /* synthesis syn_preserve = 1 */ = 0;
            always @(posedge rclk) st <= g & ic & n;
            genvar m;
            for (m = 0; m < 4; m = m + 1) begin : cb
                wire o0, o1, d;
                LUT4 #(.INIT(16'hFEFE)) u0(.F(o0), .I0(avp[3*m]), .I1(avp[3*m + 1]), .I2(avp[3*m + 2]), .I3(1'b0));
                LUT4 #(.INIT(16'hFEFE)) u1(.F(o1), .I0(avp[3*m + 3]), .I1(avp[3*m + 4]), .I2(avp[3*m + 5]), .I3(1'b0));
                MUX2_LUT5 x(.O(d), .I0(o0), .I1(o1), .S0(st));
                always @(posedge rclk) if (~on2) c[m] <= 1'b0; else c[m] <= d;
            end
            mcb_nd nd(.c(c), .self(n), .rd_p(rd_p), .f(fsq[kk]), .d(ndw));
            mcb_ild ild(.own(ic), .lo_last(llq[kk]), .h383(h3q[kk]), .h385(h5q[kk]), .s(n), .d(ildw));
            assign cv = c;
        end else begin : b
            assign cv = kk < 2 ? c : c2; assign ndw = 1'b0; assign ildw = 1'b1;
        end
        assign cva[4*kk +: 4] = cv; assign ildv[kk] = ildw;
    end endgenerate
    wire [5:0] x0 = xk[5:0], x1 = xk[11:6], x2 = xk[17:12], x3 = xk[23:18];
    // F2-T (FRM ≠ 0): the second copy of c (F2-R3) is not needed — each group of ne copies has its own c (xd[k].a.c)
    generate if (FRM != 0) begin : c2c
        reg s /* synthesis syn_preserve = 1 */ = 0;
        always @(posedge rclk) s <= sl1;
        assign c2 = c; assign sl2a = s;
    end else begin : c2n
        assign c2 = c; assign sl2a = sl2;
    end endgenerate
    wire adv = ~il_a | ne_a;
    wire [12:0] lcu;                                        // F2-T4: line count (lcg below)
    // F2-T4 (FRM ≠ 0; FAST gates: lo → copies of lo_last (ll, lh), load of the lo bits ~10 LUTs): "lo = 14" — as ready registers q14
    // (two copies): lo changes only with on2b — by reset to 0 or by a step on adv, so (lo' = 14) = on2b & (adv ? lo = 13 : lo = 14).
    wire [1:0] q14;
    generate if (FRM != 0) begin : q14c
        // e13, e14 — compares of lo (LUT4), the select by adv = ~il_a | ne_a — its own LUT4 per copy (not the shared adv with load 13), reset
        // on2b — at the register.
        reg [1:0] q /* synthesis syn_preserve = 1 */ = 2'b00;
        wire e13, e14; wire [1:0] qd;
        LUT4 #(.INIT(16'h2000)) u13(.F(e13), .I0(lo[0]), .I1(lo[1]), .I2(lo[2]), .I3(lo[3]));
        LUT4 #(.INIT(16'h4000)) u14(.F(e14), .I0(lo[0]), .I1(lo[1]), .I2(lo[2]), .I3(lo[3]));
        LUT4 #(.INIT(16'hF2D0)) m0(.F(qd[0]), .I0(il_a), .I1(ne_a), .I2(e13), .I3(e14));
        LUT4 #(.INIT(16'hF2D0)) m1(.F(qd[1]), .I0(il_a), .I1(ne_a), .I2(e13), .I3(e14));
        always @(posedge rclk) if (~on2b) q <= 2'b00; else q <= qd;
        assign q14 = q;
        // synthesis translate_off
        always @(posedge rclk) if (q !== {2{lo == 4'd14}}) $display("DIFFERENCE Q14_MISMATCH %t", $time);
        // synthesis translate_on
    end else begin : q14n
        // OSNOVA: q14 is unused; a compare lo = 14 here (even without a load) changed the OSNOVA synthesis (synthesis testbench osS, F2-T4)
        assign q14 = 2'b00;
    end endgenerate
    // F2-T (FRM ≠ 0): lo_last, h383, h385 — four copies each (the same D), a copy per group k (copies of il with s from group k): copy load
    // ~7 inputs instead of ~29 (in build p3 the path h383 → il_s went through a 3.7 ns net)
    generate if (FRM != 0) begin : hc
        reg [3:0] ll /* synthesis syn_preserve = 1 */ = 0, h3 /* synthesis syn_preserve = 1 */ = 0, h5 /* synthesis syn_preserve = 1 */ = 0;
        always @(posedge rclk) begin
            h3 <= {4{&hp383}}; h5 <= {4{&hp385}};
            if (~on2e) ll <= 4'd0; else if (adv) ll <= {4{q14[0]}};
        end
        assign llq = ll; assign h3q = h3; assign h5q = h5;
    end else begin : hcn
        assign llq = {4{lo_last}}; assign h3q = {4{h383}}; assign h5q = {4{h385}};
    end endgenerate
    // c for the ne copies: group k — copies of its own fsq[k] (FRM ≠ 0 — c of its own group; FRM = 0 — c and c2, as before)
    wire [3:0] cn0 = FRM != 0 ? cva[3:0] : c, cn1 = FRM != 0 ? cva[7:4] : c, cn2 = FRM != 0 ? cva[11:8] : c2,
               cn3 = FRM != 0 ? cva[15:12] : c2;
    // F2-T (FRM ≠ 0): the next values of the ne and il copies — as primitives (mcb_nd, mcb_ild), each copy has its own; nx/ix — in the order
    // {ne_y2, ne_x2, ne_s, ne_y, ne_x, ne_a, ne_p, ne}, il — likewise; an il copy takes its own ne (the ne copies are equal — one D).
    wire [7:0] nx, ix;
    generate if (FRM != 0) begin : nec
        wire [7:0] nq = {ne_y2, ne_x2, ne_s, ne_y, ne_x, ne_a, ne_p, ne}, iq = {il_y2, il_x2, il_s, il_y, il_x, il_a, il_p, il};
        wire [31:0] cg = {cn3, cn3, cn2, cn2, cn1, cn1, cn0, cn0};
        genvar e;
        for (e = 0; e < 8; e = e + 1) begin : k
            mcb_nd nd(.c(cg[4*e +: 4]), .self(nq[e]), .rd_p(rd_p), .f(fsq[e / 2]), .d(nx[e]));
            mcb_ild ild(.own(iq[e]), .lo_last(llq[e / 2]), .h383(h3q[e / 2]), .h385(h5q[e / 2]), .s(nq[e]), .d(ix[e]));
        end
    end else begin : nen
        assign nx = 8'd0; assign ix = 8'hFF;
    end endgenerate
    always @(posedge rclk) begin
        on1 <= on; sl1 <= sel_a; sl2 <= sl1;
        on2 <= ot[0]; on2_r <= ot[0]; on2b <= ot[4]; on2_v <= on1 & sl2;
        wg1 <= wg; fs1 <= fls; fs2 <= fs1;
        c <= on2 ? {|x3, |x2, |x1, |x0} : 4'd0;
        rd_p <= ne;
        // ne copies — each from its own value (one D: the copies are equal)
        if (~on2) begin ne <= 0; ne_p <= 0; ne_a <= 0; ne_x <= 0; ne_y <= 0; ne_s <= 0; ne_x2 <= 0; ne_y2 <= 0; end
        else begin
            ne   <= fsq[0] ? (cn0[0] & ~ne   & ~rd_p) : &cn0;
            ne_p <= fsq[0] ? (cn0[0] & ~ne_p & ~rd_p) : &cn0;
            ne_a <= fsq[1] ? (cn1[0] & ~ne_a & ~rd_p) : &cn1;
            ne_x <= fsq[1] ? (cn1[0] & ~ne_x & ~rd_p) : &cn1;
            ne_y <= fsq[2] ? (cn2[0] & ~ne_y & ~rd_p) : &cn2;
            ne_s <= fsq[2] ? (cn2[0] & ~ne_s & ~rd_p) : &cn2;
            ne_x2 <= fsq[3] ? (cn3[0] & ~ne_x2 & ~rd_p) : &cn3;
            ne_y2 <= fsq[3] ? (cn3[0] & ~ne_y2 & ~rd_p) : &cn3;
            if (FRM != 0) {ne_y2, ne_x2, ne_s, ne_y, ne_x, ne_a, ne_p, ne} <= nx;
        end
        hp383 <= {hi[8:6] == 3'b101, hi[5:0] == 6'b111111}; hp385 <= {hi[8:6] == 3'b110, hi[5:0] == 6'b000001};
        // F2-T4 (FRM ≠ 0; FAST gates: lcp → lc_last and lc → lcp — compare and AND of eight bits in two LUT stages, nets up to 3 ns): three
        // stages of one LUT each — lcp (2 bits of lc each, fl ≠ 0), lq (AND of 4), lc_last = &lq; lc_last is one cycle later than before (3 cycles
        // from lc). This is allowed: lc_last is taken only in the cycle of a line event (lcg, vgc), lc is stable between events (once per line,
        // 384 · 16 bytes), the frame length fl changes by a write of 0x0A03 (testbench tb_out_eq.v also writes it on the fly). With FRM = 0 — as before.
        lcp <= {fl != 0, lcu[12] == fl_m1[12], lcu[11:10] == fl_m1[11:10], lcu[9:8] == fl_m1[9:8], lcu[7:6] == fl_m1[7:6],
                lcu[5:4] == fl_m1[5:4], lcu[3:2] == fl_m1[3:2], lcu[1:0] == fl_m1[1:0]}; hi_inc <= hi + 1'b1;
        h383 <= &hp383; h385 <= &hp385;
        lq <= {&lcp[7:4], &lcp[3:0]};
        fl_m1 <= fl - 1'b1; lc_last <= FRM != 0 ? &lq : &lcp; lc_inc <= lcu + 1'b1;
    end
    // F2-T4 (FRM ≠ 0; FAST gates: paths ne_a/il_a/lo_last → lc — the enable of 13 lc flip-flops by one LUT from signals with a large
    // load): the line count lc — one cycle later, by the ready event register lev (= adv & lo_last & h383, the same reset on2b) and
    // lc_last taken in the same cycle (llc). lc is needed only via lcp → lc_last (3 cycles), and lc_last is taken only in the event cycle
    // (here and in vgc); events come no more often than once per line (384 · 16 bytes), lc is stable between them — lc_last in the event cycle is the same
    // (testbenches tb_out_eq.v, tb_fifo_cdc.v). With FRM = 0 — the old lc (the OSNOVA build is the same).
    generate if (FRM != 0) begin : lcg
        reg lev = 1'b0, llc = 1'b0; reg [12:0] q = 13'd0;
        always @(posedge rclk)
            if (~on2b) begin lev <= 1'b0; q <= 13'd0; end
            else begin lev <= adv & lo_last & h383; llc <= lc_last; if (lev) q <= llc ? 13'd0 : lc_inc; end
        assign lcu = q;
    end else begin : lcn
        assign lcu = lc;
    end endgenerate
    // byte and line count (on2b, ne_a, il_a); F2-T4 (FRM ≠ 0): copies of il — reset by their own copy on2i (the same D as on2b),
    // as the last assignment of the block (overrides the reset branch on on2b)
    always @(posedge rclk) begin
        if (~on2b) begin lo <= 0; hi <= 0; {il, il_p, il_a, il_x, il_y, il_s, il_x2, il_y2} <= 8'hFF; {il_c3, il_c2, il_c1, il_c0} <= 4'hF; lo_last <= 0; lc <= 0; vgap <= 0; end
        else begin
            if (adv) begin
                lo <= lo + 1'b1; lo_last <= lo == 4'd14;
                if (lo_last) begin
                    hi <= h385 ? 9'd0 : hi_inc;
                    if (h383) begin
                        {il, il_p, il_a, il_x, il_y, il_s, il_x2, il_y2} <= 8'h00; {il_c3, il_c2, il_c1, il_c0} <= 4'h0;
                        if (lc_last) begin vgap <= 1; lc <= 0; end else lc <= lc_inc;
                    end
                    if (h385) begin {il, il_p, il_a, il_x, il_y, il_s, il_x2, il_y2} <= 8'hFF; {il_c3, il_c2, il_c1, il_c0} <= 4'hF; end
                end
            end
            if (il_a & ne_a & ~(lo_last & h383)) vgap <= 0;
        end
        if (FRM != 0) begin
            if (~on2i) begin {il_y2, il_x2, il_s, il_y, il_x, il_a, il_p, il} <= 8'hFF; {il_c3, il_c2, il_c1, il_c0} <= 4'hF; end
            else begin {il_y2, il_x2, il_s, il_y, il_x, il_a, il_p, il} <= ix; {il_c3, il_c2, il_c1, il_c0} <= ildv; end
        end
    end
    // K1-V (FRM ≠ 0, FAST timing): vgap — its own copy (vgap_f) from its own copies of ne_a and il_a (ne_v, il_v: the same D and initial
    // values) — the vgap enable does not wait for the shared ne_a/il_a (load ~30); with FRM = 0 — the old vgap (the OSNOVA build is the same)
    wire vgap_u;
    generate if (FRM != 0) begin : vgc
        reg ne_v /* synthesis syn_preserve = 1 */ = 0, il_v /* synthesis syn_preserve = 1 */ = 1, vgap_f = 0;
        // F2-T4: lh = llq[1] & h3q[1] as a ready register (D — their D: ll' = ~on2e ? 0 : adv ? lo == 14 : ll, h3' = &hp383)
        reg lh = 1'b0;
        always @(posedge rclk) lh <= on2e & ((~il_v | ne_v) ? q14[0] : llq[1]) & (&hp383);   // F2-T4: step — via the copy il_v/ne_v (= il_a/ne_a), not adv
        // synthesis translate_off
        always @(posedge rclk) if (lh !== (llq[1] & h3q[1])) $display("DIFFERENCE LH_MISMATCH %t", $time);
        // synthesis translate_on
        wire adv_v = ~il_v | ne_v;
        wire nvd, ivd;
        mcb_nd nd(.c(cn1), .self(ne_v), .rd_p(rd_p), .f(fsq[1]), .d(nvd));
        mcb_ild ild(.own(il_v), .lo_last(llq[1]), .h383(h3q[1]), .h385(h5q[1]), .s(ne_v), .d(ivd));
        always @(posedge rclk) begin
            if (~on2) ne_v <= 0; else ne_v <= nvd;
            if (~on2e) begin il_v <= 1; vgap_f <= 0; end
            else begin
                il_v <= ivd;
                if (adv_v & lh & lc_lv) vgap_f <= 1;
                if (il_v & ne_v & ~lh) vgap_f <= 0;
            end
        end
        assign vgap_u = vgap_f;
    end else begin : vgn
        assign vgap_u = vgap;
    end endgenerate
    // line and frame flags (on2_v)
    always @(posedge rclk)
        if (~on2_v) begin v <= 0; hs0 <= 0; vs0 <= 0; end
        else begin
            vs0 <= ~(vgap_u & ~(il & ne));                 // low from the end of the last line until the first byte of the next frame
            if (il) begin v <= ne; if (ne) hs0 <= 1; end else begin hs0 <= 0; v <= 1; end
        end
    // F2-T4 (FRM ≠ 0; FAST gates p0/p1: v → v1, vs0 → vs1 — v1, vs1, hs1 at the pins, net up to 4.5 ns): v1, hs1, vs1 have their own copies of v,
    // hs0, vs0 (vk, hk, sk: the same reset on2_v and D) — they can be placed between the core and the pins, the path is split into two
    // cycles.
    wire vw, hw, sw;
    generate if (FRM != 0) begin : vkc
        reg vk /* synthesis syn_preserve = 1 */ = 0, hk /* synthesis syn_preserve = 1 */ = 0, sk /* synthesis syn_preserve = 1 */ = 0;
        always @(posedge rclk)
            if (~on2_v) begin vk <= 0; hk <= 0; sk <= 0; end
            else begin
                sk <= ~(vgap_u & ~(il & ne));
                if (il) begin vk <= ne; if (ne) hk <= 1; end else begin hk <= 0; vk <= 1; end
            end
        assign vw = vk; assign hw = hk; assign sw = sk;
        // synthesis translate_off
        always @(posedge rclk) if ({vk, hk, sk} !== {v, hs0, vs0}) $display("DIFFERENCE VK_MISMATCH %t", $time);
        // synthesis translate_on
    end else begin : vkn
        assign vw = v; assign hw = hs0; assign sw = vs0;
    end endgenerate
    // F1.2-A: read pointers — a separate block, reset before step. K1-A: reset — the copy on2_r, step — il_p & ne_p (with
    // on2_r = 1 the copy on2b is also 1 — one D); rg4 — for the difference x3.
    // F2-T4 (FRM ≠ 0; FAST gates: ne_p → rgn/rg2, enable of 36 flip-flops): the step of rg2, rg3, rg4 — by its own copy of ne/il (ne_q, il_q:
    // the same D, reset and initial values — mcb_nd/mcb_ild), rp, rg, rgn — ne_p/il_p. With FRM = 0 — the old single step.
    // F2-T4 (FAST gate t4m p3: pq.i → rg2, load 19): rg4 steps by the copy pr (str = pr_i & pr_n), rg2/rg3 — by pq (stq).
    wire stq, str;
    // OSNOVA (FRM = 0): the old single pointer block (byte for byte ecbac218); FRM ≠ 0 — rp/rg/rgn by il_p & ne_p, rg2/rg3 by stq,
    // rg4 by str (own copies of ne/il, below).
    generate if (FRM != 0) begin : rgs4
        always @(posedge rclk)
            if (~on2_r) begin rp <= 0; rg <= 0; rgn <= 6'd1; end
            else if (il_p & ne_p) begin rp <= rn; rg <= rgn; rgn <= rg2; end
        always @(posedge rclk)
            if (~on2_r) begin rg2 <= 6'd3; rg3 <= 6'd2; end
            else if (stq) begin rg2 <= rg3; rg3 <= rg4; end
        always @(posedge rclk)
            if (~on2_r) rg4 <= 6'd6;
            else if (str) rg4 <= r5 ^ (r5 >> 1);
    end else begin : rgs0
        always @(posedge rclk)
            if (~on2_r) begin rp <= 0; rg <= 0; rgn <= 6'd1; rg2 <= 6'd3; rg3 <= 6'd2; rg4 <= 6'd6; end
            else if (il_p & ne_p) begin rp <= rn; rg <= rgn; rgn <= rg2; rg2 <= rg3; rg3 <= rg4; rg4 <= r5 ^ (r5 >> 1); end
    end endgenerate
    wire pq_n, pq_i, pr_n, pr_i;                            // F2-T4: copy of ne_p/il_p for the step of rg2…rg4 — and for d0r[3:0]; pr — for d0r[7:4] and the rg4 step
    generate if (FRM != 0) begin : pq
        reg n /* synthesis syn_preserve = 1 */ = 1'b0, i /* synthesis syn_preserve = 1 */ = 1'b1;
        wire nd_, id_;
        mcb_nd nd(.c(cn0), .self(n), .rd_p(rd_p), .f(fsq[0]), .d(nd_));
        mcb_ild ild(.own(i), .lo_last(llq[0]), .h383(h3q[0]), .h385(h5q[0]), .s(n), .d(id_));
        always @(posedge rclk) begin
            if (~on2) n <= 1'b0; else n <= nd_;
            if (~on2i) i <= 1'b1; else i <= id_;
        end
        assign stq = i & n; assign pq_n = n; assign pq_i = i;
        // F2-T4 (FAST gate t4m p1: ne_p → rgn CE, load 19 with d0r[7:4]): the high half of d0r has its own pair of copies (n2, i2;
        // the same D, reset and initial values, their own mcb_nd/mcb_ild from their own values)
        reg n2 /* synthesis syn_preserve = 1 */ = 1'b0, i2 /* synthesis syn_preserve = 1 */ = 1'b1;
        wire nd2, id2;
        mcb_nd nd_2(.c(cn0), .self(n2), .rd_p(rd_p), .f(fsq[0]), .d(nd2));
        mcb_ild ild_2(.own(i2), .lo_last(llq[0]), .h383(h3q[0]), .h385(h5q[0]), .s(n2), .d(id2));
        always @(posedge rclk) begin
            if (~on2) n2 <= 1'b0; else n2 <= nd2;
            if (~on2i) i2 <= 1'b1; else i2 <= id2;
        end
        assign pr_n = n2; assign pr_i = i2; assign str = i2 & n2;
        // synthesis translate_off
        always @(posedge rclk) if ({n2, i2} !== {ne_p, il_p}) $display("DIFFERENCE PR_MISMATCH %t", $time);
        // synthesis translate_on
        // synthesis translate_off
        always @(posedge rclk) if ({n, i} !== {ne_p, il_p}) $display("DIFFERENCE PQ_MISMATCH %t", $time);
        // F2-T4 (review F2-T3, mutant 7 of out_eq.sh): with il = 0 the read pointer is a multiple of 16 — rp and lo step together with il = 1 (adv = ne =
        // the rp step), il changes only on lo_last & adv (lo → 0), the line pause (il = 0) is a whole 16 steps of lo; the reset is shared (on2b/on2_r).
        // So with il = 0 the stage 1 addresses are a = rp[2:0] = 0, b = 1: the state "il = 0, ne = 1, q = 4" of the mcb_ct3 counter is unreachable.
        always @(posedge rclk) if (on2_r & on2b & ~il_p & (rp[3:0] != 4'd0)) $display("DIFFERENCE IL0_RP_NOT_16 %t", $time);
        // synthesis translate_on
    end else begin : pqn
        // OSNOVA: unused (step — il_p & ne_p in rgs0, d0e = 0); the net name stq changed the OSNOVA synthesis — zeros
        assign stq = 1'b0; assign pq_n = 1'b0; assign pq_i = 1'b0; assign pr_n = 1'b0; assign pr_i = 1'b0; assign str = 1'b0;
    end endgenerate
    // F1.1 (No. 207): mem is registers, a 32:1 select in one m3s cycle does not fit (−14…−22 %), so the read is done in two stages.
    // Stage 1 (one cycle earlier): four bytes each for both possible next rp — rp (hold) and rp + 1 (step), the low 3 bits
    // of the address; stage 2: select 1 of 8 by the high bits and the step flag stp. d0r = the old mem[rp] provided that cell rp was not
    // written one cycle before the load: ne enables a cell no earlier than 4 rclk edges after the write (wg → wg1 → x → c → ne),
    // stage 1 takes it 1 edge earlier than before — a margin of 3 edges.
    // K1-A: the low bits of rp (a) and rp + 1 (b) — its own copy for every 4 bits of each group of eight (8 copies of a, 8 copies of b; load
    // of a copy bit — 4 selects 8:1); reset of a — on2c, of b — on2d; step of a — il_x & ne_x (groups 0, 1) / il_x2 & ne_x2 (2, 3), of b — il_y/ne_y, il_y2/ne_y2.
    reg [5:0] rp1 = 6'd1;
    // stage 2 — one 8:1 select from {gb, ga} by the ready register sel = {stp, stp ? ub : ua} (previously 4:1 by ua and ub, then 2:1
    // by stp: stp, ua, ub — registers of the same edge, sel — their function on the same edge); a copy of sel per half byte
    reg [2:0] sel0 /* synthesis syn_preserve = 1 */ = 0, sel1 /* synthesis syn_preserve = 1 */ = 0;
    reg on2c /* synthesis syn_preserve = 1 */ = 0, on2d /* synthesis syn_preserve = 1 */ = 0, on2s /* synthesis syn_preserve = 1 */ = 0;
    // rp steps on this edge (the old stp is its register). K1-B (FRM ≠ 0, FAST timing): without on2s — sel(t+1) with on2s(t) = 0
    // is not needed: d0r is loaded at t+2 only with ne(t+1) = 1, and ne(t+1) = 0 (reset by on2(t) = on2s(t) = 0, one D) — the output is the same
    // (testbench tb_out_eq.v); seln — one LUT4. With FRM = 0 — the old expression (the OSNOVA build is the same).
    wire stpn = FRM != 0 ? il_s & ne_s : on2s & il_s & ne_s;
    wire [2:0] seln = stpn ? {1'b1, rp1[4:3]} : {1'b0, rp[4:3]};
    // F2-T (FRM ≠ 0): sel0, sel1 — each bit by its own LUT4 (previously one LUT seln for both copies: net up to 2.3 ns)
    wire [5:0] seq;
    generate if (FRM != 0) begin : sq
        genvar sc, sb;
        for (sc = 0; sc < 2; sc = sc + 1) begin : c
            LUT4 #(.INIT(16'h8888)) u2(.F(seq[3*sc + 2]), .I0(il_s), .I1(ne_s), .I2(1'b0), .I3(1'b0));
            for (sb = 0; sb < 2; sb = sb + 1) begin : b
                LUT4 #(.INIT(16'hF870)) u(.F(seq[3*sc + sb]), .I0(il_s), .I1(ne_s), .I2(rp[3 + sb]), .I3(rp1[3 + sb]));
            end
        end
    end else begin : sqn
        assign seq = 6'd0;
    end endgenerate
    always @(posedge rclk) begin
        on2c <= ot[2]; on2d <= ot[2]; on2s <= ot[2];
        if (~on2d) rp1 <= 6'd1; else if (il_y & ne_y) rp1 <= rp1 + 1'b1;   // rp1 = rp + 1 always
        sel0 <= FRM != 0 ? seq[2:0] : seln; sel1 <= FRM != 0 ? seq[5:3] : seln;
    end
    // F2-T (FRM ≠ 0): the step of the stage 1 counters — own copies of ne/il per group of eight g (nA/iA — address a, nB/iB — address b; the same D and
    // reset as ne/il, each copy from itself — mcb_nd/mcb_ild), with their own copies of rd_p (rq: the old nA, = rd_p), lo_last, h383,
    // h385 — copy load 6 inputs (previously ne_x/il_x… — 24…26 inputs, net 3.7…3.9 ns in builds p3/p4)
    // F2-T4 (FRM ≠ 0; FAST gates: stc.nA/nB → rs[2G…2G+1].a/b, d 14…18): copies of nA/iA/nB/iB — per half byte (8 instead of 4),
    // rq, ll, h3, h5 — still per group of eight G.
    wire [7:0] nAw, iAw, nBw, iBw;
    generate if (FRM != 0) begin : stc
        reg [7:0] nA /* synthesis syn_preserve = 1 */ = 0, nB /* synthesis syn_preserve = 1 */ = 0;
        reg [7:0] iA /* synthesis syn_preserve = 1 */ = 8'hFF, iB /* synthesis syn_preserve = 1 */ = 8'hFF;
        reg [3:0] rq /* synthesis syn_preserve = 1 */ = 0, ll /* synthesis syn_preserve = 1 */ = 0;
        reg [3:0] h3 /* synthesis syn_preserve = 1 */ = 0, h5 /* synthesis syn_preserve = 1 */ = 0;
        wire [7:0] nAd, iAd, nBd, iBd;
        genvar g;
        for (g = 0; g < 8; g = g + 1) begin : k
            mcb_nd na(.c(cva[4*(g/2) +: 4]), .self(nA[g]), .rd_p(rq[g/2]), .f(fsq[g/2]), .d(nAd[g]));
            mcb_nd nb(.c(cva[4*(g/2) +: 4]), .self(nB[g]), .rd_p(rq[g/2]), .f(fsq[g/2]), .d(nBd[g]));
            mcb_ild ia(.own(iA[g]), .lo_last(ll[g/2]), .h383(h3[g/2]), .h385(h5[g/2]), .s(nA[g]), .d(iAd[g]));
            mcb_ild ib(.own(iB[g]), .lo_last(ll[g/2]), .h383(h3[g/2]), .h385(h5[g/2]), .s(nB[g]), .d(iBd[g]));
        end
        always @(posedge rclk) begin
            rq <= {nA[6], nA[4], nA[2], nA[0]};
            h3 <= {4{&hp383}}; h5 <= {4{&hp385}};
            if (~on2) begin nA <= 8'd0; nB <= 8'd0; end else begin nA <= nAd; nB <= nBd; end
            if (~on2t) begin ll <= 4'd0; iA <= 8'hFF; iB <= 8'hFF; end
            else begin if (adv) ll <= {4{q14[1]}}; iA <= iAd; iB <= iBd; end
        end
        assign nAw = nA; assign iAw = iA; assign nBw = nB; assign iBw = iB;
    end else begin : stn
        assign nAw = 8'd0; assign iAw = 8'hFF; assign nBw = 8'd0; assign iBw = 8'hFF;
    end endgenerate
    wire [31:0] gaw, gbw;                                  // byte g of stage 1: gaw[8g +: 8] (rp), gbw[8g +: 8] (rp + 1)
    genvar gg;
    generate for (gg = 0; gg < 8; gg = gg + 1) begin : rs  // group of eight g = gg / 2, half byte gg % 2
        reg [2:0] a /* synthesis syn_preserve = 1 */ = 3'd0, b /* synthesis syn_preserve = 1 */ = 3'd1;   // a = rp[2:0], b = rp1[2:0]
        localparam [1:0] G = gg / 2; localparam integer H = gg % 2;
        reg [3:0] ga = 0, gb = 0;
        wire sa = gg < 4 ? il_x & ne_x : il_x2 & ne_x2, sb = gg < 4 ? il_y & ne_y : il_y2 & ne_y2;   // step (copies per half)
        // F2-R3 (defect 0xF2E9: path rs[5].b_0 → rs[5].b / rs[5].gb, slack 0.7 ns out of 6 — on the device bytes of cells 16…19, bits 4…7, from the previous
        // round): with FRM ≠ 0 the addresses a, b have a second copy (a2, b2: the same reset and step) for bits 2, 3 of the half byte — load of the address
        // bit 8 inputs instead of 16. With FRM = 0 — a, b themselves (the OSNOVA build is the same).
        // F2-T (FRM ≠ 0): the next values of a, b, a2, b2 — mcb_ct3 (own LUTs, without a shared step LUT on CE), reset — by own copies
        // on2c/on2d per group of eight halves (oc, od: the same D on1 & sl2; previously on2c drove 48 RESET inputs, net up to 4.6 ns)
        wire [2:0] a2w, b2w, anx, bnx; wire ocw, odw;
        if (FRM != 0) begin : ac
            reg [2:0] a2 /* synthesis syn_preserve = 1 */ = 3'd0, b2 /* synthesis syn_preserve = 1 */ = 3'd1;
            reg oc /* synthesis syn_preserve = 1 */ = 0, od /* synthesis syn_preserve = 1 */ = 0;
            wire [2:0] a2n, b2n;
            mcb_ct3 ca(.q(a), .il(iAw[gg]), .ne(nAw[gg]), .d(anx));
            mcb_ct3 cb(.q(b), .il(iBw[gg]), .ne(nBw[gg]), .d(bnx));
            mcb_ct3 ca2(.q(a2), .il(iAw[gg]), .ne(nAw[gg]), .d(a2n));
            mcb_ct3 cb2(.q(b2), .il(iBw[gg]), .ne(nBw[gg]), .d(b2n));
            always @(posedge rclk) begin
                oc <= ot[gg < 4 ? 2 : 3]; od <= ot[gg < 4 ? 2 : 3];
                if (~oc) a2 <= 3'd0; else a2 <= a2n;
                if (~od) b2 <= 3'd1; else b2 <= b2n;
            end
            assign a2w = a2; assign b2w = b2; assign ocw = oc; assign odw = od;
        end else begin : an
            assign a2w = a; assign b2w = b; assign anx = 3'd0; assign bnx = 3'd0; assign ocw = on2c; assign odw = on2d;
        end
        // stage 1 8:1 select — as nested 2:1 (the low address bit innermost)
        wire [3:0] ma, mb;
        genvar nb;
        for (nb = 0; nb < 4; nb = nb + 1) begin : m
            wire [7:0] ca = {mem[8*G + 7][4*H + nb], mem[8*G + 6][4*H + nb], mem[8*G + 5][4*H + nb], mem[8*G + 4][4*H + nb],
                             mem[8*G + 3][4*H + nb], mem[8*G + 2][4*H + nb], mem[8*G + 1][4*H + nb], mem[8*G + 0][4*H + nb]};
            wire [2:0] ax = nb < 2 ? a : a2w, bx = nb < 2 ? b : b2w;
            assign ma[nb] = ax[2] ? (ax[1] ? (ax[0] ? ca[7] : ca[6]) : (ax[0] ? ca[5] : ca[4]))
                                  : (ax[1] ? (ax[0] ? ca[3] : ca[2]) : (ax[0] ? ca[1] : ca[0]));
            assign mb[nb] = bx[2] ? (bx[1] ? (bx[0] ? ca[7] : ca[6]) : (bx[0] ? ca[5] : ca[4]))
                                  : (bx[1] ? (bx[0] ? ca[3] : ca[2]) : (bx[0] ? ca[1] : ca[0]));
        end
        always @(posedge rclk) begin
            if (~(FRM != 0 ? ocw : on2c)) a <= 3'd0; else if (FRM != 0) a <= anx; else if (sa) a <= a + 1'b1;
            if (~(FRM != 0 ? odw : on2d)) b <= 3'd1; else if (FRM != 0) b <= bnx; else if (sb) b <= b + 1'b1;
            ga <= ma; gb <= mb;
        end
        assign gaw[4*gg +: 4] = ga; assign gbw[4*gg +: 4] = gb;
    end endgenerate
    // 8:1 select — as nested 2:1 (sel[0] innermost, sel[2] outermost): maps onto LUT4 + MUX2_LUT5 + MUX2_LUT6 of one block
    wire [7:0] rq_s;
    genvar bb;
    generate for (bb = 0; bb < 8; bb = bb + 1) begin : s2
        wire [2:0] q = bb < 4 ? sel0 : sel1;
        wire a01 = q[0] ? gaw[8 + bb] : gaw[bb],      a23 = q[0] ? gaw[24 + bb] : gaw[16 + bb];
        wire b01 = q[0] ? gbw[8 + bb] : gbw[bb],      b23 = q[0] ? gbw[24 + bb] : gbw[16 + bb];
        wire a03 = q[1] ? a23 : a01, b03 = q[1] ? b23 : b01;
        assign rq_s[bb] = q[2] ? b03 : a03;
    end endgenerate
    reg on2f /* synthesis syn_preserve = 1 */ = 0, on2g /* synthesis syn_preserve = 1 */ = 0; reg [7:0] d0r = 0;   // F2-T4: on2g — copy of on2f (high half of d0r)
    // F2-T (FRM ≠ 0): the d0r enable — by two LUT4 (each half byte has its own copy of il/ne: il, ne / il_p, ne_p), previously one LUT for 8 CE.
    // F2-T4 (FAST gate p1: ne → d0r, ne drives the line flags): the low half — by the copy pq (pq_i, pq_n; the same D and reset).
    wire [1:0] d0e;
    generate if (FRM != 0) begin : de
        always @(posedge rclk) on2g <= on1 & sl2;
        always @(posedge rclk) lc_lv <= &lq;      // F2-T4: copy of lc_last (the same D), only with FRM ≠ 0
        LUT4 #(.INIT(16'h8080)) e0(.F(d0e[0]), .I0(on2f), .I1(pq_i), .I2(pq_n), .I3(1'b0));
        LUT4 #(.INIT(16'h8080)) e1(.F(d0e[1]), .I0(on2g), .I1(pr_i), .I2(pr_n), .I3(1'b0));   // F2-T4: copy of pr
    end else begin : den
        assign d0e = 2'b00;
    end endgenerate
    always @(posedge rclk) begin
        on2f <= on1 & sl2;
        if (FRM != 0) begin if (d0e[0]) d0r[3:0] <= rq_s[3:0]; if (d0e[1]) d0r[7:4] <= rq_s[7:4]; end
        else if (on2f & il & ne) d0r <= rq_s;
    end
    reg [7:0] altr = 0;                                     // register read byte: source select in a separate cycle (both are stable)
    always @(posedge rclk) begin altr <= sl2a ? alt_m : alt_o; d1 <= !asel ? altr : d0r; hs1 <= hw; vs1 <= sw; v1 <= vw; end
    // F1.2-A: PE0 is high in the second half of cycle n (from the falling edge) with v1[n] — byte d1[n] leaves the pin on edge n + 1 — and
    // falls on that edge: b (falling edge) = a ^ v1 gives PE0 = v1, a (rising edge) = b gives PE0 = 0. Paths a → b and b → a — half an m3s cycle.
    reg pa = 0, pb = 0;
    always @(negedge rclk) pb <= pa ^ v1;
    always @(posedge rclk) pa <= pb;
    // F2-T (FRM ≠ 0): the PE0 clock LUT — as an explicit primitive named ck_Z_s (INS_LOC loc.cst R2C8[0][B]): with primitives in mcb_fifo
    // Gowin synthesis names the ck output without the _Z suffix (net ck, LUT ck_s), and the location from loc.cst is not found (CT1135)
    generate if (FRM != 0) begin                           // unnamed block: the cell name has no block prefix
        LUT4 #(.INIT(16'h6666)) ck_Z_s(.F(ck), .I0(pa), .I1(pb), .I2(1'b0), .I3(1'b0));
    end else begin
        assign ck = pa ^ pb;
    end endgenerate
endmodule

// F2-T (FAST, FRM ≠ 0): the next value of an ne copy — in one CLS: MUX2_LUT5 by f (fsq) from LUT4 "&c" and LUT4 "c0 & ~self & ~rd_p";
// reset by on2 — at the register (as before: ne <= ~on2 ? 0 : …).
module mcb_nd(input [3:0] c, input self, input rd_p, input f, output d);
    wire a, b;
    LUT4 #(.INIT(16'h8000)) ua(.F(a), .I0(c[0]), .I1(c[1]), .I2(c[2]), .I3(c[3]));
    LUT4 #(.INIT(16'h0202)) ub(.F(b), .I0(c[0]), .I1(self), .I2(rd_p), .I3(1'b0));
    MUX2_LUT5 x(.O(d), .I0(a), .I1(b), .S0(f));
endmodule
// F2-T (FAST, FRM ≠ 0): the next value of an il copy with on2b = 1 — in one CLS: MUX2_LUT5 by s (an ne copy equal to ne_a) from two LUT4
// from its own copy (own = il_a: the il copies are equal) and lo_last, h383, h385. adv = ~il | ne: s = 1 — there is a step, il ← lo_last ? (h385 ? 1 :
// h383 ? 0 : il) : il; s = 0 — step only with il = 0: il ← il | (lo_last & h385). Set on ~on2b — at the register.
module mcb_ild(input own, input lo_last, input h383, input h385, input s, output d);
    wire a, b;
    LUT4 #(.INIT(16'hEEAA)) ua(.F(a), .I0(own), .I1(lo_last), .I2(h383), .I3(h385));
    LUT4 #(.INIT(16'hEE2A)) ub(.F(b), .I0(own), .I1(lo_last), .I2(h383), .I3(h385));
    MUX2_LUT5 x(.O(d), .I0(a), .I1(b), .S0(s));
endmodule
// F2-T (FAST, FRM ≠ 0): the next value of the 3-bit stage 1 address counter (step = il & ne) — own LUTs per bit: bit 0 —
// LUT4 (il, ne, q0), bit 1 — LUT4 (il, ne, q1, q0), bit 2 — MUX2_LUT5 by ne from LUT4 "q[2]" and "il ? q[2] ^ (q[1] & q[0]) : q[2]"
// (in one CLS); without CE (previously a shared step LUT on the CE of 16 registers); set/reset — at the register.
module mcb_ct3(input [2:0] q, input il, input ne, output [2:0] d);
    wire a, b;
    LUT4 #(.INIT(16'h7878)) u0(.F(d[0]), .I0(il), .I1(ne), .I2(q[0]), .I3(1'b0));
    LUT4 #(.INIT(16'h78F0)) u1(.F(d[1]), .I0(il), .I1(ne), .I2(q[1]), .I3(q[0]));
    LUT4 #(.INIT(16'hAAAA)) ua(.F(a), .I0(q[2]), .I1(1'b0), .I2(1'b0), .I3(1'b0));
    LUT4 #(.INIT(16'h6CCC)) ub(.F(b), .I0(il), .I1(q[2]), .I2(q[1]), .I3(q[0]));
    MUX2_LUT5 x(.O(d[2]), .I0(a), .I1(b), .S0(ne));
endmodule
