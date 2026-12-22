// mcpscope K1, common base (part A): service registers 0x0000…0x00FF and 0x0B00…0x0BFF on the SCLK clock.
// Based on patch/fpga/scope9/s9_svc.v (sha256 d7fea94e…56d8) and f0_svc of the F0 draft (OSCP = 1).
// Differences from s9_svc (all per the common-base spec): 0x0000 = common map version 0x10; signature byte 5 = 0; 0x0012…0x0014
// read as 0; capability table 0x0030…0x003F (constant from build parameters); status 0x0040/0x0041.
// Button, hold, lock and power-off live in mcb_osc (OSC clock, Pwr-6): writes 0x0003/0x0B02 = 0xA5 and 0x006C/0x0B00
// are passed there by toggles t_off, t_lock (the v_lock value holds until the next write), a read of 0x0040 — by t_lclr (clears
// bit 7); their state is read here through two registers (st_btn_a, st40_a, ph_n_a — the bits change rarely and each
// independently; ph_n is already binary, converted from Gray code in mcb_osc, and changes one bit at a time).
module mcb_svc #(
    parameter [15:0]  USERCODE = 16'hF101,
    parameter [7:0]   MAPV = 8'h10,
    parameter [127:0] CAPT = 128'd0,
    parameter [31:0]  BUILD_DATE = 32'h20261129
)(
    input             clk,
    input             wr, input [15:0] wa, input [7:0] wd,
    input             cmd_stb, input rd_cap, input [15:0] ra,
    output reg [7:0]  rq = 0,
    input      [3:0]  pins,
    input      [7:0]  st_btn_a,             // from mcb_osc (OSC clock)
    input      [7:0]  st40_a,               // from mcb_osc; bit 2 is replaced by the local out_en
    input      [3:0]  ph_n_a,
    input             out_en,               // 0x0A00 bit 0 (same clock)
    output reg        t_off = 1'b0, t_lock = 1'b0, v_lock = 1'b0, t_lclr = 1'b0
);
    reg [7:0] b1 = 0, b2 = 0, s1 = 0, s2 = 0; reg [3:0] n1 = 0, n2 = 0;
    always @(posedge clk) begin b1 <= st_btn_a; b2 <= b1; s1 <= st40_a; s2 <= s1; n1 <= ph_n_a; n2 <= n1; end
    wire [7:0] st_btn = b2;
    wire [7:0] st40 = {s2[7:3], out_en, s2[1:0]};

    localparam [7:0] SIG_X0 = 8'h53 ^ 8'h39 ^ MAPV ^ USERCODE[15:8] ^ USERCODE[7:0];
    reg [2:0] sig_n = 0; reg [1:0] id_n = 0;
    reg [7:0] scr [0:3] /* synthesis syn_ramstyle = "registers" */;   // F1.1 (No. 207): memory as registers, not SSRAM: in an SSRAM block Gowin does not set the RESET bit on neighbouring flip-flops, so they come up as 1
    reg [7:0] tport = 0; reg [15:0] tcnt = 0; reg [7:0] tcnt_hi = 0;
    integer i;
    initial for (i = 0; i < 4; i = i + 1) scr[i] = 8'd0;
    reg lk_go = 1'b0;
    always @(posedge clk) begin
        if (cmd_stb) begin sig_n <= 0; id_n <= 0; end
        if (rd_cap && ra == 16'h006C) sig_n <= sig_n + 1'b1;
        if (rd_cap && ra == 16'h0001) id_n <= id_n + 1'b1;
        if (rd_cap && ra == 16'h0025) tcnt_hi <= tcnt[15:8];
        if (rd_cap && ra == 16'h0040) t_lclr <= ~t_lclr;     // bit 7 "since the last read"
        // F1-S return 1 (F1 review S-1): the lock value v_lock changes one SCLK cycle before the t_lock toggle — the value reaches
        // the OSC domain no later than the flag (the second half of the rule is in mcb_osc: the value is taken one stage after the flag)
        lk_go <= 1'b0;
        if (lk_go) t_lock <= ~t_lock;
        if (wr) case (wa)
            16'h0003, 16'h0B02: if (wd == 8'hA5) t_off <= ~t_off;            // Pwr-5: only 0xA5
            16'h006C, 16'h0B00: begin v_lock <= wd[0]; lk_go <= 1'b1; end    // Pwr-4
            16'h0020, 16'h0021, 16'h0022, 16'h0023: scr[wa[1:0]] <= wd;
            16'h0024: begin tport <= wd; tcnt <= tcnt + 1'b1; end
            16'h0025: tcnt <= 16'd0;
            default: ;
        endcase
        casez (ra)
            16'h0000: rq <= MAPV;
            16'h0001: rq <= id_n[1] ? 8'h5A : 8'hA5;
            16'h0002: rq <= {7'd0, pins[0]};
            16'h0010: rq <= USERCODE[7:0];
            16'h0011: rq <= USERCODE[15:8];
            16'h0018: rq <= BUILD_DATE[7:0];
            16'h0019: rq <= BUILD_DATE[15:8];
            16'h001A: rq <= BUILD_DATE[23:16];
            16'h001B: rq <= BUILD_DATE[31:24];
            16'h0020, 16'h0021, 16'h0022, 16'h0023: rq <= scr[ra[1:0]];
            16'h0024: rq <= tport;
            16'h0025: rq <= tcnt[7:0];
            16'h0026: rq <= tcnt_hi;
            16'b0000_0000_0011_????: rq <= CAPT[8*ra[3:0] +: 8];
            16'h0040: rq <= st40;
            16'h0041: rq <= {4'd0, n2};
            16'h006C: case (sig_n)
                          3'd0: rq <= 8'h53; 3'd1: rq <= 8'h39; 3'd2: rq <= MAPV; 3'd3: rq <= USERCODE[15:8];
                          3'd4: rq <= USERCODE[7:0]; 3'd5: rq <= 8'h00; 3'd6: rq <= st_btn; default: rq <= SIG_X0 ^ st_btn;
                      endcase
            16'h0B00: rq <= {7'd0, st_btn[2]};
            16'h0B01: rq <= st_btn;
            16'h0B03: rq <= {4'd0, pins};
            default: rq <= 8'h00;
        endcase
    end
endmodule
