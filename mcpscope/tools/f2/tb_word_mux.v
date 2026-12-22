`timescale 1ps/1ps
// F2-Z: mcb_word with R1_MUX = 1 (8:1 select at the r1 input with LUT4/MUX2_LUT5/MUX2_LUT6 primitives, models — tools/f1/models_f1.v) against
// R1_MUX = 0 (the previous line) on every PCLK edge: r1 and w128. Clock parameters — FAST 0xF2E2 (fast.v). Duty cycle and shift —
// all 3 × 8 combinations in turn, the early bit 0x0130 and w8 are random; the input lanes are random on every PCLK cycle.
// Output: "RESULT: OK" (N comparisons) or "RESULT: ERRORS". A mutant (inputs of lanes 0 and 1 of the first LUT4 in mcb_word.v swapped) must fail: ref/f2/h/word_mux.txt.
module tb;
    reg pclk = 0, sclk = 0; reg [1:0] c = 0;
    always #2000 begin c = c + 1'b1; pclk = ~c[0]; sclk = ~c[1]; end
    reg [63:0] r0 = 0; reg [1:0] duty = 2; reg [2:0] rot = 0;
    reg wr = 0; reg [15:0] wa = 0; reg [7:0] wd = 0;
    wire [127:0] wa128, wb128; wire [47:0] ca, cb; wire w8a, w8b; wire [7:0] ea, eb, qa, qb;
    localparam [63:0] PAT = {8'hC3, 8'h78, 8'h3C, 8'hF0, 8'h87, 8'h1E, 8'h78, 8'hE1};
    mcb_word #(.CLK_PAT(PAT), .CLK_ODDR(8'h40), .ODDR_A(1), .R1_MUX(0)) a(.pclk(pclk), .sclk(sclk), .r0(r0), .duty(duty), .rot(rot),
        .w128(wa128), .wcnt(ca), .w8(w8a), .early(ea), .wr(wr), .wa(wa), .wd(wd), .ra(16'd0), .rq(qa));
    mcb_word #(.CLK_PAT(PAT), .CLK_ODDR(8'h40), .ODDR_A(1), .R1_MUX(1)) b(.pclk(pclk), .sclk(sclk), .r0(r0), .duty(duty), .rot(rot),
        .w128(wb128), .wcnt(cb), .w8(w8b), .early(eb), .wr(wr), .wa(wa), .wd(wd), .ra(16'd0), .rq(qb));
    integer n = 0, errs = 0, i, seed = 1;
    always @(posedge pclk) r0 <= {$random(seed), $random(seed)};
    always @(negedge pclk) begin
        n = n + 1;
        if (a.r1 !== b.r1 || wa128 !== wb128) begin
            errs = errs + 1;
            if (errs < 5) $display("MISMATCH t=%0t duty %0d rot %0d: r1 %h / %h", $time, duty, rot, a.r1, b.r1);
        end
    end
    task wreg(input [15:0] ad, input [7:0] d); begin @(posedge sclk); wr <= 1; wa <= ad; wd <= d; @(posedge sclk); wr <= 0; end endtask
    initial begin
        for (i = 0; i < 24; i = i + 1) begin
            duty = i / 8; rot = i % 8;
            wreg(16'h0130, $random(seed)); wreg(16'h0107, $random(seed));
            repeat (400) @(posedge sclk);
        end
        if (errs == 0) $display("RESULT: OK (comparisons %0d)", n);
        else $display("RESULT: ERRORS (comparisons %0d, mismatches %0d)", n, errs);
        $finish;
    end
endmodule
