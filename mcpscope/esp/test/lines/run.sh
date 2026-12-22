#!/bin/bash
# M0-A: test of the ESP module's lines to the device, on the PC, running the real firmware code (per the ESP module spec).
# ./run.sh [--main DIR] [-v] [scenario]   — default sources are ../../main (the same that go into ./build.sh c5).
# --main — other sources with the same layout (for example 0.13.11 from git: git archive 41a1556 dpos350p/esp/fw/main).
# The real main/secrets.h is not copied into the test: the test passwords are in test/lines/secrets.h.
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
MAIN="$HERE/../../main"
ARGS=()
while [ $# -gt 0 ]; do
  case "$1" in
    --main) MAIN="$2"; shift 2 ;;
    *) ARGS+=("$1"); shift ;;
  esac
done
IDF=${IDF_DIR:-$HOME/esp/esp-idf-v5.5}
CJSON="$IDF/components/json/cJSON"
[ -f "$CJSON/cJSON.c" ] || { echo "missing $CJSON/cJSON.c (ESP-IDF 5.5.6)"; exit 2; }
W=$(mktemp -d "${TMPDIR:-/tmp}/m0a_lines.XXXXXX")
trap 'rm -rf "$W"' EXIT
mkdir -p "$W/main"
for f in "$MAIN"/*.c "$MAIN"/*.h; do
  [ "$(basename "$f")" = secrets.h ] && continue
  cp "$f" "$W/main/"
done
gcc ${TEST_CFLAGS:-} -std=gnu11 -O1 -g -w -fno-strict-aliasing -I "$HERE/fake" -I "$W/main" -I "$HERE" -I "$CJSON" \
    "$HERE/test_lines.c" "$CJSON/cJSON.c" $(ls "$W/main"/upd_logic.c "$W/main"/cfg_logic.c 2>/dev/null) -o "$W/test_lines" -Wl,-z,now -no-pie
[ -n "$KEEP_BIN" ] && cp "$W/test_lines" "$KEEP_BIN"
"$W/test_lines" "${ARGS[@]}"
