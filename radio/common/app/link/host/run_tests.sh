#!/bin/sh
# R4-zh: PC link checks (no device, no network to the device). Builds link.c + core/proto.c (unchanged copy of the core)
# with the fake ESP three times (LINK_TOUCH_GUARD 0, 1, 2) and runs them; then builds the "device on the PC" (sim) and runs the radio_pc.py checks
# against it on 127.0.0.1.
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
APP=$(cd "$HERE/../.." && pwd)
OUT=${OUT:-${TMPDIR:-/tmp}/radio_link_host}
mkdir -p "$OUT"
CF="-O1 -g -std=gnu11 -Wall -Wextra -Werror -DLINK_HOST -fsanitize=address,undefined -fno-sanitize-recover=all
    -I$APP/core -I$APP/link -I$HERE"
REN="-Dmemcpy=hmemcpy -Dmemset=hmemset -Dmemcmp=hmemcmp -Dstrlen=hstrlen"   # link.c: core hw.h functions, not libc
for g in 0 1 2; do
	gcc $CF $REN -DLINK_TOUCH_GUARD=$g -c "$APP/link/link.c" -o "$OUT/link_g$g.o"
	gcc $CF -DLINK_TOUCH_GUARD=$g -o "$OUT/test_link_g$g" "$HERE/test_link.c" "$HERE/pc.c" "$HERE/fake_esp.c" \
		"$OUT/link_g$g.o" "$APP/core/proto.c"
	"$OUT/test_link_g$g"
done
# V2 "before the fix": no pause after a frame (LINK_HOST_NO_PACING) — share of requests without a signature while the module is busy (for comparison)
gcc $CF $REN -DLINK_HOST_NO_PACING -c "$APP/link/link.c" -o "$OUT/link_nopace.o"
gcc $CF -DLINK_HOST_NO_PACING -o "$OUT/test_link_nopace" "$HERE/test_link.c" "$HERE/pc.c" "$HERE/fake_esp.c" "$OUT/link_nopace.o" "$APP/core/proto.c"
echo "-- before the fix (no pause):"; "$OUT/test_link_nopace" | grep "busy ESP" || true
gcc $CF -o "$OUT/link_sim" "$HERE/sim_main.c" "$HERE/fake_esp.c" "$OUT/link_g0.o" "$APP/core/proto.c"
python3 "$APP/../tools/radio_pc/test_radio_pc.py" --sim "$OUT/link_sim"
