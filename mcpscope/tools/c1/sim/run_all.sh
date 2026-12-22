#!/bin/sh
# All C1-A tests in one command (from the repository root or from anywhere):
#   sh mcpscope/tools/c1/sim/run_all.sh            → reference, model, loader, stock firmware (PC) + simulation (run_sim.sh)
#   sh mcpscope/tools/c1/sim/run_all.sh --no-sim   → without simulation (the old option name --no-rog is accepted too)
# Exit 0 — everything passed. Temporary files — in ~/dpos-data/scratch/mcpscope/C1/pytest-a (the --basetemp rule).
set -e
H=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$H/../../../.." && pwd)
PY="${PY:-python3}"
BT="${C1_BASETEMP:-${DPOS_DATA:-$HOME/dpos-data}/scratch/mcpscope/C1/pytest-a}"
cd "$ROOT"
"$PY" -m pytest mcpscope/tools/c1/ref mcpscope/tools/c1/sim -q -p no:cacheprovider --basetemp "$BT"
case ${1:-} in --no-sim|--no-rog) exit 0;; esac
sh "$H/run_sim.sh"
