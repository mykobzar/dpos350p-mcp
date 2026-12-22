// F1.2-A, item 1: direction of the PE0 output clock delay step (0x0104, bit 3 = 1) and the limits of the 0x0120 counter against the line.
// mcb_rx (RTL unchanged) + a model of the PE0 line per UG289E table 4-49 (SDTAP 0 — fixed delay C_STATIC_DLY; 1 — on the falling edge of
// VALUE one step; SETN = 0 — increases, 1 — decreases; DF — an attempt to go outside 0…127, the line stays at the edge). The model is our own, here
// (models_f1.v is changed by task F1.2-B); IODELAY of the ADC lines inside mcb_rx — from models_f1.v (this bench does not check their sign).
// Scenario: 140 "later" steps (bit 7 = 1), 140 "earlier", 140 "later", 30 "earlier"; after each step 0x0120 is compared with
// the model delay; result — "RESULT: OK" if the counter and the line matched on every step, bit 7 = 1 increased the delay, both
// limits (127 and 0) were reached, and the model DF was never set (the counter does not issue a step at the limit).
`timescale 1ps/1ps
module IODELAY_UG289(input SDTAP, SETN, VALUE, output reg DF = 0);
    parameter C_STATIC_DLY = 0;
    integer dly = C_STATIC_DLY;
    always @(negedge VALUE) if (SDTAP) begin
        if (!SETN) begin if (dly == 127) DF <= 1; else dly = dly + 1; end
        else begin if (dly == 0) DF <= 1; else dly = dly - 1; end
    end
endmodule

module tb_pe0_dir;
    localparam [6:0] P0 = `PCK;
    reg sclk = 0, pclk = 0, fclk = 0;
    always #8000 sclk = ~sclk;           // SCLK 62.5 MHz
    always #4000 pclk = ~pclk;
    always #1000 fclk = ~fclk;
    reg wr = 0; reg [15:0] wa = 0, ra = 16'h0120; reg [7:0] wd = 0; wire [7:0] rq;
    wire pk_dyn, pk_dir, pk_val; wire [7:0] adc_clk; wire [63:0] raw;
    mcb_rx #(.PCK_DLY(P0)) rx(.fclk(fclk), .pclk(pclk), .sclk(sclk), .rst(1'b0), .adc_clk(adc_clk), .adc(64'd0), .raw(raw),
        .wr(wr), .wa(wa), .wd(wd), .ra(ra), .rq(rq), .pk_dyn(pk_dyn), .pk_dir(pk_dir), .pk_val(pk_val));
    wire df;
    IODELAY_UG289 #(.C_STATIC_DLY(P0)) line(.SDTAP(pk_dyn), .SETN(pk_dir), .VALUE(pk_val), .DF(df));
    integer err = 0, n, hi_seen = 0, lo_seen = 0, up_ok = 1, prev;
    task step(input later);
        begin
            @(posedge sclk); #1 wr = 1; wa = 16'h0104; wd = {later, 3'b000, 1'b1, 3'b000};
            @(posedge sclk); #1 wr = 0;
            repeat (14) @(posedge sclk);                        // queue: 2 + 4 + 4 cycles per step
            #1 ra = 16'h0120; @(posedge sclk); @(posedge sclk); #1;
            if (rq[6:0] !== line.dly[6:0]) begin
                err = err + 1;
                if (err < 10) $display("MISMATCH: 0x0120 = %0d, line = %0d (bit 7 = %0d)", rq[6:0], line.dly, later);
            end
            if (line.dly == 127) hi_seen = 1;
            if (line.dly == 0) lo_seen = 1;
        end
    endtask
    initial begin
        repeat (8) @(posedge sclk);
        #1 if (rq[6:0] !== P0 || line.dly != P0) begin err = err + 1; $display("after load 0x0120 = %0d, line %0d", rq[6:0], line.dly); end
        prev = line.dly;
        step(1);
        if (line.dly != prev + 1) begin up_ok = 0; $display("bit 7 = 1 did not increase the delay: %0d -> %0d", prev, line.dly); end
        for (n = 1; n < 140; n = n + 1) step(1);
        for (n = 0; n < 140; n = n + 1) step(0);
        for (n = 0; n < 140; n = n + 1) step(1);
        for (n = 0; n < 30; n = n + 1) step(0);
        $display("0x0120 = %0d, line = %0d; limit 127: %0d, limit 0: %0d; model DF: %0d; mismatches: %0d",
                 rq[6:0], line.dly, hi_seen, lo_seen, df, err);
        if (err == 0 && up_ok && hi_seen && lo_seen && df == 0 && line.dly == 97) $display("RESULT: OK");
        else $display("RESULT: ERRORS");
        $finish;
    end
endmodule
