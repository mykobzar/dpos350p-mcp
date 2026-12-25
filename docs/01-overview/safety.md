# What never to do, and the risks that remain

For every reader, before installing anything: the actions that can damage the device or lose data for good, the
battery rules, the backups to make first, and the risks that remain even when you follow the rules. Keeping the stock
oscilloscope intact and always reachable is part of the project's goal; these rules protect it.

Everything here was verified on **one unit** (the test unit, stock firmware 2025-06-19). Your unit may differ in board
revision, ADC batch or firmware version. You can make your device unusable; the ways back are in
[recovery.md](recovery.md), and some of them need the case opened.

## Never do

| Never | Why |
|---|---|
| erase or write SPI NOR `0x1EB000`–`0x1FFFFF` | this unit's factory calibration and settings; there is no copy anywhere unless you made a backup. The only exception is `Restore` in [Service](../03-loader/service.md): it writes back this unit's own saved calibration, after a hold on the screen |
| write the rest of the SPI NOR in any other way than through the **stock updater** with an `.iso` whose stage-0 emulation passed | a hang after BT0 can only be fixed through FEL mode (case open) |
| write the FPGA's configuration flash or its security bits | the stock design must stay there; this stack only loads designs into SRAM |
| run the stock "System calibration" procedures from an app or a script, or while experimenting | they write NOR |
| load an FPGA design that has not passed the pin check | two outputs driving one net can damage the FPGA or the CPU |
| drive a CPU or FPGA pin whose wiring is unknown | 19 CPU pins and 5 FPGA pins are unknown; all code of this stack treats them as inputs only |
| set the ADC clock outside 80–100 MHz (800–1000 MS/s) | the range the stack is built and checked for; not a measured hardware limit |
| switch the input relays more than 5 times per second | each switch needs 60 ms to settle |
| write a NOR dump from another unit | its calibration area belongs to that unit |
| run **Disk formatting** in the stock firmware or in a firmware variant | it erases `/apps` and the loader file `/DPOSMCP.BIN` 🟡 |
| format, erase or repair the internal disk on a PC | the stock updater accepts only the file system the device made itself and formats any other disk at the next update, with every file on it ([09-reference/boot-and-flash.md](../09-reference/boot-and-flash.md#how-the-stock-updater-works)) |
| keep backups or replaced files on the device disk | if the disk is lost, so are they; keep them on the PC |

## Battery rules

| Battery level | Rule |
|---|---|
| ≥ 40 % | needed to install or update anything |
| ≥ 50 % | needed to load an FPGA design (the loader refuses below it) |
| 20 % | stop long work; during long work check the level every 10 minutes |
| 10 % | switch the device off cleanly |

The device has **one** USB-C port: it charges **or** carries data, not both. The apps turn USB data on only when asked,
because the data pull-up stops fast charging.

## Backups to make first

1. A copy of the whole internal disk, read on the PC through "USB connect":
   [02-install/2-backup.md](../02-install/2-backup.md).
2. A copy of the 2 MB SPI NOR, **especially `0x1EB000`–`0x1FFFFF`**. The app Service makes it, reads twice and
   compares: [03-loader/service.md](../03-loader/service.md). Other ways:
   [02-install/2-backup.md](../02-install/2-backup.md).
3. Every file you replace (loader, apps, designs, calibration): keep a copy on the **PC**, not on the device. The tools
   write these copies to the folder you pass with `--rollback-dir`.

## The pin check

Before any FPGA design, CPU program or ESP firmware goes to the device, it passes a pin-and-direction check (the tools
call it "gate"). For FPGA designs it compares all 148 I/O pins with the reference pin file, checks when the FPGA may
drive the shared port-E bus, the state after load, the power hold and the button, a timing margin of at least 5 %, a
bit-exact simulation and a byte-identical rebuild; after the first load a JTAG snapshot compares 144 pin directions
(0 differences in every session on the test unit). CPU programs are checked for the pins they touch, including the
touch-controller pins. ESP builds are checked for every line they can drive. If you change code, run the check before
the device sees the build: [08-develop/README.md](../08-develop/README.md).

## Remaining risks

These are open gaps, not solved problems.

1. **Loader update window.** The loader exists in one copy. If power fails while it is being replaced, the file can be
   left empty, and stage 0 skips an empty file. A file
   with a damaged *header* would still run: the stage-0 check covers only the body, `entry` is only checked to be
   less than the size, and `hdr_version`, `fw_tag` and `flags` are not checked. The way back is touch at power-on →
   "USB connect" ([recovery.md](recovery.md)).
2. **Every way back needs the touch screen.** The stack's programs never change the touch controller's control pins
   and write it only the one reset value the stock firmware also writes. If touch stopped working *and* the loader were
   broken, only FEL mode would remain ❓.
3. **Disk corruption.** If the internal disk wrote a sector only partly, the root directory entries could be lost.
   Writes are rare, go through a temporary file and are refused below 40 % battery. Real hardware behaviour ❓.
4. **ESP module firmware that holds the CPU reset, the power key or JTAG at every start and cannot reach the network.**
   Every module build is checked for these lines before install; the only way back from such a firmware is the
   module's own USB port inside the case. Running the battery flat clears a hang but not a repeating fault.
5. **ESP module powered while the device is off.** The module runs from the battery past the power switch. Its
   firmware must not drive pins of unpowered chips; every build is checked for this, and with the device off all
   lines are inputs. The effect of a firmware that broke this rule is unknown ❓.
6. **A power cut during `Restore` in Service.** The calibration can be left half old and half new; the firmware is not
   touched. The way back is to repeat the restore from the same file. Tried on a PC model only 🟡.

## Known limits

- FEL mode of a device that does not start needs the case open. It was done on another unit, not on the
  test unit 🟡:
  [recovery.md](recovery.md#when-the-device-does-not-boot-at-all). The recovery mode started from Service works, but
  only
  while the loader works.
- Stage 0 lives in NOR and is never changed after install, so the damaged-header case above stays as it is.
