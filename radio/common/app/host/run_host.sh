#!/bin/sh
# RADIO, R4: check of the app logic on the PC with the model of the RADIO FPGA design (host/fake.c) and Pluto recordings. PC only.
#   sh host/run_host.sh [output folder]   (default /tmp/radio-scratch/app)
# Build: app sources radio/, dsp/fm_glue.c, dsp/rf_spec.c, ui/ui.c, fm/*.c (scalar, FM_NEON=0) + host/*.c; gcc with
# ASan/UBSan; link to the PC — LINK_ENABLE=0 (empty functions; the module is checked by its own link/host/run_tests.sh). Scenarios main, batt, reset, stock, mut (mutants: the checks must fire) → register write logs regwrites_*.log, screens *.png, result run_*.txt.
set -e
HERE=$(cd "$(dirname "$0")/.." && pwd)
OUT=${1:-/tmp/radio-scratch/app}
REC=${REC:-recordings}
PY=${PY:-python3}
mkdir -p "$OUT" "$OUT/mutN1"
cd "$HERE"
# V1: clock chip model — ms5351_plan of the core (core/ms5351.c unchanged; write functions renamed, not needed on the PC)
gcc -std=gnu11 -O2 -w -fno-builtin -Icore -c core/ms5351.c -o "$OUT/ms5351_host.o" \
	-Dms5351_set_clk0=core_set_clk0 -Dms5351_clk0=core_clk0 -Dms5351_clk0_mhz=core_clk0_mhz -Dms5351_nacks=core_nacks \
	-Dms5351_clk0_failed=core_clk0_failed -Dms5351_set_clk1=core_set_clk1 -Dms5351_clk1=core_clk1 -Dms5351_clk1_mhz=core_clk1_mhz \
	-Dms5351_clk1_failed=core_clk1_failed
# R6: DAB chain (dab/pipe + dab/c + faad2) — without sanitizers, as host_dab/run.sh; the dabmode/ module and text/tii.c — in $APP
ROOT=$(cd "$HERE/../.." && pwd); DC=$ROOT/dab/c; DA=$ROOT/dab/aac; DP=$ROOT/dab/pipe; DB=$OUT/dab
mkdir -p "$DB"
AINC="-DHAVE_CONFIG_H -I$DA/port/include -I$DA/faad2/include -I$DA/faad2/libfaad -I$DA"
ACOM="-std=gnu11 -ffreestanding -nostdinc -fno-builtin -fno-tree-loop-distribute-patterns -ffunction-sections -fdata-sections -Wall -Wextra"
GI=$(gcc -print-file-name=include)
for s in "$DA"/faad2/libfaad/*.c; do
	b=$(basename "$s" .c)
	case "$b" in huffman) W=-Wno-unused-parameter;; ps_dec) W=-Wno-old-style-declaration;; sbr_hfadj) W=-Wno-missing-field-initializers;;
		sbr_syntax) W=-Wno-type-limits;; syntax) W=-Wno-implicit-fallthrough;; *) W=;; esac
	[ "$DB/f_$b.o" -nt "$s" ] || gcc -O2 -g $ACOM -isystem "$GI" $AINC -Werror $W -c "$s" -o "$DB/f_$b.o"
done
for s in aac_dab port/aac_arena port/aac_libc; do gcc -O2 -g $ACOM -isystem "$GI" $AINC -Werror -c "$DA/$s.c" -o "$DB/p_$(basename $s).o"; done
DCF="-O2 -g -std=gnu11 -D_GNU_SOURCE -Wall -Wextra -Werror -I$DC -I$DA -I$DP"
for s in dab_math dab_fft dab_tab dab_vit dab_rs dab_ofdm dab_fic dab_msc dab_pad dab_rx; do gcc $DCF -c "$DC/$s.c" -o "$DB/c_$s.o"; done
for s in dp_iq dp_aud dab_pipe; do gcc $DCF -c "$DP/$s.c" -o "$DB/d_$s.o"; done
DABO="$DB/*.o"
APP="dabmode/dabm.c dabmode/dabm_aud.c dabmode/dabm_ui.c dabmode/dabm_jpg.c text/tii.c radio/main.c radio/radio_batt.c radio/rf_ctl.c radio/rf_aud.c radio/rf_ui.c radio/rf_hw.c radio/rf_plan.c radio/rf_frm.c radio/rf_clock.c dsp/fm_glue.c text/text.c dsp/rf_spec.c dsp/fplan2.c cal/skew_cal.c link/link.c ui/ui.c fm/fm_math.c fm/fm_dsp.c fm/fm_rds.c fm/fm_front.c fm/fm_meas.c fm/fm_pll.c fm/fm_rdsdem.c fm/fm_audio.c fm/fm_rx.c"
gcc -std=gnu11 -O2 -g -Wall -Wextra -Werror -fno-builtin -Wno-builtin-declaration-mismatch -fsanitize=address,undefined \
	-Icore -Iradio -Idsp -Iui -Ifm -Ical -Ilink -Itext -Idabmode -I$DC -I$DP -I$DA -Ihost -DLINK_ENABLE=0 -DFMG_HOST_COST $APP host/host.c host/fake.c "$OUT/ms5351_host.o" $DABO -o "$OUT/radio_host" -lm \
	-Wl,--wrap=fmg_feed,--wrap=fmg_init,--wrap=fmg_status,--wrap=ui_sched_step,--wrap=link_take_touch,--wrap=link_guard,--wrap=fp2_best,--wrap=link_log
gcc -std=gnu11 -O2 -g -Wall -Wextra -Werror -fno-builtin -Wno-builtin-declaration-mismatch -fsanitize=address,undefined \
	-Icore -Iradio -Idsp -Iui -Ifm -Ical -Ilink -Itext -Idabmode -I$DC -I$DP -I$DA -Ihost -DLINK_ENABLE=0 -DFMG_HOST_COST $APP host/host.c host/fake.c "$OUT/ms5351_host.o" $DABO -DRF_HOST_MUT_N1 -o "$OUT/radio_host_mutN1" -lm \
	-Wl,--wrap=fmg_feed,--wrap=fmg_init,--wrap=fmg_status,--wrap=ui_sched_step,--wrap=link_take_touch,--wrap=link_guard,--wrap=fp2_best,--wrap=link_log
gcc -std=gnu11 -O2 -g -Wall -Wextra -Werror -fno-builtin -Wno-builtin-declaration-mismatch -fsanitize=address,undefined \
	-Icore -Iradio -Idsp -Iui -Ifm -Ical -Ilink -Itext -Idabmode -I$DC -I$DP -I$DA -Ihost -DLINK_ENABLE=0 -DFMG_HOST_COST $APP host/host.c host/fake.c "$OUT/ms5351_host.o" $DABO -DRF_HOST_MUT_CLKEQ -o "$OUT/radio_host_mutCLK" -lm \
	-Wl,--wrap=fmg_feed,--wrap=fmg_init,--wrap=fmg_status,--wrap=ui_sched_step,--wrap=link_take_touch,--wrap=link_guard,--wrap=fp2_best,--wrap=link_log
gcc -std=gnu11 -O2 -g -Wall -Wextra -Werror -fno-builtin -Wno-builtin-declaration-mismatch -fsanitize=address,undefined \
	-Icore -Iradio -Idsp -Iui -Ifm -Ical -Ilink -Itext -Idabmode -I$DC -I$DP -I$DA -Ihost -DLINK_ENABLE=0 -DFMG_HOST_COST $APP host/host.c host/fake.c "$OUT/ms5351_host.o" $DABO -DRF_HOST_MUT_NOPACE -o "$OUT/radio_host_mutPACE" -lm \
	-Wl,--wrap=fmg_feed,--wrap=fmg_init,--wrap=fmg_status,--wrap=ui_sched_step,--wrap=link_take_touch,--wrap=link_guard,--wrap=fp2_best,--wrap=link_log
rc=0
for s in main batt reset stock mut skew skewinv clkfail pcunmute pcmix rangestrong ddcretry ddcfail b2 dab retune rangelost f602 scanon zerojit zerosteep hum humbig v5b v5bglitch refppm offgrid dabref retune197 ref100 ref350 hops stepaway measlost; do
	echo "== scenario $s"
	"$OUT/radio_host" $s "$OUT" "$REC" > "$OUT/run_$s.txt" 2>&1 || rc=1
	tail -n 30 "$OUT/run_$s.txt"
done
# V1 items 1–2: mutant "as on the device" (comparison with the achieved fs) — the clock change protection must stop within ≤ 8 changes
echo "== mutant V1 (comparison with the achieved fs): the CLK0 change protection must stop"
mkdir -p "$OUT/mutCLK"
"$OUT/radio_host_mutCLK" clkstorm "$OUT/mutCLK" "$REC" > "$OUT/run_mutCLK_clkstorm.txt" 2>&1 || rc=1
grep -E "state|CLK0 changes|RESULT" "$OUT/run_mutCLK_clkstorm.txt" | head -4
# V2 item 1: mutant "without clock change pacing" must FAIL b2 (changes more often than 0.5 s)
echo "== mutant V2 (no CLK0 change pacing): b2 must fail"
mkdir -p "$OUT/mutPACE"
if "$OUT/radio_host_mutPACE" b2 "$OUT/mutPACE" "$REC" > "$OUT/run_mutPACE_b2.txt" 2>&1; then
	echo "FAIL: pacing mutant not caught"; rc=1
else
	grep -E "CLK0 changes|FAIL" "$OUT/run_mutPACE_b2.txt" | head -3; echo "pacing mutant caught (as it should be)"
fi
# P-4: mutant "before the fix" (a lost snapshot is evaluated as the previous one) must FAIL rangelost
gcc -std=gnu11 -O2 -g -Wall -Wextra -Werror -fno-builtin -Wno-builtin-declaration-mismatch -fsanitize=address,undefined \
	-Icore -Iradio -Idsp -Iui -Ifm -Ical -Ilink -Itext -Idabmode -I$DC -I$DP -I$DA -Ihost -DLINK_ENABLE=0 -DFMG_HOST_COST $APP host/host.c host/fake.c "$OUT/ms5351_host.o" $DABO -DRF_HOST_MUT_P4 -o "$OUT/radio_host_mutP4" -lm \
	-Wl,--wrap=fmg_feed,--wrap=fmg_init,--wrap=fmg_status,--wrap=ui_sched_step,--wrap=link_take_touch,--wrap=link_guard,--wrap=fp2_best,--wrap=link_log
echo "== mutant P-4 (lost snapshot — the previous one): rangelost must fail"
mkdir -p "$OUT/mutP4"
if "$OUT/radio_host_mutP4" rangelost "$OUT/mutP4" "$REC" > "$OUT/run_mutP4.txt" 2>&1; then
	echo "FAIL: mutant P-4 not caught"; rc=1
else
	grep -E "P-4" "$OUT/run_mutP4.txt" | head -2; echo "mutant P-4 caught (as it should be)"
fi
# V4: mutant "as in V3" (imprecise centring rejects the range) must FAIL zerojit
echo "== mutant V4 (imprecise centring → coarser): zerojit must fail"
mkdir -p "$OUT/mutZERO"
gcc -std=gnu11 -O2 -g -Wall -Wextra -Werror -fno-builtin -Wno-builtin-declaration-mismatch -fsanitize=address,undefined \
	-Icore -Iradio -Idsp -Iui -Ifm -Ical -Ilink -Itext -Idabmode -I$DC -I$DP -I$DA -Ihost -DLINK_ENABLE=0 -DFMG_HOST_COST $APP host/host.c host/fake.c "$OUT/ms5351_host.o" $DABO -DRF_HOST_MUT_ZERO -o "$OUT/radio_host_mutZERO" -lm \
	-Wl,--wrap=fmg_feed,--wrap=fmg_init,--wrap=fmg_status,--wrap=ui_sched_step,--wrap=link_take_touch,--wrap=link_guard,--wrap=fp2_best,--wrap=link_log
if "$OUT/radio_host_mutZERO" zerojit "$OUT/mutZERO" "$REC" > "$OUT/run_mutZERO.txt" 2>&1; then
	echo "FAIL: mutant V4 not caught"; rc=1
else
	grep -E "FAIL|zerojit" "$OUT/run_mutZERO.txt" | head -3; echo "mutant V4 caught (as it should be)"
fi
# R4n-1: mutant "one slope for all V/div" must FAIL zerosteep
echo "== mutant R4n-1 (common slope): zerosteep must fail"
mkdir -p "$OUT/mutSLOPE"
gcc -std=gnu11 -O2 -g -Wall -Wextra -Werror -fno-builtin -Wno-builtin-declaration-mismatch -fsanitize=address,undefined \
	-Icore -Iradio -Idsp -Iui -Ifm -Ical -Ilink -Itext -Idabmode -I$DC -I$DP -I$DA -Ihost -DLINK_ENABLE=0 -DFMG_HOST_COST $APP host/host.c host/fake.c "$OUT/ms5351_host.o" $DABO -DRF_HOST_MUT_SLOPE -o "$OUT/radio_host_mutSLOPE" -lm \
	-Wl,--wrap=fmg_feed,--wrap=fmg_init,--wrap=fmg_status,--wrap=ui_sched_step,--wrap=link_take_touch,--wrap=link_guard,--wrap=fp2_best,--wrap=link_log
if "$OUT/radio_host_mutSLOPE" zerosteep "$OUT/mutSLOPE" "$REC" > "$OUT/run_mutSLOPE.txt" 2>&1; then
	echo "FAIL: mutant R4n-1 not caught"; rc=1
else
	grep -E "FAIL|zerosteep" "$OUT/run_mutSLOPE.txt" | head -3; echo "mutant R4n-1 caught (as it should be)"
fi
# R4n-2: mutants "no return to the best PWM" and "no end by fork width" must FAIL zerojit (builds — in parallel)
for M in BEST WIDTH; do
	gcc -std=gnu11 -O2 -g -Wall -Wextra -Werror -fno-builtin -Wno-builtin-declaration-mismatch -fsanitize=address,undefined \
		-Icore -Iradio -Idsp -Iui -Ifm -Ical -Ilink -Itext -Idabmode -I$DC -I$DP -I$DA -Ihost -DLINK_ENABLE=0 -DFMG_HOST_COST $APP host/host.c host/fake.c "$OUT/ms5351_host.o" $DABO -DRF_HOST_MUT_$M -o "$OUT/radio_host_mut$M" -lm \
		-Wl,--wrap=fmg_feed,--wrap=fmg_init,--wrap=fmg_status,--wrap=ui_sched_step,--wrap=link_take_touch,--wrap=link_guard,--wrap=fp2_best,--wrap=link_log &
done
wait
for M in BEST WIDTH; do
	echo "== mutant R4n-2 $M: zerojit must fail"
	mkdir -p "$OUT/mut$M"
	if "$OUT/radio_host_mut$M" zerojit "$OUT/mut$M" "$REC" > "$OUT/run_mut$M.txt" 2>&1; then
		echo "FAIL: mutant R4n-2 $M not caught"; rc=1
	else
		grep -E "^FAIL" "$OUT/run_mut$M.txt" | head -2; echo "mutant R4n-2 $M caught (as it should be)"
	fi
done
# V4 analysis: mutant "as in V4" (one snapshot per step + FPGA design 0xF602: half of the snapshot samples are CH1) must FAIL hum and give
# the V4 log signature: "clips 3064", mean code ×16 ≈ 1034 and ≈ 3073
echo "== mutant V4 layout (old logic + FPGA design 0xF602): hum must fail with a log as in V4"
mkdir -p "$OUT/mutF602"
gcc -std=gnu11 -O2 -g -Wall -Wextra -Werror -fno-builtin -Wno-builtin-declaration-mismatch -fsanitize=address,undefined \
	-Icore -Iradio -Idsp -Iui -Ifm -Ical -Ilink -Itext -Idabmode -I$DC -I$DP -I$DA -Ihost -DLINK_ENABLE=0 -DFMG_HOST_COST $APP host/host.c host/fake.c "$OUT/ms5351_host.o" $DABO -DRF_HOST_MUT_F602 -o "$OUT/radio_host_mutF602" -lm \
	-Wl,--wrap=fmg_feed,--wrap=fmg_init,--wrap=fmg_status,--wrap=ui_sched_step,--wrap=link_take_touch,--wrap=link_guard,--wrap=fp2_best,--wrap=link_log
if "$OUT/radio_host_mutF602" hum "$OUT/mutF602" "$REC" > "$OUT/run_mutF602.txt" 2>&1; then
	echo "FAIL: mutant V4 layout not caught"; rc=1
elif ! grep -q "FAIL: interference — log as in V4" "$OUT/run_mutF602.txt"; then
	echo "FAIL: mutant V4 layout did not give a log as in V4 (3064 / 64 / 192)"; rc=1
else
	grep -E "V4 log signature|^FAIL" "$OUT/run_mutF602.txt" | head -5; echo "mutant V4 layout caught (as it should be)"
fi
# V5b analysis: mutant "as in V5b" (lane receive not set up + overload on any 0/255 and full peak) must FAIL v5b and give
# the device log: "clipping -> coarser" at 500 mV/div and coarser
echo "== mutant V5b (lane receive not set up, old criterion): v5b must fail with a log as in V5b"
mkdir -p "$OUT/mutV5B"
gcc -std=gnu11 -O2 -g -Wall -Wextra -Werror -fno-builtin -Wno-builtin-declaration-mismatch -fsanitize=address,undefined \
	-Icore -Iradio -Idsp -Iui -Ifm -Ical -Ilink -Itext -Idabmode -I$DC -I$DP -I$DA -Ihost -DLINK_ENABLE=0 -DFMG_HOST_COST $APP host/host.c host/fake.c "$OUT/ms5351_host.o" $DABO -DRF_HOST_MUT_V5B -o "$OUT/radio_host_mutV5B" -lm \
	-Wl,--wrap=fmg_feed,--wrap=fmg_init,--wrap=fmg_status,--wrap=ui_sched_step,--wrap=link_take_touch,--wrap=link_guard,--wrap=fp2_best,--wrap=link_log
if "$OUT/radio_host_mutV5B" v5b "$OUT/mutV5B" "$REC" > "$OUT/run_mutV5B.txt" 2>&1; then
	echo "FAIL: mutant V5b not caught"; rc=1
elif ! grep -q "FAIL: V5b — log as on the device" "$OUT/run_mutV5B.txt"; then
	echo "FAIL: mutant V5b did not give a log as in V5b"; rc=1
else
	grep -E "V5b: CH2|range chosen|^FAIL" "$OUT/run_mutV5B.txt" | head -6 | cut -c1-200; echo "mutant V5b caught (as it should be)"
fi
# V6: mutant "as in V6" (station frequency = channel of the largest ratio, no move to the grid, no reference correction) must
# FAIL refppm (reference +197 ppm not found) and offgrid (tuning stays on the neighbouring channel with a +100 kHz offset)
gcc -std=gnu11 -O2 -g -Wall -Wextra -Werror -fno-builtin -Wno-builtin-declaration-mismatch -fsanitize=address,undefined \
	-Icore -Iradio -Idsp -Iui -Ifm -Ical -Ilink -Itext -Idabmode -I$DC -I$DP -I$DA -Ihost -DLINK_ENABLE=0 -DFMG_HOST_COST $APP host/host.c host/fake.c "$OUT/ms5351_host.o" $DABO -DRF_HOST_MUT_GRID -o "$OUT/radio_host_mutGRID" -lm \
	-Wl,--wrap=fmg_feed,--wrap=fmg_init,--wrap=fmg_status,--wrap=ui_sched_step,--wrap=link_take_touch,--wrap=link_guard,--wrap=fp2_best,--wrap=link_log
mkdir -p "$OUT/mutGRID"
for S6 in refppm offgrid; do
	echo "== mutant V6 grid/reference: $S6 must fail"
	if "$OUT/radio_host_mutGRID" $S6 "$OUT/mutGRID" "$REC" > "$OUT/run_mutGRID_$S6.txt" 2>&1; then
		echo "FAIL: mutant V6 grid/reference not caught on $S6"; rc=1
	else
		grep -E "^  V6 |^FAIL" "$OUT/run_mutGRID_$S6.txt" | head -3 | cut -c1-200; echo "mutant V6 grid/reference caught on $S6 (as it should be)"
	fi
done
# R4-r-2 (review R4r-1, R4r-5): mutants — each must FAIL its own scenario:
#   REFFS   — as R4-r: the reference correction changes the FM receiver fs (full filter computation while the bus is with the processor) → retune197
#   NOHOLD  — no holding of observations until the DDC is reconfigured (the offset is counted twice) → ref100
#   NOLIM   — no ±250 ppm limit → ref350
#   NOHOPLIM — no "≤ 2 grid moves" limit → hops
for MS in REFFS:retune197 NOHOLD:ref100 NOLIM:ref350 NOHOPLIM:hops; do
	M=${MS%%:*}; SC=${MS#*:}
	gcc -std=gnu11 -O2 -g -Wall -Wextra -Werror -fno-builtin -Wno-builtin-declaration-mismatch -fsanitize=address,undefined \
		-Icore -Iradio -Idsp -Iui -Ifm -Ical -Ilink -Itext -Idabmode -I$DC -I$DP -I$DA -Ihost -DLINK_ENABLE=0 -DFMG_HOST_COST $APP host/host.c host/fake.c "$OUT/ms5351_host.o" $DABO -DRF_HOST_MUT_$M -o "$OUT/radio_host_mut$M" -lm \
		-Wl,--wrap=fmg_feed,--wrap=fmg_init,--wrap=fmg_status,--wrap=ui_sched_step,--wrap=link_take_touch,--wrap=link_guard,--wrap=fp2_best,--wrap=link_log &
done
wait
for MS in REFFS:retune197 NOHOLD:ref100 NOLIM:ref350 NOHOPLIM:hops; do
	M=${MS%%:*}; SC=${MS#*:}
	echo "== mutant R4-r-2 $M: $SC must fail"
	mkdir -p "$OUT/mut$M"
	if "$OUT/radio_host_mut$M" $SC "$OUT/mut$M" "$REC" > "$OUT/run_mut$M.txt" 2>&1; then
		echo "FAIL: mutant R4-r-2 $M not caught"; rc=1
	else
		grep -E "^FAIL|V8 |reference \+|grid moves" "$OUT/run_mut$M.txt" | head -3 | cut -c1-200; echo "mutant R4-r-2 $M caught (as it should be)"
	fi
done
# V6: mutant "search of the integer DAB frequency offset ±20 carriers" (as before V6) must FAIL dabref (reference +197 ppm: −37 kHz at 190 MHz)
echo "== mutant V6-DAB (offset search ±20 kHz): dabref must fail"
mkdir -p "$OUT/mutCFO"
gcc $DCF -DDAB_CFO_INT_MAX=20 -c "$DC/dab_ofdm.c" -o "$OUT/mutCFO/c_dab_ofdm.o"
DABM=$(ls $DB/*.o | grep -v c_dab_ofdm.o | tr '\n' ' ')
gcc -std=gnu11 -O2 -g -Wall -Wextra -Werror -fno-builtin -Wno-builtin-declaration-mismatch -fsanitize=address,undefined \
	-Icore -Iradio -Idsp -Iui -Ifm -Ical -Ilink -Itext -Idabmode -I$DC -I$DP -I$DA -Ihost -DLINK_ENABLE=0 -DFMG_HOST_COST $APP host/host.c host/fake.c "$OUT/ms5351_host.o" $DABM "$OUT/mutCFO/c_dab_ofdm.o" -o "$OUT/radio_host_mutCFO" -lm \
	-Wl,--wrap=fmg_feed,--wrap=fmg_init,--wrap=fmg_status,--wrap=ui_sched_step,--wrap=link_take_touch,--wrap=link_guard,--wrap=fp2_best,--wrap=link_log
if "$OUT/radio_host_mutCFO" dabref "$OUT/mutCFO" "$REC" > "$OUT/run_mutCFO.txt" 2>&1; then
	echo "FAIL: mutant V6-DAB not caught"; rc=1
else
	grep -E "V6 DAB|DAB scan|^LOG: dab scan|^FAIL" "$OUT/run_mutCFO.txt" | head -4 | cut -c1-200; echo "mutant V6-DAB caught (as it should be)"
fi
# review R4 N-1: mutant "before the fix" (one touch state machine, the origin is lost) must FAIL pcunmute (V1)
echo "== mutant N-1 (before the fix): pcunmute must fail"
if "$OUT/radio_host_mutN1" pcunmute "$OUT/mutN1" "$REC" > "$OUT/run_mutN1_pcunmute.txt" 2>&1; then
	echo "FAIL: mutant N-1 not caught"; rc=1
else
	grep -E "V1|RESULT" "$OUT/run_mutN1_pcunmute.txt" | head -3; echo "mutant N-1 caught (as it should be)"
fi
gcc -std=gnu11 -O2 -Wall -Wextra -Werror -fno-builtin -Wno-builtin-declaration-mismatch -Icore -Iradio -Idsp -Ifm \
	host/t_fplan2.c dsp/fplan2.c fm/fm_math.c -o "$OUT/t_fplan2" -lm
echo "== clock from RDS CT (rf_clock.c): unit check"
gcc -std=gnu11 -O2 -Wall -Wextra -Werror -fno-builtin -Wno-builtin-declaration-mismatch -Icore -Iradio host/t_clock.c radio/rf_clock.c -o "$OUT/t_clock"
"$OUT/t_clock" || rc=1
echo "== fplan2: C against the fplan2.py reference"
$PY -I "$HERE/host/t_fplan2.py" "$OUT/t_fplan2" "$OUT/fplan2_check.txt" || rc=1
$PY -I "$HERE/host/png.py" "$OUT"
echo "RESULT of all scenarios: $([ $rc = 0 ] && echo pass || echo 'ERRORS FOUND')"
exit $rc
