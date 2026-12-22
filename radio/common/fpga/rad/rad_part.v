// fnirsi-fm R3-b: private part of the RADIO FPGA design (per the RADIO FPGA spec) for the mcb_base foundation copy (GEN = 2, FRM = 1).
// "Private part" ports of the foundation (mcb_base.v: p_*, w128, w8, frm_*) + DAC from the private part (p_dac, clock clk_dac — R1 B2).
// Contents:
//   DDC registers 0x0500…0x0546: shadow → working copy only on START; R2 is limited to 4…64 on write; MODE_ERR, SAT, OVF;
//   rad_ddc (variant R, P = 8; the core takes bytes 8…15 of the word wch — see "CH2 input" below);
//   CH2 input (0xF603, analysis V4): in dual-channel mode CH1 and CH2 alternate in time every other slot —
//   slot order 3 6 2 5 1 4 0 7 (mcb_word, lane clocks of radio.v; 0x0102 = 0): CH2 (lanes 4…7) — the ODD slots 1, 3, 5, 7 (lanes 6, 5,
//   4, 7), CH1 — the even ones. The word w128 with w8 = 1 = {new[slots 4…7], old[4…7], new[0…3], old[0…3]} → CH2 in time order is
//   bytes 1, 3, 9, 11, 5, 7, 13, 15. CH2ODD = 1 (0xF603): wch[127:64] = these bytes (wires only); CH2ODD = 0 (0xF601/0xF602,
//   a bug: bytes 8…15 = slots 4…7 = lanes 1, 4, 0, 7 — half of the samples are CH1) — kept only to reproduce old builds;
//   IQ block assembly: 1 532 samples per block, a ring slot of 384 words, the kind-4 header is written as word 0 after
//   the last sample; no free slot — the block is dropped entirely (the number grows, 0x0604, OVF, bit 6 of the next header);
//   ring rad_ring (16 BSRAM, 5 slots), unload rad_frm (like fst_frm: PE1, pause, abort and frame repeat) → frm_pclk (copy without
//   changes) → frm_we/frm_din/frm_end; registers 0x0600…0x060D;
//   raw CH2 snapshot (Ch-R1; lane skew calibration, DIAG FULL page): 0x0550 bit 0 with
//   DDC stopped and w8 = 1 — 766 consecutive words, the 8 CH2 samples of a word (wch, 6 128 CH2 samples in time order) into a free ring slot, kind-5 header
//   (byte 2 = 0x15), the frame leaves through the same unload; 0x0550 R: bit 0 running, 1 ready (snapshot written into the ring), 2 refused (DDC running,
//   w8 = 0 or no slot); 0x0551 R — snapshot number (also the number in the header, bytes 4, 5 — low byte and 0);
//   round 4, GAIN = 1 (variant 0xF602): gain corrections of the CH2 lines d_0…d_3 — 0x0530…0x0537 (d_j — the pair 0x0530 + 2j: low byte
//   and bit 8 = sign in the high byte, 9 bits signed, step 2^-12; reading the high byte — the sign on all bits), shadow → working copy on START, like the other
//   DDC settings; core — rad_ddc GAIN = 1 (ddc.run_RG). GAIN = 0 — no registers, reads 0.
//   audio rad_aud — file rad/rad_audio.v (task R3-v, another developer); without it — the stub rad_audio_stub.v (DAC 0x2000,
//   output off) with the same ports.
// PE1 — input only (two SCLK registers), the private part does not drive pins (port E output conditions are in mcb_base).
// Word count wc — its own, as fst_part.v:76-77: 0 from load, +1 on each SCLK cycle → wc = wcnt[39:0] on every cycle.
// Block stamp (header, bytes 6…10) — wc of the cycle in which the first sample of the block is in the sv/sd register (output S7 + 1 cycle);
// the last input word of that sample = stamp − LAT (0x050F), LAT = 22 (21 core edges + register sv; testbench tb_rad.v checks it).
// Author decisions 🟡 (not stated in the spec): START with the STOP bit in the same byte — START is executed; an accepted START clears
// MODE_ERR, SAT, OVF and counters 0x0544, 0x0604, 0x0606, 0x0608, 0x060C; START during an ongoing unload aborts it (kill, without counting
// 0x060A) — the processor issues START only with PE1 = 0; 0x060A is cleared only by CLR; 16-bit values are read as a snapshot
// on reading the low byte (one snapshot register for all — read the pair in a row: low, then high); PHI0 is taken from the shadow in the core start cycle (there is no own working copy — PHI0 is needed only there).
module rad_part #(parameter integer CH2ODD = 0, parameter integer GAIN = 0, parameter integer LAT = 22, parameter integer NSMP = 1532, parameter integer NWS = 384, parameter integer NSLOT = 5) (
    input              sclk, pclk, clk_dac,
    input      [127:0] w128,
    input              w8,
    input              wr, input [15:0] wa, input [7:0] wd, input [15:0] ra, input rd_stb,
    output     [7:0]   rq,
    input              pe1,
    output             frm_we, output [7:0] frm_din, output frm_end,
    output     [13:0]  p_dac
);
    reg [39:0] wc = 40'd0;
    always @(posedge sclk) wc <= wc + 1'b1;
    // CH2 input: 8 samples of the word in time order — in bytes 8…15 of wch (byte 8 — the earliest); bytes 0…7 are unused
    wire [127:0] wch;
    generate if (CH2ODD != 0) begin : c2o
        assign wch = {w128[127:120], w128[111:104], w128[63:56], w128[47:40], w128[95:88], w128[79:72], w128[31:24], w128[15:8], 64'd0};   // MUT_CH2
    end else begin : c2w
        assign wch = w128;
    end endgenerate
    reg [15:0] ra_l = 16'd0; reg rs_l = 1'b0;
    always @(posedge sclk) begin ra_l <= ra; rs_l <= rd_stb; end
    reg [1:0] p1s = 2'b00;
    always @(posedge sclk) p1s <= {p1s[0], pe1};
    wire pe1_s = p1s[1];
    wire rd_lo = rs_l;                                   // read strobe (address — ra_l)

    // ================================================================ registers 0x05xx: shadow
    reg wq = 1'b0; reg [7:0] waq = 8'd0, wdq = 8'd0;
    always @(posedge sclk) begin wq <= wr && wa[15:8] == 8'h05; waq <= wa[7:0]; wdq <= wd; end
    reg [1:0]   s_mode = 2'd0;
    reg [6:0]   s_r2 = 7'd48;
    reg [4:0]   s_s = 5'd20;
    reg [31:0]  s_ftw = 32'd0, s_phi0 = 32'h0020_0000;
    reg [127:16] s_k = 112'd0;                            // K_1…K_7: K_k in [16k+15:16k]
    reg [35:0]  s_dg = 36'd0, r_dg = 36'd0;                // GAIN: d_j in [9j+8:9j]
    wire [6:0] r2w = (wdq < 8'd4) ? 7'd4 : (wdq > 8'd64) ? 7'd64 : wdq[6:0];   // MUT_R2
    always @(posedge sclk) if (wq) begin
        case (waq)
            8'h01: s_mode <= wdq[1:0];
            8'h02: s_r2 <= r2w;
            8'h03: s_s <= wdq[4:0];
            8'h04: s_ftw[7:0] <= wdq;   8'h05: s_ftw[15:8] <= wdq;   8'h06: s_ftw[23:16] <= wdq;   8'h07: s_ftw[31:24] <= wdq;
            8'h08: s_phi0[7:0] <= wdq;  8'h09: s_phi0[15:8] <= wdq;  8'h0A: s_phi0[23:16] <= wdq;  8'h0B: s_phi0[31:24] <= wdq;
            default: ;
        endcase
        if (waq[7:4] == 4'h1 && waq[3:1] != 3'd0) s_k[16 * waq[3:1] + 8 * waq[0] +: 8] <= wdq;   // 0x0512…0x051F
        if (GAIN != 0 && waq[7:3] == 5'b0011_0) begin                                         // 0x0530…0x0537
            if (!waq[0]) s_dg[9 * waq[2:1] +: 8] <= wdq; else s_dg[9 * waq[2:1] + 8] <= wdq[0];
        end
    end

    // ================================================================ commands 0x0500, working state
    wire cmd = wq && waq == 8'h00;
    wire c_start = cmd & wdq[0], c_stop = cmd & wdq[1], c_clr = cmd & wdq[2];
    wire c_snap = wq && waq == 8'h50 && wdq[0];
    wire st_ok = c_start & s_mode == 2'd0 & w8;
    reg run = 1'b0, mode_err = 1'b0, f_sat = 1'b0, f_ovf = 1'b0;
    reg [7:0] epoch = 8'd0;
    reg [31:0] r_ftw = 32'd0; reg [127:16] r_k = 112'd0; reg [6:0] r_r2 = 7'd48; reg [4:0] r_s = 5'd20;
    reg st1 = 1'b0, st2 = 1'b0;                            // core start — 2 cycles after the shadow transfer (rad_ddc: setup in 2 cycles)
    reg [4:0] blank = 5'd0;                                // core outputs of the previous run and before start — not into the ring
    wire w8_fall = run & ~w8;
    always @(posedge sclk) begin
        st1 <= st_ok; st2 <= st1;
        if (st_ok) begin
            r_ftw <= s_ftw; r_k <= s_k; r_r2 <= s_r2; r_s <= s_s; if (GAIN != 0) r_dg <= s_dg;
            run <= 1'b1; mode_err <= 1'b0;
            epoch <= epoch + 1'b1;                         // MUT_EPOCH
        end else if (c_start) mode_err <= 1'b1;
        else if (c_stop) run <= 1'b0;
        else if (w8_fall) begin run <= 1'b0; mode_err <= 1'b1; end
        if (c_clr) mode_err <= 1'b0;
        // outputs of the previous run: the last old word enters the core no later than cycle st_ok + 1 → its sample — no later than st_ok + 22;
        // the first new sample — no earlier than st_ok + 2 + (R2 − 1) + 21 = st_ok + 26 (R2 ≥ 4): the blocking window is cycles st_ok + 1 … st_ok + 22
        blank <= st_ok ? 5'd22 : (blank != 5'd0) ? blank - 1'b1 : 5'd0;   // MUT_BLANK
    end
    wire wact = run & ~w8_fall & ~c_stop & blank == 5'd0;    // samples go into the ring

    // ================================================================ DDC
    wire signed [15:0] o_i, o_q; wire o_valid; wire [1:0] o_sat;
    rad_ddc #(.P(8), .GAIN(GAIN)) ddc (.i_dg(r_dg), .clk(sclk), .w128(wch), .i_en(run), .i_start(st2), .i_ftw(r_ftw), .i_phi0(s_phi0), .i_k({r_k, 16'd0}),
        .i_r2(r_r2), .i_s({1'b0, r_s}), .i_sat_clr(1'b0), .o_i(o_i), .o_q(o_q), .o_valid(o_valid), .o_sat(o_sat), .o_sat_hold(),
        .d_y1i(), .d_y1q(), .d_y1v(), .d_vi(), .d_vq(), .d_vv());
    reg sv = 1'b0, ss = 1'b0; reg [31:0] sd = 32'd0;
    always @(posedge sclk) begin                           // sd holds until the next sample (≥ 4 cycles): the ring is written from it
        sv <= o_valid & wact;
        if (o_valid) sd <= {o_q, o_i};                     // bytes I_lo I_hi Q_lo Q_hi   MUT_IQ
        ss <= |o_sat;
    end

    // ================================================================ IQ blocks → ring
    reg inblk = 1'b0, drop = 1'b0, gap = 1'b0, bsat = 1'b0;
    reg [10:0] spos = 11'd0;
    reg [15:0] blkno = 16'd0;
    reg [39:0] stamp = 40'd0;
    reg [2:0] wslot = 3'd0, rslot = 3'd0, nready = 3'd0;
    reg [10:0] wbase = 11'd0, rbase = 11'd0;
    reg mw = 1'b0, mh = 1'b0; reg [1:0] mlane = 2'd0; reg [10:0] ma = 11'd0;
    reg hq1 = 1'b0, hq2 = 1'b0; reg [15:0] hb_no = 16'd0; reg hb_sat = 1'b0, hb_gap = 1'b0; reg [7:0] hx = 8'd0;
    // raw CH2 snapshot: in the write cycle (mr) the 8 CH2 samples of this cycle's word go into the ring (wch bytes 8…15, without an own register — R3-b,
    // resources); scnt — snapshot word number 0…765 (2 w128 words per ring word); the first word — 2 cycles after the command
    reg sact = 1'b0, sdone = 1'b0, srej = 1'b0, mr = 1'b0, hb_raw = 1'b0, mrh = 1'b0; reg [9:0] scnt = 10'd0;
    reg [7:0] snapno = 8'd0;
    localparam integer NRAW = 2 * (NWS - 1);
    // header (bytes 0…14) — directly from the fields: hb_no/hb_sat/hb_gap are captured with the last sample, stamp holds until the first sample
    // of the next block (≥ 4 cycles after the last; the header is written on the 3rd), r_r2, r_s, epoch are changed only by START (which also
    // cancels the header write)
    wire [119:0] hdr = hb_raw ? {8'd0, epoch, 8'd0, 8'd0, stamp, hb_no, 8'd0, 8'h15, 8'h23, 8'h46}
                              : {8'd0, epoch, {3'd0, r_s}, {1'b0, r_r2}, stamp, hb_no, {hb_sat, hb_gap, 6'd0}, 8'h14, 8'h23, 8'h46};
    reg [15:0] fin_no = 16'd0;                            // block number of the frame being unloaded (from word 0 of the slot)
    reg [15:0] c_sat = 16'd0, c_drop = 16'd0, c_sent = 16'd0, c_abrt = 16'd0, last_no = 16'd0, fill = 16'd0, maxf = 16'd0;
    wire last = spos == NSMP - 1;
    wire fin, abrt, f_busy, fl_bad;
    wire hdone = hq2;                                      // the header is being written (the slot is ready from this cycle)
    wire [2:0] nr_inc = hdone ? 3'd1 : 3'd0;
    wire clrc = st_ok | c_clr;
    function [7:0] x15(input [119:0] h);                   // XOR of bytes 0…14
        integer i;
        begin x15 = 8'd0; for (i = 0; i < 15; i = i + 1) x15 = x15 ^ h[8*i +: 8]; end
    endfunction
    always @(posedge sclk) begin
        mw <= 1'b0; mh <= 1'b0; hq1 <= 1'b0; hq2 <= hq1; mr <= 1'b0;
        if (st_ok) sact <= 1'b0;
        else if (c_snap) begin
            if (sact | run | ~w8 | ~(nready < NSLOT) | inblk) srej <= 1'b1;
            else begin sact <= 1'b1; sdone <= 1'b0; srej <= 1'b0; scnt <= 10'd0; stamp <= wc + 2'd2; end  // first word — 2 cycles later
        end else if (sact) begin                           // w128 word of this cycle → ring
            mr <= 1'b1; mrh <= scnt[0]; ma <= wbase + 11'd1 + scnt[9:1];
            scnt <= scnt + 1'b1;
            if (scnt == NRAW - 1) begin sact <= 1'b0; sdone <= 1'b1; hq1 <= 1'b1; hb_no <= {8'd0, snapno}; hb_raw <= 1'b1; snapno <= snapno + 1'b1; end
        end
        if (st_ok) begin
            inblk <= 1'b0; drop <= 1'b0; gap <= 1'b0; blkno <= 16'd0;
            wslot <= 3'd0; rslot <= 3'd0; nready <= 3'd0; wbase <= 11'd0; rbase <= 11'd0; hq2 <= 1'b0;
        end else begin
            if (sv) begin
                if (!inblk) begin                          // first sample of a block: is there a slot?
                    inblk <= 1'b1; spos <= 11'd1; stamp <= wc; bsat <= ss;
                    if (nready < NSLOT) begin drop <= 1'b0; mw <= 1'b1; ma <= wbase + 11'd1; mlane <= 2'd0; end
                    else begin drop <= 1'b1; gap <= 1'b1; end
                end else begin
                    spos <= spos + 1'b1; bsat <= bsat | ss;
                    if (!drop) begin mw <= 1'b1; ma <= wbase + 11'd1 + spos[10:2]; mlane <= spos[1:0]; end
                    if (last) begin
                        inblk <= 1'b0; blkno <= blkno + 1'b1;   // a dropped block also gets a number   MUT_DROPNO
                        if (!drop) begin hq1 <= 1'b1; hb_no <= blkno; hb_sat <= bsat | ss; hb_gap <= gap; hb_raw <= 1'b0; end
                    end
                end
            end else if (!wact) begin inblk <= 1'b0; end   // STOP / MODE_ERR: an unfinished block is dropped
            if (hq1) hx <= x15(hdr);                       // MUT_XOR
            if (hq2) begin                                 // header — word 0 of the slot, all 16 bytes (written in the next cycle)
                mh <= 1'b1; ma <= wbase;
                if (!hb_raw) gap <= 1'b0;
                wslot <= (wslot == NSLOT - 1) ? 3'd0 : wslot + 1'b1;
                wbase <= (wslot == NSLOT - 1) ? 11'd0 : wbase + NWS[10:0];
            end
            if (fin) begin                                 // the slot has been output entirely — free   MUT_ABRT
                rslot <= (rslot == NSLOT - 1) ? 3'd0 : rslot + 1'b1;
                rbase <= (rslot == NSLOT - 1) ? 11'd0 : rbase + NWS[10:0];
            end
            nready <= nready + nr_inc - (fin ? 3'd1 : 3'd0);
        end
    end
    // flags and counters
    wire dropev = sv & ~inblk & ~(nready < NSLOT) & ~st_ok;
    always @(posedge sclk) begin
        if (clrc) begin f_sat <= 1'b0; f_ovf <= 1'b0; end
        else begin
            if (sv & ss) f_sat <= 1'b1;
            if (dropev) f_ovf <= 1'b1;
        end
        if (clrc) c_sat <= 16'd0; else if (sv & ss & ~&c_sat) c_sat <= c_sat + 1'b1;
        if (clrc) c_drop <= 16'd0; else if (dropev & ~&c_drop) c_drop <= c_drop + 1'b1;
        if (clrc) c_sent <= 16'd0; else if (fin) c_sent <= c_sent + 1'b1;
        if (c_clr) c_abrt <= 16'd0; else if (abrt & ~&c_abrt) c_abrt <= c_abrt + 1'b1;
        if (st_ok) last_no <= 16'd0; else if (fin) last_no <= fin_no;
        fill <= {4'd0, nready, 9'd0} - {6'd0, nready, 7'd0} + ((inblk & ~drop) ? {7'd0, spos[10:2]} : 16'd0);   // 384·n + words of the block
        if (clrc) maxf <= 16'd0; else if (fill > maxf) maxf <= fill;
    end
    // block number of the output frame — from the ring header (bytes 4, 5 of word 0) at unload start
    wire [10:0] rd_a; wire [127:0] rd_q;
    // ring write: sample bytes — a quarter of the word mlane; header — all 16
    reg [15:0] mwe; reg [127:0] mdi;
    integer j;
    always @* begin
        for (j = 0; j < 16; j = j + 1) begin
            mwe[j] = mh | (mw & mlane == j / 4) | (mr & mrh == (j / 8));                       // MUT_RAW
            mdi[8*j +: 8] = mh ? (j == 15 ? hx : hdr[8*j +: 8]) : mr ? wch[64 + 8*(j % 8) +: 8] : sd[8*(j % 4) +: 8];
        end
    end
    rad_ring ring (.clk(sclk), .we(mwe), .wa(ma), .di(mdi), .ra(rd_a), .q(rd_q));
    wire fv; wire [7:0] fb0, fb1;
    rad_frm #(.NW(NWS)) frm (.clk(sclk), .wr(wr), .wa(wa), .wd(wd), .pe1_s(pe1_s), .rdy(nready != 3'd0), .rbase(rbase), .kill(st_ok),
        .rd_a(rd_a), .rd_q(rd_q), .o_v(fv), .o_b0(fb0), .o_b1(fb1), .o_end(frm_end), .busy(f_busy), .fin(fin), .abrt(abrt), .fl_bad(fl_bad));
    always @(posedge sclk) if (rd_a == rbase) fin_no <= rd_q[47:32];   // word 0 of the slot: bytes 4, 5 — block number
    frm_pclk fp (.sclk(sclk), .pclk(pclk), .v(fv), .b0(fb0), .b1(fb1), .we(frm_we), .din(frm_din));

    // ================================================================ audio (R3-v; until it exists — a stub with the same ports)
    wire [7:0] rq_aud;
    rad_aud aud (.sclk(sclk), .clk_dac(clk_dac), .wr(wr), .wa(wa), .wd(wd), .ra(ra_l), .rd_stb(rs_l), .rq(rq_aud), .p_dac(p_dac));

    // ================================================================ read of 0x05xx, 0x06xx (register at ra_l)
    reg [15:0] snap = 16'd0;                               // snapshot of a 16-bit value on reading the low byte (one for all)
    reg [7:0] rq_p = 8'd0;
    always @(posedge sclk) begin
        if (rd_lo) case (ra_l)
            16'h0544: snap <= c_sat;
            16'h0602: snap <= fill;
            16'h0604: snap <= c_drop;
            16'h0606: snap <= maxf;
            16'h0608: snap <= c_sent;
            16'h060A: snap <= c_abrt;
            16'h060C: snap <= last_no;
            default: ;
        endcase
        if (ra_l[15:8] == 8'h05) case (ra_l[7:0])
            8'h00: rq_p <= {3'd0, w8, f_ovf, f_sat, mode_err, run};
            8'h01: rq_p <= {6'd0, s_mode};
            8'h02: rq_p <= {1'b0, s_r2};
            8'h03: rq_p <= {3'd0, s_s};
            8'h04: rq_p <= s_ftw[7:0];   8'h05: rq_p <= s_ftw[15:8];   8'h06: rq_p <= s_ftw[23:16];   8'h07: rq_p <= s_ftw[31:24];
            8'h08: rq_p <= s_phi0[7:0];  8'h09: rq_p <= s_phi0[15:8];  8'h0A: rq_p <= s_phi0[23:16];  8'h0B: rq_p <= s_phi0[31:24];
            8'h0F: rq_p <= LAT;
            8'h12, 8'h13, 8'h14, 8'h15, 8'h16, 8'h17, 8'h18, 8'h19, 8'h1A, 8'h1B, 8'h1C, 8'h1D, 8'h1E, 8'h1F:
                   rq_p <= s_k[16 * ra_l[3:1] + 8 * ra_l[0] +: 8];
            8'h44: rq_p <= snap[7:0];  8'h45: rq_p <= snap[15:8];
            8'h46: rq_p <= epoch;
            8'h30, 8'h32, 8'h34, 8'h36: rq_p <= (GAIN != 0) ? s_dg[9 * ra_l[2:1] +: 8] : 8'h00;
            8'h31, 8'h33, 8'h35, 8'h37: rq_p <= (GAIN != 0) ? {8{s_dg[9 * ra_l[2:1] + 8]}} : 8'h00;
            8'h50: rq_p <= {5'd0, srej, sdone, sact};
            8'h51: rq_p <= snapno;
            default: rq_p <= 8'h00;
        endcase
        else if (ra_l[15:8] == 8'h06) case (ra_l[7:0])
            8'h00: rq_p <= {1'b0, nready, f_ovf, nready != 3'd0, fl_bad, f_busy};
            8'h02, 8'h04, 8'h06, 8'h08, 8'h0A, 8'h0C: rq_p <= snap[7:0];
            8'h03, 8'h05, 8'h07, 8'h09, 8'h0B, 8'h0D: rq_p <= snap[15:8];
            default: rq_p <= 8'h00;
        endcase
        else rq_p <= 8'h00;
    end
    assign rq = rq_p | rq_aud;                             // each block returns 0 outside its addresses
endmodule
