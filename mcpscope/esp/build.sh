#!/bin/bash
# Build: ./build.sh [c5|c5p|s3]. C5 — ESP-IDF 5.5 (5.4 only has a preview), S3 — any installed one.
# c5p — experimental C5 variant with Wi-Fi/lwIP buffers in PSRAM (sdkconfig.defaults.c5psram, version 0.10.0).
set -e
cd "$(dirname "$0")"
BOARD=${1:-c5}
DEFS=()
case "$BOARD" in
  c5) T=esp32c5; IDF=${IDF_DIR:-$HOME/esp/esp-idf-v5.5} ;;
  c5p) T=esp32c5; IDF=${IDF_DIR:-$HOME/esp/esp-idf-v5.5}
       DEFS=(-D "SDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.defaults.esp32c5;sdkconfig.defaults.c5psram") ;;
  s3) T=esp32s3; IDF=${IDF_DIR:-$HOME/esp/esp-idf} ;;
  *) echo "board: c5, c5p or s3"; exit 2 ;;
esac
# T-042 (SEC-T-042 F3): idf.py does not regenerate an existing sdkconfig.$BOARD (in .gitignore) — new values from sdkconfig.defaults*
# do not get into it, and the build silently comes out with the old ones (so the TCP window would have stayed 65534). Check: every CONFIG_…=… from the
# defaults files of this board must be set the same way in sdkconfig.$BOARD; otherwise — refusal with a message. No file — idf.py creates it from the defaults.
SDK="sdkconfig.$BOARD"
case "$BOARD" in
  c5) DEFF=(sdkconfig.defaults sdkconfig.defaults.esp32c5) ;;
  c5p) DEFF=(sdkconfig.defaults sdkconfig.defaults.esp32c5 sdkconfig.defaults.c5psram) ;;
  s3) DEFF=(sdkconfig.defaults sdkconfig.defaults.esp32s3) ;;
esac
if [ -f "$SDK" ]; then
  BAD=$(awk 'FNR==NR { if ($0 ~ /^CONFIG_[A-Z0-9_]+=/) { k=substr($0,1,index($0,"=")-1); want[k]=substr($0,index($0,"=")+1) } next }
             /^CONFIG_[A-Z0-9_]+=/ { k=substr($0,1,index($0,"=")-1); have[k]=substr($0,index($0,"=")+1) }
             /^# CONFIG_[A-Z0-9_]+ is not set/ { split($0, a, " "); have[a[2]]="n" }
             END { for (k in want) { h=(k in have) ? have[k] : "missing"; if (h != want[k] && !(want[k]=="n" && h=="n"))
                     print "  " k " = " h " (in defaults: " want[k] ")" } }' <(cat "${DEFF[@]}") "$SDK")
  if [ -n "$BAD" ]; then
    echo "REFUSED: $SDK differs from ${DEFF[*]}:" >&2
    echo "$BAD" >&2
    echo "Delete $SDK (idf.py will create it from the defaults) and run the build again." >&2
    exit 3
  fi
fi
. "$IDF/export.sh" >/dev/null 2>&1
idf.py ${IDF_FLAGS:-} -B "build_$BOARD" -D SDKCONFIG="sdkconfig.$BOARD" -D IDF_TARGET="$T" "${DEFS[@]}" build
