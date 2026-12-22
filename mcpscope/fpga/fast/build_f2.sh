#!/bin/bash
# F2-A: build of the FAST design (kind 2, USERCODE 0xF2EE since F2-T4 (0xF2ED — F2-T, 0xF2EC — the first F2-T build); 0xF2EA — F2-R3; earlier 0xF2E9 (F2-R2), 0xF2E8 (F2-R), 0xF2E6 (F2-N2), 0xF2E5, 0xF2A1, 0xF2D1, 0xF2E1, 0xF2E2, 0xF2E3) — build_f1.sh with no change to order and parameters; added sources
# P-5 Z1 (0xF2F9): lane 6 — ODDRC as in osnova.v (OSER4, h2 and loc_o4.cst removed); numbers from D12_UC get pin file scope_eq176_d12.cst
# (P-6 Z2, 0xF2FA: numbers from D24_UC get scope_eq176_d24.cst, 24 mA)
# (12 mA on the eight ADC clocks is allowed, 2026-12-12; 16 mA is not).
# of the specific part fast/*.v (top level — fast/fast.v instead of osnova.v). Source folder: mcpscope/fpga/*.v, mcpscope/fpga/fast/*.v
# (in one folder) and scope_eq176.cst — a copy of patch/fpga/scope/scope_eq176.cst.
#   build_f2.sh <source folder> <build folder> [place] [route]
# Below — the text of build_f1.sh:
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
FILES="mcb_base.v mcb_bus.v mcb_osc.v mcb_svc.v mcb_rx.v mcb_word.v mcb_out.v mcb_gen.v s9_ana.v trig_cmpp.v fst_trig.v fst_ring.v fst_frm.v frm_pclk.v fst_part.v fast.v"
rm -rf "$O"; mkdir -p "$O"; cd "$O"
for f in $FILES scope_eq176.cst; do cp "$SRC/$f" .; done
# F2-U: the build number (USERCODE) comes from fast.v in the build folder (mcb_base parameter USERCODE), and it also goes to -user_code.
# UC=XXXX (4 hex digits) — variants of the same design with a different number (slack improvement, F2-U): only this parameter is replaced
# in the copy of fast.v, the source is not changed. Without UC — the number from fast.v as is (0xF2EA: r.tcl and s.bin the same as
# before). Repeated gate builds (window_gate.sh, ssram_scan.sh) take fast.v from the build folder — the same number.
if [ -n "$UC" ]; then
    echo "$UC" | grep -qE '^[0-9A-F]{4}$' || { echo "UC must be 4 uppercase hex digits"; exit 7; }
    sed -i "s/\.USERCODE(16'h[0-9A-F]\{4\})/.USERCODE(16'h$UC)/" fast.v
fi
UCV=$(grep -oE "\.USERCODE\(16'h[0-9A-F]{4}\)" fast.v | grep -oE "[0-9A-F]{4}\)" | tr -d ')')
[ "$(grep -cE "\.USERCODE\(16'h[0-9A-F]{4}\)" fast.v)" = 1 ] && [ -n "$UCV" ] && { [ -z "$UC" ] || [ "$UCV" = "$UC" ]; } \
    || { echo "USERCODE in fast.v not found or not unique"; exit 7; }
echo "$CST_SHA  scope_eq176.cst" | sha256sum -c --quiet || { echo "wrong pin file"; exit 3; }
# P-5 Z1: numbers from D12_UC get pin file patch/fpga/scope/scope_eq176_d12.cst: the stored file where " DRIVE=12" is added to the
# eight IO_PORT adc_clk[0…7] lines (nothing else; checksum CST_D12_SHA = tools/c1/pins/pinlist.py CST_D12_SHA256). Both the checksum
# and the fact that it is derived from scope_eq176.cst by this substitution are verified. Other numbers get scope_eq176.cst (8 mA).
# The pin gate accepts 12 mA only for D12_UC.
# P-6 Z2 (2026-12-12): likewise numbers from D24_UC get scope_eq176_d24.cst (" DRIVE=24" on the same
# eight lines, checksum CST_D24_SHA = pinlist.py CST_D24_SHA256); the pin gate accepts 24 mA only for D24_UC. A number may be in
# at most one list.
D12_UC="F2F9"
CST_D12_SHA=1762a62920ec58863c724f8ee59e6a794c63a8f558251881b28323fe9c824497
D24_UC="F2FA"
CST_D24_SHA=2c6d5024125fb5a73c8616941d20b4d5700ccce74b581796cbfd2df8278a00f1
inl() { case " $1 " in *" $UCV "*) true;; *) false;; esac; }
CSTB=scope_eq176.cst; MA=8
if inl "$D12_UC" && inl "$D24_UC"; then echo "number $UCV is in both D12_UC and D24_UC"; exit 3; fi
if inl "$D12_UC"; then MA=12; DSHA=$CST_D12_SHA; elif inl "$D24_UC"; then MA=24; DSHA=$CST_D24_SHA; fi
if [ $MA != 8 ]; then
    CSTB=scope_eq176_d$MA.cst
    cp "$SRC/$CSTB" .
    echo "$DSHA  $CSTB" | sha256sum -c --quiet || { echo "wrong $MA mA pin file"; exit 3; }
    sed -E "s/^(IO_PORT \"adc_clk\[[0-7]\]\" IO_TYPE=LVCMOS33);\$/\1 DRIVE=$MA;/" scope_eq176.cst | cmp -s - $CSTB \
        || { echo "$MA mA pin file is not scope_eq176.cst + DRIVE=$MA on adc_clk[0…7]"; exit 3; }
fi
sha256sum $FILES scope_eq176.cst $([ $CSTB = scope_eq176.cst ] || echo $CSTB) > SOURCES.sha256
# F2-E (No. 345): FAST lane clocks are the same as OSNOVA's (osnova.v from the same source folder): otherwise lane sampling and the
# 0x0108… order are wrong. osnova.v stays in the build folder (it is not built: it is not in r.tcl) — repeated builds
# (ssram_scan.sh) check against it as well.
cp "$SRC/osnova.v" . && sha256sum osnova.v >> SOURCES.sha256
# P-5 Z1 (was F2-N: lane 6 — OSER4): clocks of all eight lanes as in osnova.v: patterns and delays (lane n — byte / 7 bits number n
# from the low end in {…}; lane 6 — 2nd from the left: 0x78, 46), lane 6 — ODDRC (CLK_ODDR = 0x40, CLK_O4 = 0 — explicit in fast.v),
# ODDR_A as in osnova.v.
lanes() { grep -oE "\.$2\(\{[^}]*\}\)" "$1" | grep -oE "[0-9]+'[dh][0-9A-Fa-f]+" | tr '\n' ' '; }
o4() { grep -oE "\.(CLK_ODDR|CLK_O4|ODDR_A)\([^)]*\)" "$1" | sort | tr '\n' ' '; }
[ "$(lanes osnova.v CLK_PAT | wc -w)" = 8 ] && [ "$(lanes osnova.v CLK_DLY | wc -w)" = 8 ] \
    && [ "$(lanes osnova.v CLK_PAT)" = "$(lanes fast.v CLK_PAT)" ] && [ "$(lanes osnova.v CLK_DLY)" = "$(lanes fast.v CLK_DLY)" ] \
    && [ "$(lanes fast.v CLK_PAT | cut -d' ' -f2)" = "8'h78" ] && [ "$(lanes fast.v CLK_DLY | cut -d' ' -f2)" = "7'd46" ] \
    && [ "$(o4 fast.v)" = ".CLK_O4(8'h00) .CLK_ODDR(8'h40) .ODDR_A(1) " ] && [ "$(o4 osnova.v)" = ".CLK_ODDR(8'h40) .ODDR_A(1) " ] \
    || { echo "lane clocks in fast.v ≠ osnova.v or lane 6 is not ODDR (CLK_ODDR 0x40, CLK_O4 0, 0x78, 46)"; lanes osnova.v CLK_PAT; lanes fast.v CLK_PAT; o4 fast.v; o4 osnova.v; exit 6; }
# K1-V: LOC=1 — placement of the PE0 clock cells (INS_LOC, mcpscope/fpga/loc.cst in the source folder). The pin file is not
# changed: Gowin takes one .cst, so the build concatenates pins_loc.cst = scope_eq176.cst + loc.cst (byte for byte, checked below);
# loc.cst holds only INS_LOC lines for cells pa/pb/ck/v1 (the pin gate checks them too, tools/c1/pins/build.py).
# P-5 Z1: loc_o4.cst (placement of the OSER4 half-select cells of lane 6, F2-N) is not used — ODDR has no such cells. The build's
# pin file is $CSTB (8, 12 or 24 mA), followed by loc.cst.
CSTF=$CSTB
if [ -n "$LOC" ]; then
    cp "$SRC/loc.cst" .
    if grep -vqE '^INS_LOC "u/out/ff/(pa_s0|pb_s0|ck_Z_s|v1_s0)" R[0-9]+C[0-9]+\[[0-3]\]\[[AB]\];$' loc.cst; then echo "loc.cst contains more than INS_LOC lines for the PE0 clock cells"; exit 5; fi
    cat $CSTB loc.cst > pins_loc.cst
    cmp -n $(stat -c%s $CSTB) $CSTB pins_loc.cst || exit 4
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
# F2-E (No. 345): the mcb_word lane order (ordr) is derived from the same settings (0x0101/0x0102, one SCLK cycle after the write), an 8:1
# select at the r1 input; after a write of 0x0101/0x0102 the samples are unreliable anyway (calibration, output stopped). The data path raw → r1 (PCLK clock) stays checked.
set_false_path -from [get_regs {u/word/ordr_*}] -to [get_regs {u/word/r1_*}]
# F2-Z (decision for 0xF2E2): data path raw → r1 (PCLK clock, 8:1 select) — slack of at least 20 % of the 8 ns period at the worst
# corner: requirement 6.4 ns instead of 8 (tightening; check — tools/f2/f2h_paths.py: real slack = 8 − delay)
set_max_delay -from [get_regs {u/rx/raw_*}] -to [get_regs {u/word/r1_*}] 6.4
# F2-T4: output start (u/out/srg.*: look-ahead registers and the start copies themselves) and FIFO input stage B (u/out/sb_*) — PCLK
# clock, the FAST gate (tools/f2/f2h_paths.py --fast) requires slack up to 1.277 ns (B(d) + 5 %) — requirement 6.7 ns instead of 8
# (tightening, like raw → r1): without it Gowin placed sa_f far from sb_d (0.8…1.1 ns, builds t4n/t4o p0, p1).
set_max_delay -to [get_regs {u/out/srg.* u/out/sb_*}] 6.7
# F2-R3 (defect of 0xF2E9 on the device: at 1000 the bytes of output FIFO cells 16…19, bits 4…7, came from the previous FIFO round;
# a stage 1 rs[5] slice, paths rs[5].b_0 → rs[5].b (address counter) and → rs[5].gb with slack 0.713/0.694 ns of 6 — 11…12 %; the
# tools/f2/cdc_sim.sh MUT=5:bc testbench gives the same trace): FIFO read (m3s clock, mcb_fifo) — requirement 4.8 ns instead of 6
# (tightening, target — 20 % period slack, like the FIFO input on the PCLK clock, F2-Z) for all "m3s register → m3s register" read
# and output paths. The mcb_fifo m3s registers — all except mem/oh/wp/wg (PCLK clock) and pa/pb (half cycle: fall ↔ rise paths
# stay per clock, 3 ns). Gate — tools/f2/f2h_paths.py --m3s: real slack ≥ 0.9 ns (15 %); 20 % was not reached in build 0xF2EA.
# F2-T: 0xF2EC (ref/f2/t2) had 4.65 ns (a sweep of 86 builds, the best 0.892 ns). Since 0xF2ED (output FIFO read — copies and
# explicit LUT4/MUX2_LUT5 primitives at each register, path xd.n → xd.x one LUT level; mcb_out.v) — 4.8 ns again;
# the f2h_paths --m3s gate is the same (≥ 0.9).
# F2-T4: copy registers pq.* (step rg2…rg4, enable d0r) and q14c.* ("lo = 14") are also FIFO read (m3s clock); without them in the
# lists the paths pq → rg2/rg3 and q14c → hc/vgc held only to 6 ns (FAST gate for builds t4n p0, t4m p3).
set_max_delay -from [get_regs {u/out/ff/a* u/out/ff/c* u/out/ff/d* u/out/ff/f* u/out/ff/h* u/out/ff/i* u/out/ff/l* u/out/ff/n* u/out/ff/on* u/out/ff/r* u/out/ff/s* u/out/ff/v* u/out/ff/x* u/out/ff/wg1* u/out/ff/pq.* u/out/ff/q14c.*}] -to [get_regs {u/out/ff/a* u/out/ff/c* u/out/ff/d* u/out/ff/f* u/out/ff/h* u/out/ff/i* u/out/ff/l* u/out/ff/n* u/out/ff/on* u/out/ff/r* u/out/ff/s* u/out/ff/v* u/out/ff/x* u/out/ff/wg1* u/out/ff/pq.* u/out/ff/q14c.* u/out/pq_* u/out/hq_* u/out/vq_*}] 4.8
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
set_option -user_code 0x0000$UCV
set_option -place_option $PL
set_option -route_option $RT${XOPT}
run all
T
echo "F2 FAST BUILD (0x$UCV, lane 6 — ODDR, pin file $CSTB$([ $CSTB = scope_eq176.cst ] || echo ": $MA mA on the ADC clocks")). Does not go to the device without a decision; to the device only after the \"pins\" gate." > NOTE.txt
$G/bin/gw_sh r.tcl > log.txt 2>&1 || true
grep -E "^ERROR|ERROR  ?\(|icense" log.txt | head -8 | cut -c1-220 > err.txt || true
cat err.txt
[ -f impl/pnr/s.bin ] && sha256sum impl/pnr/s.bin impl/pnr/s.fs > DESIGN.sha256 && cat DESIGN.sha256
