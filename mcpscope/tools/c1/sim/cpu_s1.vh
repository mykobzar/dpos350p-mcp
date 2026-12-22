// CPU model on the register bus with the bus timings and the port E rules (C1-A, item 2).
// Included into the bench module (`include): uses its registers dp0, dp2, dp3, dr, de, ctl_in, pe1_r and the wire d.
//   T_LO, T_HI  — low and high strobe level, ps (≥ 2 SCLK cycles with the ADC clock running; ≥ 1 us without it and for
//                 the loader); D, PE2, PE3 change together with the falling strobe edge (like the core's fast write, fpga_bus.c:246-253),
//                 so the high level is the hold time;
//   T_RD        — read of D after the rising strobe edge (≥ 1 us);
//   T_DOUT      — P-E2: PE2 = 1, pause ≥ 1 us, then D as outputs;
//   T_P3A, T_P3B, T_PE1 — P-E3: inputs ≥ 1 us before PE1 rises; after PE1 falls ≥ 5 us before PE0, PE2, PE3 become outputs;
//                 first strobe — no earlier than 2.5 us.
// The model never violates its own rules: the tasks keep the pauses themselves. Output contention is caught by the bench monitor.
integer T_LO = 1000000, T_HI = 1000000, T_RD = 1000000;
integer T_DOUT = 1000000, T_P3A = 1000000, T_P3B = 5000000, T_PE1 = 2500000;

task cpu_put(input cmd, input [7:0] b);      // address byte (cmd = 1, PE3 = 1 with PE2 = 1) or data byte
    begin
`ifdef C1_DFIRST
        if (!de) begin de = 1; #10000; dp2 = 1; #(T_DOUT); end   // negative check: D before PE2 = 1 (like the stock firmware)
`else
        if (!de) begin dp2 = 1; #(T_DOUT); de = 1; end
`endif
        dr = b; dp3 = cmd; dp0 = 0; #(T_LO); dp0 = 1; #(T_HI);
    end
endtask

task cpu_idle;                               // end of exchange: D as inputs, then PE3 = 0, PE2 = 0 (P-E2 in reverse)
    begin
        if (de) begin de = 0; #1000; end
        dp3 = 0; dp2 = 0; #1000;
    end
endtask

task cpu_read(output [7:0] v);               // read strobe with PE2 = PE3 = 0, D read after T_RD
    begin
        if (de || dp2 || dp3) cpu_idle;
        dp0 = 0; #(T_LO); dp0 = 1; #(T_RD); v = d;
    end
endtask

task cpu_stream_pulse(input integer t_on);  // P-E3: PE0, PE2, PE3, D as inputs; 1 us; PE1 = 1; …; PE1 = 0; 5 us; outputs
    begin
        cpu_idle;
        ctl_in = 1; #(T_P3A);
        pe1_r = 1; #(t_on);
        pe1_r = 0; #(T_P3B);
        dp0 = 1; dp2 = 0; dp3 = 0; ctl_in = 0;
        if (T_PE1 > T_P3B) #(T_PE1 - T_P3B);
    end
endtask
