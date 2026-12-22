`timescale 1ps/1ps
// C1-A test bench (item 2): CPU model with the register-bus timings (cpu_s1.vh) and CSI controller model (csi_s1.v) against the FPGA design.
// Design under test — scope9 (patch/fpga/scope9, read only; the SCLK frequency is set by the rPLL model, see run_sim.sh).
// Parts:
//   1. exchange driven by the vector bus_vec.hex (gen_vectors.py — expectations from the reference model ref/s1ref.py): minimal strobe — 2 SCLK
//      cycles, in four phases relative to SCLK; then a slow 1 us strobe (loader timing);
//   2. Pwr-5: after writing 0x00, 0x01, 0xFF to 0x0003 the power hold stays on (power_hold = 1);
//   3. streaming: 0x0A02/03 = 2 lines per frame, 0x0A00 = 3 (streaming, test counter), entry per P-E3, reception of
//      two frames by the CSI model: line length 6 144, gap ≥ 32, 2 lines per frame; exit per P-E3; exchange after streaming;
//   4. output-contention monitor: D (CPU de and FPGA output pe_oe) and PE0/2/3 (CPU and drive_csi) — any duration
//      > 0 is counted as an error.
// Result: "RESULT: PASS" or "RESULT: ERRORS n".
module tb;
    reg ckr = 0; always #5263 ckr = ~ckr;
    reg cd = 0; always #4000 cd = ~cd;
    wire [7:0] ck; wire [7:0] d; reg [7:0] dr = 0; reg de = 0; assign d = de ? dr : 8'hZZ;
    wire p0, p2, p3; reg dp0 = 1, dp2 = 0, dp3 = 0, ctl_in = 0, pe1_r = 0;
    assign p0 = ctl_in ? 1'bZ : dp0; assign p2 = ctl_in ? 1'bZ : dp2; assign p3 = ctl_in ? 1'bZ : dp3;
    scope9 #(.RICE(0)) dut(.clk_ref(ckr), .adc_clk(ck), .adc_ret(ck), .adc(64'd0), .pe_d(d), .pe0(p0), .pe1(pe1_r),
        .pe2(p2), .pe3(p3), .power_btn(1'b1), .clk_dac(cd), .probe_in(4'd0), .lock_o());
    csi_s1 csi(.en(pe1_r), .pclk(p0), .hs(p2), .vs(p3), .d(d));
    `include "cpu_s1.vh"

    // ---- output-contention monitor (port E rules)
    integer errs = 0; time t_cd = 0, t_cc = 0; reg cd_on = 0, cc_on = 0;
    wire c_d = de & dut.pe_oe;
    wire c_c = ~ctl_in & dut.drive_csi;
    always @(c_d) if (c_d) begin cd_on = 1; t_cd = $time; end
                  else if (cd_on) begin cd_on = 0; if ($time > t_cd) begin errs = errs + 1;
                      $display("CONTENTION D: %0d ps at t = %0t", $time - t_cd, t_cd); end end
    always @(c_c) if (c_c) begin cc_on = 1; t_cc = $time; end
                  else if (cc_on) begin cc_on = 0; if ($time > t_cc) begin errs = errs + 1;
                      $display("CONTENTION PE0/2/3: %0d ps at t = %0t", $time - t_cc, t_cc); end end

    // ---- vector
    reg [31:0] vec [0:1023]; integer vi, nrd, nbad; reg [7:0] v;
    task run_vec(input [8*16:1] what);
        reg [7:0] op, b, e, m; begin
        nrd = 0; nbad = 0; vi = 0;
        while (1) begin
            {op, b, e, m} = vec[vi]; vi = vi + 1;
            if (op == 8'h0F) disable run_vec;
            case (op)
                8'h00: cpu_put(1, b);
                8'h01: cpu_put(0, b);
                8'h02: begin cpu_read(v); nrd = nrd + 1;
                        if ((v & m) !== (e & m)) begin nbad = nbad + 1; errs = errs + 1;
                            $display("%0s: word %0d read %h, expected %h", what, vi - 1, v, e); end end
                8'h03: cpu_idle;
                8'h04: cpu_stream_pulse(5000000);
            endcase
        end
    end endtask

    integer T, ph, k, lo_min; time t0;
    // time progress (for debugging simulation hangs) and watchdog
    initial forever begin #100000000; $display("[t = %0t us]", $time / 1000000); $fflush; end
    initial begin #20000000000; $display("RESULT: WATCHDOG — simulation did not finish within 20 ms"); $finish; end
    initial begin
        $readmemh("bus_vec.hex", vec);
        wait (dut.lock); repeat (40) @(posedge dut.sclk);
        @(posedge dut.sclk); t0 = $time; @(posedge dut.sclk); T = $time - t0;
        lo_min = 2 * T;
`ifdef C1_SHORT
        lo_min = T / 2;                          // negative check: strobe shorter than the limit — the bench must find errors
`endif
        $display("SCLK %0d ps (%0d MSa/s); minimum strobe %0d ps", T, 16000000 / T, lo_min);
        // 1. exchange: minimum strobe in four phases; repeating the vector needs the same initial state — the value of
        //    0x0021 before the first byte does not matter, the scenario itself writes what it reads, except the first check (single
        //    byte after load) — it is meaningful only in the first pass; so the phases run back to back, and each next
        //    pass starts after a data byte (a single byte is also 0x00XX)
        T_LO = lo_min; T_HI = lo_min;
        for (ph = 0; ph < 4; ph = ph + 1) begin
            #(ph * T * 10 / 43);
            run_vec("strobe 2T");
            $display("exchange, strobe %0d/%0d ps, phase %0d: reads %0d, errors %0d", T_LO, T_HI, ph, nrd, nbad);
        end
        T_LO = 1000000; T_HI = 1000000;
        run_vec("strobe 1us");
        $display("exchange, strobe 1 us: reads %0d, errors %0d", nrd, nbad);
        // 2. Pwr-5
        if (dut.power_hold !== 1'b1) begin errs = errs + 1; $display("ERROR: power hold released by a non-0xA5 write"); end
        // 3. streaming
        T_LO = lo_min; T_HI = lo_min;
        cpu_put(1, 8'h0A); cpu_put(1, 8'h02); cpu_put(0, 8'd2); cpu_put(0, 8'd0); cpu_idle;
        cpu_put(1, 8'h0A); cpu_put(1, 8'h00); cpu_put(0, 8'h03); cpu_idle;
        repeat (8) @(posedge dut.sclk);
        csi.reset; csi.fd = $fopen("csi_bytes.txt", "w");
        cpu_idle; ctl_in = 1; #(T_P3A); pe1_r = 1;
        k = 0; while (csi.frames < 2 && k < 400) begin #1000000; k = k + 1; end
        if (csi.frames < 2) $display("streaming: in 400 us frames %0d, lines %0d, bytes %0d", csi.frames, csi.lines, csi.total);
        pe1_r = 0; #(T_P3B); dp0 = 1; dp2 = 0; dp3 = 0; ctl_in = 0;       // P-E3: 5 us > 2.5 us
        $fclose(csi.fd); csi.fd = 0;
        $display("streaming: frames %0d, lines in the last %0d, bytes %0d, receive errors %0d", csi.frames,
                 csi.last_frame_lines, csi.total, csi.errs);
        if (csi.frames < 2 || csi.last_frame_lines != 2 || csi.errs != 0) errs = errs + 1;
        cpu_put(1, 8'h0A); cpu_put(1, 8'h00); cpu_put(0, 8'h00); cpu_idle;
        cpu_put(1, 8'h00); cpu_put(1, 8'h20); cpu_idle; cpu_read(v);
        if (v !== 8'h42) begin errs = errs + 1; $display("exchange after streaming: %h, expected 42", v); end
        if (errs == 0) $display("RESULT: PASS"); else $display("RESULT: ERRORS %0d", errs);
        $finish;
    end
endmodule
