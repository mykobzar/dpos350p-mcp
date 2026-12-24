# Back up the device

Make a copy of the device's internal disk on the PC before you change anything. An optional second part reads the
2 MB SPI NOR flash. Both procedures only read.

**Needs:** [1-pc-setup.md](1-pc-setup.md) done; the USB cable; free space on the PC of about twice the disk size
(the tool checks).

## The two memories

| Memory | Size | What is on it | Who can change it |
|---|---|---|---|
| **SPI NOR flash** (W25Q16JV) | 2 MB | BT0, stock updater, boot logo, stock firmware, **settings and factory calibration of your unit** (`0x1EB000`–`0x1FFFFF`) | only the stock updater (with an `.iso`) and the stock firmware's own settings and calibration menus; in this project only `Restore` of [Service](../03-loader/service.md), and only the calibration |
| **internal disk** (SD-NAND, FAT16, about 120 MB) | 128 MB | your screenshots, waveforms, captures; after the install `/DPOSMCP.BIN` and `/apps/…` | the stock firmware ("USB connect"), the loader |

Keep every backup on the PC, never on the device disk.

## 1. Back up the internal disk

`mcpscope/tools/l0_backup.py` reads the whole disk **block device** twice in stock "USB connect" mode and saves the
image only if both reads are equal. It then extracts every file from the image with its own FAT16 reader. It never
mounts anything, opens the device only with `O_RDONLY`, and refuses to start unless the kernel read-only flag is set
on the disk. On the test unit a run read 125 829 120 bytes, each of the two reads taking 14–15 s.

1. On the device: **System → "USB connect"**. Connect the USB cable to the PC.
2. Find the disk without opening it:
   ```sh
   .venv/bin/python mcpscope/tools/l0_backup.py --find
   ```
   Expected: the disks with USB ID `0483:5720`, for example `/dev/sdX`. Below, `/dev/sdX` is that disk.
   If it prints `no 0483:5720 disks found`: check the cable and that "USB connect" is open.
3. If your desktop mounted the disk, unmount it. Then set the kernel read-only flag on the disk and its partition:
   ```sh
   sudo blockdev --setro /dev/sdX /dev/sdX1
   ```
   The flag is cleared when you unplug the disk.
4. Run the checks without reading data:
   ```sh
   .venv/bin/python mcpscope/tools/l0_backup.py --device /dev/sdX --check-only
   ```
   Expected: `Checks passed: {…}`. A line starting with `REFUSAL:` says which check failed.
5. Read the battery level from the device screen (for example 80) and run the backup into a new, empty folder given
   by an absolute path:
   ```sh
   .venv/bin/python mcpscope/tools/l0_backup.py --device /dev/sdX --battery 80 --out /abs/disk-backup
   ```
   Expected: `Image 125829120 B, sha256 …`, the number of files and the path of the record file `L0-LEDGER.md`.
   The output folder holds `disk.img`, the extracted files and their sums. If the run takes longer than 10 minutes,
   the tool asks for the battery level again (every 10 minutes); below 20 % it stops.

   | Exit code | Meaning |
   |---|---|
   | 0 | both reads were equal; all files were written with their sums |
   | 1 | refused before reading (a check failed, wrong arguments, the folder is not empty) |
   | 2 | the two reads differed or a read failed; do not trust the folder |
   | 3 | a known file differs from the sum the tool has on record, or is missing. This is normal on your unit: the sums on record are those of the test unit's files |

6. Leave "USB connect" on the device screen and unplug the cable.

To rehearse without the device, run the same tool on an image file: `--from-image FILE --battery N --out /abs/dir`.

## 2. Back up the SPI NOR flash (optional)

**Once the loader is installed, use the app Service.** It copies the whole flash to the internal disk or straight to the
PC, reads it twice and compares ([../03-loader/service.md](../03-loader/service.md)). A backup made then contains
stage 0; the calibration area is the unit's own either way.

### Without Service

The loader has no NOR read command. The other reader in this repository is the older plugin `patch/plugin/mcp9.c`
(command `NOR_READ`, read only), run for a while in place of the loader. `tools/nor_backup.py` reads the full 2 MB
through it twice and saves the dump only if both reads are equal. On the test unit this gave a dump whose firmware area
equalled the patched `.iso` and whose calibration area was the unit's own.

❓ A build of `mcp9.c` from the current sources has not been run on a device.

This part needs stage 0 on the device, so do it after [3-stage0.md](3-stage0.md), before [4-loader.md](4-loader.md)
or with the loader file temporarily replaced.

1. Build the old plugin and pack it:
   ```sh
   cd patch/plugin && sh build.sh mcp9.c && cd ../..
   mkdir -p build/nor
   python3 tools/mkplugin.py pack patch/plugin/plugin.bin patch/plugin/plugin.syms build/nor/DPOSMCP.BIN
   ```
2. Through "USB connect" (touch the screen at power-on if a loader is already installed), copy
   `build/nor/DPOSMCP.BIN` to the disk root as `/DPOSMCP.BIN`. If a loader file is already there, keep a copy of it on
   the PC.
3. Leave "USB connect", then power off and on **without** touching the screen.
4. Read the flash:
   ```sh
   .venv/bin/python tools/nor_backup.py /abs/nor-backup
   ```
   Expected: `saved /abs/nor-backup/nor_full_2MB.bin  sha256 …`.

   After saving, the tool compares the dump with the patched `.iso` at
   `patch/build/DPOS350P-MCP-loader-v2.iso` (where [3-stage0.md](3-stage0.md) writes it). If that file is
   missing, the compare step fails after the dump has already been saved. A comparison with a third-party dump is
   skipped when that dump is absent.
5. Put the loader back as `/DPOSMCP.BIN` ([4-loader.md](4-loader.md)).

Without a running loader or plugin, the only other known way needs the case open: the SPI/FEL header next to the NOR
flash, an
external programmer, or FEL mode with `xfel` (community documentation: `mkubi/FNIRSI-DPOS350P-Hack`). It was not used
here. masterbender read the whole flash this way on another unit, three times with equal results 🟡; the steps are in
[../01-overview/recovery.md](../01-overview/recovery.md#when-the-device-does-not-boot-at-all).

**Never write a NOR dump from another unit into yours.** Its calibration belongs to that unit.

Next: [3-stage0.md](3-stage0.md)
