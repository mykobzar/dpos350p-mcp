// fnirsi-fm R3-b: STUB of the audio block rad_aud (per the RADIO FPGA spec). The real block is rad/rad_audio.v (task R3-v, another
// developer). The build (build_radio.sh) and the testbench (sim/run_rad.sh) take rad_audio.v if it exists, otherwise this file.
// Module and ports — as rad_aud in rad/rad_audio.v (R3-v, 2026-12-18 20:24); rad_part.v expects the same:
//   sclk, clk_dac        — clocks: SCLK (register bus, queue write) and the DAC clock (pin 3, CLK1)
//   wr, wa[15:0], wd[7:0] — register bus write as is (mcb_bus: 0x09xx, 0x1000…0x1FFF — the block decodes its own addresses itself)
//   ra[15:0], rd_stb     — read address and strobe from the private part register (ra_l, rs_l — like fst_part.v)
//   rq[7:0]              — read byte: register at ra; 0x00 outside 0x09xx (the private part ORs rq together)
//   p_dac[13:0]          — DAC code: register in the clk_dac clock, initial value 8192 (0x2000) — goes to mcb_base p_dac (GEN = 2)
// Stub: the output is always off, DAC = 0x2000 from the first cycle (RF-9), reading 0x09xx gives 0x00 (0x0901 bit 0 = 0: "output OFF"),
// writes have no effect. A build with the stub is not fit for the device (bit 3 of 0x0035 is declared, but there is no queue) — PC only.
module rad_aud (
    input             sclk, clk_dac,
    input             wr, input [15:0] wa, input [7:0] wd,
    input      [15:0] ra, input rd_stb,
    output     [7:0]  rq,
    output     [13:0] p_dac
);
    reg [13:0] dac_r = 14'd8192;
    always @(posedge clk_dac) dac_r <= 14'd8192;
    assign p_dac = dac_r;
    assign rq = 8'h00;
endmodule
