// fnirsi-fm: behavioural models of the mcb_word primitives (R1_MUX = 1) for the tb_ch2.v testbench — per the Gowin description (prim_sim.v:
// LUT4: F = INIT[{I3, I2, I1, I0}]; MUX2_LUT5/6: O = S0 ? I1 : I0). Simulation only.
module LUT4 #(parameter [15:0] INIT = 16'h0000) (output F, input I0, I1, I2, I3);
    assign F = INIT[{I3, I2, I1, I0}];
endmodule
module MUX2_LUT5 (output O, input I0, I1, S0); assign O = S0 ? I1 : I0; endmodule
module MUX2_LUT6 (output O, input I0, I1, S0); assign O = S0 ? I1 : I0; endmodule
