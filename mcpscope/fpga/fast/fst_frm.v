// mcpscope K2 (FAST), stage F2-A: frame upload to the processor (node 0x0A20…), one segment.
// Based on patch/fpga/scope9/blk/frm_csi.v (a word is 8 SCLK cycles of 2 bytes, padding with zero words up to a 384-word line)
// and the F0 draft mcpscope/ref/f0/src/f0_frm.v (header as the first word, upload without a request, pause).
// Frame on the bus: a header word (from the fst_ring table row), frame data words (starting from word 0x0A22/23, count
// 0x0A24/25; 0 — to the end of the frame), padding with zero words to a whole line and to no fewer than 0x0A02/03 lines
// (the line count is set before the upload; with 8 bits the shift s = 0 and padding is only to the line).
// Start order: a request (0x0A20 bit 0) is written while PE1 = 0 and outputs nothing; the upload starts when PE1 = 1, output
// is enabled (0x0A00 bit 0), the source is frame (0x0A00 bits 3:2 = 1), the segment has been written, the pause after the
// previous frame has elapsed, and there is a request or 0x0A2B bit 0 with a segment not yet uploaded. PE1 falling in the
// middle of a frame: output stops on the same cycle (the common-part output FIFO is reset by the PE1 fall itself, mcb_out),
// the frame is not counted, the segment stays ready and is output again from the start, with the same header (the number
// comes from the table row).
// Pause between frames (0x0A30/31 — a common-part register, here its copy on write): the next start is no earlier than
// P + 32 SCLK cycles after the writer has handed over the last byte (32 cycles to drain the output FIFO, like the
// 2·P + 64 PCLK cycles for stream frames in mcb_out).
// Registers (block 0x0A2x): 0x20 W bit 0 — request; R bit 0 — upload in progress. 0x21 RW segment (stored; one segment).
//   0x22/23 RW first word; 0x24/25 RW word count (0 — to the end of the frame). 0x26 R bit 0 in progress, bit 1 an upload took place.
//   0x27/28 R frame words sent; 0x29/2A R padding words. 0x2B RW bit 0 — upload a ready segment without a request.
//   0x2C/2D R frames uploaded since the last arm (snapshot on read of 0x2C).
// F2-I (Ch-016, V-2: wait not forever but a reasonable time): a request lives no longer than the limit 0x0A2E/2F
//   (RW, 16 bits, unit — 65,536 SCLK cycles; after load 1,000 ≈ 1.05 / 1.10 / 1.23 s at 1000 / 950 / 850; each byte
//   takes effect immediately, the limit is taken at the moment the request is written). Counting starts at the request write
//   regardless of PE1. If the upload for it has not started (segment not written, PE1 = 0, output disabled, pause in
//   progress), the request is dropped: nothing goes to the bus, 0x0A26 bit 2 = 1 (cleared by the next request). A dropped
//   request does not revive without a new one. 0 — the request is dropped immediately. Read of 0x0A20 bit 1 — a request is
//   waiting. Without a request (0x0A2B bit 0) the limit does not apply.
// Bit 2 of register 0x0A20 ("no padding to a line") is not set in this family — it is not executed and reads as 0.
module fst_frm #(parameter integer AW = 12, parameter integer RD_LAT = 4, parameter integer LINE_W = 384) (
    input              clk,
    input              wr, input [15:0] wa, input [7:0] wd, input [15:0] ra, input rd_stb,
    output reg [7:0]   rq = 0,
    input              pe1_s,               // PE1, synchronized to SCLK
    input      [15:0]  flen,
    input      [127:0] hdr,
    input              seg_rdy, arm,
    output             rd_en,
    output     [AW-1:0] rd_idx,
    input      [127:0] rd_q,
    input              rd_qv,
    output reg         o_v = 0,
    output reg [7:0]   o_b0 = 0, o_b1 = 0,
    output             busy,
    output reg         o_end = 1,
    output reg         up_done = 0          // upload finished (not interrupted by a PE1 fall): pulse, for re-arm via 0x0601
);
    // ---- registers: local ones and copies of the common-part output registers (0x0A00, 0x0A02/03, 0x0A30/31 — on write, as in mcb_out)
    reg wq = 0; reg [7:0] waq = 0, wdq = 0;
    reg oe = 0, sfrm = 0; reg [7:0] fl_lo = 0; reg [12:0] fl = 0; reg [7:0] pl_lo = 0; reg [15:0] pause = 16'd6250;
    reg [7:0] seg = 0; reg [15:0] fw = 0, cnt = 0; reg autou = 0; reg req = 0;
    reg [15:0] rlim = 16'd1000; reg [15:0] rtu = 0, rtp = 0; reg rtz = 1'b1, rov = 1'b0;   // F2-I, V-2: request limit (units, fractions)
    wire start;
    always @(posedge clk) begin
        wq <= wr && wa[15:8] == 8'h0A; waq <= wa[7:0]; wdq <= wd;
        if (start) req <= 1'b0;
        else if (req && rtz) begin req <= 1'b0; rov <= 1'b1; end          // limit expired, upload has not started
        if (!rtz) begin                                                   // remaining = (rtu−1)·65,536 + rtp + 1 cycles
            rtp <= rtp - 1'b1; if (rtp == 16'd0) rtu <= rtu - 1'b1;
            rtz <= rtp == 16'd0 && rtu == 16'd1;
        end
        if (wq) case (waq)
            8'h00: begin oe <= wdq[0]; sfrm <= wdq[3:2] == 2'd1; end
            8'h02: fl_lo <= wdq;
            8'h03: fl <= {wdq[4:0], fl_lo};
            8'h30: pl_lo <= wdq;
            8'h31: pause <= {wdq, pl_lo};
            8'h20: if (wdq[0]) begin req <= 1'b1; rtu <= rlim; rtp <= 16'hFFFF; rtz <= rlim == 16'd0; rov <= 1'b0; end
            8'h2E: rlim[7:0] <= wdq; 8'h2F: rlim[15:8] <= wdq;
            8'h21: seg <= wdq;
            8'h22: fw[7:0] <= wdq;  8'h23: fw[15:8] <= wdq;
            8'h24: cnt[7:0] <= wdq; 8'h25: cnt[15:8] <= wdq;
            8'h2B: autou <= wdq[0];
            default: ;
        endcase
    end

    // ---- start, pause
    localparam [1:0] H_IDLE = 2'd0, H_HDR = 2'd1, H_DATA = 2'd2;
    reg [1:0] hst = H_IDLE;
    reg go_ok = 0, rdy = 0, unl = 0, start_d = 0, was_end = 1, pz_z = 1; reg [16:0] pz = 0;
    assign busy = hst != H_IDLE;
    assign start = go_ok & ((req & seg_rdy) | (autou & rdy)) & ~start_d;
    always @(posedge clk) begin
        rdy <= seg_rdy & ~unl;
        go_ok <= pe1_s & oe & sfrm & pz_z & ~busy & o_end;
        start_d <= start;
        was_end <= o_end;
        if (o_end & ~was_end) begin pz <= {1'b0, pause} + 17'd32; pz_z <= 1'b0; end
        else if (!pz_z) begin pz <= pz - 1'b1; pz_z <= pz == 17'd1; end
    end

    // ---- word requests: a frame word or a zero padding word, no more often than once per 8 cycles
    reg was = 0;
    reg [15:0] left = 0, idx = 0, sent = 0, pads = 0, upl = 0; reg [8:0] wm = 0; reg [12:0] ln = 0;
    reg [2:0] ic = 0; reg [RD_LAT-1:0] zd = 0;
    reg [3:0] oc = 0;
    wire abort = busy && !pe1_s;
    wire slot = hst == H_DATA && ic == 3'd0;
    wire need_pad = wm != 9'd0 || ln < fl;
    wire issue_rd = slot && !abort && left != 16'd0;
    wire issue_z = slot && !abort && left == 16'd0 && need_pad;
    wire fin = slot && !abort && left == 16'd0 && !need_pad && zd == 0 && oc == 4'd0 && !rd_qv;
    wire wm_last = wm == LINE_W - 1;
    assign rd_en = issue_rd; assign rd_idx = idx[AW-1:0];
    reg hv = 0;
    always @(posedge clk) up_done <= hst == H_DATA && fin;
    always @(posedge clk) begin
        if (ic != 3'd0) ic <= ic - 1'b1;
        hv <= 1'b0;
        if (arm) begin upl <= 16'd0; unl <= 1'b0; end
        if (start) begin
            hst <= H_HDR; hv <= 1'b1; was <= 1'b1; idx <= fw; sent <= 16'd0; pads <= 16'd0; wm <= 9'd1; ln <= 13'd0; ic <= 3'd7;
            left <= (cnt != 16'd0) ? cnt : (flen > fw ? flen - fw : 16'd0);
        end else if (abort) hst <= H_IDLE;
        else if (hst == H_HDR) hst <= H_DATA;
        else if (hst == H_DATA) begin
            if (issue_rd | issue_z) begin
                ic <= 3'd7; wm <= wm_last ? 9'd0 : wm + 1'b1; if (wm_last) ln <= ln + 1'b1;
                if (issue_rd) begin idx <= idx + 1'b1; left <= left - 1'b1; sent <= sent + 1'b1; end
                else pads <= pads + 1'b1;
            end else if (fin) begin hst <= H_IDLE; upl <= upl + 1'b1; unl <= 1'b1; end
        end
        zd <= abort ? {RD_LAT{1'b0}} : {zd[RD_LAT-2:0], issue_z};
    end
    wire zq = zd[RD_LAT-1];

    // ---- byte output: 8 cycles per word, pairs directly from hdr / rd_q (held until the next word); the last pair from tl
    wire [2:0] pk = 3'd0 - oc[2:0];
    reg hsel = 0, zw = 0; reg [15:0] tl = 0;
    wire [15:0] pr = hsel ? hdr[16*pk +: 16] : rd_q[16*pk +: 16];
    always @(posedge clk) begin
        o_v <= 1'b0;
        if (oc != 4'd0 && !abort) begin o_v <= 1'b1; {o_b1, o_b0} <= zw ? 16'd0 : (oc == 4'd1) ? tl : pr; end
        if (abort) oc <= 4'd0;
        else if (hv) begin hsel <= 1'b1; zw <= 1'b0; tl <= hdr[127:112]; oc <= 4'd8; end
        else if ((rd_qv & busy) | zq) begin hsel <= 1'b0; zw <= ~rd_qv; tl <= rd_q[127:112]; oc <= 4'd8; end
        else if (oc != 4'd0) oc <= oc - 1'b1;
        o_end <= !busy && oc == 4'd0 && !o_v;
    end

    // ---- register read
    reg [15:0] upl_s = 0;
    always @(posedge clk) begin
        if (rd_stb && ra == 16'h0A2C) upl_s <= upl;
        if (ra[15:4] != 12'h0A2) rq <= 8'h00;
        else case (ra[3:0])
            4'h0: rq <= {6'd0, req, busy};
            4'h1: rq <= seg;
            4'h2: rq <= fw[7:0];   4'h3: rq <= fw[15:8];
            4'h4: rq <= cnt[7:0];  4'h5: rq <= cnt[15:8];
            4'h6: rq <= {5'd0, rov, was, busy};
            4'h7: rq <= sent[7:0]; 4'h8: rq <= sent[15:8];
            4'h9: rq <= pads[7:0]; 4'hA: rq <= pads[15:8];
            4'hB: rq <= {7'd0, autou};
            4'hC: rq <= upl_s[7:0]; 4'hD: rq <= upl_s[15:8];
            4'hE: rq <= rlim[7:0];  4'hF: rq <= rlim[15:8];
            default: rq <= 8'h00;
        endcase
    end
endmodule
