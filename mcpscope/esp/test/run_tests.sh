#!/bin/sh
# Model tests of the ESP module firmware on the PC (the real main/*_logic.c sources with IDF stubbed). Run: mcpscope/esp/test/run_tests.sh
# M0-B: test_upd.c is built twice — with the Wi-Fi exception enabled (development build) and disabled (final build).
set -e
cd "$(dirname "$0")"
OUT=${TMPDIR:-/tmp}/dposesp_tests.$$
mkdir -p "$OUT"
trap 'rm -rf "$OUT"' EXIT
CC=${CC:-gcc}
FLAGS="-std=gnu11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -I../main"
$CC $FLAGS -o "$OUT/fan" test_fan_logic.c ../main/fan_logic.c && "$OUT/fan"
$CC $FLAGS -o "$OUT/key" test_key_logic.c ../main/key_logic.c && "$OUT/key"   # M1-A: hold key (ESP module spec, hold-key rules)
# M1-B: network logic (S1–S8) — the real net_logic.c
$CC $FLAGS -o "$OUT/net" test_net_logic.c ../main/net_logic.c && "$OUT/net"
# T8: start-up state, password rules, power cuts after every NVS write, migration from 0.15.0 — the real auth_logic.c
$CC $FLAGS -o "$OUT/auth" test_auth_logic.c ../main/auth_logic.c ../main/cfg_logic.c && "$OUT/auth"
# First setup: list of networks, pacing of the search, stay-awake window, Host/Origin check — the real setup_logic.c
$CC $FLAGS -o "$OUT/setup" test_setup_logic.c ../main/setup_logic.c ../main/auth_logic.c && "$OUT/setup"
for W in 1 0; do
  $CC $FLAGS -DUPD_WIFI_APPLY=$W -o "$OUT/upd$W" test_upd.c ../main/upd_logic.c ../main/cfg_logic.c ../main/auth_logic.c
  "$OUT/upd$W" > "$OUT/upd$W.log" || { cat "$OUT/upd$W.log"; exit 1; }
  grep -E "FAIL|^OK|^UPD" "$OUT/upd$W.log"
done
