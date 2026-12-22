#!/bin/sh
# C1-A simulation bench on this machine: CPU model with the bus timings and the CSI model against scope9 at 850, 950, 1000 MSa/s.
#   sh mcpscope/tools/c1/sim/run_sim.sh            → exit 0 = "RESULT: PASS" at all three frequencies
# What it does: builds bus_vec.hex with the reference (gen_vectors.py) directly in the work folder ~/dpos-data/scratch/fpga/c1a-sim-<time>-<pid>/src,
# copies the scope9 sources there (patch/fpga/scope9 — read only) and the bench files, replaces the rPLL model period in the copy of models.v
# for the frequency (FCLK = sample rate / 2), builds with iverilog (oss-cad-suite), runs, removes the folder and checks that no
# vvp processes of this run are left. Everything runs on this machine.
set -e
H=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$H/../../../.." && pwd)
S9="$ROOT/patch/fpga/scope9"
OUT="${C1_SIM_OUT:-$H/../../../ref/c1/a/sim}"
mkdir -p "$OUT"
L=${DPOS_DATA:-$HOME/dpos-data}/scratch/fpga/c1a-sim-$(date +%s)-$$; S=$L/src   # S — folder for the bench build and runs
mkdir -p "$S/blk"
trap 'rm -rf "$L"' EXIT
python3 "$H/gen_vectors.py" "$S/bus_vec.hex"
grep -q 'always #(IDIV_SEL == 1 ? 2105 : 1053) f = ~f;' "$S9/models.v" || { echo "models.v: expected rPLL line not found"; exit 2; }
B="scope9.v s9_bus.v s9_svc.v s9_rx.v s9_corr.v s9_ana.v s9_stream.v s9_word.v s9_vf.v blk/trig_blk.v blk/trig_unit.v blk/trig_cmp.v blk/ring_blk.v blk/meas_blk.v blk/frm_csi.v blk/dec_g.v blk/rk_enc.v"
for f in $B models.v; do cp "$S9/$f" "$S/$f"; done
cp "$H/tb_c1.v" "$H/csi_s1.v" "$H/cpu_s1.vh" "$S/"
IV=${IV:-$HOME/opt/fpga/oss-cad-suite/bin}
rc=0
for RUN in 850 950 1000 950:C1_SHORT 950:C1_DFIRST; do
  F=${RUN%%:*}; DEF=""; NAME=$F; case $RUN in *:*) DEF="-D${RUN#*:}"; NAME="${F}_${RUN#*:}";; esac
  HALF=$((1000000 / F)); HALF2=$((2000000 / F))
  ( set +e; cd "$S" && mkdir -p f$NAME && sed "s/always #(IDIV_SEL == 1 ? 2105 : 1053) f = ~f;/always #(IDIV_SEL == 1 ? $HALF2 : $HALF) f = ~f;/" models.v > f$NAME/models_c1.v && cp bus_vec.hex f$NAME/ && cd f$NAME && \
    "$IV/iverilog" -g2012 $DEF -I .. -o out.vvp -s tb $(for f in $B; do printf '../%s ' $f; done) models_c1.v ../csi_s1.v ../tb_c1.v 2>&1 | grep -v -E 'sorry|warning|timescale' | head -20; \
    timeout 1800 "$IV/vvp" -n out.vvp | grep -v '^\[t = ' ) > "$OUT/sim_$NAME.log" 2>&1 || true
  cp "$S/f$NAME/csi_bytes.txt" "$L/csi_$NAME.txt" 2>/dev/null && \
    echo "CSI bytes: $(wc -l < "$L/csi_$NAME.txt"), sha256 $(sha256sum "$L/csi_$NAME.txt" | cut -c1-16)" >> "$OUT/sim_$NAME.log"
  echo "== $NAME"; grep -E 'SCLK|exchange|streaming|CONTENTION|RESULT' "$OUT/sim_$NAME.log" | sort | uniq -c | sort -rn | head -12
  if [ -n "$DEF" ]; then
    grep -q 'RESULT: ERRORS' "$OUT/sim_$NAME.log" && echo "negative check $NAME: the bench found errors — correct" || { echo "negative check $NAME: NO errors found"; rc=1; }
  else
    grep -q 'RESULT: PASS' "$OUT/sim_$NAME.log" || rc=1
  fi
done
# vvp processes of this run — by work folder (vvp runs via ld-linux: pgrep -a vvp does not see it)
n=0; for p in $(pgrep -f 'libexec/vvp'); do case $(readlink /proc/$p/cwd 2>/dev/null) in "$L"/*) n=$((n+1));; esac; done
[ $n = 0 ] && echo 'no vvp processes of this run' || { echo "vvp processes of this run: $n"; rc=1; }
rm -rf "$L"; [ -e "$L" ] && echo 'run folder left behind' || echo 'run folder removed'
exit $rc
