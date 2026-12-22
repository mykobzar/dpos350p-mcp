#!/bin/sh
# RADIO, R6: check of DAB+ mode on the PC (PC only; nothing is sent to the device).
#   sh host_dab/run.sh [output folder]   (default /tmp/radio-scratch/dab_app)
# Build (gcc): dabmode/*.c, radio/rf_aud.c (the REAL FM audio path, read only), ui/ui.c, dsp/fplan2.c + fm/fm_math.c,
# DAB chain dab/pipe + dab/c + faad2 (dab/aac, as dab/pipe/mk.sh host), model host_dab/fake_dab.c, scenario host_dab/host_dab.c.
# Our files, rf_aud.c, ui.c — with ASan/UBSan. Screens *.rgb565 → PNG (host/png.py).
set -e
HERE=$(cd "$(dirname "$0")/.." && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
DC=$ROOT/dab/c; DA=$ROOT/dab/aac; DP=$ROOT/dab/pipe
OUT=${1:-/tmp/radio-scratch/dab_app}
REC=${REC:-recordings/dab_7B_190640.cs16}
PY=${PY:-python3}
B=$OUT/build
mkdir -p "$OUT" "$B"
# --- DAB chain (no sanitizers: as dab/pipe/mk.sh host) ---
AINC="-DHAVE_CONFIG_H -I$DA/port/include -I$DA/faad2/include -I$DA/faad2/libfaad -I$DA"
ACOM="-std=gnu11 -ffreestanding -nostdinc -fno-builtin -fno-tree-loop-distribute-patterns -ffunction-sections -fdata-sections -Wall -Wextra"
GI=$(gcc -print-file-name=include)
if [ ! -f "$B/.faad_ok" ]; then
	for s in "$DA"/faad2/libfaad/*.c; do
		b=$(basename "$s" .c)
		case "$b" in huffman) W=-Wno-unused-parameter;; ps_dec) W=-Wno-old-style-declaration;; sbr_hfadj) W=-Wno-missing-field-initializers;;
			sbr_syntax) W=-Wno-type-limits;; syntax) W=-Wno-implicit-fallthrough;; *) W=;; esac
		gcc -O2 -g $ACOM -isystem "$GI" $AINC -Werror $W -c "$s" -o "$B/f_$b.o"
	done
	for s in aac_dab port/aac_arena port/aac_libc; do gcc -O2 -g $ACOM -isystem "$GI" $AINC -Werror -c "$DA/$s.c" -o "$B/p_$(basename $s).o"; done
	touch "$B/.faad_ok"
fi
CF="-O2 -g -std=gnu11 -D_GNU_SOURCE -Wall -Wextra -Werror -I$DC -I$DA -I$DP"
for s in dab_math dab_fft dab_tab dab_vit dab_rs dab_ofdm dab_fic dab_msc dab_pad dab_rx; do gcc $CF -c "$DC/$s.c" -o "$B/c_$s.o"; done
for s in dp_iq dp_aud dab_pipe; do gcc $CF -c "$DP/$s.c" -o "$B/d_$s.o"; done
# --- app: module, rf_aud, ui, fplan2 (ASan/UBSan) ---
SAN="-fsanitize=address,undefined -fno-sanitize-recover=undefined"
AF="-std=gnu11 -O1 -g -Wall -Wextra -Werror -fno-builtin -Wno-builtin-declaration-mismatch $SAN -I$HERE/dabmode -I$HERE/core -I$HERE/radio -I$HERE/dsp -I$HERE/ui -I$HERE/fm -I$HERE/text -I$DC -I$DP -I$DA"
for s in text/text text/tii dabmode/dabm dabmode/dabm_aud dabmode/dabm_ui radio/rf_aud ui/ui dsp/fplan2 fm/fm_math host_dab/host_dab; do
	gcc $AF -c "$HERE/$s.c" -o "$B/a_$(basename $s).o"
done
gcc -std=gnu11 -O2 -g -Wall -Wextra -Werror $SAN -I$HERE/dabmode -c "$HERE/dabmode/dabm_jpg.c" -o "$B/a_dabm_jpg.o"
gcc -std=gnu11 -O2 -g -Wall -Wextra -Werror $SAN -c "$HERE/host_dab/fake_dab.c" -o "$B/a_fake_dab.o"
gcc $SAN -o "$B/host_dab" "$B"/a_*.o "$B"/c_*.o "$B"/d_*.o "$B"/f_*.o "$B"/p_*.o -lm \
	-Wl,--wrap=dab_pipe_work,--wrap=dab_pipe_frame,--wrap=dp_rs_init,--wrap=fp2_rise_db10,--wrap=dabm_jpg_step,--wrap=dab_pipe_status,--wrap=ui_sched_step,--wrap=fp2_best
rc=0
echo "== scenario A: fs from the fplan2 plan"
ASAN_OPTIONS=detect_leaks=0 "$B/host_dab" "$OUT" "$REC" > "$OUT/run_dab.txt" 2>&1 || rc=1
grep -vE "^      [0-9A-F]{8} " "$OUT/run_dab.txt" | grep -E "ok:|FAIL|RESULT|scan:|fs:|audio:|RADIO frames|A7|dabm_step calls|MEAS:|DLS|DL\+|slide"
echo "== scenario B: service fs 846.5 MS/s (R2 12; window 832–850)"
mkdir -p "$OUT/fs846"
ASAN_OPTIONS=detect_leaks=0 "$B/host_dab" "$OUT/fs846" "$REC" 846500000 > "$OUT/fs846/run_dab.txt" 2>&1 || rc=1
grep -E "FAIL|RESULT|fs:|audio:|A7|dabm_step calls|MEAS:" "$OUT/fs846/run_dab.txt"
$PY -I "$HERE/host/png.py" "$OUT" > /dev/null
$PY -I "$HERE/host/png.py" "$OUT/fs846" > /dev/null
ls "$OUT"/*.png "$OUT"/fs846/*.png
echo "RESULT of all scenarios: $([ $rc = 0 ] && echo PASS || echo 'ERRORS FOUND')"
exit $rc
