#!/bin/bash
# fnirsi-fm R3-b: sweep of RADIO build placements (like the FAST sweep P-6 Z2: place/route/map, LOC) and the timing margin of each
# (base timing_f1.py — read only). Output: <dir>/sweep.txt — one line per build: name, worst margin, number of paths < 5 %, CLS.
#   [GOAL=area] [PRUNE=1] bash sweep.sh <dir> "<combinations: P:R:M:LOC[:BUILD_DATE] ...>" [parallel, up to 8]
set -e
H=$(cd "$(dirname "$0")/.." && pwd)
O=$1; LIST=$2; J=${3:-6}
PY=${PY:-python3}
TF=$(cd "$(dirname "$0")/../../../.." && pwd)/mcpscope/tools/f1/timing_f1.py
mkdir -p "$O/src"
mkdir -p "$O/src/base" "$O/src/rad"; cp "$H/radio.v" "$H/build_radio.sh" "$O/src/"; cp "$H"/base/* "$O/src/base/"; cp "$H"/rad/*.v "$H"/rad/*.vh "$O/src/rad/"    # source snapshot: edits during the sweep do not affect it
one() {
    IFS=: read p r m l bd <<< "$1"; n=p${p}r${r}m${m}$([ "$l" = 1 ] && echo L)${bd:+d$bd}
    ( [ "$l" = 1 ] && export LOC=1; [ "$m" != 0 ] && export MAP=$m; [ -n "$bd" ] && export BD=$bd; bash "$O/src/build_radio.sh" "$O/src" "$O/$n" $p $r > "$O/$n.out" 2>&1 ) || true
    if [ -f "$O/$n/impl/pnr/s.bin" ]; then
        t=$(PYTHONDONTWRITEBYTECODE=1 $PY -B $TF "$O/$n" --min 5 2>&1 | grep -E "^worst over all|paths below" | head -1)
        cls=$(grep -E "^\s+CLS" "$O/$n/impl/pnr/s.rpt.txt" | head -1 | tr -s ' ')
        echo "$n | $t | $cls" >> "$O/sweep.txt"
        # PRUNE=1: the build directory is kept only if the worst margin ≥ −1 % (log $n.out and the sweep.txt line are always kept)
        w=$(echo "$t" | grep -oE -- '-?[0-9]+\.[0-9]+%' | head -1 | tr -d '%')
        [ -n "$PRUNE" ] && awk -v w="$w" 'BEGIN{exit !(w < -1.0)}' && rm -rf "$O/$n"
    else echo "$n | no build: $(head -c 200 "$O/$n.out" | tr '\n' ' ')" >> "$O/sweep.txt"; [ -n "$PRUNE" ] && rm -rf "$O/$n"; fi
}
export -f one; export H O PY TF
printf '%s\n' $LIST | xargs -P "$J" -I{} bash -c 'one {}'
sort "$O/sweep.txt"
