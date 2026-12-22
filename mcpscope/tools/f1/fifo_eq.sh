#!/bin/sh
# F1.1 (No. 207): tb_fifo_eq.v (iverilog oss-cad-suite, on this machine) — the new mcb_fifo against the previous one (commit $OLD, default abd0e68,
# before F1.1). Runs: seeds 1…8 × write density 32/96/160 of 256. Exit 0 — "RESULT: OK" everywhere (24 of 24).
set -e
# F1.2-A: PLUS — extra plus-arguments of the bench (+CKSH: the PE0 clock of the new module half a cycle earlier, OLD=69a0df7)
H=$(cd "$(dirname "$0")" && pwd); ROOT=$(cd "$H/../../.." && pwd); OLD=${OLD:-abd0e68}
# F1.4-A: FE_RDIR — working folder: a path or a name under ~/dpos-data/scratch/fpga (default mcpscope-f11); the bench is built right
# in it, in fifo_eq_<pid> (Move-B 2026-12-09: previously on ROG over ssh)
RB=${FE_RDIR:-mcpscope-f11}; case $RB in /*) ;; *) RB=${DPOS_DATA:-$HOME/dpos-data}/scratch/fpga/$RB ;; esac
L=$RB/fifo_eq_$$; rm -rf "$L"; mkdir -p "$L"; trap 'rm -rf "$L"' EXIT
git -C "$ROOT" show $OLD:mcpscope/fpga/mcb_out.v | sed -n '/^module mcb_fifo/,/^endmodule/p' | sed 's/^module mcb_fifo /module mcb_fifo_old /' > "$L/fifo_old.v"
sed -n '/^module mcb_fifo/,/^endmodule/p' "$ROOT/mcpscope/fpga/mcb_out.v" > "$L/fifo_new.v"
# K1-A (No. 311): the mcb_fifo ports have changed (copies of the write onq/weq/dinq, copies of the flags) — this bench does not build with them and
# is replaced by the out_eq.sh bench (the whole mcb_out with FIFO against the previous one cycle by cycle). Kept for builds before K1-A (OLD/commit).
# MUT=1: the step flag is ignored (always the "rp stays" stage) — the bench must catch it
[ -n "$MUT" ] && sed -i 's/d0r <= stp ? rb_q : ra_q;/d0r <= ra_q; \/\* MUTANT \*\//' "$L/fifo_new.v" && grep -q MUTANT "$L/fifo_new.v"
cp "$H/tb_fifo_eq.v" "$L/"
IV=${IV:-$HOME/opt/fpga/oss-cad-suite/bin}
( set +e; cd "$L" && "$IV/iverilog" -g2012 -o t.vvp tb_fifo_eq.v fifo_new.v fifo_old.v && for s in 1 2 3 4 5 6 7 8; do for w in 32 96 160; do echo $s $w; done; done | xargs -P 8 -L 1 sh -c "'$IV/vvp' -n t.vvp +SEED=\$0 +WP=\$1 $PLUS > r_\$0_\$1.txt 2>&1"; for f in r_*.txt; do echo "$f: $(grep -E 'rclk|compared|RESULT' $f | tr '\n' ' ')"; done; grep -h DIFFERENCE r_*.txt | head -12 ) | tee "$L/out.txt"
N=$(grep -c "RESULT: OK" "$L/out.txt"); echo "OK runs: $N of 24"; if [ -n "$MUT" ]; then [ "$N" = 0 ]; else [ "$N" = 24 ]; fi
