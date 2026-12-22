#!/bin/sh
# F2-R3: tb_fifo_cdc.v (iverilog on this machine) — the largest delay of the path "cell -> stage 1" (D) and "wg -> wg1" (DWG) at which the output
# of mcb_fifo (FRM != 0) is still correct, per rclk phase. sh cdc_sim.sh "D1 D2 …" "DWG1 …" [FILE mcb_out.v]
# The delay is put into a copy of the module: stage 1 reads memd[j] (memd[j] <= #D mem[j]), wg1 takes wgd (wgd <= #DWG wg).
# MUT=<g>:<a|b>:<bits> — a "late path" inside an m3s cycle: the 8:1 select of stage 1 rs[g] takes the given bits of address a or b
# of the previous cycle (the path "address -> ga/gb" did not make it within the cycle); MUT=<g>:<a|b>c — address counter rs[g]: bits 1, 2 on a step are computed
# from bit 0 of the previous cycle (the path "bit 0 -> counter bits 1, 2" did not make it). SEQ=1 — write bytes = byte number (cell = byte mod 32; k = shift).
# F2-T4 (review of F2-T3): OLD=<commit> — the reference "o" is mcb_fifo of that commit (without the primitive modules mcb_*, e.g. abe531f4 = 0xF2EA),
# not the same module: this catches logic errors of the new module, not only delays. LG="LINE:PAUSE …" — writing in lines (default
# 6136:40); 6145:2500, 6146:2500, 6148:2500 — a read line (6144 bytes) ends when the FIFO holds 1…4 bytes and writing has stopped: in the line
# pause (il = 0) with ne = 1 (this catches a stage 1 step without il — mutant 6 of out_eq.sh, which tb_out_eq.v does not catch).
# MUTSED='<sed expression>' — a mutant of copy "n" (a check of the bench itself).
# Work folder — ~/dpos-data/scratch/fpga/mcpscope-f2r/cdc_<pid>: the bench is built right in it and removed at the end
# (Move-B 2026-12-09: previously on a separate build machine over ssh).
set -e
H=$(cd "$(dirname "$0")" && pwd); ROOT=$(cd "$H/../../.." && pwd)
DS=${1:-"0 2000 4000"}; DW=${2:-"0"}; SRC=${3:-$ROOT/mcpscope/fpga/mcb_out.v}
L=${DPOS_DATA:-$HOME/dpos-data}/scratch/fpga/mcpscope-f2r/cdc_$$; rm -rf "$L"; mkdir -p "$L"; trap 'rm -rf "$L"' EXIT
if [ -n "$OLD" ]; then
  git -C "$ROOT" show "$OLD:mcpscope/fpga/mcb_out.v" | sed -n '/^module mcb_fifo/,/^endmodule/p' > "$L/fifo.v"
  ! grep -q 'mcb_nd\|mcb_ild\|mcb_ct3' "$L/fifo.v" || { echo "the OLD reference has the primitive modules mcb_* — a commit without them is needed"; exit 2; }
else
  sed -n '/^module mcb_fifo/,/^endmodule/p' "$SRC" > "$L/fifo.v"
fi
sed -n '/^module mcb_fifo/,/^endmodule/p' "$SRC" > "$L/new.v"      # copy "n" — always from SRC
LG=${LG:-6136:40}
# F2-T: primitive modules of mcb_out (mcb_nd, mcb_ild, mcb_ct3) and LUT4/MUX2_LUT5 models — in a separate file, shared by both instances
{ sed -n '/^module mcb_nd/,/^endmodule/p; /^module mcb_ild/,/^endmodule/p; /^module mcb_ct3/,/^endmodule/p; /^module mcb_lh/,/^endmodule/p' "$SRC"
  sed -n '/^module LUT4/,/^endmodule/p; /^module MUX2_LUT5/p; /^module MUX2_LUT6/p' "$H/../f1/models_f1.v"; } > "$L/prims.v"
for d in $DS; do for w in $DW; do
  sed -e 's/^module mcb_fifo /module mcb_fifo_cdc /' \
      -e "s/^    reg \[5:0\] wp = 0, wg = 0, .*/&\n    reg [7:0] memd [0:31]; integer dj; initial for (dj = 0; dj < 32; dj = dj + 1) memd[dj] = 0;\n    genvar dg; generate for (dg = 0; dg < 32; dg = dg + 1) begin : dl wire [7:0] mw = mem[dg]; always @(mw) memd[dg] <= #($d) mw; end endgenerate\n    reg [5:0] wgd = 0; always @(wg) wgd <= #($w) wg;/" \
      -e 's/\([{ ]\)mem\[8\*G/\1memd[8*G/g' \
      -e 's/wg1 <= wg;/wg1 <= wgd;/' "$L/new.v" > "$L/cdc_${d}_$w.v"
  [ -n "$MUT" ] && python3 - "$L/cdc_${d}_$w.v" "$MUT" <<'PY'
import re, sys
f, m = sys.argv[1], sys.argv[2].split(':'); g, w = int(m[0]), m[1]
s = open(f).read()
o = '        reg [3:0] ga = 0, gb = 0;\n'
assert s.count(o) == 1
if w.endswith('c'):
    w = w[0]; st = {'a': ('if (~on2c) a <= 3\'d0; else if (sa) a <= a + 1\'b1;'), 'b': ('if (~on2d) b <= 3\'d1; else if (sb) b <= b + 1\'b1;')}[w]
    s = s.replace(o, o + '        reg [2:0] co = 0; always @(posedge rclk) co <= %s;\n' % w)
    nx = {'a': ("else if (FRM != 0) a <= anx;", 'iAw[G] & nAw[G]'), 'b': ("else if (FRM != 0) b <= bnx;", 'iBw[G] & nBw[G]')}[w]
    if s.count(nx[0]) == 1:                                   # F2-T: the counter is mcb_ct3 (next value without CE)
        s = s.replace(nx[0], "else if (FRM != 0) %s <= gg == %d ? {%s[2] ^ (%s & %s[1] & co[0]), %s[1] ^ (%s & co[0]), %snx[0]} : %snx;"
                      % (w, g, w, nx[1], w, w, nx[1], w, w))
    else:
        assert s.count(st) == 1
        s = s.replace(st, st[:-1].replace('%s + 1\'b1' % w, 'gg == %d ? {%s[2] ^ (%s[1] & co[0]), %s[1] ^ co[0], ~%s[0]} : %s + 1\'b1' % (g, w, w, w, w, w)) + ';')
    open(f, 'w').write(s)
    sys.exit(0)
bits = [int(x) for x in m[2].split(',')]
sel = ', '.join(('(gg == %d ? %so[%d] : %s[%d])' if k in bits else '%s[%d]%s') % ((g, w, k, w, k) if k in bits else (w, k, ''))
                for k in (2, 1, 0))
s = s.replace(o, o + '        reg [2:0] ao = 0, bo = 0; always @(posedge rclk) begin ao <= a; bo <= b; end\n'
              '        wire [2:0] %sm = {%s};\n' % (w, sel))
if '%sx = nb < 2 ? %s : %s2w' % (w, w, w) in s:              # F2-R3: copies of address a2/b2 (bits 2, 3) — late path in both
    s = s.replace('%sx = nb < 2 ? %s : %s2w' % (w, w, w), '%sx = %sm' % (w, w))
else:
    s = re.sub(r'(assign m%s\[nb\] = [^;]*;)' % w, lambda x: re.sub(r'(?<![\w.])%s\[' % w, '%sm[' % w, x.group(1)), s, flags=re.S)
open(f, 'w').write(s)
PY
  [ "$(grep -c 'memd\[8\*G' "$L/cdc_${d}_$w.v")" = 2 ] && ! grep -q '[{ ]mem\[8\*G' "$L/cdc_${d}_$w.v" || { echo "stage 1 delay not inserted"; exit 2; }
  grep -q 'memd\[8\*G + 0\]' "$L/cdc_${d}_$w.v" && grep -q 'wg1 <= wgd' "$L/cdc_${d}_$w.v" || { echo "delay not inserted"; exit 2; }
  if [ -n "$MUTSED" ]; then
    cp "$L/cdc_${d}_$w.v" "$L/m.v"; sed -i "$MUTSED" "$L/cdc_${d}_$w.v"
    ! cmp -s "$L/m.v" "$L/cdc_${d}_$w.v" || { echo "mutant MUTSED not inserted"; exit 2; }; rm "$L/m.v"
  fi
done; done
cp "$H/tb_fifo_cdc.v" "$L/"
IV=${IV:-$HOME/opt/fpga/oss-cad-suite/bin}
( set +e; cd "$L" && for d in $DS; do for w in $DW; do "$IV/iverilog" -g2012 -o t_${d}_$w.vvp tb_fifo_cdc.v fifo.v prims.v cdc_${d}_$w.v || exit 3; done; done
  for d in $DS; do for w in $DW; do for lg in $LG; do for p in 0 500 1000 1500 2000 2500 3000 3500 4000 4500 5000 5500; do echo $d $w $p $lg; done; done; done; done |
  xargs -P 14 -L 1 sh -c "l=\${3%%:*}; g=\${3##*:}; '$IV/vvp' -n t_\$0_\$1.vvp +PH=\$2 +SEQ=${SEQ:-0} +LINE=\$l +GAP=\$g | grep -a PH | sed \"s/^/D \$0 DWG \$1 LG \$3 /\"" | sort -n -k2 -k4 -k6 -k8 )
