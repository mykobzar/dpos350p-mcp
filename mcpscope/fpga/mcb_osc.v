// mcpscope K1, common base (part A): power, button and service exchange without the ADC clock (requirements Pwr-1…Pwr-7, S1-O2).
// Clock — the chip's own oscillator OSC (DS100E §2.13: fout = 250 MHz / FREQ_DIV; table 3-20: ±5 % at 0…85 °C);
// FREQ_DIV = 4 — 62.5 MHz (59.4…65.6 MHz). Runs from design load, independent of the ADC clock and the PLL.
// Base: f0_osc from the F0 draft and s9_svc (patch/fpga/scope9/s9_svc.v, button logic cycle-for-cycle).
//
// What it does (always, with or without the ADC clock):
//  * button and power hold — scope9/scope8 logic unchanged, on the OSC clock (Pwr-1…Pwr-4): Pwr-2 0x3E0000 cycles =
//    62.0…68.4 ms, Pwr-3 2^19 cycles = 8.0…8.8 ms (spec limits, "why Pwr-6": 50…100 and 5…15 ms);
//  * power-off 0xA5 to 0x0003/0x0B02 (Pwr-5) and button disable 0x006C/0x0B00 bit 0 (Pwr-4) — from its own decoding of slow
//    strobes (below) and from SCLK bus writes passed here through clock-domain crossings (t_off, t_lock/v_lock);
//  * without capture (main_ok = 0) it answers reads of 0x0000, 0x0001, 0x0002, 0x0030…0x003F, 0x0040, 0x0041, 0x006C, 0x0B00, 0x0B01,
//    0x0B03 (required: 0x0001, 0x006C, 0x0002, 0x0030, 0x0040; the rest — 0x00). The D pins are driven at this time by the same
//    pin register as during output, on the OSC clock via DCS (mcb_out).
// Its own decoder accepts ONLY a slow strobe (per the spec: without the ADC clock, and from the loader, low and high levels are ≥ 1 µs):
// low level ≥ KLOW OSC cycles (≥ 243 ns), D/PE2/PE3 unchanged during the last KST cycles of the low level (they are sampled there —
// no hold after the edge is needed), high level before the falling edge ≥ KHIGH cycles. A fast strobe (≥ 2 SCLK cycles, 32…51 ns)
// is not executed by this decoder at all, and after it the address is considered unknown: the address is known again after two slow address bytes
// (the last two take effect) or after a slow data byte + one address byte. Therefore this block cannot misdecode fast exchanges (they
// are executed by the SCLK bus), and it does not execute a write to the power registers at an unknown address —
// per the spec: "when the clock source changes, the design does not execute a write the CPU did not issue".
module mcb_osc #(
    parameter [15:0]  USERCODE = 16'hF101,
    parameter [7:0]   MAPV = 8'h10,
    parameter [127:0] CAPT = 128'd0,        // capability table 0x0030…0x003F, byte 0 is the lowest
    parameter integer FREQ_DIV = 4,
    parameter [7:0]   BLANK = 8'd119,       // OSC cycles after the PE1 falling edge (119 cycles per the spec; 1.8…2.0 µs at 59.4…65.6 MHz)
    parameter integer KLOW = 16, KST = 8, KHIGH = 8,
    parameter integer SIM_OSC = 0           // simulation only: 1 — clock from outside (sim_oclk), without the OSC primitive
)(
    input             sim_oclk,
    input             pe0, pe1, pe2, pe3,
    input      [7:0]  pe_d,
    input             power_btn,            // pin 7, 0 = pressed
    input      [3:0]  pins,                 // {171, 170, 42, 5}
    input             lock_a,               // PLL lock (asynchronous)
    input             ph_done_a,            // common clock start done and the SCLK bus is ready after the start (asynchronous)
    input      [3:0]  ph_g,                 // clock start count, Gray code (clk_ref clock)
    input             out_en_a,             // output enabled (0x0A00 bit 0, SCLK clock)
    input             t_off_a, t_lock_a, v_lock_a, t_lclr_a,   // SCLK bus writes: power-off, disable (value), read of 0x0040
    output            oclk,
    output            power_hold,
    output reg [7:0]  rq = 0,               // read byte of its own decoder
    output reg        main_ok = 1'b0,       // 1 — ADC clocks locked and started: the SCLK bus answers, D comes from it
    output reg [7:0]  st_btn = 8'h00,       // signature byte 6 / 0x0B01 (Pwr-7)
    output reg [7:0]  st40 = 8'h00,         // 0x0040 (bit 2 — copy of out_en_a)
    output reg [3:0]  ph_n = 4'd0           // 0x0041
);
    generate if (SIM_OSC != 0) begin : so
        assign oclk = sim_oclk;
    end else begin : ho
        OSC #(.FREQ_DIV(FREQ_DIV), .DEVICE("GW1N-9C")) osc(.OSCOUT(oclk));
    end endgenerate
    wire clk = oclk;

    // ---- synchronizers
    reg [2:0] e0s = 3'b111; reg [1:0] e1s = 2'b00, e2s = 2'b00, e3s = 2'b00; reg [7:0] eds0 = 0, eds1 = 0;
    reg [1:0] lks = 0, pds = 0, oes = 0; reg [3:0] pg1 = 0, pg2 = 0;
    reg [2:0] tof = 0, tlc = 0; reg [3:0] tlk = 0; reg [1:0] vlk = 0;
    always @(posedge clk) begin
        e0s <= {e0s[1:0], pe0}; e1s <= {e1s[0], pe1}; e2s <= {e2s[0], pe2}; e3s <= {e3s[0], pe3};
        eds0 <= pe_d; eds1 <= eds0;
        lks <= {lks[0], lock_a}; pds <= {pds[0], ph_done_a}; oes <= {oes[0], out_en_a};
        pg1 <= ph_g; pg2 <= pg1;
        tof <= {tof[1:0], t_off_a}; tlk <= {tlk[2:0], t_lock_a}; tlc <= {tlc[1:0], t_lclr_a}; vlk <= {vlk[0], v_lock_a};
    end
    wire e0 = e0s[1], e0p = e0s[2], e1 = e1s[1], e2 = e2s[1], e3 = e3s[1];
    wire [7:0] ed = eds1;

    // ---- slow strobe decoding
    reg [7:0] blank = BLANK; reg e1d = 1'b0;
    reg [4:0] lowc = 0, stc = 0; reg [3:0] highc = 0; reg hi_ok = 1'b0;
    reg c2 = 0, c3 = 0; reg [7:0] cd = 0;
    reg [15:0] addr = 0; reg last_cmd = 1'b0, known = 1'b1, aok = 1'b0;
    reg wr = 0, rd_stb = 0, cmd_stb = 0, inval = 0; reg [15:0] wa = 0, ra = 16'hFFFF; reg [7:0] wd = 0;
    function is_port(input [15:0] a);
        is_port = a == 16'h0001 || a == 16'h0024 || a == 16'h006C || a == 16'h0103 || a == 16'h0104;
    endfunction
    wire rise = e0 & ~e0p, fall = ~e0 & e0p;
    wire slow = (lowc >= KLOW) && (stc >= KST) && hi_ok;
    always @(posedge clk) begin
        e1d <= e1;
        if (e1) blank <= BLANK; else if (blank != 8'd0) blank <= blank - 1'b1;
        wr <= 1'b0; rd_stb <= 1'b0; cmd_stb <= 1'b0; inval <= 1'b0;
        // strobe levels
        if (e0) begin highc <= (highc == 4'hF) ? highc : highc + 1'b1; end
        if (fall) begin
            hi_ok <= highc >= KHIGH; lowc <= 5'd1; stc <= 5'd0; {c3, c2, cd} <= {e3, e2, ed};
        end else if (~e0) begin
            lowc <= (lowc == 5'h1F) ? lowc : lowc + 1'b1;
            if ({e3, e2, ed} == {c3, c2, cd}) stc <= (stc == 5'h1F) ? stc : stc + 1'b1;
            else begin stc <= 5'd0; {c3, c2, cd} <= {e3, e2, ed}; end
        end
        if (rise) highc <= 4'd1;
        // PE1 falling edge: address forgotten
        if (e1d & ~e1) begin last_cmd <= 1'b0; known <= 1'b1; aok <= 1'b0; end
        else if (rise & ~e1 & (blank == 8'd0)) begin
            if (!slow) begin                                     // fast or incomplete strobe: not executed, address unknown
                known <= 1'b0; aok <= 1'b0; last_cmd <= 1'b0; inval <= 1'b1;
            end else if (c3 & c2) begin                          // address byte
                addr <= last_cmd ? {addr[7:0], cd} : {8'h00, cd};
                aok <= last_cmd ? 1'b1 : known;                  // second in a row — address is always known; first — if what preceded it is known
                last_cmd <= 1'b1; cmd_stb <= 1'b1;
            end else begin                                       // data: write or read
                if (c2) begin wr <= aok; wa <= addr; wd <= cd; end
                else begin rd_stb <= 1'b1; ra <= aok ? addr : 16'hFFFF; end
                if (aok && !is_port(addr)) addr <= addr + 1'b1;
                last_cmd <= 1'b0; known <= 1'b1;
            end
        end
    end

    // ---- button and hold (s9_svc.v:35-48 / scope8 0xC2D7…0xC2DA, cycle-for-cycle; OSC clock)
    reg off = 1'b0, btn_seen_up = 1'b0, btn_off_dis = 1'b0; reg [1:0] btn_s = 2'b00; reg [21:0] btn_cnt = 0;
    reg [19:0] btn_up_cnt = 0; reg off_req = 1'b0;
    always @(posedge clk) begin
        btn_s <= {btn_s[0], power_btn};
        btn_up_cnt <= btn_s[1] ? (btn_up_cnt[19] ? btn_up_cnt : btn_up_cnt + 1'b1) : 20'd0;   // 2^19 cycles (Pwr-3)
        if (btn_off_dis) begin btn_seen_up <= 1'b0; btn_cnt <= 0; end
        else if (btn_s[1]) begin if (btn_up_cnt[19]) btn_seen_up <= 1'b1; btn_cnt <= 0; end
        else if (btn_seen_up) begin
            btn_cnt <= btn_cnt + 1'b1;
            if (&btn_cnt[21:18] & btn_cnt[17]) off <= 1'b1;      // 0x3E0000 cycles (Pwr-2)
        end
        if (off_req) off <= 1'b1;
    end
    assign power_hold = ~off;                                    // Pwr-1: 1 after load without any command

    // ---- writes to the power registers: own decoder and SCLK bus
    reg lost = 1'b0; reg [2:0] sig_n = 0; reg [1:0] id_n = 0; reg rd_d = 1'b0;
    always @(posedge clk) begin
        rd_d <= rd_stb;
        off_req <= 1'b0;
        if (wr && (wa == 16'h0003 || wa == 16'h0B02) && wd == 8'hA5) off_req <= 1'b1;   // Pwr-5: only 0xA5
        if (tof[2] ^ tof[1]) off_req <= 1'b1;                    // the SCLK bus accepted 0xA5 into 0x0003/0x0B02
        if (wr && (wa == 16'h006C || wa == 16'h0B00)) btn_off_dis <= wd[0];                 // Pwr-4
        // F1-S fix 1 (review item S-1): the flag is one stage later (tlk[3] ^ tlk[2], taken 3 cycles ago), the value vlk[1] is taken
        // 2 cycles ago, i.e. one OSC cycle after the flag: an old value is never taken with a new flag for any path skew
        // smaller than an OSC cycle (and mcb_svc changes the value one SCLK cycle before the flag)
        else if (tlk[3] ^ tlk[2]) btn_off_dis <= vlk[1];
        // lock loss: lock was present and was lost (bit 7); cleared by reading 0x0040 (own decoder or SCLK bus)
        if (lks[1] == 1'b0 && st40[0]) lost <= 1'b1;
        else if ((rd_d && ra == 16'h0040) || (tlc[2] ^ tlc[1])) lost <= 1'b0;
        // port byte counter: any address byte and any unexecuted strobe restarts it
        if (cmd_stb || inval) begin sig_n <= 0; id_n <= 0; end
        else begin
            if (rd_d && ra == 16'h006C) sig_n <= sig_n + 1'b1;   // after the byte has been taken into rq (same cycle)
            if (rd_d && ra == 16'h0001) id_n <= id_n + 1'b1;
        end
    end

    // ---- state: lock, start, output
    reg [3:0] okc = 0;
    always @(posedge clk) begin
        ph_n <= pg2 ^ {1'b0, pg2[3:1]} ^ {2'b00, pg2[3:2]} ^ {3'b000, pg2[3]};    // Gray → binary
        // main_ok: lock and start stable for 16 OSC cycles; cleared immediately when either is lost
        if (lks[1] & pds[1]) begin if (okc != 4'hF) okc <= okc + 1'b1; else main_ok <= 1'b1; end
        else begin okc <= 4'd0; main_ok <= 1'b0; end
        st_btn <= {3'd0, pins[0], off, btn_off_dis, btn_seen_up, ~btn_s[1]};
        st40 <= {lost, pins[0], btn_off_dis, btn_seen_up, ~btn_s[1], oes[1], pds[1] & lks[1], lks[1]};
    end

    // ---- replies of its own decoder: the byte is taken once, one cycle after the strobe, and held until the next read
    localparam [7:0] SIG_X0 = 8'h53 ^ 8'h39 ^ MAPV ^ USERCODE[15:8] ^ USERCODE[7:0];   // byte 5 = 0
    always @(posedge clk) if (rd_d) begin
        casez (ra)
            16'h0000: rq <= MAPV;
            16'h0001: rq <= id_n[1] ? 8'h5A : 8'hA5;
            16'h0002: rq <= {7'd0, pins[0]};
            16'b0000_0000_0011_????: rq <= CAPT[8*ra[3:0] +: 8];
            16'h0040: rq <= st40;
            16'h0041: rq <= {4'd0, ph_n};
            16'h006C: case (sig_n)
                          3'd0: rq <= 8'h53; 3'd1: rq <= 8'h39; 3'd2: rq <= MAPV; 3'd3: rq <= USERCODE[15:8];
                          3'd4: rq <= USERCODE[7:0]; 3'd5: rq <= 8'h00; 3'd6: rq <= st_btn; default: rq <= SIG_X0 ^ st_btn;
                      endcase
            16'h0B00: rq <= {7'd0, btn_off_dis};
            16'h0B01: rq <= st_btn;
            16'h0B03: rq <= {4'd0, pins};
            default: rq <= 8'h00;
        endcase
    end
endmodule
