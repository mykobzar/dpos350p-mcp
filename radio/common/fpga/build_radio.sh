#!/bin/bash
# fnirsi-fm R3-b: build of the RADIO FPGA design (type 6, USERCODE 0xF601) on this machine — modelled on the base mcpscope/fpga/fast/build_f2.sh
# (FAST 0xF2FA: same set_option, same order, same t.sdc timing constraints; DAC clock 20 ns per R1 §7.4 instead of 8 ns in FAST).
#   bash build_radio.sh <source dir> <build dir> [place] [route]      (argument order as in build_f1.sh/build_f2.sh:
#   this is how the base gate ssram_scan.sh calls a rebuild with BUILD_SH=this file)
#   source dir: common/fpga (radio.v, base/, rad/) or a flat dir (all build files side by side — this is how ssram_scan.sh builds it
#   from the build dir). GOAL=timing by default (as FAST 0xF2FA), MAP, GFREQ, REPL — variables as in build_f2.sh; LOC=1 — placement
#   of the PE0 clock cells (loc.cst of the base copy, concatenation pins_loc.cst = pin file + loc.cst). The build dir must be under
#   ~/dpos-data/scratch/radio_build/, not inside the base project (refused, code 8).
# rad_lut2.v in the build dir has rad_lut_init.vh substituted (`include expanded; hashes of the source and the copy in SOURCES.sha256), so that
# the build dir is self-contained (ssram_scan.sh copies only the files listed in r.tcl).
set -e
SRC=$(cd "$1" && pwd); O=$2; PL=${3:-1}; RT=${4:-1}
GOAL=${GOAL-timing}
mkdir -p "$O"; O=$(cd "$O" && pwd)
R=$(cd "$(dirname "$0")/../../.." && pwd)
case "$O/" in "$R"/*) echo "the build folder is inside the base project — not allowed"; exit 8;; esac
if [ -d "$SRC/base" ]; then SB=$SRC/base; SR=$SRC/rad; else SB=$SRC; SR=$SRC; fi
CST_SHA=e98bebdd6ea6a8bc7b42426461cd8c056e68f431ce54b07b7b090dfb7c52ca08
CST_D24_SHA=2c6d5024125fb5a73c8616941d20b4d5700ccce74b581796cbfd2df8278a00f1
L=${GOWIN_LIBS:-$HOME/opt/fpga/gowin_libs}       # GOWIN_LIBS: folder with the Gowin shared libraries
G=${GOWIN_HOME:-$HOME/opt/fpga/gowin_std/IDE}    # GOWIN_HOME: Gowin EDA IDE folder
export LD_LIBRARY_PATH=$L/usr/lib/x86_64-linux-gnu:$L/usr/lib/x86_64-linux-gnu/nss:$L/lib/x86_64-linux-gnu:$G/lib QT_QPA_PLATFORM=offscreen
unset DISPLAY WAYLAND_DISPLAY
AUD=rad_audio.v; { [ -f "$SR/rad_audio.v" ] && [ -z "$AUD_STUB" ]; } || AUD=rad_audio_stub.v   # AUD_STUB=1 — stub (measurement without audio)
BASEF="mcb_base.v mcb_bus.v mcb_osc.v mcb_svc.v mcb_rx.v mcb_word.v mcb_out.v s9_ana.v frm_pclk.v"
RADF="rad_lut2.v rad_dly2.v rad_ddc.v rad_ring.v rad_frm.v $AUD rad_part.v"
FILES="$BASEF $RADF radio.v"
rm -rf "$O"; mkdir -p "$O"; cd "$O"
for f in $BASEF osnova.v scope_eq176.cst scope_eq176_d24.cst loc.cst; do cp "$SB/$f" .; done
for f in $RADF; do cp "$SR/$f" .; done
cp "$SRC/radio.v" .
if grep -q '^`include "rad_lut_init.vh"' rad_lut2.v; then    # source: expand `include (in a flat dir it is already expanded)
    cp "$SR/rad_lut_init.vh" .
    sha256sum rad_lut2.v rad_lut_init.vh | sed 's/$/ (source)/' > SOURCES.src
    awk '/^`include "rad_lut_init.vh"/{while ((getline l < "rad_lut_init.vh") > 0) print l; next} {print}' rad_lut2.v > rad_lut2.x && mv rad_lut2.x rad_lut2.v
    rm rad_lut_init.vh
fi
# BD=YYYYMMDD — build date (signature register constant, BUILD_DATE): as in the FAST sweep P-6 Z2 (placement choice); only
# this parameter is replaced in the radio.v copy (the source is not changed); the value is written to NOTE.txt
if [ -n "$BD" ]; then
    echo "$BD" | grep -qE '^2026[01][0-9][0-3][0-9]$' || { echo "BD — YYYYMMDD"; exit 7; }
    sed -i "s/\.BUILD_DATE(32'h[0-9]\{8\})/.BUILD_DATE(32'h$BD)/" radio.v
fi
# V=2 — variant 0xF602 (round 4, decision "safety first"): in the radio.v copy — USERCODE F602 and ANA_GPWM_OSC 1
# (generator PWM from OSC); the lane gain correction in the FPGA is removed (rad_part GAIN = 0 — the RTL stays for the future, 0x0035 = 0x4D as in
# 0xF601). Each replacement must hit exactly one line, otherwise refused (code 7). Without V — 0xF601, files as they are.
if [ "$V" = 2 ]; then
    for r in "s/\.USERCODE(16'hF601)/.USERCODE(16'hF602)/" "s/\.ANA_GPWM_OSC(0)/.ANA_GPWM_OSC(1)/"; do
        cp radio.v radio.x; sed -i "$r" radio.v; cmp -s radio.v radio.x && { echo "variant 2: substitution failed: $r"; exit 7; }
    done; rm -f radio.x
elif [ "$V" = 3 ]; then    # V=3 — variant 0xF603 (review V4): variant 2 + CH2 input from the odd word slots (rad_part CH2ODD 1)
    for r in "s/\.USERCODE(16'hF601)/.USERCODE(16'hF603)/" "s/\.ANA_GPWM_OSC(0)/.ANA_GPWM_OSC(1)/" "s/rad_part #(\.CH2ODD(0), /rad_part #(.CH2ODD(1), /"; do
        cp radio.v radio.x; sed -i "$r" radio.v; cmp -s radio.v radio.x && { echo "variant 3: substitution failed: $r"; exit 7; }
    done; rm -f radio.x
elif [ -n "$V" ] && [ "$V" != 1 ]; then echo "V must be 1, 2 or 3"; exit 7; fi
UCV=$(grep -oE "\.USERCODE\(16'h[0-9A-F]{4}\)" radio.v | grep -oE "[0-9A-F]{4}\)" | tr -d ')')
[ "$(grep -cE "\.USERCODE\(16'h[0-9A-F]{4}\)" radio.v)" = 1 ] && [ -n "$UCV" ] || { echo "USERCODE not found in radio.v or not exactly one"; exit 7; }
case $UCV in F6??) ;; *) echo "the RADIO number must be 0xF6NN, not $UCV"; exit 7;; esac
echo "$CST_SHA  scope_eq176.cst" | sha256sum -c --quiet || { echo "wrong pin file"; exit 3; }
echo "$CST_D24_SHA  scope_eq176_d24.cst" | sha256sum -c --quiet || { echo "wrong 24 mA pin file"; exit 3; }
sed -E "s/^(IO_PORT \"adc_clk\[[0-7]\]\" IO_TYPE=LVCMOS33);\$/\1 DRIVE=24;/" scope_eq176.cst | cmp -s - scope_eq176_d24.cst \
    || { echo "the 24 mA pin file is not scope_eq176.cst + DRIVE=24 on adc_clk[0…7]"; exit 3; }
CSTB=scope_eq176_d24.cst
{ cat SOURCES.src 2>/dev/null || true; sha256sum $FILES osnova.v scope_eq176.cst $CSTB; } > SOURCES.sha256; rm -f SOURCES.src
# lane clocks — as in osnova.v of the base copy (= FAST 0xF2FA): patterns, delays, lane 6 — ODDRC (CLK_ODDR 0x40, CLK_O4 0, 0x78, 46)
lanes() { grep -oE "\.$2\(\{[^}]*\}\)" "$1" | grep -oE "[0-9]+'[dh][0-9A-Fa-f]+" | tr '\n' ' '; }
o4() { grep -oE "\.(CLK_ODDR|CLK_O4|ODDR_A)\([^)]*\)" "$1" | sort | tr '\n' ' '; }
[ "$(lanes osnova.v CLK_PAT | wc -w)" = 8 ] && [ "$(lanes osnova.v CLK_DLY | wc -w)" = 8 ] \
    && [ "$(lanes osnova.v CLK_PAT)" = "$(lanes radio.v CLK_PAT)" ] && [ "$(lanes osnova.v CLK_DLY)" = "$(lanes radio.v CLK_DLY)" ] \
    && [ "$(lanes radio.v CLK_PAT | cut -d' ' -f2)" = "8'h78" ] && [ "$(lanes radio.v CLK_DLY | cut -d' ' -f2)" = "7'd46" ] \
    && [ "$(o4 radio.v)" = ".CLK_O4(8'h00) .CLK_ODDR(8'h40) .ODDR_A(1) " ] && [ "$(o4 osnova.v)" = ".CLK_ODDR(8'h40) .ODDR_A(1) " ] \
    || { echo "bus clocks of radio.v ≠ osnova.v or bus 6 is not ODDR"; exit 6; }
CSTF=$CSTB
if [ -n "$LOC" ]; then
    if grep -vqE '^INS_LOC "u/out/ff/(pa_s0|pb_s0|ck_Z_s|v1_s0)" R[0-9]+C[0-9]+\[[0-3]\]\[[AB]\];$' loc.cst; then echo "loc.cst has more than INS_LOC of the PE0 clock cells"; exit 5; fi
    cat $CSTB loc.cst > pins_loc.cst
    cmp -n $(stat -c%s $CSTB) $CSTB pins_loc.cst || exit 4
    sha256sum loc.cst pins_loc.cst >> SOURCES.sha256
    CSTF=pins_loc.cst
else
    rm -f loc.cst
fi
cat > t.sdc <<'T'
# RF-11 (2026-12-19): RADIO fs ≤ 950 MS/s → CLK0 ≤ 95 MHz. The period and all FAST tightenings derived from the period
# are multiplied by 1000/950 (relative margin as in FAST): ref 10.0 → 10.526; m3s 6.0 → 6.316 (FCLK/3); raw → r1 6.4 → 6.737 (80 %
# of the PCLK period); srg/sb 6.7 → 7.053; FIFO read m3s 4.8 → 5.053 (80 % of the m3s period). Unchanged: dac 20 (R1 §7.4), osc 15.2 (own
# oscillator), envelopes to pins pe0/pe_d/pe2/pe3 (13.5/6.5, 9.5/4.0 — derived from the receive window, not the period; the window — gates
# window_gate.sh + tools/window_r6.py at 850…950)
create_clock -name ref -period 10.526 [get_ports {clk_ref}]
create_clock -name dac -period 20 [get_ports {clk_dac}]
create_clock -name osc -period 15.2 [get_pins {u/po/ho.osc/OSCOUT}]
create_clock -name m3s -period 6.316 [get_pins {u/dcs/CLKOUT}]
# clocks from the PLL: FCLK = 5 × clk_ref; FCLK/3 (DCS input); PCLK = FCLK/4, SCLK = FCLK/8 (CLKDIV after DHCEN, started on one edge)
create_generated_clock -name fclk -source [get_ports {clk_ref}] -master_clock ref -multiply_by 5 [get_pins {u/pll/CLKOUT}]
create_generated_clock -name m3 -source [get_ports {clk_ref}] -master_clock ref -multiply_by 5 -divide_by 3 [get_pins {u/pll/CLKOUTD3}]
create_generated_clock -name pclk -source [get_ports {clk_ref}] -master_clock ref -multiply_by 5 -divide_by 4 [get_pins {u/d4/CLKOUT}]
create_generated_clock -name sclk -source [get_ports {clk_ref}] -master_clock ref -multiply_by 5 -divide_by 8 [get_pins {u/d8/CLKOUT}]
# the groups are asynchronous: every crossing between them is a synchronizer (base — per the F1-A analysis; RADIO — R1 §7.4: SCLK ↔ clk_dac in rad_audio)
set_clock_groups -asynchronous -group [get_clocks {ref fclk m3 pclk sclk}] -group [get_clocks {dac}] -group [get_clocks {osc}] -group [get_clocks {m3s}]
set_false_path -from [get_regs {u/ph_stop_s* u/ph_rst_s*}]
set_false_path -to [get_regs {u/out/pg1_*}]
set_false_path -from [get_regs {u/rx/clk_rot_* u/rx/clk_duty_* u/rx/dat_edge_*}]
set_false_path -from [get_regs {u/word/ordr_*}] -to [get_regs {u/word/r1_*}]
set_max_delay -from [get_regs {u/rx/raw_*}] -to [get_regs {u/word/r1_*}] 6.737
set_max_delay -to [get_regs {u/out/srg.* u/out/sb_*}] 7.053
set_max_delay -from [get_regs {u/out/ff/a* u/out/ff/c* u/out/ff/d* u/out/ff/f* u/out/ff/h* u/out/ff/i* u/out/ff/l* u/out/ff/n* u/out/ff/on* u/out/ff/r* u/out/ff/s* u/out/ff/v* u/out/ff/x* u/out/ff/wg1* u/out/ff/pq.* u/out/ff/q14c.*}] -to [get_regs {u/out/ff/a* u/out/ff/c* u/out/ff/d* u/out/ff/f* u/out/ff/h* u/out/ff/i* u/out/ff/l* u/out/ff/n* u/out/ff/on* u/out/ff/r* u/out/ff/s* u/out/ff/v* u/out/ff/x* u/out/ff/wg1* u/out/ff/pq.* u/out/ff/q14c.* u/out/pq_* u/out/hq_* u/out/vq_*}] 5.053
set_max_delay -from [get_regs {u/out/ff/pa_* u/out/ff/pb_*}] -to [get_ports {pe0}] 13.5
set_min_delay -from [get_regs {u/out/ff/pa_* u/out/ff/pb_*}] -to [get_ports {pe0}] 6.5
set_max_delay -from [get_regs {u/out/pq_* u/out/hq_* u/out/vq_*}] -to [get_ports {pe2 pe3 pe_d[*]}] 9.5
set_min_delay -from [get_regs {u/out/pq_* u/out/hq_* u/out/vq_*}] -to [get_ports {pe2 pe3 pe_d[*]}] 4.0
report_timing -setup -max_paths 3000 -max_common_paths 1
report_timing -setup -to [get_ports {pe0 pe2 pe3 pe_d[*]}] -max_paths 200 -max_common_paths 4
report_timing -hold -to [get_ports {pe0 pe2 pe3 pe_d[*]}] -max_paths 200 -max_common_paths 4
report_timing -hold -max_paths 300 -max_common_paths 1
T
XOPT=""
[ -n "$GOAL" ] && XOPT="$XOPT
set_option -opt_goal $GOAL"
[ -n "$MAP" ] && XOPT="$XOPT
set_option -map_option $MAP"
[ -n "$GFREQ" ] && XOPT="$XOPT
set_option -global_freq $GFREQ"
[ -n "$REPL" ] && XOPT="$XOPT
set_option -replicate_resources $REPL"
cat > r.tcl <<T
set_device -device_version C GW1N-LV9EQ176C6/I5
$(for f in $FILES; do echo add_file $f; done)
add_file $CSTF
add_file t.sdc
set_option -top_module scope_top
set_option -output_base_name s
set_option -use_sspi_as_gpio 1
set_option -use_mspi_as_gpio 1
set_option -use_ready_as_gpio 1
set_option -use_done_as_gpio 1
set_option -bit_security 0
set_option -oreg_in_iob 1
set_option -ioreg_in_iob 1
set_option -user_code 0x0000$UCV
set_option -place_option $PL
set_option -route_option $RT${XOPT}
run all
T
echo "RADIO BUILD (0x$UCV${V:+, variant $V}, BUILD_DATE $(grep -oE "BUILD_DATE\(32'h[0-9]{8}" radio.v | cut -c18-), audio: $AUD, pin file $CSTB: 24 mA on the ADC clocks, RF-10$([ -n "$LOC" ] && echo ', LOC=1')). PC only: goes to the device only after an independent re-check of the pin gate (S0 §5.1)." > NOTE.txt
$G/bin/gw_sh r.tcl > log.txt 2>&1 || true
grep -E "^ERROR|ERROR  ?\(|icense" log.txt | head -8 | cut -c1-220 > err.txt || true
cat err.txt
[ -f impl/pnr/s.bin ] && sha256sum impl/pnr/s.bin impl/pnr/s.fs > DESIGN.sha256 && cat DESIGN.sha256
