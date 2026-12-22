// mcpscope K2 (FAST), stage F2-A: the FAST specific part (part B) for the common base mcb_base — the "specific part" ports
// with no changes to the base: register bus (p_*), word in time order and word count (w128, wcnt, w8), frame write into the
// output FIFO (frm_we, frm_din, frm_end; the "frame" source is mcb_out with FRM = 1).
// F2-B: manual start (0x0438), re-arm after upload (0x0601 bit 0).
// F2-A contents: edge event (fst_trig, 0x04xx), frame memory of one segment of 3,072 words (fst_ring, 0x06xx), frame upload
// with a header (fst_frm, 0x0A20…0x0A2D) and transfer of byte pairs to the PCLK clock (frm_pclk, unchanged).
// PE1 is a pin input (read only; the pin is not driven), two SCLK registers.
// The word count is local (wc): like mcb_word.wcnt (mcb_word.v:37 — 0 from load, +1 on every SCLK cycle, not reset by a
// repeated clock start), so wc = wcnt on every cycle by construction. A local copy, so that the common wcnt goes only to
// mcb_out (timestamp of stream frames ts1, the SCLK → PCLK path). The copy alone does not close the wcnt → ts1 path: in the
// s4 sweep (without the specific-part load) it is again down to −24.6 % — that is the placement of the common part
// (FINDINGS No. 305). The tb_fast testbench checks wc = wcnt on every cycle.
// Read: the specific part takes the address and read strobe into its own register (ra_l, rs_l — a single load on the mcb_bus
// bus: in F2-A the u/bus/ra → mcb_svc common-part read paths lost slack because of the fan-out to the FAST blocks); the blocks
// return a register by ra_l, here an OR without a register: there are still two registers on the "strobe → byte" path (as in
// f0_vf / scope9.v); the base takes the byte one more cycle later (mcb_base: rdata), the bus on the CAP-th cycle after the
// strobe (mcb_bus).
module fst_part #(parameter integer DEPTH = 3072, parameter integer AW = 12)(
    input              sclk, pclk,
    input      [127:0] w128,
    input              w8,
    input              wr, input [15:0] wa, input [7:0] wd, input [15:0] ra, input rd_stb,
    output     [7:0]   rq,
    input              pe1,
    output             frm_we, output [7:0] frm_din, output frm_end
);
    reg [47:0] wc = 48'd0;
    always @(posedge sclk) wc <= wc + 1'b1;
    reg [15:0] ra_l = 16'd0; reg rs_l = 1'b0;
    always @(posedge sclk) begin ra_l <= ra; rs_l <= rd_stb; end
    reg [1:0] p1s = 2'b00;
    always @(posedge sclk) p1s <= {p1s[0], pe1};
    wire pe1_s = p1s[1];

    wire tq_ev, tq_fo, up_done; wire [3:0] tq_idx; wire [47:0] tq_word; wire [7:0] rq_t, rq_r, rq_f;
    fst_trig trig(.clk(sclk), .w8(w8), .d(w128), .wcnt(wc), .wr(wr), .wa(wa), .wd(wd), .ra(ra_l), .rd_stb(rs_l), .rq(rq_t),
        .tq_ev(tq_ev), .tq_idx(tq_idx), .tq_word(tq_word), .tq_fo(tq_fo));
    wire up_busy, rd_en, rd_qv, seg_rdy, arm; wire [AW-1:0] rd_idx; wire [127:0] rd_q, hdr; wire [15:0] flen;
    fst_ring #(.DEPTH(DEPTH), .AW(AW), .TLAT(6)) ring(.clk(sclk), .w8(w8), .d(w128), .tq_ev(tq_ev), .tq_idx(tq_idx),
        .tq_word(tq_word), .tq_fo(tq_fo), .up_done(up_done), .wr(wr), .wa(wa), .wd(wd), .ra(ra_l), .rd_stb(rs_l), .rq(rq_r), .up_busy(up_busy),
        .rd_en(rd_en), .rd_idx(rd_idx), .rd_q(rd_q), .rd_qv(rd_qv), .hdr(hdr), .flen(flen), .seg_rdy(seg_rdy), .arm_o(arm));
    wire fv; wire [7:0] fb0, fb1;
    fst_frm #(.AW(AW), .RD_LAT(4)) frm(.clk(sclk), .wr(wr), .wa(wa), .wd(wd), .ra(ra_l), .rd_stb(rs_l), .rq(rq_f), .pe1_s(pe1_s),
        .flen(flen), .hdr(hdr), .seg_rdy(seg_rdy), .arm(arm), .rd_en(rd_en), .rd_idx(rd_idx), .rd_q(rd_q), .rd_qv(rd_qv),
        .o_v(fv), .o_b0(fb0), .o_b1(fb1), .busy(up_busy), .o_end(frm_end), .up_done(up_done));
    frm_pclk fp(.sclk(sclk), .pclk(pclk), .v(fv), .b0(fb0), .b1(fb1), .we(frm_we), .din(frm_din));
    assign rq = rq_t | rq_r | rq_f;                     // each block returns 0 outside its own addresses
endmodule
