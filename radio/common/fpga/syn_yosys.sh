#!/bin/sh
# fnirsi-fm R3-a: rough resource estimate of rad_ddc by yosys synth_gowin (GW1N). Not Gowin: packing, ALU carry,
# register merging and MULT differ in Gowin — the result is only a guide (README §Resources).
#   sh radio/common/fpga/syn_yosys.sh [P]      → syn/stat_P<P>.txt, log syn/yosys_P<P>.log
set -e
H=$(cd "$(dirname "$0")" && pwd)
P=${1:-8}
YS=${YS:-$HOME/opt/fpga/oss-cad-suite/bin/yosys}
mkdir -p "$H/syn"
"$YS" -l "$H/syn/yosys_P$P.log" -q -p "read_verilog -sv -I $H/rad $H/rad/rad_lut2.v $H/rad/rad_dly2.v $H/rad/rad_ddc.v; \
    chparam -set P $P rad_ddc; synth_gowin -family gw1n -top rad_ddc -noiopads; \
    tee -o $H/syn/stat_P$P.txt stat"
grep -E 'cells|ALU|LUT|DFF|DPX9B|MULT|MUX2' "$H/syn/stat_P$P.txt"
