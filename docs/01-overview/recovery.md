# How to get back when something goes wrong

For anyone who owns the device: every known way back, from the easiest to the hardest, with what each one needs and
whether it was done on hardware. Keeping the stock oscilloscope always reachable is part of the project's goal; this
page is how you reach it when an app, a design or the loader fails.

Verified on **one unit** only. Keep rollback files on the PC: the tools write a copy of every file they replace into
the folder you pass with `--rollback-dir`. Nothing is kept on the device disk.

## The main way back

For everything above stage 0 (a bad loader file, a bad app, a bad FPGA design file):

1. Power on while **touching the screen** (within about 1.6 s). You get the stock firmware.
2. Open **System → "USB connect"** and connect USB to the PC. The disk "XTQKJ V3S Disk" (`0483:5720`) appears.
3. Fix, replace or delete the file, `sync`, unmount, leave "USB connect", power off and on.

Copying a loader file through "USB connect" was done 6 times on the test unit; touch at power-on and reading the disk
also work there.

## Problem → way back

| Problem | Way back | Needs | Verified on |
|---|---|---|---|
| An app or its FPGA design misbehaves | switch off (hold the power button), switch on, pick another menu item. Power-off always restores the stock FPGA design from the FPGA's own flash | nothing | 1 unit |
| An app hangs | its watchdog (16 s in the app core) resets the device to the loader; otherwise power off and on | nothing | 1 unit |
| Bad calibration file | delete it or put the previous one back from the rollback folder; the app runs uncalibrated | PC | 1 unit |
| The calibration in the SPI NOR is damaged or was changed by mistake | `Restore` in the app Service, from your own saved copy ([03-loader/service.md](../03-loader/service.md)) | a calibration file saved earlier, battery ≥ 40 % | 1 unit |
| Bad app file or design file | the loader refuses to start it (reason on screen) and the menu stays; reinstall the old files from the rollback folder, or delete the app | PC | PC model only |
| A newer loader works but you want the old one | install the old file with the normal loader update ([03-loader/update.md](../03-loader/update.md)) | the loader | PC model only |
| Loader broken, hangs, or empty after a power cut; the menu does not appear | the main way back above: copy the old `DPOSMCP.BIN` from the rollback folder to the root, or delete it | working touch screen, PC | 1 unit |
| You want to remove the loader but keep stage 0 | "USB connect" → delete `/DPOSMCP.BIN` (and `/apps` if you like). Stage 0 without the file behaves like stock firmware. Steps: [02-install/5-uninstall.md](../02-install/5-uninstall.md) | PC | 1 unit |
| You want the original firmware back (remove stage 0) | "USB connect" → copy the **original** `DPOS350P-FNIRSI-2025619.iso` to the root (one dot, lower-case `iso`) → power off and on → the stock updater rewrites the firmware area, keeping the calibration. Steps: [02-install/5-uninstall.md](../02-install/5-uninstall.md) | original `.iso` | not verified 🟡 (the updater ran on the test unit only with the patched file) |
| A broken `.iso` was flashed, or the stock update failed | the updater does not write the firmware magic, deletes the file and starts again as a USB disk by itself → copy the original `.iso` to it → power off and on | original `.iso` | not verified 🟡 (updater analysis) |
| ESP module firmware broken | an unconfirmed new image rolls back by itself after 5 minutes; otherwise reinstall over Wi-Fi or over USB through the loader; last resort: the module's own USB port inside the case. See [04-esp32/9-troubleshooting.md](../04-esp32/9-troubleshooting.md) | see the module pages | 1 unit, partly |
| The screen is dark after `Recovery` in Service | `service_recovery.py leave` on the PC, or unplug USB, switch off with the power button, wait 10 seconds, switch on ([03-loader/service.md](../03-loader/service.md#recovery-mode-fel)) | nothing | 1 unit |
| Code after BT0 hangs on every power-on (stage 0 or the patched firmware) | FEL mode, below | case open, soldering | not verified ❓ |

## What touch at power-on needs

All the ways back above go through touching the screen at power-on, so touch has to work.

The touch controller (GT911) is wired to `PG6`/`PG7` (I²C) and `PE22`/`PE24` (ready and reset). No program of this
stack changes `PE22`/`PE24`. The only write to the touch controller is the "clear status" write `0x814E = 0`, which the
stock code also does. Every CPU build is checked for both ([08-develop/device-rules.md](../08-develop/device-rules.md)).

## When the device does not boot at all

The only state that cannot be recovered without opening the case is a **stage 0 or patched firmware that hangs on
every power-on**. The device never reaches the main loop, so touch at power-on cannot help, and the stock updater is
not reachable because the firmware header is valid.

Protection against it:

- stage 0 is small and runs only in the main loop, after the stock update check;
- it is emulated on the exact `.iso` before flashing ([02-install/3-stage0.md](../02-install/3-stage0.md));
- the patched image runs on the test unit.

The recovery mode of the app Service is the same FEL mode, but the app has to start first, so it does not help here.

> **Warning.** The FEL steps below need the case opened and were never tried on the test unit ❓. They come from
> community notes (`mkubi/FNIRSI-DPOS350P-Hack`).

1. Open the case.
2. Find the SPI/FEL header next to the NOR chip: GND, GND, 3.3 V, RESET, SPI CS (`PC2`), MISO, MOSI, CLK.
3. Short CS to GND while powering on. The CPU enters FEL mode; `xfel version` reports a V3s with 64 MB DRAM.
4. Read and write the NOR with `xfel`, or with an external programmer while RESET is held low.

Rules if you ever do this:

- write back only **your own** NOR backup ([02-install/2-backup.md](../02-install/2-backup.md)), or only the firmware
  area;
- never write `0x1EB000`–`0x1FFFFF` from another unit;
- `xfel` is reported to erase Zbit flash chips and write nothing 🟡.

## The ESP module

The module is powered straight from the battery and wired to the CPU reset line, the power-key line and the FPGA JTAG.
A bad module firmware can therefore affect even the stock firmware. Its own ways back:
[04-esp32/9-troubleshooting.md](../04-esp32/9-troubleshooting.md).

After a module firmware error on the test unit, the 2 MB SPI NOR was read back and compared with the earlier backup:
0 differences. The module did not touch the NOR.

## The restore helper

`mcpscope/tools/l1/restore.py` helps with the "USB connect" route. It checks that the mount point really is the
device disk (vfat, USB `0483:5720`, sizes), writes files in a safe order with the loader **last**, reads every file
back and stops at the first mismatch. Without `--apply` it only shows the plan. It was never run on the device ❓;
a plain `cp`, `sync` and `sha256sum` is what was used on the test unit.
