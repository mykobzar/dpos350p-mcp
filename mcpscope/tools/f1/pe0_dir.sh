#!/bin/sh
# F1.2-A, item 1: direction of the PE0 delay step and the 0x0120 limits against the line per UG289 (tb_pe0_dir.v) — iverilog on this machine.
#   sh mcpscope/tools/f1/pe0_dir.sh [output]     → 0: the current mcb_rx gives "RESULT: OK", mcb_rx of F1.1 (git 69a0df7) gives "RESULT: ERRORS"
# PCK_DLY — from mcpscope/fpga/mcb_rx.v. Working folder — under PD_RDIR (a path or a name under ~/dpos-data/scratch/fpga; by default this
# folder itself), temporary, deleted. Move-B (2026-12-09): previously on ROG over ssh.
set -e
H=$(cd "$(dirname "$0")" && pwd); ROOT=$(cd "$H/../../.." && pwd)
OUT=${1:-/dev/stdout}
case ${PD_RDIR:-} in /*) RB=$PD_RDIR ;; *) RB=${DPOS_DATA:-$HOME/dpos-data}/scratch/fpga${PD_RDIR:+/$PD_RDIR} ;; esac
L=$RB/f12a-dir-$(date +%s)-$$; mkdir -p "$L"; trap 'rm -rf "$L"' EXIT
cp "$ROOT/mcpscope/fpga/mcb_rx.v" "$H/tb_pe0_dir.v" "$H/models_f1.v" "$L/"
git -C "$ROOT" show 69a0df7:mcpscope/fpga/mcb_rx.v > "$L/mcb_rx_f11.v"
P=$(sed -n "s/.*parameter \[6:0\]  PCK_DLY = 7'd\([0-9]*\).*/\1/p" "$ROOT/mcpscope/fpga/mcb_rx.v")
( set +e; cd "$L" && IV=${IV:-$HOME/opt/fpga/oss-cad-suite/bin}; for v in new f11; do f=mcb_rx.v; [ $v = f11 ] && f=mcb_rx_f11.v; \
  "$IV/iverilog" -g2012 -DPCK=$P -o t_$v.vvp -s tb_pe0_dir models_f1.v $f tb_pe0_dir.v 2>&1 | grep -v -i 'sorry\|timescale'; \
  echo "== $v ($f, PCK_DLY $P)"; "$IV/vvp" -n t_$v.vvp | grep -v finish; done ) > "$L/out.txt"
cat "$L/out.txt" > "$OUT"
n=$(sed -n '/== new/,/== f11/p' "$L/out.txt" | grep -c 'RESULT: OK' || true)
o=$(sed -n '/== f11/,$p' "$L/out.txt" | grep -c 'RESULT: ERRORS' || true)
[ "$n" = 1 ] && [ "$o" = 1 ]
