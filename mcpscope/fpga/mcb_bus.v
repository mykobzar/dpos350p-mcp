// mcpscope K1, common base (part A): register bus on the SCLK clock.
// Based on patch/fpga/scope9/s9_bus.v (sha256 e2972aeb…a68eb, main 4cfdb40); the byte parsing logic is unchanged:
// strobe — PE0 rising edge 0 → 1 while PE1 = 0; PE3 = PE2 = 1 — address byte, the last two take effect; PE2 = 1 — write;
// PE2 = PE3 = 0 — read (PE3 = 1, PE2 = 0 is forbidden and is treated as a read); after a data byte the address is + 1, except
// for ports; the port byte count is reset by any address byte (cmd_stb). After PE1 falls — BLANK SCLK cycles without accepting
// strobes, and a partially received address is forgotten.
// Changes relative to s9_bus:
//  1. BLANK is a parameter (119 SCLK cycles; the "at least 5 us" value decided on 2026-11-26 (the "PE1 fall" item)
//     is to be set together with the processor pause by a spec change that does not exist yet).
//  2. arst — asynchronous set when the SCLK clock stops (common clock start, PLL loss of lock; the "ADC clock appearing
//     and disappearing in the middle of a transfer" case): while the clock is stopped, the parser is held in its initial
//     state; after start — BLANK cycles without accepting strobes, s0 = 111 (no false edge from stale PE0 history), the
//     address is forgotten. Without this, the first cycle after start could take the old PE0 history for a strobe edge and
//     perform a write with D, PE2, PE3 sampled at a different time — a write the processor never issued. arst is released
//     synchronously (2 registers in mcb_base).
module mcb_bus #(parameter integer CAP = 5, parameter [7:0] BLANK = 8'd119)(
    input             clk,
    input             arst,                 // 1 — SCLK clock stopped or just started (released synchronously to clk)
    input             pe0, pe1, pe2, pe3,
    input      [7:0]  pe_d,
    output reg        wr = 0,               // write pulse — 2 cycles after wa/wd/wsel
    output reg [15:0] wa = 0,
    output reg [7:0]  wd = 0,
    output reg        wsel = 0,
    output reg        cmd_stb = 0,          // an address byte arrived: ports start over
    output reg [15:0] ra = 0,
    output reg        rd_stb = 0,
    output reg        rd_cap = 0,
    input      [7:0]  rdata,
    output reg [7:0]  rd = 0,
    output reg        up = 1'b0             // 1 — blanking after clock start is over: the bus accepts strobes (for 0x0040 bit 1)
);
    function is_port(input [15:0] a);       // ports of the common part
        is_port = a == 16'h0001 || a == 16'h0024 || a == 16'h006C || a == 16'h0103 || a == 16'h0104;
    endfunction
    reg [2:0] s0 = 3'b111;
    reg s1 = 1'b0, s1d = 1'b0, s2w = 1'b0, s3c = 1'b0; reg [7:0] sd = 8'd0;
    reg [7:0] blank = BLANK;                // blanking after load too (the clock has just started)
    wire strobe = s0[1] & ~s0[2] & (blank == 8'd0);
    reg [15:0] addr = 16'd0; reg last_cmd = 1'b0;
    reg [CAP-1:0] cp = 0; reg [1:0] wp = 0;
    always @(posedge clk or posedge arst)
        if (arst) begin
            s0 <= 3'b111; blank <= BLANK; last_cmd <= 1'b0; wp <= 2'b00; wr <= 1'b0; cmd_stb <= 1'b0; rd_stb <= 1'b0;
            cp <= {CAP{1'b0}}; rd_cap <= 1'b0; s1 <= 1'b0; s1d <= 1'b0; up <= 1'b0;
        end else begin
            if (blank == 8'd0) up <= 1'b1;
            s0 <= {s0[1:0], pe0}; s1 <= pe1; s1d <= s1;
            if (s1) blank <= BLANK;             // for the whole output phase and BLANK cycles after PE1 falls
            else if (blank != 8'd0) blank <= blank - 1'b1;
            if (s1d & ~s1) last_cmd <= 1'b0;
            cmd_stb <= 1'b0; rd_stb <= 1'b0;
            wp <= {wp[0], 1'b0}; wr <= wp[1];
            cp <= {cp[CAP-2:0], rd_stb};
            rd_cap <= cp[CAP-2];
            if (~s1 & strobe) begin
                if (s3c & s2w) begin
                    last_cmd <= 1'b1; cmd_stb <= 1'b1;
                end else if (s2w) begin
                    wp[0] <= 1'b1; last_cmd <= 1'b0;
                end else begin
                    rd_stb <= 1'b1; last_cmd <= 1'b0;
                end
            end
        end
    // parser data without reset (as in s9_bus): address, byte, select; they do not change during arst and are not used without a strobe
    always @(posedge clk) begin
        s2w <= pe2; s3c <= pe3; sd <= pe_d;
        if (cp[CAP-2]) rd <= rdata;
        if (~arst & ~s1 & strobe) begin
            if (s3c & s2w) addr <= last_cmd ? {addr[7:0], sd} : {8'h00, sd};
            else if (s2w) begin
                wa <= addr; wd <= sd; wsel <= 1'b1;
                if (!is_port(addr)) addr <= addr + 1'b1;
            end else begin
                ra <= addr; wsel <= 1'b0;
                if (!is_port(addr)) addr <= addr + 1'b1;
            end
        end
    end
endmodule
