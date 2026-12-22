`timescale 1ps/1ps
// F1.2-B. Model of the processor (V3s/R11) CSI receive with timings: one frame into the buffer, like fpga_csi.c capture().
// Sources and assumptions (from the F1.2-B report):
//  * the byte is taken on the PE0 falling edge (S1 spec; fpga_csi.c csi_setup: CLK_POL = 0, HREF_POL = VREF_POL = 1) ✅;
//  * PE0 at the processor lags behind the data by X_PS — the difference of the paths "PE0 clock through logic and IODELAY" against
//    "data from the registers in the pins" (F1.1 analysis, problem 2; 2.6 ns — an estimate from the device log 🟡, there is no timing report);
//  * setup time TSU_PS and hold time TH_PS: in the V3s Datasheet 1.0 (section 6.1 CSI, fig. 6-3…6-6) and R11 Datasheet 1.0
//    there are no numbers for CSI ❓ — parameters. Default TH = 442, TSU = 200 ps — fitted to the device log 🟡, not from a document:
//    at X = 2600 the "clean / errors" boundary defines X + TH: 850 (r 16 clean, 17 not) → 3 018…3 048; 950 (r 0 clean, 4 not) →
//    3 036…3 156; 1000 (r 0 not) → > 3 000; common — 3 036…3 048 (one number for three frequencies). TSU — start of the "byte
//    of the next cycle" plateau (850: r ≥ 38…42).
//  * bit skew SKEW_PS[i] (D0…D7, HS, VS) — extra delay of line i, default 0 ❓;
//  * setup/hold violation — the bit is taken randomly (old or new value), $random with seed SEED;
//  * buffer — lines × LINE bytes, a line is written from its own start (BUFLEN = LINE), extra bytes of a line are dropped,
//    missing ones remain from the previous capture (the buffer is the same, CAP_BUF_LO) — as the memory on the device;
//  * frame: start — VS rise (by the received value), end — lines lines collected or VS fall; otherwise — bench timeout.
// Parameters are set by plus-arguments: +CSI_X_PS= +CSI_TSU_PS= +CSI_TH_PS= +CSI_SEED= +CSI_SKEW=d0,d1,…,d7,hs,vs (ps).
module csi_tm #(parameter integer LINE = 6144, parameter integer MAXL = 8)(
    input        en,           // PE1
    input        pe0,          // PE0 on the FPGA pin
    input        hs,           // PE2
    input        vs,           // PE3
    input  [7:0] d
);
    integer X_PS = 2600, TSU_PS = 200, TH_PS = 442, SEED = 1;
    integer SKEW [0:9];
    integer i;
    initial begin
        for (i = 0; i < 10; i = i + 1) SKEW[i] = 0;
        if ($value$plusargs("CSI_X_PS=%d", X_PS)) ;
        if ($value$plusargs("CSI_TSU_PS=%d", TSU_PS)) ;
        if ($value$plusargs("CSI_TH_PS=%d", TH_PS)) ;
        if ($value$plusargs("CSI_SEED=%d", SEED)) ;
        begin : sk
            reg [8*80:1] s; integer n, p, v, c; reg neg;
            if ($value$plusargs("CSI_SKEW=%s", s)) begin
                // parsing "a,b,c…" from right to left is not needed: a Verilog string is bytes from the end; we read by positions
                n = 0; v = 0; neg = 0;
                for (p = 80; p >= 1; p = p - 1) begin
                    c = s[8*p -: 8];
                    if (c >= "0" && c <= "9") v = v * 10 + (c - "0");
                    else if (c == "-") neg = 1;
                    else if (c == "," && n < 10) begin SKEW[n] = neg ? -v : v; n = n + 1; v = 0; neg = 0; end
                end
                if (n < 10) SKEW[n] = neg ? -v : v;
            end
        end
        $display("CSI model: X = %0d ps, setup %0d ps, hold %0d ps, skew %0d %0d %0d %0d %0d %0d %0d %0d %0d %0d ps",
                 X_PS, TSU_PS, TH_PS, SKEW[0], SKEW[1], SKEW[2], SKEW[3], SKEW[4], SKEW[5], SKEW[6], SKEW[7], SKEW[8], SKEW[9]);
    end

    // clock at the processor: PE0 + X (transport delay, every edge)
    reg pk = 1'b1;
    always @(pe0) pk <= #(X_PS) pe0;
    // lines at the processor: input + skew; time of the last change of each line
    wire [9:0] in = {vs, hs, d};
    reg  [9:0] li = 0;
    time tch [0:9];
    genvar g;
    generate for (g = 0; g < 10; g = g + 1) begin : ln
        always @(in[g]) li[g] <= #(SKEW[g] > 0 ? SKEW[g] : 0) in[g];
        always @(li[g]) tch[g] = $time;
    end endgenerate
    initial for (i = 0; i < 10; i = i + 1) tch[i] = 0;

    // ---- capture
    reg [7:0] buf_m [0:LINE*MAXL-1];
    initial for (i = 0; i < LINE*MAXL; i = i + 1) buf_m[i] = 8'h00;
    reg armed = 0, in_frm = 0, done = 0, in_line = 0, pvs = 0;
    integer lines = 0, nl = 0, nb = 0, nviol = 0, nshort = 0, nlong = 0, nsamp = 0;
    time t; reg [9:0] v, bad;
    always @(negedge pk) if (en === 1'b1) begin
        t = $time; v = li;
        for (i = 0; i < 10; i = i + 1) bad[i] = (t - tch[i] < TSU_PS) && tch[i] != 0;
        if (TH_PS > 0) #(TH_PS);
        for (i = 0; i < 10; i = i + 1) if (tch[i] > t) bad[i] = 1'b1;
        for (i = 0; i < 10; i = i + 1) if (bad[i] || v[i] === 1'bx || v[i] === 1'bz) v[i] = $random(SEED);
        if (bad != 0) nviol = nviol + 1;
        nsamp = nsamp + 1;
        if (armed && !done) begin
            if (!in_frm) begin
                if (!pvs && v[9]) begin in_frm = 1; nl = 0; nb = 0; in_line = 0; end
            end else if (pvs && !v[9]) begin
                if (in_line) begin end_line; end
                done = 1;
            end
            if (in_frm && !done) begin
                if (v[8]) begin
                    in_line = 1;
                    if (nb < LINE) buf_m[nl * LINE + nb] = v[7:0];
                    nb = nb + 1;
                end else if (in_line) end_line;
            end
        end
        pvs = v[9];
    end
    task end_line; begin
        if (nb < LINE) nshort = nshort + 1; else if (nb > LINE) nlong = nlong + 1;
        in_line = 0; nb = 0; nl = nl + 1;
        if (nl >= lines) done = 1;
    end endtask

    // bench: arm(n) — CSI_CAP = 1 before the PE1 rise; done — frame received
    task arm(input integer n); begin
        lines = n; armed = 1; in_frm = 0; done = 0; in_line = 0; nl = 0; nb = 0; nviol = 0; nshort = 0; nlong = 0; nsamp = 0;
    end endtask
    task disarm; begin armed = 0; end endtask
    // counter errors over the buffer (scenarios.py counter_errors): adjacent bytes, difference ≠ 1 modulo 256
    function integer counter_errors(input integer n); integer j, e; begin
        e = 0; for (j = 1; j < n * LINE; j = j + 1) if (((buf_m[j] - buf_m[j - 1]) & 8'hFF) != 8'd1) e = e + 1;
        counter_errors = e;
    end endfunction
endmodule
