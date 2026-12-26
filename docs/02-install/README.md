# Install stage 0 and the loader

This route is for anyone with a DPOS350P who wants the loader menu on the device. It takes you from the stock
firmware to a device that starts the loader, and shows how to go back. The loader is the base of the project's goal,
one device whose functions are separate apps: it adds the app menu and keeps the stock mode "Standard" available.

**Needs:** a PC, the device with at least 40 % battery, a USB-C data cable, your own copy of the official update
file. No ARM or FPGA knowledge.

**Two ways through it.** Without the command line: the [browser page](https://mykobzar.github.io/dpos350p-mcp/) makes the patched update
file and gives the starter pack (the loader and the app Service in one archive); you copy both to the device disk with
a file manager, the update file first; every PC action is shown for [Windows](windows.md) and for
[macOS](macos.md). With the command line of a Linux PC: the tools of this repository, steps 1 to 4
below. Both put the same files on the device. Read the safety block below in either case.

**Which firmware you end up with:** step 3 installs the stock firmware of 2025-06-19 with stage 0 added, in place of
whatever firmware version your device has now. The tools accept only that one official file,
`DPOS350P-FNIRSI-2025619.iso` (sha256 `6635ddd6…d58c`, [1-pc-setup.md](1-pc-setup.md#5-the-official-update-file)).

> **Warning.** Everything here was verified on one unit only (the test unit, stock firmware 2025-06-19). Step 3 writes
> the SPI NOR flash through the stock updater. Read the safety block below before you start.

![Boot chain: boot ROM, BT0, stock firmware with stage 0, the loader, apps](../../images/boot-flow.svg)

*Boot chain of the device after the install. Drawing, schematic.*

## What you will have at the end

1. The SoC boot ROM starts **BT0** from the SPI NOR flash. BT0 starts the **stock firmware** (or, if the firmware header
   is missing, the **stock updater**).
2. The stock firmware carries a small patch, **stage 0**: 484 bytes of code in a 4 KB all-zero gap of the stock
   image. It replaces one call in the firmware main loop. You install it once, with a patched copy of the official
   update file and the stock updater.
3. For the first 60 frames after power-on (about 1.6 s) stage 0 only watches the touch screen. If you touch the screen,
   it does nothing and you have the plain stock oscilloscope. If you do not touch, it reads `/DPOSMCP.BIN` from the
   internal disk, checks it and runs it.
4. `/DPOSMCP.BIN` is **the loader**. It draws a menu with **"Standard"** (the stock oscilloscope) and one tile per app
   folder `/apps/<NAME>/`. It talks to a PC over USB and, with the ESP module, over Wi-Fi.
5. An **app** is a bare-metal program that takes over the whole device. Before it starts, the loader can have the ESP
   module load the app's own FPGA design. To leave an app, reboot or power off.

The loader never writes the SPI NOR flash. Only the stock updater writes it, and only when you give it an `.iso`.

## The route

| Step | Page | What it changes on the device | Way back |
|---|---|---|---|
| 1 | [1-pc-setup.md](1-pc-setup.md) (for the command-line ways only) | nothing | — |
| 2 | [2-backup.md](2-backup.md) | nothing (reads only) | — |
| 3 | [3-stage0.md](3-stage0.md) | firmware area of the SPI NOR (stage 0 added) | stock update with the original file ([5-uninstall.md](5-uninstall.md)) |
| 4 | [4-loader.md](4-loader.md) | one file on the internal disk, `/DPOSMCP.BIN`; with the starter pack also the folder `/apps/SERVICE/` | touch the screen at power-on; delete the file through "USB connect" |
| 5 | [5-uninstall.md](5-uninstall.md) | only if you want to go back | — |

Steps 2 to 5 with a file manager in place of the command line: [windows.md](windows.md), [macos.md](macos.md).

After step 4, continue with [the loader pages](../03-loader/README.md). To add more programs to the menu with a
browser and a file manager: [../03-loader/add-a-program.md](../03-loader/add-a-program.md).

## What needs the ESP module

Without the ESP module the loader works over USB only. Apps without their own FPGA design still start. Wi-Fi, and
loading an app's own FPGA design (the scope app `C1TEST` and `RADIO` both have one), need the module. See
[../04-esp32/README.md](../04-esp32/README.md).

## Safety

- **Verified on one unit only.** Nothing was tried on a second device or another firmware version.
- **Never erase or write SPI NOR `0x1EB000`–`0x1FFFFF`.** It holds this unit's factory calibration and settings. In
  this project only `Restore` of the app [Service](../03-loader/service.md) writes there, from this unit's own copy;
  the stock updater writes only `0x58000`–`0x1DA7FB`
  ([../09-reference/boot-and-flash.md](../09-reference/boot-and-flash.md)).
- **Flash only a patched `.iso` that the [browser page](https://mykobzar.github.io/dpos350p-mcp/) offered for download or for which `tools/make_stage0_iso.py`
  ended with `PASS`** ([3-stage0.md](3-stage0.md)). Both give the one file that passed the stage-0 emulation. The
  worst case is a stage 0 that hangs on every start; that can only be fixed in FEL mode, with the case open.
- **The way back for everything above stage 0** (a bad loader file, a bad app, a bad FPGA design file):
  1. Power on while touching the screen. You get the stock firmware.
  2. Open **System → "USB connect"**. The disk appears on the PC.
  3. Fix or delete the file.
- **Battery:** at least 40 % to install anything, 50 % to load an FPGA design, stop at 10 %.
- **One USB port:** it charges or carries data, not both. While the PC link is on, the device does not charge properly
  from a QC charger.
- **Before any modified build goes to the device**, it passes the pin-and-direction check
  ([../08-develop/README.md](../08-develop/README.md)). The prebuilt files in `release/` passed it.
- Do not use the stock calibration procedures while experimenting. Nothing here needs them.
- Nothing in `release/` is a FNIRSI file. Stage 0 applied to the official file and the patched `.iso` are never shipped:
  you need your own official update file.

The full lists: [../01-overview/safety.md](../01-overview/safety.md) and
[../01-overview/recovery.md](../01-overview/recovery.md).

## Checklist before flashing

- [ ] Disk backup done ([2-backup.md](2-backup.md)).
- [ ] **This** patched `.iso` comes from the browser page, or `tools/make_stage0_iso.py` ended with `PASS` for it
      ([3-stage0.md](3-stage0.md)).
- [ ] The loader file has the reference sha256: "Check a file" of the browser page names it, or it passes
      `tools/mkplugin.py check` ([4-loader.md](4-loader.md)).
- [ ] Battery at least 40 %. The device must not power off while the updater writes NOR.

Next: [1-pc-setup.md](1-pc-setup.md)
