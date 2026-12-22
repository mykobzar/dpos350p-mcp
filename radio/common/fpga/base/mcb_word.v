// mcpscope K1, common foundation: the sample word in time order for the private part (0x0107…0x010F, 0x0130),
// and a running counter of input words (header timestamp).
// Based on patch/fpga/scope9/s9_word.v variant F (FIXED = 1, O64 = 0; sha256 b6705041…3484).
// K1-G (No. 342): the lane order is no longer a constant (an old measurement "up to mirroring", 0 4 5 1 2 6 7 3 —
// wrong), but is derived at build time from the clock patterns (CLK_PAT, CLK_ODDR — the same parameters as in mcb_rx) and the current duty cycle
// 0x0101 and shift 0x0102: slot k = the k-th lane in time (byte 0 — the earliest; slot → lane, read only).
//   * Lane on OSER8: the pattern bits go out starting from D0 (Gowin prim_sim.v model, K1-G simulation); the rising edge is bit b
//     (p[b] = 1, p[b−1] = 0); shift 0x0102 = r gives b − r (mcb_rx: {p0,p0} >> r); P-6 Z2: duty cycle 0x0101 does not move the rising edge
//     (mcb_rx: 3/5 = p3 & pl, 5/3 = p3 | pe — the falling edge changes; before 0xF2FA it was 3/5 +1 slot, 5/3 −1). Slot A = (b − r) mod 8.
//   * Lane on ODDR (CLK_ODDR; since K1-G2 — ODDRC with reset): the pattern does not depend on 0x0101/0x0102 (mcb_rx: p = p0), the edge is at the change
//     D0 → D1 (p[0] = 0, p[4] = 1) or D1 → D0 (+4 slots). Its slot on the same A scale is ODDR_A, a build constant measured on the device (Gowin
//     models are wrong for ODDR): with clock delay 46 the edge is at A ≈ 1.2…1.3 (0xF101/0xF102 and 0xF14B with ODDRC, No. 342, No. 350) → 1.
//   * Lane on OSER4 (F2-N, CLK_O4 in mcb_rx/mcb_base; its CLK_ODDR is 0) — like a lane on OSER8: mcb_rx feeds OSER4 the same pattern p
//     in halves rotated so that the edge sits in the same slot that OSER8 would give (Gowin model).
//   * Slot — in ascending slot order; when slots coincide (only ODDR with OSER8 when 0x0102 ≠ 0 — sampling is then non-uniform,
//     K1-G §1.3; since P-6 Z2 the duty cycle does not lead to this) ODDR comes first.
// The table for 8 shift values is built at build time (constant functions), the register ordr — from the written 0x0101/0x0102 (SCLK clock).
// New: 0x0130 — a bit per lane: the lane is taken one PCLK cycle earlier. So that the path does not start at the receive registers at the pins
// (finding F0 N-4: `rx/raw → word/w128` −12…−56 % within FAST), the word is assembled from r2/r3, and "one cycle earlier" from r1/r2;
// r1 is already by slots (8:1 select by ordr at the r1 input; the latency in cycles is the same). The 0x0130 bit by slots (ep) is a register, one SCLK
// cycle after the write (data after writing 0x0130 is unreliable anyway: calibration writes it while output is stopped).
// wcnt — count of SCLK cycles since the FPGA design was loaded (48 bits); not reset by a repeated clock start (like s9_word:64).
module mcb_word #(
    parameter [63:0] CLK_PAT = {8'hE1, 8'h87, 8'h1E, 8'h78, 8'hC3, 8'h0F, 8'h3C, 8'hF0},
    parameter [7:0]  CLK_ODDR = 8'h00,
    parameter integer ODDR_A = 1,
    parameter integer R1_MUX = 0             // F2-Z: 1 — 8:1 select at the r1 input with explicit primitives (LUT4 + MUX2_LUT5 + MUX2_LUT6)
)(
    input              pclk, sclk,
    input      [63:0]  r0,                  // lane n = r0[8n +: 8], PCLK clock
    input      [1:0]   duty,                // 0x0101 (mcb_rx, SCLK clock)
    input      [2:0]   rot,                 // 0x0102
    output reg [127:0] w128 = 0,
    output reg [47:0]  wcnt = 0,
    output reg         w8 = 1'b0,
    output reg [7:0]   early = 8'd0,        // 0x0130
    input              wr, input [15:0] wa, input [7:0] wd, input [15:0] ra,
    output reg [7:0]   rq = 0
);
    // ---- lane order: build constants
    function integer rise_bit(input integer g);        // rising edge bit of the pattern of lane g (−1 — no edge, −2 — more than one)
        integer i; reg [7:0] p;
        begin
            p = CLK_PAT[8*g +: 8]; rise_bit = -1;
            for (i = 0; i < 8; i = i + 1) if (p[i] && !p[(i + 7) % 8]) rise_bit = (rise_bit == -1) ? i : -2;
        end
    endfunction
    function integer key_of(input integer g, input integer sh);   // 2·slot A + (OSER8 ? 1 : 0); sh = d − r (mod 8)
        reg [7:0] p;
        begin
            p = CLK_PAT[8*g +: 8];
            if (CLK_ODDR[g]) key_of = 2 * ((ODDR_A + (p[0] ? 4 : 0)) % 8);
            else key_of = 2 * ((rise_bit(g) + sh) % 8) + 1;
        end
    endfunction
    function [23:0] ord_word(input integer sh);       // slot k → lane: [3k +: 3]
        integer g, h, rk;
        begin
            ord_word = 24'd0;
            for (g = 0; g < 8; g = g + 1) begin
                rk = 0;
                for (h = 0; h < 8; h = h + 1)
                    if (key_of(h, sh) < key_of(g, sh) || (key_of(h, sh) == key_of(g, sh) && h < g)) rk = rk + 1;
                ord_word[3*rk +: 3] = g;
            end
        end
    endfunction
    function integer pat_bad(input integer dummy);     // an OSER8 pattern without a single edge or an ODDR without a D0/D1 change
        integer g; reg [7:0] p;
        begin
            pat_bad = 0;
            for (g = 0; g < 8; g = g + 1) begin
                p = CLK_PAT[8*g +: 8];
                if (CLK_ODDR[g] ? (p[0] == p[4]) : (rise_bit(g) < 0)) pat_bad = 1;
            end
        end
    endfunction
    generate if (pat_bad(0) != 0) begin : bad
        mcb_word_clk_pat_without_single_rising_edge stop();   // deliberately non-existent module: such a build fails
    end endgenerate

    localparam [191:0] TAB = {ord_word(7), ord_word(6), ord_word(5), ord_word(4), ord_word(3), ord_word(2), ord_word(1), ord_word(0)};
    // P-6 Z2: the duty cycle does not move the rising edge (mcb_rx) — the shift comes only from 0x0102; the duty input stays (interface, the port is unused)
    wire [2:0] sh = 3'd0 - rot;
    reg [23:0] ordr = TAB[0 +: 24];         // after load 0x0102 = 0 → sh = 0 (0x0101 = 2 — the reset value — does not affect the slot)
    reg [7:0] ep = 8'd0;
    integer i;
    always @(posedge sclk) begin
        ordr <= TAB[24*sh +: 24];
        for (i = 0; i < 8; i = i + 1) ep[i] <= early[ordr[3*i +: 3]];
    end

    always @(posedge sclk) begin
        if (wr && wa == 16'h0107) w8 <= wd[0];
        if (wr && wa == 16'h0130) early <= wd;
        if (ra == 16'h0107) rq <= {7'd0, w8};
        else if (ra[15:3] == 13'b0000_0001_0000_1) rq <= {5'd0, ordr[3*ra[2:0] +: 3]};
        else if (ra == 16'h0130) rq <= early;
        else rq <= 8'h00;
    end
    reg [63:0] r1 = 0, r2 = 0, r3 = 0;      // by slots
    genvar k;
    // F2-Z (FAST, R1_MUX = 1): the same select r1[k] = r0[lane ordr[k]] as a tree in one CFU — four LUT4 "2:1" by ordr[k][0], two
    // MUX2_LUT5 by ordr[k][1], MUX2_LUT6 by ordr[k][2] (build 0xF2E1: synthesis built it as a chain of 2–3 LUTs, path raw → r1 —
    // slack 0.557 ns out of 8). The function is the same (testbench tb_word_mux.v: R1_MUX 0 versus 1 on all ordr). With R1_MUX = 0 — the old line.
    generate for (k = 0; k < 8; k = k + 1) begin : pm
        if (R1_MUX != 0) begin : mx
            genvar b;
            for (b = 0; b < 8; b = b + 1) begin : bt
                wire [2:0] s = ordr[3*k +: 3];
                wire l0, l1, l2, l3, m0, m1, o;
                LUT4 #(.INIT(16'hCACA)) u0(.F(l0), .I0(r0[b]),      .I1(r0[8 + b]),  .I2(s[0]), .I3(1'b0));
                LUT4 #(.INIT(16'hCACA)) u1(.F(l1), .I0(r0[16 + b]), .I1(r0[24 + b]), .I2(s[0]), .I3(1'b0));
                LUT4 #(.INIT(16'hCACA)) u2(.F(l2), .I0(r0[32 + b]), .I1(r0[40 + b]), .I2(s[0]), .I3(1'b0));
                LUT4 #(.INIT(16'hCACA)) u3(.F(l3), .I0(r0[48 + b]), .I1(r0[56 + b]), .I2(s[0]), .I3(1'b0));
                MUX2_LUT5 v0(.O(m0), .I0(l0), .I1(l1), .S0(s[1]));
                MUX2_LUT5 v1(.O(m1), .I0(l2), .I1(l3), .S0(s[1]));
                MUX2_LUT6 w0(.O(o), .I0(m0), .I1(m1), .S0(s[2]));
                always @(posedge pclk) r1[8*k + b] <= o;
            end
        end else begin : rt
            always @(posedge pclk) r1[8*k +: 8] <= r0[8*ordr[3*k +: 3] +: 8];
        end
    end endgenerate
    always @(posedge pclk) begin r2 <= r1; r3 <= r2; end
    wire [63:0] o_now, o_old;
    generate for (k = 0; k < 8; k = k + 1) begin : sel
        assign o_now[8*k +: 8] = ep[k] ? r1[8*k +: 8] : r2[8*k +: 8];
        assign o_old[8*k +: 8] = ep[k] ? r2[8*k +: 8] : r3[8*k +: 8];
    end endgenerate
    always @(posedge sclk) begin
        w128 <= w8 ? {o_now[63:32], o_old[63:32], o_now[31:0], o_old[31:0]} : {o_now, o_old};
        wcnt <= wcnt + 1'b1;
    end
endmodule
