#!/bin/sh
# R4-b: PC check of the screen layer. PC only: nothing is connected to the device.
#   sh run_host.sh [output_folder]   (default /tmp/radio-scratch/ui)
# 1) host_data.py — FM band data and the SlideShow picture from the mockups; 2) gcc: ui.c + ui_host.c; 3) run the checks;
# 4) host_cmp.py — frames -> PNG and pixel-exact comparison with common/ui/*.png, per region in regions.csv.
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
OUT=${1:-/tmp/radio-scratch/ui}
PY=${PY:-python3}
MOCK=$(cd "$(dirname "$0")/../../ui" && pwd)
mkdir -p "$OUT"
$PY -I "$HERE/host_data.py" "$OUT"
gcc -std=gnu11 -O2 -Wall -Wextra -Werror -fsanitize=address,undefined -I"$HERE" "$HERE/ui.c" "$HERE/ui_host.c" -o "$OUT/ui_host"
"$OUT/ui_host" "$OUT"
rc=0
for s in fm_main dab_main fm_list; do
	$PY -I "$HERE/host_cmp.py" "$OUT/$s.rgb565" "$MOCK/$s.png" "$s" "$MOCK/regions.csv" "$OUT/$s.png" || rc=1
done
# start-up frame (RF-9: OUT OFF, UNMUTE) against fm_main.png: differences must be only in st.out and btn9
$PY -I "$HERE/host_cmp.py" "$OUT/fm_start.rgb565" "$MOCK/fm_main.png" fm_main "$MOCK/regions.csv" "$OUT/fm_start.png" > "$OUT/fm_start.txt" || true
cat "$OUT/fm_start.txt"
grep -E '^   ' "$OUT/fm_start.txt" | grep -vE '^ +(st\.out|btn9\.MUTE) ' && { echo "fm_start: extra differences"; rc=1; } || echo "fm_start: differences only in st.out and btn9 (RF-9) - ok"
$PY -I -c "
import numpy as np; from PIL import Image
a=np.fromfile('$OUT/graphics.rgb565','<u2').reshape(600,1022).astype(np.uint16)
r,g,b=a>>11,(a>>5)&63,a&31
Image.fromarray(np.stack([(r<<3)|(r>>2),(g<<2)|(g>>4),(b<<3)|(b>>2)],-1).astype(np.uint8)).save('$OUT/graphics.png')"
echo "comparison with mockups: $([ $rc = 0 ] && echo 'pixel-exact' || echo 'DIFFERENCES FOUND')"
exit $rc
