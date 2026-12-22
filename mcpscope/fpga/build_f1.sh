#!/bin/bash
# Build of the OSNOVA (base) design (stage F1) on the build machine. Order and parameters as in patch/fpga/scope9/build_std.sh
# (the same set_option; dual-purpose pins used as regular I/O — only four: SSPI, MSPI, READY, DONE; not JTAG or RECONFIG_N).
#   build_f1.sh <source folder> <build folder> [place] [route]
# F1.4-A: variables GOAL (auto|area|timing), MAP (1…4), GFREQ (MHz), REPL (1) — as in scope9 build_std.sh (their values are
# allowed by the C1 pin tool: tools/c1/pins/build.py TCL_OPTS_FREE); without them r.tcl is unchanged, no lines are added to it.
# Source folder: mcpscope/fpga/*.v and scope_eq176.cst — a copy of patch/fpga/scope/scope_eq176.cst (its checksum is verified
# below; the pin file goes into the build unchanged and without added lines). ADC clock in the constraints — 100 MHz (10.0 ns).
# F1.2-A: the "window" gate — tools/f1/window_gate.sh (a repeated build with -gen_sdf 1: the same s.bin, SDF → window_f12.py; the
# build itself has no -gen_sdf — it is not in the list of parameters allowed by the C1 pin tool); paths to pins PE0/PE_D/PE2/PE3
# are in the timing report (below, set_max_delay/set_min_delay).
# Design file — impl/pnr/s.bin (and s.fs); to the device only after the "pins" gate.
set -e
SRC=$(cd "$1" && pwd); O=$2; PL=${3:-1}; RT=${4:-1}
CST_SHA=e98bebdd6ea6a8bc7b42426461cd8c056e68f431ce54b07b7b090dfb7c52ca08
L=${GOWIN_LIBS:-$HOME/opt/fpga/gowin_libs}       # GOWIN_LIBS: folder with the Gowin shared libraries
G=${GOWIN_HOME:-$HOME/opt/fpga/gowin_std/IDE}    # GOWIN_HOME: Gowin EDA IDE folder
export LD_LIBRARY_PATH=$L/usr/lib/x86_64-linux-gnu:$L/usr/lib/x86_64-linux-gnu/nss:$L/lib/x86_64-linux-gnu:$G/lib QT_QPA_PLATFORM=offscreen
# Headless build: with DISPLAY set, the Qt "offscreen" plugin tries GLX and gw_sh fails ("Could not initialize GLX",
# 2026-12-09) — the build does not depend on the desktop session.
unset DISPLAY WAYLAND_DISPLAY
FILES="mcb_base.v mcb_bus.v mcb_osc.v mcb_svc.v mcb_rx.v mcb_word.v mcb_out.v mcb_gen.v s9_ana.v osnova.v"
rm -rf "$O"; mkdir -p "$O"; cd "$O"
for f in $FILES scope_eq176.cst; do cp "$SRC/$f" .; done
echo "$CST_SHA  scope_eq176.cst" | sha256sum -c --quiet || { echo "wrong pin file"; exit 3; }
sha256sum $FILES scope_eq176.cst > SOURCES.sha256
# K1-V: LOC=1 — placement of the PE0 clock cells (INS_LOC, mcpscope/fpga/loc.cst in the source folder). The pin file is not
# changed: Gowin takes one .cst, so the build concatenates pins_loc.cst = scope_eq176.cst + loc.cst (byte for byte, checked below);
# loc.cst holds only INS_LOC lines for cells pa/pb/ck/v1 (the pin gate checks them too, tools/c1/pins/build.py).
CSTF=scope_eq176.cst
if [ -n "$LOC" ]; then
    cp "$SRC/loc.cst" .
    if grep -vqE '^INS_LOC "u/out/ff/(pa_s0|pb_s0|ck_Z_s|v1_s0)" R[0-9]+C[0-9]+\[[0-3]\]\[[AB]\];$' loc.cst; then echo "loc.cst contains more than INS_LOC lines for the PE0 clock cells"; exit 5; fi
    cat scope_eq176.cst loc.cst > pins_loc.cst
    cmp -n $(stat -c%s scope_eq176.cst) scope_eq176.cst pins_loc.cst || exit 4
    sha256sum loc.cst pins_loc.cst >> SOURCES.sha256
    CSTF=pins_loc.cst
fi
cat > t.sdc <<'T'
create_clock -name ref -period 10.0 [get_ports {clk_ref}]
create_clock -name dac -period 8 [get_ports {clk_dac}]
create_clock -name osc -period 15.2 [get_pins {u/po/ho.osc/OSCOUT}]
create_clock -name m3s -period 6.0 [get_pins {u/dcs/CLKOUT}]
# clocks from the PLL: FCLK = 5 × clk_ref; FCLK/3 (DCS input); PCLK = FCLK/4, SCLK = FCLK/8 (CLKDIV after DHCEN, started on one edge)
create_generated_clock -name fclk -source [get_ports {clk_ref}] -master_clock ref -multiply_by 5 [get_pins {u/pll/CLKOUT}]
create_generated_clock -name m3 -source [get_ports {clk_ref}] -master_clock ref -multiply_by 5 -divide_by 3 [get_pins {u/pll/CLKOUTD3}]
create_generated_clock -name pclk -source [get_ports {clk_ref}] -master_clock ref -multiply_by 5 -divide_by 4 [get_pins {u/d4/CLKOUT}]
create_generated_clock -name sclk -source [get_ports {clk_ref}] -master_clock ref -multiply_by 5 -divide_by 8 [get_pins {u/d8/CLKOUT}]
# the groups are asynchronous: every crossing between them goes through a synchronizer
set_clock_groups -asynchronous -group [get_clocks {ref fclk m3 pclk sclk}] -group [get_clocks {dac}] -group [get_clocks {osc}] -group [get_clocks {m3s}]
# common clock start (scope8 0xC2DC, as in base_t.sdc): ph_stop is the CE input of the DHCEN element (it resynchronizes CE on the
# FCLK falling edge itself); ph_rst is set and released while FCLK is stopped (reset of CLKDIV, OSER8, async set of the mcb_bus parser)
set_false_path -from [get_regs {u/ph_stop_s* u/ph_rst_s*}]
# clock start count in Gray code (clk_ref clock) — synchronizer in the PCLK domain (pg1 → pg2)
set_false_path -to [get_regs {u/out/pg1_*}]
# receive settings (as in scope9 build_std.sh): pattern, duty cycle, capture edge — stable during operation, changed by calibration
set_false_path -from [get_regs {u/rx/clk_rot_* u/rx/clk_duty_* u/rx/dat_edge_*}]
# F1.2-A: outputs to the processor (CSI) — time from the m3s clock → pin (including the clock network, as in the Gowin report):
# data PE_D and flags PE2/PE3 (register in the pin → IODELAY DAT_ODLY → buffer) and the PE0 clock (registers pa/pb → gate →
# IODELAY PCK_DLY → buffer). The processor requirement is the "PE0 fall − data" difference (receive window; gate —
# tools/f1/window_f12.py on the build's SDF); here — the envelopes within which the window with PCK_DLY in the middle is valid
# at 850…1000: slow corner — upper bound, fast corner — lower bound. Without them the pin paths are not in the report (F1.1
# analysis: the F1.1 s.tr has no paths to pe0).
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
set_option -user_code 0x0000F104
set_option -place_option $PL
set_option -route_option $RT${XOPT}
run all
T
echo "OSNOVA BUILD (0xF104, K1-G2). To the device only after the \"pins\" gate." > NOTE.txt
$G/bin/gw_sh r.tcl > log.txt 2>&1 || true
grep -E "^ERROR|ERROR  ?\(|icense" log.txt | head -8 | cut -c1-220 > err.txt || true
cat err.txt
[ -f impl/pnr/s.bin ] && sha256sum impl/pnr/s.bin impl/pnr/s.fs > DESIGN.sha256 && cat DESIGN.sha256
