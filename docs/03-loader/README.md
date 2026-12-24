# The loader

The loader is the base of the project's goal: one device whose functions are separate apps, each with its own FPGA
design if it needs one, while the stock oscilloscope stays untouched and always available as "Standard". It draws the
app menu, starts apps, and lets a PC (and through it an AI agent) install, start and update them over USB or Wi-Fi.
These pages are for anyone who uses the device after [the install](../02-install/README.md).

## What it does

- Shows a menu of tiles: **"Standard"** (the stock firmware) and one tile per app folder `/apps/<NAME>/`. One touch
  starts an item; the "i" corner opens its description.
- Starts a variant of the factory firmware from RAM, without installing it ([patched-firmware.md](patched-firmware.md)).
- Before starting an app: checks the battery, has the ESP module load the app's FPGA design, reads the app's
  calibration from the disk and passes a boot-info block to the app.
- Installs and removes apps and updates itself on request from the PC.
- Asks for a confirmation on the device screen before a loader update, a module firmware update and an app delete.
- Talks to the FPGA only through its own bus code. Before a design load it waits up to 30 s after power-on for the
  ESP module to come up.

What it never does:

- It never writes the SPI NOR flash; it has no NOR write code.
- It writes the internal disk only on a request from the PC while it is in the menu. Nothing is written when an app
  starts. The full list of what it writes: [../09-reference/disk-and-memory.md](../09-reference/disk-and-memory.md).

## Version

| Item | Value |
|---|---|
| Version | 3.0.0 (previous published: 2.6.0) |
| Build string (shown by `info`, used by `--expect-version`) | `mcpscope-ldr70` |
| File | `release/loader/DPOSMCP.BIN`, installed as `/DPOSMCP.BIN` |
| Size | 142 848 bytes |
| sha256 | `9d3e69cb4d8d68831f856606855769fa3036b826f0d69cf3aefa5d41b546f2a8` |
| Source | `mcpscope/loader/src/` |

## Status

Confidence marks are explained in the [root README](../../README.md#confidence-marks).

| Part | State | Numbers | Verified on |
|---|---|---|---|
| Menu, "i" panel, one-touch start, "Standard" | works | stock screen about 1.6 s, then the menu; 8 tiles on a page | 1 unit |
| Pages (more than 8 items), reasons on dimmed tiles, `Power off` after a failed design load | works in the model | — | PC model only |
| Firmware variants from the menu | works | NOR unchanged; no ESP module needed | 1 unit |
| Start an app with its own FPGA design | works | needs the ESP module and battery ≥ 50 % | 1 unit |
| PC link over USB | works | `8888:2222`, vendor class | 1 unit |
| PC link over Wi-Fi | works | TCP 5350 through the ESP module | 1 unit |
| Install and delete apps | works | delete needs a 2 s hold on the screen | 1 unit |
| Loader update over Wi-Fi | works | 8 times; 2.6.0 → 3.0.0 twice | 1 unit |
| Loader update over USB | works | twice, with earlier versions | 1 unit; not verified for 3.0.0 |
| Go back to an older loader by update | works | 3.0.0 → 2.6.0 once, over Wi-Fi | 1 unit |
| Install 3.0.0 by copying through "USB connect" | partly | done 6 times with earlier loader files | not verified for 3.0.0 |
| Screenshot by memory read over USB | works | 1 226 400 bytes per frame | 1 unit |
| Read the SPI NOR flash | not there; the app [Service](service.md) does it | — | — |

## Pages

1. [menu.md](menu.md): the menu, the "i" panel, questions on the screen, "Standard", starting and leaving apps.
2. [pc-tool.md](pc-tool.md): the PC link, the command-line tool, screenshots.
3. [apps.md](apps.md): install, start, roll back and delete an app; what the menu shows for it.
4. [service.md](service.md): check the device, back up its flash, restore its calibration, recovery mode.
5. [patched-firmware.md](patched-firmware.md): start a variant of the factory firmware from the menu.
   Variants: [factory-mcp10.md](factory-mcp10.md), [factory-lcr.md](factory-lcr.md).
6. [own-patched-build.md](own-patched-build.md): add your own patched build.
7. [update.md](update.md): replace the loader with a newer (or older) file.

## Known limits

- No direct switch from one app to another: reboot or power off. A firmware variant is left by power off and on.
- The factory menu item "Disk formatting" erases `/apps` and the loader file 🟡.
- After an app ran with its own FPGA design, power the device off and on before "Standard"
  ([menu.md](menu.md#standard)).
- In "Standard" the PC link accepts only reads and REBOOT.
- The time the menu needs to draw a screen was not measured ❓.
- Over Wi-Fi there is no screenshot. Over USB the Wi-Fi tool cannot check which FPGA design is loaded, so it refuses
  `start Standard` and `loader-update` there; a USB loader update uses `mcpscope/tools/l1/installer.py`
  ([update.md](update.md#over-usb)).
- A loader update has a short window in which a power cut leaves the device in the stock firmware
  ([update.md](update.md#the-remaining-risk)).
- Building the loader and its pin check: [../08-develop/loader-build.md](../08-develop/loader-build.md).
