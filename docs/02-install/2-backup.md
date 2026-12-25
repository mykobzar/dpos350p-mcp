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

Before the loader is installed, nothing on the device can read the flash for the PC. The stock updater, which
installs stage 0, never writes the calibration area `0x1EB000`–`0x1FFFFF`
([../09-reference/boot-and-flash.md](../09-reference/boot-and-flash.md)). Make this backup with Service right after
[4-loader.md](4-loader.md).

An older way that reads the flash without Service, through the archived plugin `mcp9.c`, is kept for reference in
[../10-legacy/README.md](../10-legacy/README.md#nor-backup-with-the-old-plugin).

Without a running loader or plugin, the only other known way needs the case open: the SPI/FEL header next to the NOR
flash, an
external programmer, or FEL mode with `xfel` (community documentation: `mkubi/FNIRSI-DPOS350P-Hack`). It was not used
here. masterbender read the whole flash this way on another unit, three times with equal results 🟡; the steps are in
[../01-overview/recovery.md](../01-overview/recovery.md#when-the-device-does-not-boot-at-all).

**Never write a NOR dump from another unit into yours.** Its calibration belongs to that unit.

Next: [3-stage0.md](3-stage0.md)
