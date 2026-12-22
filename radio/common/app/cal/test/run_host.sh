#!/bin/sh
# R4-d: PC check of the lane delay calibration — C (cal/skew_cal.c) against the R1-Z model (model/skew/skewcal.py).
#   sh common/app/cal/test/run_host.sh [--fast]   → test/out/run_host.txt, test/results_cal.json; exit 0 — gates PASS.
# PC only: sends nothing to the device. The model is only read.
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
PY=${PY:-python3}
mkdir -p "$HERE/build" "$HERE/out"
gcc -O2 -std=gnu11 -Wall -Wextra -Werror -shared -fPIC -o "$HERE/build/libskc.so" "$HERE/../skew_cal.c" "$HERE/abi.c"
"$PY" -I "$HERE/skc_test.py" "$@" 2>&1 | tee "$HERE/out/run_host.txt"
