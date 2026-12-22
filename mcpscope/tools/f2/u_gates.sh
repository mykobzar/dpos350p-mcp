#!/bin/bash
# F2-U: FPGA design gates of one variant (the same RTL as mcpscope/fpga/fast; build number and placement are its own) — as for 0xF2EA.
#   bash mcpscope/tools/f2/u_gates.sh <variant name> <UC 4 hex> <build_f2.sh build folder>
# Move-B (2026-12-09): the build runs on this machine (previously on a separate build machine, files were fetched by scp); repeated gate builds go to
# ~/dpos-data/scratch/fpga/mcpscope-f2u.
# Writes mcpscope/ref/f2/u/<name>/: 0000<UC>.bin, build/ (build files, s.tr.gz, power), pincheck, window/, ssram/, gate_pins_author.json.
# Rebuild ×2 from git archive and the C1TEST package — separately (u_pack.sh).
set -e
V=$1; UC=$2; D=$(cd "$3" && pwd)
ROOT=$(cd "$(dirname "$0")/../../.." && pwd); cd "$ROOT"
O=mcpscope/ref/f2/u/$V; B=$O/build; mkdir -p $B/impl/pnr
for f in DESIGN.sha256 SOURCES.sha256 r.tcl t.sdc NOTE.txt loc.cst loc_o4.cst pins_loc.cst scope_eq176.cst fast.v; do cp "$D/$f" $B/; done
for f in cmd.do device.cfg s.rpt.txt s.bin s.tr s.power.html; do cp "$D/impl/pnr/$f" $B/impl/pnr/; done
grep -q "USERCODE(16'h$UC)" $B/fast.v && grep -q "user_code 0x0000$UC" $B/r.tcl || { echo "build number is not $UC"; exit 2; }
(cd $B && sha256sum -c --quiet <(grep s.bin DESIGN.sha256)) || { echo "s.bin does not match DESIGN.sha256"; exit 2; }
mv $B/impl/pnr/s.bin $O/0000$UC.bin
gzip -f $B/impl/pnr/s.tr; mv $B/impl/pnr/s.tr.gz $B/; gzip -f $B/impl/pnr/s.power.html; mv $B/impl/pnr/s.power.html.gz $B/
# the number in the source — from mcpscope/fpga/fast/fast.v (previously F2EA stood here — the source number of F2-U; from 0xF2EE on the check against it would fail)
UC0=$(grep -oE "\.USERCODE\(16'h[0-9A-F]{4}\)" mcpscope/fpga/fast/fast.v | grep -oE "[0-9A-F]{4}\)" | tr -d ')')
[ -n "$UC0" ] || { echo "build number not found in mcpscope/fpga/fast/fast.v"; exit 2; }
diff <(sed "s/16'h$UC/16'h$UC0/" $B/fast.v) mcpscope/fpga/fast/fast.v > /dev/null || { echo "fast.v differs not only in the build number"; exit 2; }
PY=${PY:-python3}
rc=0
$PY -m mcpscope.tools.c1.pins.pincheck build $B --design $O/0000$UC.bin --json $O/pincheck.json > $O/pincheck.txt || rc=1
tail -3 $O/pincheck.txt
python3 mcpscope/tools/f2/f2h_paths.py $B/s.tr.gz --m3s > $O/f2h_m3s.txt || true
python3 mcpscope/tools/f2/f2h_paths.py $B/s.tr.gz > $O/f2h_pclk.txt || true
python3 mcpscope/tools/f2/f2h_paths.py $B/s.tr.gz --fast > $O/f2h_fast.txt || true   # F2-U2: FAST gate by distance
python3 mcpscope/tools/f2/path_route.py $B/s.tr.gz --n 25 --json $O/paths.json > $O/paths.txt
WG_BUILD=mcpscope/fpga/fast/build_f2.sh WG_RBASE=mcpscope-f2u sh mcpscope/tools/f1/window_gate.sh $D $O/window > $O/window_run.txt 2>&1 || rc=1
tail -2 $O/window_run.txt
BUILD_SH=mcpscope/fpga/fast/build_f2.sh SS_RBASE=mcpscope-f2u sh mcpscope/tools/f1/ssram_scan.sh $D $O/ssram > $O/ssram_run.txt 2>&1 || rc=1
tail -2 $O/ssram_run.txt
echo "GATES $V ($UC): code $rc"
exit $rc
