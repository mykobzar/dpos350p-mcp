// fnirsi-fm R3-a: DDC core, variant R (per the DDC study; bit-exact reference — common/model/ddc.py run_R).
// Digital down-conversion of the CH2 samples from the private part word w128 (mcpscope fst_part.v: bytes 8…15 — CH2 in time
// order, byte 8 — the earliest), P samples per SCLK cycle, one word per cycle, everything on registers (each stage is a register).
//
// Stages (number — the SCLK edge after which the value is in the register; word t at the w128 input in cycle 0; P = 8, LP = 3):
//   S0  1        x_k = byte (16−P+k) ^ 0x80 (signed 8 bits); phase φ: PHI0 at start, then φ += FTW·P (mod 2^32)
//   S1  —        a_k = (φ[31:16] + K_k)[15:6], K_0 = 0 — without its own register (R3-b): the address is taken by the BSRAM input register
//   S2  2, 3     table {COS, NSIN}: block j (DPX9B) reads a_j (port A) and a_{j+P/2} (port B); output after edge 3
//   S3  4        pI = x·COS, pQ = x·NSIN (16 bits, exact): `*` 9×9 directly from the BSRAM output register and x3 into the product
//                register (synthesis → MULT9X9; on Gowin x3 and the product go into the input/output register of the macro)
//   S4  4+s      CIC1 N=2 ÷P polyphase: stages s = 1…LP, w[j] = u[2j+1] + 2u[2j] + u[2j−1] (u[−1] — the last sample
//                of the stage in the previous cycle, 0 at start); y1 = 16+2·LP bits (22 at P = 8) — after edge 4+LP
//   S5  5+LP     v = (y1 + 2^(D2−1)) >>> D2, D2 = 2·LP+2 (8 at P = 8) → 14 bits (BIAS1 = 0: D1 = 0)
//   S6  6+LP…9+LP    4 integrators modulo 2^38 (pipeline: integrator i takes the output of i−1 from the previous cycle)
//       9+LP     decision "take the sample": word number mod R2 = R2 − 1 (the counter is reset by start)
//       10+LP…14+LP  4 combs M = 1 modulo 2^38, only on taken samples; R3-b: one path for I and Q in turn —
//                I in the take cycle, Q (captured in register hq) one cycle later; the comb memory is separate for I and for Q
//   S7  14+LP…17+LP  + 2^(S−1) (S = 0 — no rounding), 39 bits; shift by S[5:3]·8; by S[2:0]; saturation to 16 bits — the same
//                path in turn: I → o_i (held), Q → o_q and o_valid (21 edges at P = 8, as before R3-b), saturation flags
// R3-b (RADIO design resources, flip-flops): the S1 address register was removed (−80 FF and x4 −64), combs and output — I/Q in turn (≈ −230 FF);
// R3-b 2: output — shift and rounding in two stages instead of three (without the 2^(S−1) register), x1/x2 — in BSRAM (rad_dly2): latency 20. Flag chains — as registers (syn_srlstyle): Gowin put vt into SSRAM (forbidden by the base, No. 207).
//
// Start: i_start = 1 with i_en = 1 in the cycle of word t = 0 — φ ← PHI0, CIC1/CIC2 memory and the R2 counter ← 0. The "first" flag goes
// down the pipeline together with the data; the memory of each stage is cleared by a synchronous flip-flop reset (DFFR/DFFRE, without LUT) when
// the first sample is at the input of the stage above (integrators, CIC1 memory) or passes the stage (comb memory: between start and
// the first taken sample with R2 ≥ 4 there is always a cycle). Outputs of the previous run already in the pipeline come out as usual.
// i_en = 0 — stop (o_valid stops after the pipeline drains); after a stop — only by a new start. The settings
// (FTW, PHI0, K, R2, S) may be changed only outside a run or with a new start, no later than 2 SCLK cycles before it.
// i_phi0 and i_k enter the design without their own register — feed them from registers in the SCLK clock (register map);
// R2 − 1, S and 2^(S−1) are computed here as registers; FTW·P — without a register (R3-b): i_ftw must come from a register.
// R2 is limited to 4…64 (S6: with R2 > 64 38 bits are not enough), S — 0…38 (with |y2| < 2^37, S ≥ 38 gives 0 anyway).
// Round 4 (variant RG, ddc.run_RG): GAIN = 1 — gain correction of the CH2 lines before the mixer: x' = sat8(x + ((x·d_j + 2^11) >>> 12)),
// line j = k mod 4 (lane skew calibration), d_j — 9 bits signed (i_dg[9j+8:9j], from a map register). The multiplication — from register
// xa (cycle 1) into register pg (cycle 2, on Gowin — input/output registers of MULT9X9), addition and saturation — into register x3 (cycle 3):
// the latency is the same as without correction. GAIN = 0 — the old design (x3 ← x2), i_dg is unused.
module rad_ddc #(parameter integer P = 8, parameter integer GAIN = 0) (
    input                     clk,          // SCLK
    input      [127:0]        w128,         // private part word (fst_part.v)
    input                     i_en,         // enable
    input                     i_start,      // start (pulse in the cycle of the first word)
    input      [31:0]         i_ftw,        // phase step per sample
    input      [31:0]         i_phi0,       // initial phase (0x0020_0000 — address rounding)
    input      [16*P-1:0]     i_k,          // K_k = ((k·FTW) mod 2^32) >> 16 in bits [16k+15:16k]; K_0 is unused
    input      [35:0]         i_dg,         // GAIN = 1: corrections d_0…d_3 of the lines (9 bits signed)
    input      [6:0]          i_r2,         // R2, 4…64
    input      [5:0]          i_s,          // output shift S, 0…38
    input                     i_sat_clr,    // clear of the sticky saturation flags
    output reg signed [15:0]  o_i = 16'sd0,
    output reg signed [15:0]  o_q = 16'sd0,
    output reg                o_valid = 1'b0,
    output reg [1:0]          o_sat = 2'b00,       // {Q, I}: this sample is saturated (together with o_valid)
    output reg [1:0]          o_sat_hold = 2'b00,  // {Q, I}: sticky, cleared by i_sat_clr or start
    // debug (for the testbench; do not connect in the design — synthesis removes them)
    output     [23:0]         d_y1i, d_y1q,        // CIC1 output (signed, extended to 24 bits)
    output                    d_y1v,
    output     [13:0]         d_vi, d_vq,          // after S5 rounding
    output                    d_vv
);
    localparam integer LP  = (P == 16) ? 4 : 3;
    localparam integer NB  = P / 2;                  // BSRAM blocks
    localparam integer W1  = 16 + 2 * LP;            // CIC1 output
    localparam integer D2  = W1 - 14;                // S5 drop
    localparam integer W2  = 38;                     // CIC2
    localparam integer WR  = 39;                     // output stage
    localparam integer E_P  = 5;                     // product for CIC1 (R3-b round 3: register after the multiplier, edge 5)
    localparam integer E_Y  = E_P + LP;              // y1
    localparam integer E_V  = E_Y + 1;               // v
    localparam integer E_I1 = E_V + 1;               // integrator 1 (4 — E_I1 + 3, the "take" decision is there too)
    localparam integer E_I4 = E_I1 + 3;
    localparam integer E_O  = E_I4 + 8;              // output Q: 4 combs + shift + rounding + saturation + I/Q queue cycle
    localparam integer NT   = E_O - E_I4;            // length of the flag chain of decimated samples
    localparam integer E_T  = E_I4 + 4;              // length of the "valid"/"first" chain (R3-b: +1 — Q memory reset)

    // ---------------------------------------------------------------- settings: by register (decoupling from the register bus)
    wire [31:0] c_step = i_ftw << LP;                // R3-b: without a register (i_ftw is a map register; the shift is wires only)
    reg [6:0]  c_r2m1 = 7'd3;
    reg [5:0]  c_s = 0;
    always @(posedge clk) begin
        c_r2m1 <= (i_r2 < 7'd4) ? 7'd3 : (i_r2 > 7'd64) ? 7'd63 : i_r2 - 7'd1;
        c_s    <= (i_s > 6'd38) ? 6'd38 : i_s;
    end

    // ---------------------------------------------------------------- "valid" and "first" flags along the pipeline
    reg run = 1'b0;
    wire v0 = i_en & (i_start | run);
    wire f0 = i_en & i_start;
    always @(posedge clk) run <= v0;
    reg [E_T-1:0] vt /* synthesis syn_srlstyle = "registers" */ = 0;
    reg [E_T-1:0] ft /* synthesis syn_srlstyle = "registers" */ = 0;
    wire [E_T:0] vv = {vt, v0}, ff = {ft, f0};        // vv[n] — flag of the values taken by edge n
    always @(posedge clk) begin vt <= vv[E_T-1:0]; ft <= ff[E_T-1:0]; end

    // ---------------------------------------------------------------- S0: samples, phase
    reg [31:0] ph = 0;
    reg [15:0] th1 = 0;
    // x is delayed to match the table: x2 — the word from two cycles ago from BSRAM (rad_dly2, R3-b: instead of registers x1, x2), x3 — a register
    // (Gowin puts it into the multiplier input register)
    wire [8*P-1:0] x2;
    reg  [8*P-1:0] x3 /* synthesis syn_srlstyle = "registers" */ = 0;
    rad_dly2 #(.W(8*P)) dx (.clk(clk), .d(w128[127 -: 8*P] ^ {P{8'h80}}), .q(x2));   // bytes 16−P…15; byte 16−P — x_0
    generate if (GAIN != 0) begin : gg
        reg [8*P-1:0] xa = 0;
        reg [17*P-1:0] pg = 0;
        always @(posedge clk) xa <= w128[127 -: 8*P] ^ {P{8'h80}};
        genvar q;
        for (q = 0; q < P; q = q + 1) begin : gq
            wire signed [8:0] xs = {xa[8*q+7], xa[8*q +: 8]};
            wire signed [8:0] ds = i_dg[9*(q % 4) +: 9];
            wire signed [17:0] pp = xs * ds;
            always @(posedge clk) pg[17*q +: 17] <= pp[16:0];
            wire signed [16:0] pq = pg[17*q +: 17];
            wire signed [5:0]  cr = (pq + 17'sd2048) >>> 12;                    // |x·d| ≤ 2^15 → correction −8…8   MUT_G
            wire signed [9:0]  xc = {{2{x2[8*q+7]}}, x2[8*q +: 8]} + {{4{cr[5]}}, cr};
            always @(posedge clk) x3[8*q +: 8] <= (xc > 10'sd127) ? 8'h7F : (xc < -10'sd128) ? 8'h80 : xc[7:0];
        end
    end else begin : gn
        always @(posedge clk) x3 <= x2;
    end endgenerate
    wire [31:0] ph_c = f0 ? i_phi0 : ph;
    always @(posedge clk) begin
        ph  <= ph_c + c_step;
        th1 <= ph_c[31:16];
    end

    // ---------------------------------------------------------------- S1: addresses (without a register);  S2: table
    wire [10*P-1:0] a2;
    wire [18*P-1:0] d4;
    genvar k;
    generate
        for (k = 0; k < P; k = k + 1) begin : ga
            wire [15:0] kk = (k == 0) ? 16'd0 : i_k[16*k +: 16];
            wire [15:0] th = th1 + kk;
            assign a2[10*k +: 10] = th[15:6];
        end
        for (k = 0; k < NB; k = k + 1) begin : gl
            rad_lut2 lut (.clk(clk), .a0(a2[10*k +: 10]), .a1(a2[10*(k+NB) +: 10]),
                          .d0(d4[18*k +: 18]), .d1(d4[18*(k+NB) +: 18]));
        end
    endgenerate

    // ---------------------------------------------------------------- S3: mixer
    // R3-b round 3: the product is register pIm (edge 4, on Gowin — the MULT9X9 output), then one more register pI5 (edge 5): otherwise Gowin
    // added CIC1 stage 1 in MULTADDALU directly from the output of the neighbouring MULT9X9 (path DSP → DSP down to −3.7 % at 16 ns)
    reg [16*P-1:0] pIm = 0, pQm = 0, pI5 = 0, pQ5 = 0;
    generate
        for (k = 0; k < P; k = k + 1) begin : gm
            wire signed [8:0] ma = {x3[8*k+7], x3[8*k +: 8]};
            wire signed [8:0] mc = d4[18*k + 9 +: 9];    // COS
            wire signed [8:0] ms = d4[18*k     +: 9];    // NSIN   MUT3
            wire signed [17:0] mi = ma * mc, mq = ma * ms;
            always @(posedge clk) begin
                pIm[16*k +: 16] <= mi[15:0];
                pQm[16*k +: 16] <= mq[15:0];
                pI5[16*k +: 16] <= pIm[16*k +: 16];
                pQ5[16*k +: 16] <= pQm[16*k +: 16];
            end
        end
    endgenerate

    // ---------------------------------------------------------------- S4: CIC1 — LP stages (1 + z^-1)^2 with decimation by 2
    // stage s: input n = P >> (s−1) values of width WI = 16 + 2(s−1), output n/2 values of width WI + 2
    generate
        genvar s, j;
        for (s = 1; s <= LP; s = s + 1) begin : gc
            localparam integer N  = P >> (s - 1);
            localparam integer WI = 16 + 2 * (s - 1);
            localparam integer WO = WI + 2;
            wire [N*WI-1:0] ui, uq;
            reg  [(N/2)*WO-1:0] yi = 0, yq = 0;
            reg  signed [WI-1:0] li = 0, lq = 0;         // last sample of the stage in the previous cycle
            wire clr = ff[E_P + s - 2];                  // the first sample is at the input of the stage above: clear li, lq
            if (s == 1) begin : g0
                assign ui = pI5; assign uq = pQ5;
            end else begin : gn
                assign ui = gc[s-1].yi; assign uq = gc[s-1].yq;
            end
            always @(posedge clk) begin
                li <= clr ? {WI{1'b0}} : ui[(N-1)*WI +: WI];   // MUT5
                lq <= clr ? {WI{1'b0}} : uq[(N-1)*WI +: WI];
            end
            for (j = 0; j < N / 2; j = j + 1) begin : gj
                wire signed [WI-1:0] i1 = ui[(2*j+1)*WI +: WI], i0 = ui[2*j*WI +: WI];
                wire signed [WI-1:0] q1 = uq[(2*j+1)*WI +: WI], q0 = uq[2*j*WI +: WI];
                wire signed [WI-1:0] im, qm;
                if (j == 0) begin : gp
                    assign im = li;
                    assign qm = lq;
                end else begin : gq
                    assign im = ui[(2*j-1)*WI +: WI];
                    assign qm = uq[(2*j-1)*WI +: WI];
                end
                wire signed [WO-1:0] si = (i1 + im) + (i0 <<< 1);
                wire signed [WO-1:0] sq = (q1 + qm) + (q0 <<< 1);
                always @(posedge clk) begin
                    yi[j*WO +: WO] <= si;
                    yq[j*WO +: WO] <= sq;
                end
            end
        end
    endgenerate
    wire signed [W1-1:0] y1i = gc[LP].yi, y1q = gc[LP].yq;

    // ---------------------------------------------------------------- S5: rounding 22 → 14
    localparam [W1:0] RND1 = 1 << (D2 - 1);              // MUT1
    wire signed [W1:0] ri = {y1i[W1-1], y1i} + RND1, rq = {y1q[W1-1], y1q} + RND1;
    reg signed [13:0] vi = 0, vq = 0;
    always @(posedge clk) begin
        vi <= ri[D2 +: 14];
        vq <= rq[D2 +: 14];
    end

    // ---------------------------------------------------------------- S6: CIC2 — integrators
    reg [W2-1:0] ai1 = 0, ai2 = 0, ai3 = 0, ai4 = 0, aq1 = 0, aq2 = 0, aq3 = 0, aq4 = 0;
    wire [W2-1:0] vie = {{(W2-14){vi[13]}}, vi}, vqe = {{(W2-14){vq[13]}}, vq};
    always @(posedge clk) begin
        // synchronous reset one cycle before the first sample (in this cycle it is at the input of the stage above)
        if (ff[E_Y])        begin ai1 <= 0; aq1 <= 0; end else begin ai1 <= ai1 + vie; aq1 <= aq1 + vqe; end
        if (ff[E_V])        begin ai2 <= 0; aq2 <= 0; end else begin ai2 <= ai2 + ai1; aq2 <= aq2 + aq1; end
        if (ff[E_I1])       begin ai3 <= 0; aq3 <= 0; end else begin ai3 <= ai3 + ai2; aq3 <= aq3 + aq2; end
        if (ff[E_I1 + 1])   begin ai4 <= 0; aq4 <= 0; end else begin ai4 <= ai4 + ai3; aq4 <= aq4 + aq3; end
    end
    // the "take" decision — together with ai4 (flags of the stage 4 input)
    reg [6:0] cnt = 0;
    reg tk = 1'b0;
    wire       tv  = vv[E_I1 + 2], tf = ff[E_I1 + 2];
    wire [6:0] cur = tf ? 7'd0 : cnt;
    wire       hit = (cur == c_r2m1);                    // MUT2
    always @(posedge clk) begin
        if (tv) cnt <= hit ? 7'd0 : cur + 7'd1;
        tk   <= tv & hit;
    end

    // ---------------------------------------------------------------- S6: combs on taken samples (I, then Q — one path)
    // tq[n] — I is at the input of stage n (n = 0: ai4 in the take cycle), tq[n+1] — Q there too (Q is captured into hq in the take cycle).
    reg [NT-1:0] tkt /* synthesis syn_srlstyle = "registers" */ = 0;
    wire [NT:0] tq = {tkt, tk};                          // tq[n] — flag of the values taken by edge E_I4 + n
    always @(posedge clk) tkt <= tq[NT-1:0];
    // the memory of comb n is cleared when "first" passes the stage: for I — ff[E_I4 + n − 1], for Q — one cycle later (Q goes one cycle
    // after I). Taken samples of the previous run pass the stage no later than this cycle (reset wins), new ones — after it (R2 ≥ 4)
    wire [4:0] fz = ff[E_I4 +: 5];
    reg [W2-1:0] hq = 0;
    reg [W2-1:0] z1 = 0, z2 = 0, z3 = 0, z4 = 0;
    reg [W2-1:0] di1 = 0, di2 = 0, di3 = 0, di4 = 0, dq1 = 0, dq2 = 0, dq3 = 0, dq4 = 0;
    wire [W2-1:0] u0 = tq[0] ? ai4 : hq;                // stage 1 input: I in the take cycle, Q one cycle later
    always @(posedge clk) begin
        if (tq[0]) hq <= aq4;
        if (tq[0] | tq[1]) z1 <= u0 - (tq[1] ? dq1 : di1);
        if (tq[1] | tq[2]) z2 <= z1 - (tq[2] ? dq2 : di2);
        if (tq[2] | tq[3]) z3 <= z2 - (tq[3] ? dq3 : di3);
        if (tq[3] | tq[4]) z4 <= z3 - (tq[4] ? dq4 : di4);
        if (fz[0]) di1 <= 0; else if (tq[0]) di1 <= u0;   // MUT6
        if (fz[1]) di2 <= 0; else if (tq[1]) di2 <= z1;
        if (fz[2]) di3 <= 0; else if (tq[2]) di3 <= z2;
        if (fz[3]) di4 <= 0; else if (tq[3]) di4 <= z3;
        if (fz[1]) dq1 <= 0; else if (tq[1]) dq1 <= u0;
        if (fz[2]) dq2 <= 0; else if (tq[2]) dq2 <= z1;
        if (fz[3]) dq3 <= 0; else if (tq[3]) dq3 <= z2;
        if (fz[4]) dq4 <= 0; else if (tq[4]) dq4 <= z3;
    end

    // ---------------------------------------------------------------- S7: rounding, shift S, saturation (I, then Q)
    // R3-b: ⌊(z + 2^(S−1)) / 2^S⌋ = ⌊(⌊z / 2^(S−1)⌋ + 1) / 2⌋ for S ≥ 1 — shift by S − 1 in one stage (r1), then +1 and shift by 1
    // (r2); S = 0 — without rounding. Bit-exact with the old one (run_ddc.sh), without the 2^(S−1) register and one 39-bit stage.
    // z4: I after edge E_I4 + 4 (tq[4]), Q — one cycle later; r1 — tq[5]/tq[6], r2 — tq[6]/tq[7]
    reg signed [WR-1:0] r1 = 0, r2 = 0;
    reg [5:0] sm1 = 0; reg s0 = 1'b1;
    always @(posedge clk) begin
        sm1 <= (c_s == 6'd0) ? 6'd0 : c_s - 6'd1;
        s0  <= c_s == 6'd0;
        r1  <= $signed({z4[W2-1], z4}) >>> sm1;
        r2  <= s0 ? r1 : ((r1 + 1) >>> 1);                                  // MUT4
    end
    wire ok3 = (&r2[WR-1:15]) | ~(|r2[WR-1:15]);
    wire [15:0] o3 = ok3 ? r2[15:0] : (r2[WR-1] ? 16'sh8000 : 16'sh7FFF);
    reg si = 1'b0;
    always @(posedge clk) begin
        if (tq[6]) begin o_i <= o3; si <= ~ok3; end
        if (tq[7]) o_q <= o3;
        o_valid <= tq[7];
        o_sat   <= tq[7] ? {~ok3, si} : 2'b00;
        o_sat_hold <= (i_sat_clr | f0) ? 2'b00 : o_sat_hold | (tq[7] ? {~ok3, si} : 2'b00);
    end

    assign d_y1i = {{(24-W1){y1i[W1-1]}}, y1i};
    assign d_y1q = {{(24-W1){y1q[W1-1]}}, y1q};
    assign d_y1v = vv[E_Y];
    assign d_vi = vi; assign d_vq = vq; assign d_vv = vv[E_V];
endmodule
