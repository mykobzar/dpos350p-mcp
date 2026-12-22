// fnirsi-fm 0xF603: CH2 layout testbench — the REAL mcb_word of the base copy (lane clock parameters from radio.v, ch2_par.vh) + rad_part.
// Different CH1 and CH2 data are fed to the ADC lanes: lane g in PCLK cycle c carries the sample of instant 8c + slot(g); slot is the lane position per
// registers 0x0108…0x010F of mcb_word itself (the order must be 3 6 2 5 1 4 0 7); lanes 0…3 — CH1: h1(4c + slot/2), lanes 4…7 — CH2:
// h2(4c + (slot − 1)/2). Checks:
//   1. slot order 0x0108… = 3 6 2 5 1 4 0 7; CH2 — odd slots, CH1 — even slots;
//   2. the DDC core and snapshot input (rad_part.wch[127:64]) in EVERY SCLK cycle = 8 consecutive CH2 samples h2(k0 … k0 + 7), k0 grows
//      by 8 per cycle (no gaps and no CH1 samples) — 4 000 cycles;
//   3. raw CH2 snapshot via registers (0x0550) and frame readout: 6 128 bytes = h2(k … k + 6127) in a row, frame type 5 header.
// -DCH2ODD=0 — the 0xF601/0xF602 layout (mutant): must fail. Result line: "correct" / "errors (n)".
`timescale 1ns/1ps
`ifndef CH2ODD
`define CH2ODD 1
`endif
module tb;
`include "ch2_par.vh"
    reg sclk = 0, pclk = 0, cdac = 0;
    initial begin #4; forever begin sclk = 1; pclk = 1; #4 pclk = 0; #4 pclk = 1; sclk = 0; #4 pclk = 0; #4; end end
    always #100 cdac = ~cdac;
    reg [63:0] r0 = 0;
    reg wr = 0; reg [15:0] wa = 0, ra = 0; reg [7:0] wd = 0; reg rd_stb = 0; reg pe1 = 0;
    wire [127:0] w128; wire [47:0] wcnt; wire w8; wire [7:0] early, rq_w, rq_p, frm_din; wire frm_we, frm_end; wire [13:0] p_dac;
    mcb_word #(.CLK_PAT(CLK_PAT), .CLK_ODDR(CLK_ODDR), .ODDR_A(ODDR_A), .R1_MUX(1)) word (.pclk(pclk), .sclk(sclk), .r0(r0), .duty(2'd2), .rot(3'd0),
        .w128(w128), .wcnt(wcnt), .w8(w8), .early(early), .wr(wr), .wa(wa), .wd(wd), .ra(ra), .rq(rq_w));
    rad_part #(.CH2ODD(`CH2ODD), .GAIN(0)) dut (.sclk(sclk), .pclk(pclk), .clk_dac(cdac), .w128(w128), .w8(w8), .wr(wr), .wa(wa), .wd(wd), .ra(ra),
        .rd_stb(rd_stb), .rq(rq_p), .pe1(pe1), .frm_we(frm_we), .frm_din(frm_din), .frm_end(frm_end), .p_dac(p_dac));
    integer err = 0;
    task bad(input string msg); begin err = err + 1; if (err <= 12) $display("ERROR: %s (t=%0t)", msg, $time); end endtask
    function [7:0] h2(input integer k); reg [31:0] x; begin x = k * 32'h9E3779B1; h2 = x[31:24] ^ x[15:8] ^ k[7:0]; end endfunction
    function [7:0] h1(input integer k); reg [31:0] x; begin x = (k + 777) * 32'h85EBCA6B; h1 = ~(x[30:23] ^ x[13:6]); end endfunction

    // ---- ADC lanes
    integer slot [0:7]; integer have = 0, c = 0, g;
    always @(negedge pclk) begin
        c = c + 1;
        for (g = 0; g < 8; g = g + 1)
            r0[8*g +: 8] = !have ? $random : (g < 4) ? h1(4 * c + slot[g] / 2) : h2(4 * c + (slot[g] - 1) / 2);
    end
    // ---- registers
    task wreg(input [15:0] a, input [7:0] d); begin @(negedge sclk); wr = 1; wa = a; wd = d; @(negedge sclk); wr = 0; repeat (4) @(negedge sclk); end endtask
    reg [7:0] rv;
    task rword(input [15:0] a); begin @(negedge sclk); ra = a; repeat (3) @(negedge sclk); rv = rq_w; end endtask
    task rpart(input [15:0] a); begin @(negedge sclk); ra = a; rd_stb = 1; @(negedge sclk); rd_stb = 0; repeat (4) @(negedge sclk); rv = rq_p; end endtask

    // ---- check 2: core and snapshot input in every cycle
    integer chk = 0, k0 = -1, nchk = 0, j, cand;
    reg [63:0] xin;
    always @(negedge sclk) if (chk) begin
        xin = dut.wch[127:64];
        if (k0 < 0) begin                                    // first word: find the start (CH2 sample of the latest cycles)
            for (cand = 4 * c - 64; cand <= 4 * c && k0 < 0; cand = cand + 1) begin
                k0 = cand;
                for (j = 0; j < 8; j = j + 1) if (xin[8*j +: 8] !== h2(cand + j)) k0 = -1;
            end
            if (k0 < 0) begin bad("core input: word is not 8 consecutive CH2 samples"); chk = 0; end
        end else begin
            k0 = k0 + 8;
            for (j = 0; j < 8; j = j + 1) if (xin[8*j +: 8] !== h2(k0 + j)) begin
                err = err + 1; if (err <= 12) $display("ERROR: core input, clock %0d, sample %0d: 0x%02h, expected CH2 0x%02h", nchk, j, xin[8*j +: 8], h2(k0 + j));
            end
        end
        nchk = nchk + 1;
    end

    // ---- check 3: snapshot frame
    reg [7:0] fb [0:6143]; integer nb = 0, nfr = 0, ks, n, i;
    always @(posedge pclk) if (frm_we && pe1) begin
        if (nb < 6144) fb[nb] = frm_din;
        nb = nb + 1;
        if (nb == 6144) begin
            nfr = nfr + 1; nb = 0;
            if (fb[0] !== 8'h46 || fb[1] !== 8'h23 || fb[2] !== 8'h15) bad("snapshot header is not 46 23 15");
            ks = -1;
            for (cand = 4 * c - 8 * 6144; cand <= 4 * c && ks < 0; cand = cand + 1) begin
                ks = cand;
                for (j = 0; j < 16 && ks >= 0; j = j + 1) if (fb[16 + j] !== h2(cand + j)) ks = -1;
            end
            if (ks < 0) bad("snapshot: start not found in the CH2 stream");
            else begin
                n = 0;
                for (j = 0; j < 6128; j = j + 1) if (fb[16 + j] !== h2(ks + j)) n = n + 1;
                if (n) begin err = err + n; $display("ERROR: snapshot: %0d of 6128 bytes are not consecutive CH2 samples", n); end
                else $display("snapshot %0d: 6128 consecutive CH2 samples (from sample %0d) — correct", nfr, ks);
            end
        end
    end

    reg [23:0] ord;
    initial begin
        repeat (20) @(negedge sclk);
        for (i = 0; i < 8; i = i + 1) begin rword(16'h0108 + i); ord[3*i +: 3] = rv[2:0]; slot[rv[2:0]] = i; end
        $display("slot order 0x0108…: %0d %0d %0d %0d %0d %0d %0d %0d", ord[2:0], ord[5:3], ord[8:6], ord[11:9], ord[14:12], ord[17:15], ord[20:18], ord[23:21]);
        if (ord !== {3'd7, 3'd0, 3'd4, 3'd1, 3'd5, 3'd2, 3'd6, 3'd3}) bad("slot order is not 3 6 2 5 1 4 0 7");
        for (i = 0; i < 8; i = i + 1) if ((ord[3*i +: 3] >= 4) != (i % 2 == 1)) bad("CH2 is not on the odd slots");
        have = 1;
        wreg(16'h0107, 1);                                   // w8 = 1 (two-channel word)
        repeat (16) @(negedge sclk);
        if (w8 !== 1'b1) bad("w8 is not 1");
        chk = 1; repeat (4000) @(negedge sclk); chk = 0;
        $display("core input: %0d clocks checked", nchk);
        // snapshot: frame output (0x0A02/03 = 1, pause, 0x0A00 = 5), PE1 = 1
        wreg(16'h0A02, 1); wreg(16'h0A03, 0); wreg(16'h0A30, 8); wreg(16'h0A31, 0); wreg(16'h0A00, 8'h05);
        pe1 = 1; repeat (8) @(negedge sclk);
        for (i = 0; i < 2; i = i + 1) begin
            wreg(16'h0550, 1); repeat (1200) @(negedge sclk);
            rpart(16'h0550); if (rv !== 8'h02) bad("0x0550 is not \"ready\"");
            repeat (9000) @(negedge sclk);
        end
        if (nfr != 2) bad("snapshot frames are not 2");
        if (err == 0) $display("RESULT: PASS"); else $display("RESULT: ERRORS (%0d)", err);
        $finish;
    end
endmodule
