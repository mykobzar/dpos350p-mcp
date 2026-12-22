// fnirsi-fm R3-b: testbench of the RADIO-specific part (rad_part: registers 0x05xx/0x06xx, rad_ddc, IQ blocks, ring, frame readout,
// frm_pclk) against the ddc.run_R reference bit for bit (gen_rp.py vectors: <set>_in.hex, _exp.txt, _cfg.vh — in the -I dir).
// Clocks: SCLK 16 ns, PCLK 8 ns (SCLK edges coincide with PCLK edges, as if from one FCLK), clk_dac 200 ns (asynchronous).
// CH2 input (0xF603, CH2ODD = 1 — the default): the testbench w128 word is assembled as by mcb_word with w8 = 1 and slot order 3 6 2 5 1 4 0 7:
// the set's CH2 samples (in time order) are in bytes 1, 3, 9, 11, 5, 7, 13, 15 (odd slots), the other eight bytes hold OTHER
// data (CH1, random): the reference matches bit for bit only if the design takes exactly CH2. The mutant "as F602" (bytes 8…15) must
// fail. -DTB_OLD: the previous layout (CH2ODD = 0, set word as is) — repeats 0xF601/0xF602.
// Word w128: garbage before the core starts; from the start cycle (dut.st2 = core i_start) — set words one per cycle, garbage after the end.
// Compared (all scenarios):
//   * every sample in the sv/sd/ss register of the specific part (including dropped blocks) — I, Q, saturation against the reference;
//   * every frame on the frm_we/frm_din output (PCLK): length 6 144 (exactly — frm_end with no extra and no missing bytes), header
//     A8.4 of type 4 (46 23 14, flags, number, timestamp = wc0 + (number·1532 + 1)·R2 − 1 + LAT, R2, S, epoch, 0, XOR), 1 532 samples =
//     reference (by block number), bit 7 = block saturation per the reference, bit 6 = a number was skipped;
//   * numbers: strictly increasing; a frame cut by a PE1 drop (≥ 6 bytes) comes again with the same number; a gap only with
//     dropped blocks; the dropped count (0x0604) = the number of skipped numbers;
//   * registers (per scenario): see below. Result — a final line "correct" or "errors (n)".
// Scenarios (+scen=):
//   1 stream without PE1 pauses (DAB): all blocks in order, 0x0604 = 0, 0x0608 = frame count, 0x060C = number of the last one.
//   2 PE1 drops: cut at given frame positions (byte 1, 16, 17, 100, 3000, 6143), then random pauses within the R1 §4.4 tolerance —
//     not a single lost sample, repeats with the same number, 0x060A ≥ number of cut frames.
//   3 overflow: PE1 = 0 longer than the ring can hold — blocks dropped whole, number with a gap, bit 6, 0x0604, OVF (0x0500 bit 3,
//     0x0600 bit 3); CLR clears OVF and the counters.
//   4 register map and the edge set (R2 4, S 0, saturation): values after load, R2 0/3/65/127/200 → 4/4/64/64/64, MODE_ERR
//     (mode ≠ 0, w8 = 0 at START, w8 dropped while running), CLR, K, PHI0, LAT, empty addresses, 0x0Axx = 0, 0x0A02/03 ≠ 1 — no readout;
//     saturation: header bit 7 and 0x0544 against the reference; a second START — epoch 2, numbers from 0, a new stream from the start of the set.
`timescale 1ns/1ps
module tb;
`include "cfg.vh"
    localparam integer NSMP = 1532, FB = 6144, LAT = 22;
    reg sclk = 0, pclk = 0, cdac = 0;
    initial begin #4; forever begin sclk = 1; pclk = 1; #4 pclk = 0; #4 pclk = 1; sclk = 0; #4 pclk = 0; #4; end end
    always #100 cdac = ~cdac;

    reg [127:0] w128 = 0; reg w8 = 1;
    reg wr = 0; reg [15:0] wa = 0, ra = 0; reg [7:0] wd = 0; reg rd_stb = 0; reg pe1 = 0;
    wire [7:0] rq, frm_din; wire frm_we, frm_end; wire [13:0] p_dac;
`ifdef TB_OLD
    localparam integer CH2ODD = 0;
`else
    localparam integer CH2ODD = 1;
`endif
    // mcb_word word (w8 = 1): c2 — 8 CH2 samples in time order, c1 — 8 CH1 samples in time order
    function [127:0] lay(input [63:0] c2, input [63:0] c1);
        begin
            lay = {c2[63:56], c1[63:56], c2[55:48], c1[55:48], c2[31:24], c1[31:24], c2[23:16], c1[23:16],
                   c2[47:40], c1[47:40], c2[39:32], c1[39:32], c2[15:8],  c1[15:8],  c2[7:0],   c1[7:0]};
        end
    endfunction
    rad_part #(.CH2ODD(CH2ODD), .GAIN(GAIN)) dut (.sclk(sclk), .pclk(pclk), .clk_dac(cdac), .w128(w128), .w8(w8), .wr(wr), .wa(wa), .wd(wd), .ra(ra), .rd_stb(rd_stb),
        .rq(rq), .pe1(pe1), .frm_we(frm_we), .frm_din(frm_din), .frm_end(frm_end), .p_dac(p_dac));

    reg [127:0] win [0:NW-1];
    integer eI [0:NO-1], eQ [0:NO-1], eS [0:NO-1];
    integer err = 0, scen = 1;
    reg [8*512:1] fin, fexp;
    task bad(input string msg); begin err = err + 1; if (err <= 12) $display("ERROR: %s (t=%0t)", msg, $time); end endtask

    // ---------------------------------------------------------------- input: the set from the core start cycle
    integer idx = 1 << 30; reg [39:0] wc0 = 0; integer nstart = 0;
    reg [63:0] hist [0:8191];                              // the 8 CH2 samples of a word by word number (wc mod 8192) — for the snapshot
    reg [127:0] wsrc;
    always @(negedge sclk) begin
        if (dut.st2) begin idx = 0; wc0 = dut.wc; nstart = nstart + 1; end
        wsrc = (idx < NW) ? win[idx] : {$random, $random, $random, $random};
        w128 = (CH2ODD != 0) ? lay(wsrc[127:64], {$random, $random}) : wsrc;
        hist[dut.wc[12:0]] = wsrc[127:64];
        if (idx < (1 << 30)) idx = idx + 1;
    end

    // ---------------------------------------------------------------- every sample against the reference
    integer ns = 0, nsat_e = 0, nsat_g = 0;
    always @(negedge sclk) begin
        if (dut.st_ok) begin ns = 0; nsat_e = 0; nsat_g = 0; end
        if (dut.sv) begin
            if (ns < NO) begin
                if ($signed(dut.sd[15:0]) != eI[ns] || $signed(dut.sd[31:16]) != eQ[ns] || dut.ss != eS[ns][0]) begin
                    err = err + 1;
                    if (err <= 12) $display("ERROR: sample %0d: design %0d %0d sat %0d, reference %0d %0d sat %0d", ns,
                        $signed(dut.sd[15:0]), $signed(dut.sd[31:16]), dut.ss, eI[ns], eQ[ns], eS[ns]);
                end
                nsat_e = nsat_e + eS[ns];
            end
            nsat_g = nsat_g + dut.ss;
            ns = ns + 1;
        end
    end

    // ---------------------------------------------------------------- register bus
    task wreg(input [15:0] a, input [7:0] d);
        begin @(negedge sclk); wr = 1; wa = a; wd = d; @(negedge sclk); wr = 0; repeat (4) @(negedge sclk); end
    endtask
    reg [7:0] rv;
    task rreg(input [15:0] a);
        begin @(negedge sclk); ra = a; rd_stb = 1; @(negedge sclk); rd_stb = 0; repeat (4) @(negedge sclk); rv = rq; end
    endtask
    reg [15:0] rv16;
    task rreg16(input [15:0] a); begin rreg(a); rv16[7:0] = rv; rreg(a + 1); rv16[15:8] = rv; end endtask
    task expect8(input [15:0] a, input [7:0] v);
        begin rreg(a); if (rv !== v) begin err = err + 1; if (err <= 12) $display("ERROR: read 0x%04h = 0x%02h, expected 0x%02h", a, rv, v); end end
    endtask
    task expect16(input [15:0] a, input [15:0] v);
        begin rreg16(a); if (rv16 !== v) begin err = err + 1; if (err <= 12) $display("ERROR: read 0x%04h/+1 = %0d, expected %0d", a, rv16, v); end end
    endtask
    integer i, k;
    task cfg_ddc(input [6:0] r2, input [4:0] s_);
        begin
            wreg(16'h0501, 0); wreg(16'h0502, r2); wreg(16'h0503, s_);
            for (i = 0; i < 4; i = i + 1) wreg(16'h0504 + i, FTW[8*i +: 8]);
            for (i = 0; i < 4; i = i + 1) wreg(16'h0508 + i, PHI0[8*i +: 8]);
            for (k = 1; k < 8; k = k + 1) begin wreg(16'h0510 + 2 * k, KV[16*k +: 8]); wreg(16'h0511 + 2 * k, KV[16*k + 8 +: 8]); end
            if (GAIN != 0) for (k = 0; k < 4; k = k + 1) begin        // R3-b round 4: lane corrections 0x0530… and reading them back
                wreg(16'h0530 + 2 * k, DG[9*k +: 8]); wreg(16'h0531 + 2 * k, {7'd0, DG[9*k + 8]});
                expect8(16'h0530 + 2 * k, DG[9*k +: 8]); expect8(16'h0531 + 2 * k, {8{DG[9*k + 8]}});
            end else begin expect8(16'h0530, 0); expect8(16'h0531, 0); end
        end
    endtask
    task frm_on(input [15:0] pause);
        begin wreg(16'h0A02, 1); wreg(16'h0A03, 0); wreg(16'h0A30, pause[7:0]); wreg(16'h0A31, pause[15:8]); wreg(16'h0A00, 8'h05); end
    endtask

    // ---------------------------------------------------------------- frame reception (PCLK)
    reg [7:0] fb [0:FB-1];
    integer ndup = 0;
    integer nb = 0, nfr = 0, nfr_ep = 0, last_blk = -1, pend = -1, npart = 0, ngap = 0, maxblk = -1, epoch_exp = 0, nfr_chk = 0;
    integer got [0:63];
    initial for (i = 0; i < 64; i = i + 1) got[i] = 0;
    // with PE1 = 0 the mcb_out output FIFO does not take bytes (it is reset by the PE1 drop): the specific part sees the drop via 2 SCLK registers, and
    // bytes it has already issued keep going over frm_pclk for 2–3 more cycles — they never reach the CPU; the testbench does not take them either
    always @(posedge pclk) if (frm_we && pe1) begin
        if (nb < FB) fb[nb] = frm_din; else bad("byte beyond 6 144 in a frame");
        nb = nb + 1;
        if (nb == FB) begin if (fb[2] == 8'h15) check_raw; else check_frame; nb = 0; end
    end
    always @(negedge pe1) begin
        if (nb > 0) begin
            npart = npart + 1;
            if (nb >= 6) pend = fb[4] | (fb[5] << 8);
        end
        nb = 0;
    end
    // frm_end: the frame has ended — there must be no incomplete frame (a cut happens only on a PE1 drop)
    reg fe_d = 1;
    always @(posedge sclk) begin
        fe_d <= frm_end;
        if (frm_end & ~fe_d) fork begin repeat (4) @(posedge sclk); if (nb != 0 && pe1) bad("frame did not end at 6 144 bytes"); end join_none
    end
    reg [7:0] x; integer blk, n0, sI, sQ, satb, e_sat, j; reg [39:0] ts, ts_e;
    // raw CH2 snapshot (type 5): byte b of frame word m (1…383) = CH2 sample (b mod 8) of word number timestamp + 2(m − 1) + (b ≥ 8)
    integer nraw = 0, rawno = 0;
    task check_raw;
        begin
            nraw = nraw + 1;
            x = 0; for (j = 0; j < 15; j = j + 1) x = x ^ fb[j];
            ts = {fb[10], fb[9], fb[8], fb[7], fb[6]};
            if (fb[0] != 8'h46 || fb[1] != 8'h23 || fb[15] != x || fb[3] != 0 || fb[11] != 0 || fb[12] != 0 || fb[14] != 0)
                bad("snapshot: header");
            if ((fb[4] | (fb[5] << 8)) != rawno) begin err = err + 1; $display("ERROR: snapshot number %0d, expected %0d", fb[4] | (fb[5] << 8), rawno); end
            rawno = rawno + 1;
            for (j = 16; j < FB; j = j + 1)
                if (fb[j] !== hist[(ts + 2 * ((j - 16) / 16) + (((j - 16) % 16) >= 8)) % 8192][8 * ((j - 16) % 8) +: 8]) begin
                    err = err + 1;
                    if (err <= 12) $display("ERROR: snapshot byte %0d = %02h, input %02h", j, fb[j],
                        hist[(ts + 2 * ((j - 16) / 16) + (((j - 16) % 16) >= 8)) % 8192][8 * ((j - 16) % 8) +: 8]);
                end
        end
    endtask
    task check_frame;
        begin
            nfr = nfr + 1;
            x = 0; for (j = 0; j < 15; j = j + 1) x = x ^ fb[j];
            blk = fb[4] | (fb[5] << 8);
            ts = {fb[10], fb[9], fb[8], fb[7], fb[6]};
            if (fb[0] != 8'h46 || fb[1] != 8'h23 || fb[2] != 8'h14) bad("header: not 46 23 14");
            if (fb[15] != x) bad("header: XOR");
            if (fb[14] != 0 || fb[3][5:0] != 0) bad("header: byte 14 or bits 3[5:0] ≠ 0");
            if (fb[11] != R2 || fb[12] != S) bad("header: R2/S");
            if (fb[13] != epoch_exp[7:0]) bad("header: epoch");
            if (pend >= 0 && blk != pend) begin err = err + 1; $display("ERROR: after the abort of frame %0d, frame %0d arrived", pend, blk); end
            pend = -1;
            if (blk == last_blk) ndup = ndup + 1;           // a PE1 drop in the tail of a complete frame — the same frame once more (rad_frm)
            else if (blk < last_blk) begin err = err + 1; $display("ERROR: number %0d after %0d (repeat/order)", blk, last_blk); end
            if (blk != last_blk && (blk != last_blk + 1) != fb[3][6]) begin err = err + 1; $display("ERROR: bit 6 (gap) = %0d at %0d after %0d", fb[3][6], blk, last_blk); end
            if (blk > last_blk + 1) ngap = ngap + (blk - last_blk - 1);
            if (blk < 64 && blk != last_blk) got[blk] = got[blk] + 1;
            last_blk = blk; if (blk > maxblk) maxblk = blk;
            ts_e = wc0 + (blk * NSMP + 1) * R2 - 1 + LAT;
            if (ts != ts_e) begin err = err + 1; $display("ERROR: block %0d timestamp = %0d, expected %0d", blk, ts - wc0, ts_e - wc0); end
            n0 = blk * NSMP;
            if (n0 + NSMP <= NO) begin
                nfr_chk = nfr_chk + 1; e_sat = 0;
                for (j = 0; j < NSMP; j = j + 1) begin
                    sI = $signed({fb[17 + 4*j], fb[16 + 4*j]}); sQ = $signed({fb[19 + 4*j], fb[18 + 4*j]});
                    e_sat = e_sat | eS[n0 + j];
                    if (sI != eI[n0 + j] || sQ != eQ[n0 + j]) begin
                        err = err + 1;
                        if (err <= 12) $display("ERROR: frame %0d sample %0d: %0d %0d, reference %0d %0d", blk, j, sI, sQ, eI[n0 + j], eQ[n0 + j]);
                    end
                end
                if (fb[3][7] != e_sat) begin err = err + 1; $display("ERROR: bit 7 (saturation) of frame %0d = %0d, reference %0d", blk, fb[3][7], e_sat); end
            end
        end
    endtask

    // ---------------------------------------------------------------- scenarios
    integer t, cut, ncut, cyc, wait_n;
    integer cuts [0:5];
    initial begin cuts[0] = 1; cuts[1] = 16; cuts[2] = 17; cuts[3] = 100; cuts[4] = 3000; cuts[5] = 6143; end
    task run_start; begin wreg(16'h0500, 8'h01); epoch_exp = epoch_exp + 1; last_blk = -1; pend = -1; end endtask
    task wait_blocks(input integer nbk);   // wait until nbk blocks (of reference samples) have gone into the ring
        begin while (ns < nbk * NSMP) @(negedge sclk); end
    endtask
    integer nblk;
    initial begin
        if (!$value$plusargs("in=%s", fin) || !$value$plusargs("exp=%s", fexp)) begin $display("required: +in= +exp="); $finish; end
        if (!$value$plusargs("scen=%d", scen)) scen = 1;
        $readmemh(fin, win);
        t = $fopen(fexp, "r");
        for (i = 0; i < NO; i = i + 1) if ($fscanf(t, "%d %d %d\n", eI[i], eQ[i], eS[i]) != 3) begin $display("bad exp, line %0d", i); $finish; end
        $fclose(t);
        nblk = NO / NSMP;
        repeat (10) @(negedge sclk);
        if (scen == 4) begin
            // ---- after load
            expect8(16'h0500, 8'h10); expect8(16'h0501, 0); expect8(16'h0502, 48); expect8(16'h0503, 20);
            expect8(16'h0508, 8'h00); expect8(16'h0509, 8'h00); expect8(16'h050A, 8'h20); expect8(16'h050B, 8'h00);
            expect8(16'h050F, LAT); expect8(16'h0546, 0); expect16(16'h0544, 0);
            expect8(16'h0600, 8'h02);                         // 0x0A02/03 = 0 ≠ 1
            expect8(16'h0A00, 0); expect8(16'h0A30, 0); expect8(16'h0400, 0); expect8(16'h0520, 0); expect8(16'h05FF, 0);
            // ---- R2: limit 4…64
            wreg(16'h0502, 0);   expect8(16'h0502, 4);
            wreg(16'h0502, 3);   expect8(16'h0502, 4);
            wreg(16'h0502, 65);  expect8(16'h0502, 64);
            wreg(16'h0502, 127); expect8(16'h0502, 64);
            wreg(16'h0502, 200); expect8(16'h0502, 64);
            wreg(16'h0502, 64);  expect8(16'h0502, 64);
            wreg(16'h0502, 5);   expect8(16'h0502, 5);
            wreg(16'h0520, 8'hAA); expect8(16'h0520, 0); wreg(16'h0510, 8'h55); expect8(16'h0510, 0);
            // ---- MODE_ERR
            wreg(16'h0501, 1); expect8(16'h0501, 1); wreg(16'h0500, 1); expect8(16'h0500, 8'h12);
            wreg(16'h0500, 4); expect8(16'h0500, 8'h10);     // CLR
            wreg(16'h0501, 0); w8 = 0; wreg(16'h0500, 1); expect8(16'h0500, 8'h02); w8 = 1; wreg(16'h0500, 4);
            expect8(16'h0546, 0);                             // a rejected START does not change the epoch
            cfg_ddc(R2, S);
            for (k = 1; k < 8; k = k + 1) begin expect8(16'h0510 + 2 * k, KV[16*k +: 8]); expect8(16'h0511 + 2 * k, KV[16*k + 8 +: 8]); end
            for (i = 0; i < 4; i = i + 1) expect8(16'h0504 + i, FTW[8*i +: 8]);
            run_start; expect8(16'h0500, 8'h11); expect8(16'h0546, 1);
            // w8 dropped while running → stop, MODE_ERR; then again
            repeat (200) @(negedge sclk); w8 = 0; repeat (3) @(negedge sclk); w8 = 1;
            rreg(16'h0500); if ((rv & 8'hFB) != 8'h12) begin err = err + 1; $display("ERROR: 0x0500 = 0x%02h after the w8 fall, expected 0x12 (SAT bit any)", rv); end
            wreg(16'h0500, 4); run_start; expect8(16'h0546, 2);
            // 0x0A02/03 ≠ 1: no readout even though PE1 = 1 and blocks are ready
            wreg(16'h0A02, 2); wreg(16'h0A03, 0); wreg(16'h0A30, 200); wreg(16'h0A31, 0); wreg(16'h0A00, 8'h05); pe1 = 1;
            wait_blocks(2); repeat (2000) @(negedge sclk);
            if (nfr != 0 || nb != 0) bad("output with 0x0A02/03 ≠ 1");
            expect8(16'h0600, 8'h26);                         // 2 ready slots, something ready, 0x0A02/03 ≠ 1
            wreg(16'h0A02, 1); wreg(16'h0A03, 0);              // applied on the high byte (S1 A2.2)
            wait_blocks(nblk); repeat (6 * 3400) @(negedge sclk);
            if (nfr_chk != nblk) begin err = err + 1; $display("ERROR: frames checked %0d of %0d", nfr_chk, nblk); end
            wreg(16'h0500, 2); repeat (100) @(negedge sclk);  // STOP
            rreg16(16'h0544); if (rv16 != nsat_g) begin err = err + 1; $display("ERROR: 0x0544 = %0d, saturated samples %0d", rv16, nsat_g); end
            $display("saturated samples: design %0d (0x0544), of them within the set per the reference %0d", rv16, nsat_e);
            if (nsat_e == 0) bad("no saturation in the edge set — the check is empty");
            expect8(16'h0500, 8'h14);                         // stopped, SAT
            // raw CH2 snapshot (Ch-R1): with the DDC stopped — a type 5 frame with the input words; while running — refused
            expect8(16'h0550, 0); expect8(16'h0551, 0);
            wreg(16'h0550, 1); repeat (800) @(negedge sclk); expect8(16'h0550, 8'h02); expect8(16'h0551, 1);
            repeat (4000) @(negedge sclk);
            wreg(16'h0550, 1); repeat (800) @(negedge sclk);
            w8 = 0; wreg(16'h0550, 1); expect8(16'h0550, 8'h06); w8 = 1;
            repeat (4000) @(negedge sclk);
            if (nraw != 2) begin err = err + 1; $display("ERROR: snapshots received %0d of 2", nraw); end
            // second run (epoch 3): numbers from 0, stream from the start of the set
            pe1 = 0; repeat (20) @(negedge sclk); nfr_chk = 0; for (i = 0; i < 64; i = i + 1) got[i] = 0;
            run_start; expect8(16'h0500, 8'h11); expect16(16'h0544, 0); expect16(16'h0608, 0); pe1 = 1;
            wreg(16'h0550, 1); expect8(16'h0550, 8'h06);      // DDC running — refused (bit 1 "ready" is from the previous snapshot)
            wait_blocks(2); repeat (2 * 3400 + 7000) @(negedge sclk);
            if (nfr_chk < 2 || got[0] != 1 || got[1] != 1) begin err = err + 1; $display("ERROR: frames after the second START %0d", nfr_chk); end
            expect8(16'h0546, 3);
        end else begin
            cfg_ddc(R2, S); frm_on(200);
            run_start; expect8(16'h0500, 8'h11);
            if (scen == 1) begin
                pe1 = 1; wait_blocks(nblk); repeat (3 * 3400 + 2000) @(negedge sclk);
            end else if (scen == 2) begin
                pe1 = 1; ncut = 0;
                for (cut = 0; cut < 6; cut = cut + 1) begin     // cut at a given frame byte
                    while (nb != cuts[cut]) @(posedge pclk);
                    #1 pe1 = 0; repeat (40 + 37 * cut) @(negedge sclk); pe1 = 1;
                end
                while (ns < nblk * NSMP) begin                  // random pauses within the tolerance
                    wait_n = ($random & 32'h7) < 3 ? 300 + ($random & 32'h7FF) : 4000 + ($random & 32'h1FFF);
                    repeat (wait_n) @(negedge sclk);
                    pe1 = 0; repeat (20 + ($random & 32'h1FF)) @(negedge sclk); pe1 = 1;
                end
                repeat (4 * 3400 + 2000) @(negedge sclk);
            end else if (scen == 3) begin
                pe1 = 1; while (nfr < 1) @(negedge sclk);
                pe1 = 0; wait_blocks(7); pe1 = 1;               // ≈ 6 blocks without readout: the ring has 5 slots
                expect8(16'h0500, 8'h19);                       // RUN, OVF, w8
                rreg(16'h0600); if (!rv[3]) bad("0x0600 bit 3 (OVF) = 0");
                wait_blocks(nblk); repeat (5 * 3400 + 2000) @(negedge sclk);
            end
            // ---- stream results: switch the output off, wait for the end of the frame and the tail
            wreg(16'h0A00, 0); repeat (4000) @(negedge sclk);
            if (scen == 1 && ndup != 0) bad("full frame repeated without a PE1 fall");
            if (scen != 3) for (i = 0; i < nblk; i = i + 1) if (got[i] != 1) begin err = err + 1; $display("ERROR: block %0d received %0d times", i, got[i]); end
            if (nfr_chk != nblk - ngap && scen != 3) begin err = err + 1; $display("ERROR: frames checked %0d", nfr_chk); end
            rreg16(16'h0604); if (rv16 != ngap) begin err = err + 1; $display("ERROR: 0x0604 = %0d, numbers skipped %0d", rv16, ngap); end
            if (scen == 3 && ngap == 0) bad("there was no overflow — the scenario is empty");
            if (scen != 3 && ngap != 0) bad("blocks dropped where they must not be");
            rreg16(16'h0608); if (rv16 != nfr - ndup) begin err = err + 1; $display("ERROR: 0x0608 = %0d, frames %0d, repeats %0d", rv16, nfr, ndup); end
            rreg16(16'h060C); if (rv16 != last_blk) begin err = err + 1; $display("ERROR: 0x060C = %0d, last %0d", rv16, last_blk); end
            rreg16(16'h060A); if (rv16 < npart) begin err = err + 1; $display("ERROR: 0x060A = %0d < aborted %0d", rv16, npart); end
            $display("aborts: 0x060A = %0d, aborted frames with bytes %0d", rv16, npart);
            rreg16(16'h0606); $display("peak fill 0x0606 = %0d words", rv16);
            if (scen == 3) begin
                wreg(16'h0500, 4); rreg(16'h0500); if (rv[3]) bad("CLR did not clear OVF");
                expect16(16'h0604, 0); expect16(16'h0608, 0); expect16(16'h060A, 0);
            end
        end
        if (scen == 4) $display("raw CH2 snapshots received and checked: %0d", nraw);
        $display("scenario %0d: frames %0d (checked against the reference %0d, full repeats %0d), numbers skipped %0d, samples into the ring %0d, core starts %0d",
                 scen, nfr, nfr_chk, ndup, ngap, ns, nstart);
        if (err == 0) $display("RESULT: PASS"); else $display("RESULT: ERRORS (%0d)", err);
        $finish;
    end
    initial begin #600_000_000; $display("RESULT: ERRORS (timeout)"); $finish; end
endmodule
