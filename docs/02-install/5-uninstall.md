# Remove the loader or go back to the stock firmware

Two ways back: remove only the loader and keep stage 0, or restore the original stock firmware. The
full list of ways back for every problem is in [../01-overview/recovery.md](../01-overview/recovery.md).

**Needs:** the USB cable; for the second case, the original `DPOS350P-FNIRSI-2025619.iso` checked in
[1-pc-setup.md](1-pc-setup.md) and battery at least 40 %.

Keep the files you remove on the PC, not on the device.

The steps below use the command line of a Linux PC for the disk. With File Explorer or the Finder:
[windows.md](windows.md#ways-back), [macos.md](macos.md#ways-back).

## Remove the loader, keep stage 0

Stage 0 without `/DPOSMCP.BIN` behaves exactly like the stock firmware. Verified on the test unit.

1. Power on while touching the screen (if the loader starts, you can also choose "Standard", but touching is the way
   that does not depend on the loader).
2. Open **System → "USB connect"** and mount the disk.
3. Copy `/DPOSMCP.BIN` and, if you like, the `/apps` folder to the PC. Delete `/DPOSMCP.BIN`; delete `/apps` if you
   do not want the apps any more.
4. Unmount, leave "USB connect", power off and on.

Expected: the stock oscilloscope starts; no loader menu appears.

To install the loader again later, repeat [4-loader.md](4-loader.md).

## Restore the original firmware (remove stage 0)

> **Warning.** This writes the firmware area of the SPI NOR flash through the stock updater, like
> [3-stage0.md](3-stage0.md) step 2. Do not press the power button while it writes.

The stock updater rewrites the whole firmware area from the original file. It never writes
`0x1EB000`–`0x1FFFFF`, so this unit's calibration and settings stay.

1. Power on while touching the screen. Open **System → "USB connect"** and mount the disk at `/mnt/dpos`, as in
   [3-stage0.md](3-stage0.md#2-flash-with-the-stock-updater) step 2.
2. Copy the **original** file to the root under a name with one dot and a lower-case `iso`, and make sure no other
   `*.iso` is there:
   ```sh
   cp dpos350p/fw/DPOS350P-FNIRSI-2025619.iso /mnt/dpos/DPOS350P-FNIRSI.iso
   ls /mnt/dpos/*.iso
   sync && sudo umount /mnt/dpos
   ```
3. Leave "USB connect", unplug the cable, power off and on.
4. Wait until the oscilloscope screen comes back.
5. Check: in "USB connect", the `.iso` is gone from the root. `/DPOSMCP.BIN`, if still present, is no longer started.

## If the stock update fails

If the device starts in a USB-disk-only mode, the updater did not accept the file. The updater shows up as a USB disk
by itself.

1. Copy the original `DPOS350P-FNIRSI-2025619.iso` to that disk (one dot, lower-case `iso`).
2. Power off and on. The updater writes the firmware again.

If the device does not start at all, see [../01-overview/recovery.md](../01-overview/recovery.md).
