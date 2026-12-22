// fnirsi-fm R3-b: unloading of RADIO IQ frames to the processor (per the RADIO FPGA spec) — modelled on mcpscope fast/fst_frm.v
// (F2-A): a ring word is 8 SCLK cycles of 2 bytes (low pair first) → frm_pclk → mcb_out output FIFO (source "frame").
// Frame = one CSI line = 384 words (header + 383 data words), no padding (0x0A02/03 must be 1, otherwise there is no start).
// Start (like fst_frm, without a request): PE1 = 1 (two registers), output enabled (0x0A00 bit 0), source — frame (bits 3:2 = 1),
// 0x0A02/03 = 1, the pause has passed (0x0A30/31 + 32 cycles after the end of the previous frame), a ready slot exists (rdy).
// PE1 falling edge in the middle of a frame: output stops in the same cycle (the mcb_out output FIFO is reset by the PE1 falling edge itself), pulse abrt,
// the slot stays ready (no fin) and is output again from the start — the same header from the ring. kill (START DDC) — the same without counting.
// Tail (R3-b, 🟡 beyond fst_frm): the last bytes of a frame, after leaving the private part, still pass through frm_pclk and the mcb_out output FIFO
// (which the PE1 falling edge resets); therefore the slot is freed (fin) not immediately but TAIL SCLK cycles after the last pair, if PE1
// stays = 1 all that time; a PE1 falling edge in the tail is also an abort (abrt), the frame is output again (the processor may end up with two full frames with
// one number — either one is taken). A new frame does not start while the tail is running.
// Copies of 0x0A00, 0x0A02/03, 0x0A30/31 — on write, like fst_frm.v:44-72; there are no own registers in 0x0Axx (reading 0x0Axx gives 0).
module rad_frm #(parameter integer NW = 384, parameter integer TAIL = 64) (
    input              clk,
    input              wr, input [15:0] wa, input [7:0] wd,
    input              pe1_s,
    input              rdy,                 // a ready slot exists
    input      [10:0]  rbase,               // address of word 0 of the slot to unload (held until the slot is freed)
    input              kill,
    output reg [10:0]  rd_a = 11'd0,        // ring read address (held for 8 cycles)
    input      [127:0] rd_q,                // word at rd_a from two cycles ago
    output reg         o_v = 1'b0,
    output reg [7:0]   o_b0 = 8'd0, o_b1 = 8'd0,
    output reg         o_end = 1'b1,
    output             busy,
    output reg         fin = 1'b0,          // frame output entirely and the tail passed without a PE1 falling edge (pulse): free the slot
    output reg         abrt = 1'b0,         // abort by a PE1 falling edge (pulse)
    output             fl_bad               // 0x0A02/03 ≠ 1
);
    // ---- copies of the output registers of the common part (on write)
    reg wq = 1'b0; reg [7:0] waq = 8'd0, wdq = 8'd0;
    reg oe = 1'b0, sfrm = 1'b0; reg [7:0] fl_lo = 8'd0; reg [12:0] fl = 13'd0; reg [7:0] pl_lo = 8'd0; reg [15:0] pause = 16'd6250;
    reg fl_one = 1'b0;
    always @(posedge clk) begin
        wq <= wr && wa[15:8] == 8'h0A; waq <= wa[7:0]; wdq <= wd;
        if (wq) case (waq)
            8'h00: begin oe <= wdq[0]; sfrm <= wdq[3:2] == 2'd1; end
            8'h02: fl_lo <= wdq;
            8'h03: fl <= {wdq[4:0], fl_lo};
            8'h30: pl_lo <= wdq;
            8'h31: pause <= {wdq, pl_lo};
            default: ;
        endcase
        fl_one <= fl == 13'd1;
    end
    assign fl_bad = ~fl_one;

    // ---- start, pause (like fst_frm.v:75-86)
    reg tl = 1'b0; reg [6:0] tcnt = 7'd0;                  // tail
    reg bsy = 1'b0, go_ok = 1'b0, start_d = 1'b0, was_end = 1'b1, pz_z = 1'b1; reg [16:0] pz = 17'd0;
    assign busy = bsy;
    wire abort = (bsy | tl) & ~pe1_s;
    wire start = go_ok & rdy & ~start_d & ~kill;
    always @(posedge clk) begin
        go_ok <= pe1_s & oe & sfrm & fl_one & pz_z & ~bsy & ~tl & o_end;
        start_d <= start;
        was_end <= o_end;
        if (o_end & ~was_end) begin pz <= {1'b0, pause} + 17'd32; pz_z <= 1'b0; end
        else if (!pz_z) begin pz <= pz - 1'b1; pz_z <= pz == 17'd1; end
    end

    reg emr = 1'b0, elast = 1'b0; reg [2:0] pk = 3'd0;
    wire fin_now = emr & pk == 3'd7 & elast & ~(kill | abort);      // last pair of the last word
    // ---- word reads: address once per 8 cycles; ld — the first cycle when rd_q for the new address is ready (2 cycles after the address change)
    reg [2:0] ic = 3'd0; reg [8:0] widx = 9'd0;
    reg iss = 1'b0, iss_l = 1'b0, i1 = 1'b0, i1_l = 1'b0, ld = 1'b0, ld_l = 1'b0;
    always @(posedge clk) begin
        iss <= 1'b0; iss_l <= 1'b0;
        if (kill | abort) begin bsy <= 1'b0; ic <= 3'd0; end
        else if (start) begin
            bsy <= 1'b1; rd_a <= rbase; iss <= 1'b1; iss_l <= 1'b0; widx <= 9'd1; ic <= 3'd7;
        end else if (bsy) begin
            ic <= ic - 1'b1;
            if (ic == 3'd0 && widx != NW[8:0]) begin
                rd_a <= rd_a + 1'b1; iss <= 1'b1; iss_l <= widx == NW - 1; widx <= widx + 1'b1;
            end
            if (fin_now) bsy <= 1'b0;
        end
        i1 <= iss & ~(kill | abort); i1_l <= iss_l;
        ld <= i1 & ~(kill | abort); ld_l <= i1_l;
    end

    // ---- pair output: ld — pair 0 and then 7 cycles of pairs 1…7 from the same rd_q
    always @(posedge clk) begin
        fin <= 1'b0;
        if (kill | abort) tl <= 1'b0;
        else if (fin_now) begin tl <= 1'b1; tcnt <= TAIL - 1; end
        else if (tl) begin if (tcnt == 7'd0) begin tl <= 1'b0; fin <= 1'b1; end else tcnt <= tcnt - 1'b1; end   // MUT_TAIL
        abrt <= abort & ~kill;
        if (kill | abort) begin emr <= 1'b0; o_v <= 1'b0; end
        else begin
            o_v <= ld | emr;
            if (ld) begin {o_b1, o_b0} <= rd_q[15:0]; pk <= 3'd1; emr <= 1'b1; elast <= ld_l; end
            else if (emr) begin
                {o_b1, o_b0} <= rd_q[16*pk +: 16];
                pk <= pk + 1'b1;
                if (pk == 3'd7) emr <= 1'b0;
            end
        end
        o_end <= ~bsy & ~emr & ~ld & ~o_v;
    end
endmodule
