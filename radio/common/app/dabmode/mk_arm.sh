#!/bin/sh
# RADIO, R6: cross-build of the DAB+ mode for Cortex-A7 — flags from common/app/mk.sh (app CFLAGS + DSPFLAGS, as for dsp/*.c:
# -O3 -mfpu=neon-vfpv4 -mfloat-abi=softfp), -Werror. The dab/pipe + dab/c + faad2 path — with the dab/pipe/mk.sh arm flags.
# Objects go only into dabmode/build/arm/ (sources outside the folder are read only). Sends nothing to the device.
#   sh dabmode/mk_arm.sh -> sizes, external symbols of the module (what the app provides), "no hardware access" check, stack
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
APP=$(cd "$HERE/.." && pwd)
ROOT=$(cd "$APP/../.." && pwd)
DC=$ROOT/dab/c; DA=$ROOT/dab/aac; DP=$ROOT/dab/pipe
TC=${TC:-$HOME/opt/arm-gnu-toolchain-14.2.rel1-x86_64-arm-none-eabi/bin/arm-none-eabi-}
O=$HERE/build/arm
rm -rf "$O"; mkdir -p "$O/m" "$O/p"
CFLAGS="-marm -mcpu=cortex-a7 -mfloat-abi=soft -O2 -std=gnu11 -ffreestanding -fno-builtin -fno-tree-loop-distribute-patterns -nostdlib -ffunction-sections -fdata-sections -fno-unwind-tables -fno-asynchronous-unwind-tables -fno-stack-protector -Wall -Wextra -Werror -I$APP/core -I$APP/radio -I$APP/dsp -I$APP/ui -I$APP/fm -I$APP/cal -I$APP/link -I$APP/text"
DSPFLAGS="-O3 -mfpu=neon-vfpv4 -mfloat-abi=softfp"
for s in dabm dabm_aud dabm_ui dabm_jpg; do
	${TC}gcc $CFLAGS $DSPFLAGS -fstack-usage -I"$HERE" -I"$DC" -I"$DP" -I"$DA" -c "$HERE/$s.c" -o "$O/m/$s.o"
done
# signal path (as dab/pipe/mk.sh arm)
A7="-marm -mcpu=cortex-a7 -mfpu=neon-vfpv4 -mfloat-abi=softfp -fno-unwind-tables -fno-asynchronous-unwind-tables -fno-stack-protector"
CA="$A7 -O2 -Werror -ffreestanding -std=gnu11 -Wall -Wextra -ffunction-sections -fdata-sections -fno-tree-loop-distribute-patterns"
AINC="-DHAVE_CONFIG_H -I$DA/port/include -I$DA/faad2/include -I$DA/faad2/libfaad -I$DA"
ACOM="-std=gnu11 -ffreestanding -nostdinc -fno-builtin -fno-tree-loop-distribute-patterns -ffunction-sections -fdata-sections -Wall -Wextra"
GI=$(${TC}gcc -print-file-name=include)
for s in "$DA"/faad2/libfaad/*.c; do
	b=$(basename "$s" .c)
	case "$b" in huffman) W=-Wno-unused-parameter;; ps_dec) W=-Wno-old-style-declaration;; sbr_hfadj) W=-Wno-missing-field-initializers;;
		sbr_syntax) W=-Wno-type-limits;; syntax) W=-Wno-implicit-fallthrough;; *) W=;; esac
	${TC}gcc $A7 -O2 $ACOM -isystem "$GI" $AINC -Werror $W -c "$s" -o "$O/p/f_$b.o"
done
for s in aac_dab port/aac_arena port/aac_libc; do ${TC}gcc $A7 -O2 $ACOM -isystem "$GI" $AINC -Werror -c "$DA/$s.c" -o "$O/p/p_$(basename $s).o"; done
for s in dab_math dab_fft dab_tab dab_vit dab_rs dab_ofdm dab_fic dab_msc dab_pad dab_rx dab_vit_neon; do ${TC}gcc $CA -I"$DC" -c "$DC/$s.c" -o "$O/p/c_$s.o"; done
for s in dp_iq dp_aud dab_pipe; do ${TC}gcc $CA -I"$DC" -I"$DA" -I"$DP" -c "$DP/$s.c" -o "$O/p/d_$s.o"; done
mkdir -p "$O/t"
for s in text tii; do ${TC}gcc $CFLAGS -c "$APP/text/$s.c" -o "$O/t/$s.o"; done   # common/app/text (R4-z), ordinary flags
${TC}ld -r -o "$O/dabmode.o" "$O"/m/*.o
${TC}ld -r -o "$O/dab_all.o" "$O"/m/*.o "$O"/p/*.o "$O"/t/*.o
echo "== A7: sizes (.text/.data/.bss, bytes)"
${TC}size -t "$O"/m/*.o | sed 's|'"$O"'/m/||'
echo "text/ (text.o, tii.o):"; ${TC}size -t "$O"/t/*.o | tail -1
echo "signal path (dab/pipe + dab/c + faad2):"; ${TC}size -t "$O"/p/*.o | tail -1
echo "all together (dab_all.o):"; ${TC}size "$O/dab_all.o"
echo "== external symbols of the dabmode module (excluding the path): what the app provides"
${TC}nm -u "$O/dabmode.o" | awk '{print $2}' | grep -vE '^(dab_|dp_)' | tr '\n' ' '; echo
echo "== external symbols of the whole mode (dab_all.o)"
${TC}nm -u "$O/dab_all.o" | awk '{print $2}' | tr '\n' ' '; echo
echo "== check: the module does not touch hardware (no FPGA registers, ports or clocks) — only rfd_* and rf_aud_*"
BAD=$(${TC}nm -u "$O/dab_all.o" | awk '{print $2}' | grep -E '^(rf_w|rf_r|rf_wfast|fpga_|ms5351_|csi_|writel|readl|rf_tune|rf_scan|rf_stream|gpio|pio)' || true)
if [ -n "$BAD" ]; then echo "HARDWARE ACCESS FOUND: $BAD"; exit 1; else echo "none: external hardware calls — 0"; fi
# direct A7 peripheral addresses (0x01C0_0000…0x01FF_FFFF, 0x0300_0000…) in the module constants
${TC}objdump -d "$O/dabmode.o" | grep -ciE 'ldr.*0x01c|0x01c2|0x0300[0-9a-f]{4}' | sed 's/^/literals with peripheral addresses in the module code: /'
echo "== stack: largest function frames of the module"
cat "$O"/m/*.su | sort -t'	' -k2 -n -r | head -5
echo "== VFP/NEON in the module (v* instructions): $(${TC}objdump -d "$O/dabmode.o" | grep -cE '	v[a-z]')"
