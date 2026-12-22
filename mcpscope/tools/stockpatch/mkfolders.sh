#!/bin/sh
# Build the stock-patch folders "Factory + MCP10" and "Factory + LCR meter" from sources and your own factory .iso. PC only,
# nothing touches a device. The folders hold bytes of the factory firmware: keep them on your PC and device, do not share them.
#   sh mcpscope/tools/stockpatch/mkfolders.sh OUTDIR   -> OUTDIR/MCP10, OUTDIR/LCR (+ OUTDIR/work: target .iso, app builds, icons)
# Needs: dpos350p/fw/DPOS350P-FNIRSI-2025619.iso (yours), patch/build/DPOS350P-MCP-loader-v2-UNTESTED.iso (the installed base,
# docs/02-install/3-stage0.md), the ARM toolchain (TC), Python with numpy and Pillow (PY).
set -e
R=$(cd "$(dirname "$0")/../../.." && pwd)
O=$(mkdir -p "$1" && cd "$1" && pwd)
W=$O/work
PY=${PY:-python3}                                    # numpy, PIL
TC=${TC:-$HOME/opt/arm-gnu-toolchain-14.2.rel1-x86_64-arm-none-eabi/bin/arm-none-eabi-}
export TC
rm -rf "$W" "$O/MCP10" "$O/LCR"
mkdir -p "$W/src/patch" "$W/src/fw/core" "$W/icons"
cp -r "$R/patch/plugin" "$R/patch/loader" "$W/src/patch/"
cp "$R/fw/core/bootinfo_abi.h" "$W/src/fw/core/"
# 1. stage 0 of the variants and the variant image
(cd "$W/src/patch/loader" && sh build.sh loader_pre >/dev/null 2>&1)
$PY "$R/tools/mkpatch.py" "$R/dpos350p/fw/DPOS350P-FNIRSI-2025619.iso" "$W/src/patch/loader/loader_pre.bin" "$W/target_sp2.iso" >/dev/null
# signatures of the variant image, made from your own file (not part of the repository)
$PY "$R/tools/mksigs.py" --iso "$W/target_sp2.iso" --out "$W/src/patch/plugin/sigs_sp2.h" >/dev/null
# 2. the apps
cd "$W/src/patch/plugin"
LDS=app.ld sh build.sh mcp10.c -DTX_DPB -DSIGS_SP2 -DFILES_READONLY '-DCHIPS_DIR="/apps/MCP10"' >/dev/null 2>&1
$PY "$R/tools/mkplugin.py" app plugin.bin plugin.syms "$W/MCP10.BIN" --name "MCP + decoder" >/dev/null
cp plugin.syms "$W/MCP10.syms"
LDS=app.ld sh build.sh mcp10.c -DTX_DPB -DAPP_LCR -DSIGS_SP2 -DFILES_READONLY >/dev/null 2>&1
$PY "$R/tools/mkplugin.py" app plugin.bin plugin.syms "$W/LCR.BIN" --name "LCR meter" >/dev/null
cp plugin.syms "$W/LCR.syms"
cd "$R"
# 3. icons and folders
$PY tools/icons/mkicons.py "$W/icons" >/dev/null
common="--base patch/build/DPOS350P-MCP-loader-v2-UNTESTED.iso --stock dpos350p/fw/DPOS350P-FNIRSI-2025619.iso --target $W/target_sp2.iso"
chips=""
for f in patch/chips/*.chip; do chips="$chips --file $f"; done
$PY tools/stockpatch.py build $common --out "$O/MCP10" --name "Factory + MCP10" \
    --text "PC link USB/Wi-Fi, protocol analyzer, chip values, IR, gen" --version mcp13 \
    --icon "$W/icons/mcp10.565" --blob "$W/MCP10.BIN@0x43100000" $chips > "$W/MCP10.log"
$PY tools/stockpatch.py build $common --out "$O/LCR" --name "Factory + LCR meter" \
    --text "L/C/R, ESR, Q, D, 100 Hz-1 MHz sweep, open/short cal" --version lcr2 \
    --icon "$W/icons/lcr.565" --blob "$W/LCR.BIN@0x43100000" > "$W/LCR.log"
tail -n 2 "$W/MCP10.log" "$W/LCR.log"
