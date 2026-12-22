// mcpscope K1, common foundation: register bus on the SCLK clock.
// Based on patch/fpga/scope9/s9_bus.v (sha256 e2972aeb…a68eb, main 4cfdb40), byte decoding logic unchanged:
// strobe — PE0 rising edge 0 → 1 with PE1 = 0; PE3 = PE2 = 1 — address byte, the last two count; PE2 = 1 — write;
// PE2 = PE3 = 0 — read (PE3 = 1, PE2 = 0 — forbidden, treated as a read); after a data byte the address is + 1, except for ports;
// the port byte count is reset by any address byte (cmd_stb). After the PE1 falling edge — BLANK SCLK cycles without accepting strobes and
// a started address is forgotten.
// Changes versus s9_bus:
//  1. BLANK is a parameter (per the spec: 119 SCLK cycles; the value "no less than 5 us" (2026-11-26,
//     the "PE1 falling edge" line) is set together with the processor pause by a spec change that does not exist yet).
//  2. arst — asynchronous set when the SCLK clock stops (common clock start, PLL lock loss; the spec case "ADC clock appearing and
//     disappearing in the middle of a transfer"): while the clock is stopped, decoding is held in the initial state; after start — BLANK cycles
//     without accepting strobes, s0 = 111 (no false edge from stale PE0 history), the address is forgotten. Without this the first cycle after
//     start could take the old PE0 history for a strobe edge and execute a write with D, PE2, PE3 sampled at another time —
//     a write the processor never issued. arst release is synchronous (2 registers in mcb_base).
module mcb_bus #(parameter integer CAP = 5, parameter [7:0] BLANK = 8'd119)(
    input             clk,
    input             arst,                 // 1 — the SCLK clock is stopped or just started (release synchronous with clk)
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
    output reg        up = 1'b0             // 1 — after clock start the blank has passed: the bus accepts strobes (for 0x0040 bit 1)
);
    function is_port(input [15:0] a);       // ports of the common part
        is_port = a == 16'h0001 || a == 16'h0024 || a == 16'h006C || a == 16'h0103 || a == 16'h0104;
    endfunction
    reg [2:0] s0 = 3'b111;
    reg s1 = 1'b0, s1d = 1'b0, s2w = 1'b0, s3c = 1'b0; reg [7:0] sd = 8'd0;
    reg [7:0] blank = BLANK;                // after load — also blank (the clock has just started)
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
            if (s1) blank <= BLANK;             // during the whole output and BLANK cycles after the PE1 falling edge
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
    // decoding data without reset (like s9_bus): address, byte, select; under arst they do not change, and without a strobe they are not used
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
