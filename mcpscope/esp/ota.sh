#!/bin/sh
# Update over Wi-Fi: ./ota.sh [c5|s3] [address]. Uploads, waits for the module to come back, compares the version, confirms.
# Without the confirmation the module returns to the previous firmware by itself in 5 minutes.
#   The admin password of the module is taken from the environment DPOS_WIFI_PASS (as the other PC tools do). It is
#   never read from a file, never printed and never put on a command line: curl gets it through its standard input.
#   OTA_BIN=/abs/path/dposesp.bin OTA_VER=0.13.1 ./ota.sh c5 ADDRESS — a ready image (a release) instead of build_c5/
#   and of the version in CMakeLists.txt: the working copy is not touched.
set -e
case "${OTA_BIN:-}" in ""|/*) ;; *) OTA_BIN="$PWD/$OTA_BIN";; esac
cd "$(dirname "$0")"
BOARD=${1:-c5}
HOST=${2:-dpos-esp.local}
BIN=${OTA_BIN:-"build_$BOARD/dposesp.bin"}
[ -f "$BIN" ] || { echo "no $BIN: run ./build.sh $BOARD first"; exit 2; }
[ -n "${DPOS_WIFI_PASS:-}" ] || { echo "no module password: set the environment DPOS_WIFI_PASS"; exit 2; }
# The version comes from the image itself (esp_app_desc_t: magic 0xABCD5432 at offset 32, version string at offset 48), not from
# the working copy of CMakeLists.txt: it may be raised before the image is built (r1, 2026-11-08). OTA_VER, if set, must match.
IMGVER=$(python3 -c "import struct,sys; b=open(sys.argv[1],'rb').read(80); print(b[48:80].split(b'\0')[0].decode() if struct.unpack_from('<I',b,32)[0]==0xABCD5432 else '')" "$BIN")
if [ -n "${OTA_VER:-}" ] && [ -n "$IMGVER" ] && [ "$OTA_VER" != "$IMGVER" ]; then
  echo "OTA_VER=$OTA_VER, but the image says $IMGVER: not uploading"; exit 2
fi
VER=${IMGVER:-${OTA_VER:-$(sed -n 's/.*PROJECT_VER "\([^"]*\)".*/\1/p' CMakeLists.txt)}}
echo "image $BIN, version $VER"
# curl reads `user = "admin:<password>"` from its standard input (-K -). printf is a shell builtin, so the password is
# not in the process list; backslash and double quote are escaped as the curl config format requires.
auth_cfg() {
  printf 'user = "admin:'
  printf '%s' "$DPOS_WIFI_PASS" | sed -e 's/\\/\\\\/g' -e 's/"/\\"/g'
  printf '"\n'
}
auth_cfg | curl -K - -sS -m 180 --data-binary "@$BIN" "http://$HOST/update"; echo
i=0
while [ $i -lt 40 ]; do
  sleep 3; i=$((i+1))
  S=$(auth_cfg | curl -K - -s -m 4 "http://$HOST/api/status" || true)
  case "$S" in *"\"version\":\"$VER\""*) break ;; esac
  S=
done
[ -n "$S" ] || { echo "the module did not come back with version $VER: not confirming, it will return by itself"; exit 1; }
auth_cfg | curl -K - -sS -m 10 -X POST "http://$HOST/api/ota/confirm"; echo
echo "version $VER confirmed"
