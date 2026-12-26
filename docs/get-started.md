# Get started

For an owner of a DPOS350P who opens this project for the first time: what you need, in which order the parts are
installed, and where each instruction starts. The parts are four levels. Each level works without the next one, so you
can stop after any of them.

> **Warning.** This can make your device unusable. Read [01-overview/safety.md](01-overview/safety.md) before you
> change anything, and [01-overview/recovery.md](01-overview/recovery.md) for every way back.

## What you need

| What | Why |
|---|---|
| a FNIRSI DPOS350P, battery at 40 % or more | the battery rule for every install step ([01-overview/safety.md](01-overview/safety.md)) |
| a USB-C **data** cable | the device has one USB port: it either charges or carries data |
| a PC with a web browser and internet access | levels 1 and 2 (Service) can be done with a browser and a file manager: a page makes the update file, and the files are copied to the device disk. The firmware of the ESP module (level 3) is written from a browser page too; that page needs Chrome, Edge or Opera |
| for everything else, a **Linux PC** with `sudo` rights | the other instructions and the tools are written for Linux and its command line |
| **your own copy of the official update file** `DPOS350P-FNIRSI-2025619.iso` | this repository contains no FNIRSI file. You download the file from FNIRSI yourself; the tools check that it is exactly this one ([02-install/1-pc-setup.md](02-install/1-pc-setup.md#5-the-official-update-file)) |
| for levels 3 and 4 only: a Seeed XIAO ESP32-C5 board, a few small parts, a soldering iron, and the will to **open the case and solder inside it** | the oscilloscope driven from a PC, RADIO and Wi-Fi need this board (the ESP module) fitted inside the device |

Two things to know before you decide:

- **The firmware version.** Level 1 installs the stock firmware of 2025-06-19 with a small addition, in place of
  whatever firmware version your device has now. The tools accept only that one official file.
- **The soldering.** Levels 1 and 2 need no tools and the case stays closed. Levels 3 and 4 do not work without the
  ESP module inside the case.

## The levels

| Level | You get | You need | It changes on the device |
|---|---|---|---|
| **1. Loader menu** | a menu at power-on; the stock oscilloscope stays, as the item "Standard" | the PC, the cable, your official file | the firmware area of the flash, written **once** by the device's own updater; one file on the internal disk |
| **2. Service and firmware variants** | Service: device check, flash backup, calibration save and restore. Variants of the factory firmware started from the menu | level 1 | folders on the internal disk. `Restore` in Service writes the calibration area of the flash, and only when you hold its button on the screen |
| **3. ESP module** | Wi-Fi; apps with their own FPGA design: the oscilloscope driven from a PC, the RADIO receiver | level 1; **case open, soldering**; the module firmware is written from a browser page | a board and wires inside the case; folders on the internal disk |
| **4. PC programs and AI agents** | the oscilloscope as an instrument for a Python program or an AI agent, through the MCP server | level 3 | nothing more |

### Level 1: the loader menu

**Without the command line.** The update file goes first, the starter pack second. Every PC action of these steps,
key by key: [Windows](02-install/windows.md), [macOS](02-install/macos.md).

1. Back up the internal disk: open **System → "USB connect"** on the device, connect the cable and copy everything
   that is on the disk to the PC
   ([02-install/2-backup.md](02-install/2-backup.md#way-a-copy-the-files-with-a-file-manager)).
2. Open the [browser page](https://mykobzar.github.io/dpos350p-mcp/) and make the patched update file `DPOS350P-MCP.iso` (its step 1).
   Read its step 2, copy the file to the top level of the device disk, eject the disk, and switch the device off and
   on. **Wait until the oscilloscope screen is back** ([02-install/3-stage0.md](02-install/3-stage0.md#2-flash-with-the-stock-updater)).
3. Download the starter pack from step 3 of the same page. Copy its content, the file `DPOSMCP.BIN` and the folder
   `apps`, to the top level of the device disk, eject the disk, check the copy with "Check a file", and switch the
   device off and on ([02-install/4-loader.md](02-install/4-loader.md#way-a-copy-the-starter-pack)).
4. Result: the device starts into the loader menu with the tiles "Standard" and "Service"
   ([03-loader/menu.md](03-loader/menu.md)).

**With the command line of a Linux PC:**

1. Get this repository onto the PC:
   ```sh
   git clone https://github.com/mykobzar/dpos350p-mcp.git
   cd dpos350p-mcp
   ```
   Every command in the documentation is run from this folder.
2. Follow [02-install/README.md](02-install/README.md) and its pages 1 to 4 in order: prepare the PC, back up the
   internal disk, install stage 0, copy the loader.

   The patched update file is made in one of two ways ([02-install/3-stage0.md](02-install/3-stage0.md)): open
   the [patch page](https://mykobzar.github.io/dpos350p-mcp/) in a browser and press the button, or run
   `.venv/bin/python tools/make_stage0_iso.py dpos350p/fw/DPOS350P-FNIRSI-2025619.iso`. Flash only a file that the page
   offered for download, or for which the last line of the command starts with `PASS`.
3. Result: the device starts into the loader menu ([03-loader/menu.md](03-loader/menu.md)). Touch "Standard" for the
   stock oscilloscope.

Ways back: touch the screen while you switch the device on, and the stock firmware starts without the loader. To
remove the loader, delete its file; to put the original firmware back, install the original update file
([02-install/5-uninstall.md](02-install/5-uninstall.md)). Get the original update file from FNIRSI and keep it on the
PC before you start.

### Level 2: Service and firmware variants

No ESP module is needed. For the installer and the other PC tools, the PC talks to the loader over the USB cable;
that needs the USB access rule of [02-install/1-pc-setup.md](02-install/1-pc-setup.md#3-usb-access-without-root).

- **Service** is in the starter pack of level 1; with it the tile is already in the menu. Otherwise it is prebuilt in
  `release/SERVICE/`: install it with the installer and `--port usb`. Then make a backup
  of the firmware flash and copy it to the PC: [03-loader/service.md](03-loader/service.md). Without the command
  line: `Save to device` in Service, then copy the folder `BACKUP` through "USB connect". How apps are installed,
  started and removed: [03-loader/apps.md](03-loader/apps.md).
- **Variants of the factory firmware** (a protocol analyzer with a PC link, an LCR meter) are built on your PC from
  your own official file, with the ARM toolchain, and started from the menu without being installed into the flash:
  [03-loader/patched-firmware.md](03-loader/patched-firmware.md).

### Level 3: the ESP module

This is the hardware step. Read [04-esp32/README.md](04-esp32/README.md) and then its pages 1 to 9 in order. In short:

1. Get the parts ([04-esp32/1-parts.md](04-esp32/1-parts.md)).
2. Write the module firmware **on the bench, before the board goes into the device**: connect the bare board to the
   PC by USB, open the [browser page](https://mykobzar.github.io/dpos350p-mcp/esp/) in Chrome, Edge or Opera and press
   its button. Nothing is installed on the PC ([04-esp32/5-firmware.md](04-esp32/5-firmware.md); the same page has
   the way with one command, and the way to build the firmware yourself).
3. Still on the bench, do the first setup from a phone or a PC: join the module's Wi-Fi network `DPOS-SETUP-XXXX`,
   open `http://192.168.4.1/`, choose your home Wi-Fi and make up a module password
   ([04-esp32/6-wifi-setup.md](04-esp32/6-wifi-setup.md)).
4. Open the case and solder the module in ([04-esp32/2-opening-and-safety.md](04-esp32/2-opening-and-safety.md),
   [04-esp32/3-wiring.md](04-esp32/3-wiring.md), [04-esp32/4-power-key-fan.md](04-esp32/4-power-key-fan.md)), then
   check it ([04-esp32/8-verification.md](04-esp32/8-verification.md)).
5. Install the apps that need it, from `release/C1TEST/` and `release/RADIO/` ([03-loader/apps.md](03-loader/apps.md)).

Then: the oscilloscope, [05-scope/README.md](05-scope/README.md); the FM and DAB+ receiver,
[07-radio/README.md](07-radio/README.md).

### Level 4: PC programs and AI agents

With the scope app installed, set up the PC side: system packages, the Python environment, the native receiver, and the
MCP server registered in your MCP client. Start at [06-mcp/README.md](06-mcp/README.md), then
[06-mcp/install.md](06-mcp/install.md).

## Where next

- All pages, with a reading order for each kind of reader: [README.md](README.md).
- A term you do not know: [01-overview/glossary.md](01-overview/glossary.md).
- What works and with which numbers: [01-overview/status.md](01-overview/status.md).
- To write your own app or FPGA design: [08-develop/README.md](08-develop/README.md).
