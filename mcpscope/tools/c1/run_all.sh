#!/bin/sh
# All tests of stage C1 (C1-A, C1-B, C1-V, integration C1-S) and the earlier tests they rely on, in one command:
#   sh mcpscope/tools/c1/run_all.sh                     → all pytest groups (in parallel) + C1-A simulation (sim/run_sim.sh)
#   sh mcpscope/tools/c1/run_all.sh --no-sim            → without simulation
#   sh mcpscope/tools/c1/run_all.sh --groups c1,l4      → only the selected groups (simulation only if "sim" is selected
#                                                          or no groups are given); --list — show the group names
#   sh mcpscope/tools/c1/run_all.sh -j 2                → at most 2 groups at once (default min(number of cores, 4); -j 1 — sequential)
# A group is a name (c1, loader, check, tools, l1, l2, l3, l4, m0) or a path (mcpscope/tools/l4/tests); comma-separated, --groups
# may be given several times. Groups run as separate pytest processes: loader/tests and tools/*/tests have their own conftest.py with
# the same module name, and in one run they interfere (`from conftest import M`). Exit 0 — everything passed, 1 — any group failed
# (including a parallel one), unknown group → 2. For each group — the pytest summary line, full output — $C1_BASETEMP/gN.log
# (default ~/dpos-data/scratch/mcpscope/C1/pytest-int; pytest temporary files go there too, the --basetemp rule). Parallel cycles —
# each with its own C1_BASETEMP (otherwise logs and temporary files get mixed up).
# Full set (without --groups) — before merging into main; while debugging — only the affected groups.
H=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$H/../../.." && pwd)
PY="${PY:-python3}"
BT="${C1_BASETEMP:-${DPOS_DATA:-$HOME/dpos-data}/scratch/mcpscope/C1/pytest-int}"
NAMES="c1:mcpscope/tools/c1 loader:mcpscope/loader/tests check:mcpscope/loader/check tools:mcpscope/tools/tests l1:mcpscope/tools/l1/tests l2:mcpscope/tools/l2/tests l3:mcpscope/tools/l3/tests l4:mcpscope/tools/l4/tests m0:mcpscope/tools/m0/tests"
cd "$ROOT" || exit 2
SIM=1; SEL=""; JOBS=$(nproc 2>/dev/null || echo 2); [ "$JOBS" -gt 4 ] && JOBS=4
while [ $# -gt 0 ]; do
  case $1 in
    --no-sim) SIM=0;;
    --groups) shift; SEL="$SEL,$1";;
    --groups=*) SEL="$SEL,${1#--groups=}";;
    -j) shift; JOBS=$1;;
    -j*) JOBS=${1#-j};;
    --list) for n in $NAMES; do echo "${n%%:*}  ${n#*:}"; done; echo "sim  C1-A simulation (sim/run_sim.sh)"; exit 0;;
    *) echo "unknown argument: $1" >&2; exit 2;;
  esac
  shift
done
case $JOBS in ''|*[!0-9]*|0) echo "-j: a number ≥ 1 is required" >&2; exit 2;; esac
GROUPS_RUN=""
if [ -z "$SEL" ]; then
  for n in $NAMES; do GROUPS_RUN="$GROUPS_RUN ${n#*:}"; done
  MODE="full set"
else
  MODE="selected groups"; SIM=0
  [ -z "$(echo "$SEL" | tr -d ', ')" ] && { echo "--groups: empty group selection (see --list)" >&2; exit 2; }
  for s in $(echo "$SEL" | tr ',' ' '); do
    [ "$s" = sim ] && { SIM=1; continue; }
    p=""
    for n in $NAMES; do [ "${n%%:*}" = "$s" ] && p=${n#*:}; done
    [ -z "$p" ] && [ -d "${s%/}" ] && p=${s%/}
    [ -z "$p" ] && { echo "unknown group: $s (see --list)" >&2; exit 2; }
    GROUPS_RUN="$GROUPS_RUN $p"
  done
fi
mkdir -p "$BT"
echo "mode: $MODE; groups: $(echo $GROUPS_RUN | wc -w); at once: $JOBS; simulation: $([ $SIM = 1 ] && echo yes || echo no)"
i=0
for G in $GROUPS_RUN; do i=$((i + 1)); rm -f "$BT/g$i.log" "$BT/g$i.rc"; echo "$i $G"; done | \
  xargs -P "$JOBS" -L 1 sh -c '"$0" -m pytest "$3" -q -p no:cacheprovider --basetemp "$1/g$2" > "$1/g$2.log" 2>&1; echo $? > "$1/g$2.rc"' "$PY" "$BT" || true
rc=0
i=0
for G in $GROUPS_RUN; do
  i=$((i + 1))
  r=$(cat "$BT/g$i.rc" 2>/dev/null || echo 1)   # no exit-code file — the group did not run: failure
  printf '%-28s %s\n' "$G" "$(tail -1 "$BT/g$i.log")"
  [ "$r" = 0 ] || { rc=1; echo "   FAILURE of group $G (code $r), log $BT/g$i.log"; }
done
if [ $SIM = 1 ]; then
  echo "== C1-A simulation (sim/run_sim.sh)"
  sh "$H/sim/run_sim.sh" || rc=1
fi
echo "RESULT: $([ $rc -eq 0 ] && echo 'all groups passed' || echo 'THERE ARE FAILURES')$([ "$MODE" = "full set" ] || echo ' (selected groups, not the full set)')"
exit $rc
