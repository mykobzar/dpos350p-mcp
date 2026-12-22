// fnirsi-fm R3-v: audio of the RADIO FPGA design — a sample queue at 48 kS/s, interpolation ×4 (CIC N = 3 response) and the generator DAC output
// in the clk_dac clock (CLK1 = 192 kHz). Per the RADIO FPGA spec (audio section and clock crossings); rules
// RF-3 (anything may be connected to the output, up to a short circuit) and RF-9 (after load the audio is off, only the
// processor turns it on, by a button). Bit-exact reference — common/fpga/sim/audio/aud_model.py, testbench — common/fpga/sim/audio/tb_aud.v.
// Revision 2 (2026-12-19, after the RADIO build: clk_dac −3.2 % on the path ph → g, 14 levels at 50 MHz; flip-flops 401 → fewer):
// path pipelining (target, "source change" decision, queue flags — registers), pointers — Gray counters, watchdog — in steps of 16
// cycles, a common low byte, pair snapshot — only the high byte.
// Revision 3 (2026-12-19): RESUME — a copy in the DAC domain, changed only in OFF (handshake, no
// unconstrained paths between clocks); counters 0x0904…0x0909 — 8 bits saturating (high bytes read 0).
//
// Safety (held by the design itself, independent of the processor):
//   * after load: state OFF, DAC register = 8192 (0x2000), 0x0900 = 0; ONLY a write of 0x0900 bit 0 = 1 leaves OFF
//     (filling the queue, clearing, RESUME, clocks, any other writes — do not);
//   * window 0x2000 ± L (L = 3000) — twice: on queue write (the sample is clamped) and at the path output (w = clamp_L(t − g));
//   * no jumps: a change of the target source (PLAY ↔ not PLAY) — one cycle of output hold, then g glides to 0 (k = 8: underrun
//     and resume, from ±3 000 to 0 in ≤ 794 cycles ≈ 4.1 ms; k = 11: power-off and watchdog, ≤ 2 524 cycles = 13.1 ms); step outside
//     PLAY ≤ 12 codes per cycle (the spec limit is 23), in PLAY ≤ 24 beyond the signal step;
//   * watchdog: ≈ 19 200 clk_dac cycles (1 200 segments of 16, 19 185…19 200 = 100 ms) in PLAY/UNDER without a new accepted
//     sample → OFFING → OFF; bit 0 of 0x0900 is cleared by the SCLK domain, and the DAC domain holds the block wd_blk until it sees
//     0x0900 bit 0 = 0 — only a new write 0x0900 = 1 turns it on again (also when SCLK is stopped);
//   * the interpolator is a polyphase FIR of the three last samples (no accumulators): a glitch (wrong CLK1, interference) passes in
//     3 samples instead of leaving a permanent offset, like a corrupted CIC integrator would.
//
// Path in the clk_dac clock (every edge; on the right — values BEFORE the edge; the same in the reference aud_model.py):
//   ph = c16[1:0] (free-running counter); strobe — ph = 0
//   queue flags (registers): empty_r ← (wb − rptr = 0), ge_r ← (wb − rptr ≥ res_d), alive_r ← (the write pointer moved)
//   ph = 0: s0 ← (st = PLAY and not empty_r) ? queue[rptr] (and rptr + 1) : s0;  s1 ← s0;  s2 ← s1
//   y = (a·s0 + b·s1 + c·s2) >>> 4, (a, b, c) by ph: 1 → (1, 12, 3), 2 → (3, 12, 1), 3 → (6, 10, 0), 0 → (10, 6, 0)
//       — exactly the response of CIC N = 3, R = 4, M = 1 (1 3 6 10 12 12 10 6 3 1, sum 16 per phase): a convex combination, |y| ≤ L
//   t ← (st = PLAY) ? y : 0;  tsel ← (st = PLAY);  hold ← ((st = PLAY) ≠ tsel)   (change of the target source)
//   w ← (st = OFF) ? 0 : hold ? w : clamp_L(t − g);   DAC code = 8192 + w = {~w[12], w[12:0]} (no adder)
//   g ← hold ? t − w (the output continues from the same value) : g − (g >>> k) − (g > 0),  k = 11 in OFFING, otherwise 8
//       (step (g >> k) + 1 for g > 0 and ⌈|g|/2^k⌉ for g < 0: both ≤ |g|, no overshoot through 0; g = 0 stays)
// States: OFF → PLAY (en, not wd_blk, ge_r, not the clear cycle and not the next one); PLAY → UNDER (ph = 0 and empty_r: underrun
//   event); UNDER → PLAY (ge_r); PLAY/UNDER → OFFING (en = 0 or watchdog); OFFING → OFF (g = 0, tsel = 0, not hold —
//   then the output is already 0).
// Long paths: FIR (phase select + 3 adders) → t; t − g → window → w; g → shift → subtractor → g; wb − rptr → compare →
//   ge_r. State decisions are not in the g/w path (hold and tsel are registers).
//
// Clock crossings:
//   SCLK → clk_dac: the write pointer — a Gray counter (register, changes on the same edge as the BSRAM write), 2 registers, then
//     a register of binary wb; the "not empty" flag — one more register: from the BSRAM write to the read ≥ 1 clk_dac cycle. 0x0900 bit 0 —
//     2 registers; "clear" — a 2-bit Gray counter (two commands in a row are not lost). RESUME (12 bits) — handshake:
//     a write of 0x090D is accepted only when the DAC domain (through a synchroniser) is in OFF and the previous transfer has completed (otherwise
//     the write is dropped, 0x0901 bit 6 = 1 until the next accepted one); SCLK changes resume and toggles rs_req; the DAC domain,
//     having seen rs_req through 2 registers, copies resume into res_d ONLY in state OFF (otherwise waits for OFF) and answers rs_ack
//     (2 registers back). resume holds from the write until the answer — a copy without metastability, no false path needed; res_d
//     does not change outside OFF (the testbench checks on every cycle).
//   clk_dac → SCLK: the read pointer — a Gray counter (register), 2 registers; "not OFF", UNDER, g ≠ 0 — 2 registers per bit;
//     underrun and watchdog — toggles (events no more often than once per 4 clk_dac cycles, SCLK not slower than clk_dac);
//     meter 0x090A — toggle clk_dac/16.
// Memory — BSRAM only (2 × SDPB 1K × 16, like mcb_gen.v); there is no distributed memory (mcpscope/fpga/README.md No. 207).
//
// Registers: 0x0900 W bit 0 on, bit 1 clear the queue (executed only in OFF), bit 2 CLR of counters; R bit 0;
//   0x0901 R {0, RESUME dropped (write not in OFF or the transfer had not finished), g≠0 or the source change cycle, clk_dac present, watchdog (sticky until a write of 0x0900 bit 0 = 1), UNDER, 0, not OFF};
//   0x0902/03 fill level (12 bits), 0x0904 underruns, 0x0906 dropped, 0x0908 clamped — 8 bits, saturating at 255
//   (the spec gives 16 bits; 8 bits to save flip-flops; 0x0905/07/09 read 0), 0x090A/0B SCLK cycles
//   per 16 clk_dac periods; 0x090C/0D RESUME (RW, applied on the high byte); 0x090E/0F = L; 0x0910 = 0x32; 0x1000…0x1FFF W — samples.
//   The answer rq changes only on rd_stb (held until the next read); for pairs, reading the low (even) address also captures the
//   high byte of the same cycle — the 16 bits of the pair are consistent. The 0x0901 state — at the moment of the strobe (through a synchroniser ≈ 2
//   SCLK cycles after the event in the DAC domain).
//
// Differences from the spec (decisions of the R3-v author, for review):
//   1. ph is free-running (not reset on leaving OFF): start delay ≤ 3 cycles; does not affect the output.
//   2. The interpolator is a polyphase form of the same response (bit-exact with CIC N = 3; the testbench compares with the convolution), not
//      combs + integrators: fewer flip-flops and no accumulators that a glitch leaves corrupted forever.
//   3. Watchdog: the "processor alive" sign is a move of the write pointer (a toggle loses events with two writes per
//      clk_dac period); counting in segments of 16 cycles (19 185…19 200 cycles), from the last accepted sample or from entering PLAY.
//   4. Clearing (0x0900 bit 1) is executed by the DAC domain in OFF: rptr ← the write pointer as the DAC sees it; at the moment of the
//      rptr jump the 0x0902 snapshot may give a wrong number for one SCLK cycle (a false "full" drops one sample, counted).
//   5. Gliding: the spec's max(1, |g| >> k) gives a descent from 3 000 in 1 021 cycles = 5.3 ms > 5 ms (the spec's 885 is a continuous
//      approximation). Here g − (g >>> k) − (g > 0): 788 (g > 0) / 794 (g < 0) cycles ≈ 4.1 ms; k = 11 — ≤ 2 524 = 13.1 ms.
//   6. Target source change — one cycle of output hold, then g ← t − w (instead of g ← t' − v in the same cycle): a shorter path; on
//      leaving PLAY the output is exactly continuous, on entering PLAY it moves by one signal step in one cycle (this is not a click).
//      Path latency versus revision 1: the target is 1 cycle later (t is a register).
//   7. Right after a stopped SCLK starts, for two SCLK cycles the 0x0902 snapshot is old (rptr synchroniser); the foundation bus after
//      clock start does not accept strobes for BLANK cycles anyway (mcb_bus.v), and a write based on the old value errs towards "full" (safe).
//   8. RESUME (0x090C/0D) is accepted only in OFF (spec: "changes only in OFF"); a write outside OFF or before the end of the previous
//      transfer (≈ 4 clk_dac cycles) is dropped — 0x0901 bit 6 = 1, the processor repeats in OFF. The accepted value is read back.
//   9. Counters 0x0904/0x0906/0x0908 — 8 bits (saturation 255), high bytes 0 (the spec: 16 bits) — to save flip-flops.
`ifdef RAD_AUD_SIM
`timescale 1ns/1ps
`endif
module rad_aud #(
    parameter integer L     = 3000,         // AUD_LIM: window ±L codes from 0x2000 (build constant)
    parameter integer WD_T  = 1200,         // watchdog: segments of 16 clk_dac cycles (19 200 = 100 ms at 192 kHz)
    parameter [11:0]  RES0  = 12'd240       // RESUME after load (5 ms)
)(
    input             sclk,                 // register bus clock (SCLK)
    input             clk_dac,              // CLK1 (pin 3), 192 kHz
    input             wr,                   // register write (mcb_bus: pulse while wa/wd are valid)
    input      [15:0] wa,
    input      [7:0]  wd,
    input      [15:0] ra,                   // read address
    input             rd_stb,               // read pulse (answer and pair snapshots)
    output reg [7:0]  rq = 8'h00,           // answer for 0x09xx (register; in mcb_base — p_rq with GEN = 2)
    output     [13:0] p_dac                 // DAC code: register in the clk_dac clock (bits of w), 8192 after load
);
    localparam [1:0] S_OFF = 2'd0, S_PLAY = 2'd1, S_UNDER = 2'd2, S_OFFING = 2'd3;
    localparam signed [15:0] LP16 = L, LN16 = -L;
    localparam [12:0] LP13 = L, LN13 = -L;
    localparam [15:0] L16 = L;

    function [11:0] b2g(input [11:0] b); b2g = b ^ (b >> 1); endfunction
    function [11:0] g2b(input [11:0] gr);
        integer i;
        begin g2b[11] = gr[11]; for (i = 10; i >= 0; i = i - 1) g2b[i] = g2b[i+1] ^ gr[i]; end
    endfunction

    // ---- SCLK domain registers
    reg        en = 1'b0;                   /*MUT7*/
    reg        wds = 1'b0;                  // watchdog fired (sticky)
    reg [7:0]  lo = 8'h00;                  // low byte: of a sample (0x1000 + 2i) and of RESUME (0x090C) — pairs are not interleaved
    reg [11:0] resume = RES0;               // last accepted RESUME value (also read by 0x090C/0D)
    reg        rs_req = 1'b0, rs_rej = 1'b0;    // RESUME transfer to the DAC domain (toggle); write dropped (0x0901 bit 6)
    reg [1:0]  rsa_s = 2'b00;               // rs_ack from the DAC domain, 2 registers
    reg [1:0]  clr_g = 2'b00;               // counter of "clear" commands, Gray code
    reg [11:0] wptr = 12'd0;                // write pointer, Gray code (it also goes to the DAC domain)
    reg        full_r = 1'b0;               // queue full (register: sample writes no more often than once per 4 SCLK cycles)
    reg [11:0] rg_s1 = 12'd0, rg_s2 = 12'd0;
    reg [7:0]  c_und = 8'd0, c_drop = 8'd0, c_clamp = 8'd0;
    reg [7:0]  snp = 8'h00;                 // high byte of the pair, captured when reading the low one
    reg [2:0]  ue_s = 3'b000, we_s = 3'b000, mt_s = 3'b000;   // toggles from the DAC domain: 2 registers + previous
    reg [1:0]  noff_s = 2'b00, und_s = 2'b00, gnz_s = 2'b00;
    reg [15:0] mc = 16'hFFFF, meas = 16'hFFFF;                 // SCLK cycles since the last edge of clk_dac/16; FFFF — no clock
    // ---- clk_dac domain registers (declared here: some of them are read by the SCLK domain)
    wire [11:0] wg_x, rg_x;                                    // pointers (Gray) at the synchroniser inputs
    reg [11:0] wg_s1 = 12'd0, wg_s2 = 12'd0, wb = 12'd0, rptr = 12'd0;   // rptr — Gray code
    reg [1:0]  en_ss = 2'b00;
    reg [1:0]  cg_s1 = 2'b00, cg_s2 = 2'b00, cg_d = 2'b00; reg clr1 = 1'b0, clrx = 1'b0, clrd = 1'b0;
    reg        empty_r = 1'b1, ge_r = 1'b0, alive_r = 1'b0;
    reg [11:0] res_d = RES0;                                   // RESUME in the DAC domain (changes only in OFF)
    reg [1:0]  rsq_s = 2'b00; reg rs_ack = 1'b0;
    reg [1:0]  st = S_OFF;
    reg [3:0]  c16 = 4'd0;                                     // ph = c16[1:0]; watchdog segments; meter — c16[3]
    reg        wd_blk = 1'b0;
    reg [10:0] wdc = 11'd0;
    reg signed [12:0] s0 = 13'sd0, s1 = 13'sd0, s2 = 13'sd0, t = 13'sd0, w = 13'sd0;
    reg        tsel = 1'b0, hold = 1'b0;
    reg signed [13:0] g = 14'sd0;
    reg        ue_t = 1'b0, we_t = 1'b0, noff_r = 1'b0, und_r = 1'b0, gnz_r = 1'b0;

    // =====================================================================================================================
    // SCLK domain: registers, sample reception, queue write
    // =====================================================================================================================
    // R3-b round 3 (sclk timing: path wptr → g2b → fill level → pair select): binary copies of the pointers as registers, equal to
    // g2b(wptr) and g2b(rg_s2) on every cycle (wb_r changes on the same edge as wptr; rb_r captures g2b(rg_s1) on the same edge
    // on which rg_s2 ← rg_s1); serial XOR chains of the Gray code are no longer on the read path
    reg  [11:0] wb_r = 12'd0, rb_r = 12'd0;
    wire [11:0] wbin = wb_r;
    wire [11:0] rb   = rb_r;
    wire [11:0] fill = wbin - rb;
    wire signed [15:0] s_in = {wd, lo};
    wire        c_hi = s_in > LP16;                            /*MUT1*/
    wire        c_lo = s_in < LN16;
    wire [12:0] s13  = c_hi ? LP13 : c_lo ? LN13 : s_in[12:0];
    wire        w_smp = wr && wa[15:12] == 4'h1 && wa[0];
    wire        q_we  = w_smp && !full_r;                      // write into the queue (BSRAM — on this same edge)
    wire        w_900 = wr && wa == 16'h0900;
    wire        cclr  = w_900 && wd[2];
    wire        ue_ev = ue_s[1] ^ ue_s[2], we_ev = we_s[1] ^ we_s[2], mt_rise = mt_s[1] & ~mt_s[2];
    wire [15:0] meas_r = (mc == 16'hFFFF) ? 16'hFFFF : meas;
    reg  [15:0] pr;                                            // 16-bit pair at the read address
    reg  [15:0] pr_r = 16'd0; reg rd_d = 1'b0;                 // R3-b round 3: pair as a register, strobe — one cycle later
    always @*
        case (ra[3:1])
            3'd1:    pr = {4'd0, fill};
            3'd2:    pr = {8'd0, c_und};
            3'd3:    pr = {8'd0, c_drop};
            3'd4:    pr = {8'd0, c_clamp};
            3'd5:    pr = meas_r;
            3'd6:    pr = {4'd0, resume};
            3'd7:    pr = L16;
            default: pr = {8'd0, 7'd0, en};
        endcase

    always @(posedge sclk) begin
        // queue: pointer (Gray) — on the same edge as the BSRAM write; "full" — a register
        if (q_we) begin wptr <= b2g(wbin + 12'd1); wb_r <= wbin + 12'd1; end   /*MUT6*/
        // "full": fill level ≥ 2 048 (accounting for the write of this edge); between writes the fill level only decreases — a register
        // one cycle older than the real value is only more cautious (it drops rather than overwrites)
        full_r <= q_we ? (fill[11] || fill == 12'd2047) : fill[11];
        rg_s1 <= rg_x; rg_s2 <= rg_s1;
        rb_r <= g2b(rg_s1);                                    /*MUT6*/
        if (wr && ((wa[15:12] == 4'h1 && !wa[0]) || wa == 16'h090C)) lo <= wd;
        // registers
        if (w_900) begin
            en <= wd[0];
            if (wd[0]) wds <= 1'b0;
            if (wd[1]) clr_g <= {clr_g[0], ~clr_g[1]};
        end
        rsa_s <= {rsa_s[0], rs_ack};
        if (wr && wa == 16'h090D) begin
            if (!noff_s[1] && rs_req == rsa_s[1]) begin                /*MUT10a*/
                resume <= {wd[3:0], lo}; rs_req <= ~rs_req; rs_rej <= 1'b0;
            end else rs_rej <= 1'b1;
        end
        // watchdog: clearing bit 0 of 0x0900 (takes priority over a simultaneous write)
        if (we_ev) begin
            en <= 1'b0;                                        /*MUT4*/
            wds <= 1'b1;
        end
        // counters (saturating; CLR takes priority)
        if (cclr) c_clamp <= 8'd0; else if (w_smp && (c_hi || c_lo) && ~&c_clamp) c_clamp <= c_clamp + 1'b1;
        if (cclr) c_drop <= 8'd0;  else if (w_smp && full_r && ~&c_drop) c_drop <= c_drop + 1'b1;
        if (cclr) c_und <= 8'd0;   else if (ue_ev && ~&c_und) c_und <= c_und + 1'b1;
        // crossings from the DAC domain
        ue_s <= {ue_s[1:0], ue_t}; we_s <= {we_s[1:0], we_t}; mt_s <= {mt_s[1:0], c16[3]};
        noff_s <= {noff_s[0], noff_r}; und_s <= {und_s[0], und_r}; gnz_s <= {gnz_s[0], gnz_r};
        // clk_dac meter
        if (mt_rise) begin meas <= (mc == 16'hFFFF) ? 16'hFFFF : mc + 1'b1; mc <= 16'd0; end
        else if (mc != 16'hFFFF) mc <= mc + 1'b1;
        // read: the answer — on rd_stb delayed by one cycle (R3-b round 3, timing: the path wptr → fill → pair select → rq was at the edge);
        // the pair pr — as register pr_r. The strobe → byte latency grows by 1 cycle: with ra_l/rs_l of the private part the byte reaches mcb_base (rdata)
        // 4 cycles after the mcb_bus strobe — exactly in time for capture (CAP = 5: rd ← rdata after 4 cycles, mcb_bus.v:53-68). ra is stable.
        pr_r <= pr; rd_d <= rd_stb;
        if (rd_d) begin
            if (ra[15:5] == 11'h048 && ra[4:0] <= 5'h10) begin    // 0x0900…0x0910
                if (ra[4:0] == 5'h01)       rq <= {1'b0, rs_rej, gnz_s[1], mc != 16'hFFFF, wds, und_s[1], 1'b0, noff_s[1]};
                else if (ra[4:0] == 5'h10)  rq <= 8'h32;              // log2 R = 2, N = 3
                else if (ra[4:0] == 5'h00)  rq <= {7'd0, en};
                else if (!ra[0])            begin rq <= pr_r[7:0]; snp <= pr_r[15:8]; end
                else if (ra[3:1] >= 3'd6)   rq <= pr_r[15:8];        // RESUME, L — without snapshot
                else                        rq <= snp;
            end else rq <= 8'h00;
        end
    end

    // ---- queue: 2 SDPB blocks of 1 024 samples × 16 (like mcb_gen.v), write on SCLK, read on clk_dac (READ_MODE 1: 2 cycles)
    wire [11:0] rbin = g2b(rptr);                              /*MUT6*/
    wire [31:0] qdo [0:1];
    genvar gb;
    generate for (gb = 0; gb < 2; gb = gb + 1) begin : qm
        SDPB #(.READ_MODE(1'b1), .BIT_WIDTH_0(16), .BIT_WIDTH_1(16), .RESET_MODE("SYNC"), .BLK_SEL_0(3'b000), .BLK_SEL_1(3'b000)) m (
            .CLKA(sclk), .CEA(q_we & (wbin[10] == gb[0])), .RESETA(1'b0), .CLKB(clk_dac), .CEB(1'b1), .RESETB(1'b0), .OCE(1'b1),
            .BLKSELA(3'b000), .BLKSELB(3'b000), .ADA({wbin[9:0], 2'b00, 2'b11}), .ADB({rbin[9:0], 4'b0}),
            .DI({16'd0, {3{s13[12]}}, s13}), .DO(qdo[gb]));
    end endgenerate
    // rptr stays ≥ 4 cycles between takes — by the take the memory output already holds the sample at the current rptr
    wire signed [12:0] q13 = rbin[10] ? qdo[1][12:0] : qdo[0][12:0];

    // =====================================================================================================================
    // clk_dac domain
    // =====================================================================================================================
    wire [1:0]  ph     = c16[1:0];
    wire        en_s   = en_ss[1];
    wire [11:0] wb_n   = g2b(wg_s2);                           /*MUT6*/
    wire [11:0] dfill  = wb - rbin;
    wire        active = st == S_PLAY || st == S_UNDER;
    wire        tick   = c16 == 4'd15;
    wire        fire   = active && !alive_r && tick && wdc == WD_T - 1;   /*MUT9*/
    wire        stb    = ph == 2'd0;
    wire        take   = stb && st == S_PLAY && !empty_r;
    wire        play   = st == S_PLAY;

    reg [1:0] st_n;
    always @* begin
        st_n = st;
        case (st)
            S_OFF:    if (en_s && !wd_blk && ge_r && !clrx && !clrd) st_n = S_PLAY;   /*MUT4b*/
            S_PLAY:   if (!en_s || fire) st_n = S_OFFING; else if (stb && empty_r) st_n = S_UNDER;
            S_UNDER:  if (!en_s || fire) st_n = S_OFFING; else if (ge_r) st_n = S_PLAY;
            S_OFFING: if (g == 14'sd0 && !tsel && !hold) st_n = S_OFF;
        endcase
    end

    // interpolator: y by phase from the three last samples (ph = 1, 2, 3, 0 → phases 0…3 of the CIC response)
    //   ph:      1      2      3      0
    //   a:   0+1    2+1    4+2    8+2
    //   b:   8+4    8+4    8+2    4+2
    //   c:   2+1    0+1    0      0
    wire signed [16:0] e0 = s0, e1 = s1, e2 = s2;
    reg  signed [16:0] a1, a2, b1, b2, c1, c2;
    always @*
        case (ph)
            2'd1:    begin a1 = 17'sd0;    a2 = e0;       b1 = e1 <<< 3; b2 = e1 <<< 2; c1 = e2 <<< 1; c2 = e2;     end
            2'd2:    begin a1 = e0 <<< 1;  a2 = e0;       b1 = e1 <<< 3; b2 = e1 <<< 2; c1 = 17'sd0;    c2 = e2;     end
            2'd3:    begin a1 = e0 <<< 2;  a2 = e0 <<< 1; b1 = e1 <<< 3; b2 = e1 <<< 1; c1 = 17'sd0;    c2 = 17'sd0; end
            default: begin a1 = e0 <<< 3;  a2 = e0 <<< 1; b1 = e1 <<< 2; b2 = e1 <<< 1; c1 = 17'sd0;    c2 = 17'sd0; end
        endcase
    // keep — so that synthesis does not merge 5 adders into one multi-input LUT addition (yosys: +240 LUT)
    (* keep *) wire signed [16:0] sa = a1 + a2, sb = b1 + b2, sc = c1 + c2;
    (* keep *) wire signed [16:0] sab = sa + sb;
    wire signed [16:0] fsum = sab + sc;
    wire signed [12:0] y = fsum[16:4];                         // >>> 4; |fsum| ≤ 16·L < 2^16
    // output: window; gliding
    wire signed [14:0] tv = t - g;
    wire        v_hi = tv > LP16;                              /*MUT2*/
    wire        v_lo = tv < LN16;
    wire signed [12:0] v  = v_hi ? $signed(LP13) : v_lo ? $signed(LN13) : tv[12:0];
    wire signed [13:0] gsh = (st == S_OFFING) ? (g >>> 11) : (g >>> 8);   /*MUT8*/
    wire        gpos = !g[13] && g != 14'sd0;
    wire signed [13:0] g_gl = g - gsh - $signed({13'd0, gpos});
    wire signed [13:0] g_sw = t - w;                           /*MUT3*/

    always @(posedge clk_dac) begin
        // crossings from the SCLK domain
        wg_s1 <= wg_x; wg_s2 <= wg_s1; wb <= wb_n; alive_r <= wb_n != wb;
        en_ss <= {en_ss[0], en};
        cg_s1 <= clr_g; cg_s2 <= cg_s1; cg_d <= cg_s2; clr1 <= cg_s2 != cg_d; clrx <= clr1;   // + one cycle for skew against wg
        clrd <= clrx;
        empty_r <= dfill == 12'd0;
        ge_r <= dfill >= res_d;
        rsq_s <= {rsq_s[0], rs_req};
        if (rsq_s[1] != rs_ack && st == S_OFF) begin            /*MUT10b*/
            res_d <= resume; rs_ack <= rsq_s[1];               // resume holds from the write until the answer — a copy without metastability
        end
        // state and watchdog
        st <= st_n;
        if (st == S_PLAY && st_n == S_UNDER) ue_t <= ~ue_t;
        if (fire) we_t <= ~we_t;
        wd_blk <= fire ? 1'b1 : !en_s ? 1'b0 : wd_blk;
        if (alive_r || !active || fire) wdc <= 11'd0; else if (tick) wdc <= wdc + 1'b1;
        c16 <= c16 + 1'b1;
        // queue and interpolator
        if (clrx && st == S_OFF) rptr <= b2g(wb);              /*MUT6*/
        else if (take) rptr <= b2g(rbin + 12'd1);              /*MUT6*/
        if (stb) begin s0 <= take ? q13 : s0; s1 <= s0; s2 <= s1; end
        // target, source change, output, gliding
        t <= play ? y : 13'sd0;
        tsel <= play;
        hold <= play != tsel;
        w <= (st == S_OFF) ? 13'sd0 : hold ? w : v;
        g <= hold ? g_sw : g_gl;
        // state for SCLK
        noff_r <= st != S_OFF; und_r <= st == S_UNDER; gnz_r <= g != 14'sd0 || hold;   // gliding or source change
    end
    assign p_dac = {~w[12], w};                                // 8192 + w (|w| ≤ 3000 < 4096)

    // ---- skew of pointer bits between domains — simulation only (the testbench uses it to catch Gray code errors)
`ifdef RAD_AUD_SKEW
    genvar sk;
    generate for (sk = 0; sk < 12; sk = sk + 1) begin : skw
        assign #(0.7 * ((sk * 5) % 6)) wg_x[sk] = wptr[sk];
        assign #(0.7 * ((sk * 5 + 3) % 6)) rg_x[sk] = rptr[sk];
    end endgenerate
`else
    assign wg_x = wptr;
    assign rg_x = rptr;
`endif
endmodule
