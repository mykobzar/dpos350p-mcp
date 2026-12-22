# Lay out an app folder

Every function you add to the device is one folder `/apps/<NAME>/` on the internal disk. This page describes that folder
and its files exactly, so that the loader shows your app as whole and starts it. It is for developers.

The reference sources are the loader's parser `mcpscope/loader/src/ldr_apps.c` with its limits in
`mcpscope/loader/src/ldr_apps.h`, the PC-side model and generator `mcpscope/tools/l3/appinf.py`, and the packer
`tools/mkplugin.py`.

## Layout on the internal disk

```text
/apps/
    <NAME>/                 one folder = one app
        APP.INF             description, file list with sums           (required, written LAST at install)
        APP.BIN             the program (the name is set by firmware=)  (required)
        ICON.565            48 × 48 icon                                (optional)
        FPGA/               FPGA designs of this app                    (optional)
            0000F603.FPG    <USERCODE, 8 hex digits>.FPG
        CAL/                calibration files                           (optional, not listed in APP.INF)
            <SID 32 hex>_DEVICE.cal
            <SID 32 hex>_<build 8 hex>.cal
        TMP/                scratch folder, only if tmp=1               (optional)
```

| File | What | Required |
|---|---|---|
| `APP.BIN` | the program with a 64-byte header | yes |
| `APP.INF` | name, version, file list with lengths and CRC-32 | yes |
| `ICON.565` | 48 × 48 menu icon | no |
| `FPGA/<USERCODE>.FPG` | an FPGA design the loader loads before the start | no |
| `CAL/<SID>_DEVICE.cal`, `CAL/<SID>_<build>.cal` | calibration of this unit, for the device and for one design build | no |

`<SID>` is the CPU's unique ID (32 hex digits), so a calibration file only applies to the unit it was made on.

The loader scans `/apps` itself every time it shows the menu. It has no built-in app list.

## Names and limits

| What | Rule |
|---|---|
| folder `<NAME>` | 1–8 characters `A–Z 0–9 _`, upper case only |
| file and subfolder names | `A–Z a–z 0–9 _ . -`, no spaces, up to 48 characters |
| full path | up to 128 bytes |
| never in any path | `.iso` (any case), `:`, `\`, `~`, `//`, `.` or `..` components, a trailing dot or space, bytes ≥ `0x80` |
| design file | `FPGA/<8 hex>.FPG`, 1 KB … 1 MB |
| calibration file | `CAL/<SID>_DEVICE.cal`, `CAL/<SID>_<build>.cal`, up to 256 KB |

The PC installer also refuses release files under `CAL/` or `TMP/`, files ending in `.new`, and paths of 100 characters
or more (`mcpscope/tools/l3/appinf.py`).

Limits: up to **32 apps** in the menu; up to **8** `design.*` lines per app; design kind names 1–15 characters `A–Z 0–9
_`.

## `APP.INF`

A text file of `key=value` lines, at most 2048 bytes.

- Characters `0x20`–`0x7E` only.
- Lines end with LF; a CR is allowed only directly before LF.
- Lines starting with `#` are skipped.
- The loader skips unknown keys. The PC installer is stricter and also refuses duplicate keys.

| Key | Required | Value |
|---|---|---|
| `format` | yes | `1` |
| `name` | yes | menu name, 1–31 characters |
| `text` | yes | one-line description, up to 60 characters |
| `version` | yes | up to 16 characters |
| `firmware` | yes | file name of the program in this folder (no `/`), normally `APP.BIN` |
| `icon` | no | file name of the icon |
| `design.<KIND>` | no | one line per FPGA design: `design.FAST=FPGA/0000F2FA.FPG` |
| `design_default` | if any `design.*` exists | the kind started from the menu; not allowed without designs |
| `cal` | no | `required` (refuse to start without calibration) or `optional` (default) |
| `tmp` | no | `1` if the app has a `TMP/` folder, `0` (default) |
| `sum.<path>` | yes, for the firmware, the icon and every design | `<length in decimal>,<CRC-32 as 8 hex digits>` |

Use Latin text only. The loader draws with the stock firmware's font, and nothing beyond Latin was checked.

The RADIO app's file (`release/RADIO/APP.INF`), as a real example:

```text
format=1
name=RADIO
text=FM/DAB+ receiver (RADIO FPGA design F603)
version=0.1.0
firmware=APP.BIN
icon=ICON.565
design.RADIO=FPGA/0000F603.FPG
design.RADIO_F602=FPGA/0000F602.FPG
design.RADIO_F601=FPGA/0000F601.FPG
design_default=RADIO
cal=optional
tmp=0
sum.APP.BIN=550068,7AF0F37F
sum.ICON.565=4608,FD0E07EA
sum.FPGA/0000F603.FPG=444426,C15DFA15
sum.FPGA/0000F602.FPG=444426,E4A0EF8D
sum.FPGA/0000F601.FPG=444426,8A5390A5
```

Do not write the file by hand. Generate it with `build()` in `mcpscope/tools/l3/appinf.py`: it computes the `sum.` lines
and applies the same checks as the installer. `mcpscope/tools/c1/app/build.py` and the RADIO packers do this. An example
call is on [app-build-and-check.md](app-build-and-check.md#pack-your-own-app-by-hand).

## `ICON.565`

- 48 × 48 pixels, RGB565 with the low byte first, rows top to bottom.
- Exactly **4608 bytes**, no header, no transparency.
- With a wrong length the menu row is drawn without an icon; the app is not considered damaged.

## `APP.BIN`

Header version 2, 64 bytes, little-endian (`tools/mkplugin.py`):

| Offset | Field | Value |
|---|---|---|
| 0 | `magic` | `0x50434D44` ("DMCP") |
| 4 | `hdr_version` | `2` |
| 8 | `load_addr` | where the payload goes; the core uses `0x43800000` |
| 12 | `size` | payload bytes, non-zero, multiple of 4 |
| 16 | `entry` | offset of the entry point in the payload, `< size` |
| 20 | `sum` | 32-bit sum of all payload words |
| 24 | `fw_tag` | `0x20250619` (the stock firmware 2025-06-19) |
| 28 | `flags` | bit 0 = "takes over the device" (always set for core apps) |
| 32 | `name[32]` | UTF-8, NUL-padded, 1–31 bytes |
| 64 | payload | `.text` + `.data` of your ELF |

The app region is `0x43800000 ≤ load_addr` and `load_addr + size ≤ 0x43FF0000` (just under 8 MB, BSS and heap included).

Before a start, the loader checks:

- magic, version, region, size and entry;
- that the file length is `64 + size`;
- the length and CRC-32 of the whole file against `sum.` in `APP.INF`;
- the payload word sum.

`fw_tag` is checked by `mkplugin.py check`, not by the loader.

Pack and check:

```sh
python3 tools/mkplugin.py app build/myapp/app.bin build/myapp/app.syms /abs/out/MYAPP/APP.BIN --name "My app" --flags 1
python3 tools/mkplugin.py check /abs/out/MYAPP/APP.BIN
```

Expected from `check`: a line starting with `OK:` that shows the app name, payload size, `load 0x43800000`, `entry
+0x0`, `fw_tag 20250619` and `flags 0x1`.

The entry is the symbol `plugin_init` from `app.syms`. In Python, `mkplugin.pack_app(payload, entry, load, name, flags)`
does the same; `build.py` uses it.

## App states in the menu

| State | Menu | Start |
|---|---|---|
| whole | shown | yes |
| whole, but the requested design is missing or bad | shown | refused with the reason |
| unfinished (no `APP.INF`) | shown as `Not fully installed` | no |
| damaged (bad `APP.INF`, missing file, wrong sum, bad header) | shown with `Damaged:` and the reason | no |
| not an app (wrong folder name, …) | hidden | — |

A folder whose `APP.INF` has `kind=stock-patch` is not an app but a variant of the factory firmware:
[../03-loader/patched-firmware.md](../03-loader/patched-firmware.md).

## FPGA designs and calibration

- A design file is the Gowin bitstream from the FPGA build (`impl/pnr/*.bin`), copied unchanged and named after its
  USERCODE. A typical size is 444 426 bytes. Building a design: [fpga-build-and-check.md](fpga-build-and-check.md).
- An app **may ship no design**. It then runs with whatever design is in the FPGA, which after power-on is the stock
  one.
- Calibration files are not listed in `APP.INF`. Each carries its own checksum. They are written by the PC installer
  (`installer.py cal`, see [../03-loader/apps.md](../03-loader/apps.md)) or by the app itself under the rule in
  [device-rules.md](device-rules.md#disk-writes). The loader hands them to the app in memory
  ([app-runtime.md](app-runtime.md)).

Next: [app-runtime.md](app-runtime.md)
