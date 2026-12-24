# How the parts fit together

For every reader: how the stack reaches its goal, what each of its six parts does, what changes in your device, and
what works without the ESP module.

## The goal and how the parts serve it

The goal is a universal instrument: each function is a separate app started from a menu on the device, an app may
bring its own FPGA design, and the stock oscilloscope stays untouched and always available. Wi-Fi is added, the
device is controlled from a PC, and AI agents can operate it through MCP.

| Goal | Part that serves it |
|---|---|
| start functions as separate apps | [stage 0](#1-stage-0-inside-the-stock-firmware-in-spi-nor) starts the [loader](#2-the-loader-dposmcpbin-on-the-internal-disk); the loader starts [app folders](#3-app-folders-appsname) |
| keep the stock oscilloscope untouched and always available | stage 0 changes one call in the stock firmware; touch at power-on or the menu item "Standard" runs the stock firmware; NOR, the stock calibration and the FPGA flash are never written |
| own FPGA design per app | [FPGA designs](#4-fpga-designs) in the app folder, loaded into SRAM only; power-off brings the stock design back |
| Wi-Fi | [the ESP module](#5-the-esp-module-optional-hardware-add-on) |
| control from a PC and by AI agents | [PC side](#6-pc-side): Python library and MCP server |

![Block diagram of the stack: stage 0 in the stock firmware, the loader, app folders, FPGA designs, the ESP module and the PC side](../../images/architecture.svg)

*The parts of the stack and how they connect (drawing, not to scale).*

The stack has six parts. Each can be replaced or rolled back without touching the parts below it. After the
one-time install of stage 0 **nothing writes the SPI NOR**, with one exception: `Restore` in the app Service puts back
this unit's own calibration.

## 1. Stage 0 (inside the stock firmware, in SPI NOR)

- A small addition (484 bytes of code) to the official FNIRSI update file `DPOS350P-FNIRSI-2025619.iso`. A tool on your
  PC places it in a 4 KB all-zero gap of the stock image and replaces one call in the firmware main loop. You supply the official file; it is
  never shipped.
- It is installed **once**, with the device's own stock updater.
- At power-on the stock firmware starts as usual. For the first 60 frames (about 1.6 s) stage 0 only watches the touch
  screen. **If you touch the screen, the device stays in the stock firmware**: this is the main way back.
- Otherwise stage 0 reads `/DPOSMCP.BIN` from the internal disk, checks it and runs it. A missing, empty or truncated
  file, or one with a wrong body checksum, is skipped and the device stays stock. A damaged *header* is not rejected
  (see [safety.md](safety.md#remaining-risks)).

Install: [02-install/3-stage0.md](../02-install/3-stage0.md).

## 2. The loader `/DPOSMCP.BIN` (on the internal disk)

- A menu on the device screen: **"Standard"** (the unchanged stock oscilloscope) and one tile per app folder in
  `/apps/`. One touch starts it. To change the app, reboot and start another one.
- Before it starts an app, the loader checks the battery, has the ESP module load the app's FPGA design, reads the
  app's calibration files and passes a boot-info block to the app.
- It installs and removes apps and updates itself over USB or Wi-Fi. **Updating the loader, replacing the ESP module
  firmware and deleting an app need a confirmation on the device screen.**
- It never writes the SPI NOR. It writes only files on the internal disk, and only on a request from the PC.

Use: [03-loader/README.md](../03-loader/README.md).

## 3. App folders `/apps/<NAME>/`

An app is a bare-metal program that takes over the whole device while it runs (it replaces the stock firmware). To
leave an app, reboot or power off.

| File | Purpose |
|---|---|
| `APP.BIN` | the program for the CPU |
| `APP.INF` | text description: name, version, which FPGA designs it uses and which one is the default |
| `ICON.A4`, `ABOUT.TXT` | menu icon and description for loader 3.0.0 |
| `ICON.565` | menu icon of loader 2.6.0 and older |
| `FPGA/<USERCODE>.FPG` | FPGA design files, named by their 8-hex-digit USERCODE (for example `0000F2FA.FPG`) |
| `CAL/<SID>_<build>.cal` | calibration of *this* device (CPU serial number SID) for one FPGA build |

Apps today: the scope app `C1TEST` ([05-scope](../05-scope/README.md)), `RADIO` ([07-radio](../07-radio/README.md)) and
`SERVICE` ([03-loader/service.md](../03-loader/service.md)), which has no FPGA design of its own.
Full folder format: [08-develop/app-folder.md](../08-develop/app-folder.md).

**The device is self-contained:** calibration and FPGA designs live on the device's disk, the ESP module stores no
device data, and the PC keeps no state about the device.

## 4. FPGA designs

- After power-on the FPGA always holds the **stock** design, from its own configuration flash. That flash is never
  written. An app's design is loaded **into FPGA SRAM only** and is gone at power-off.
- All designs of this stack share one base (`mcb_*` modules: clocks, register bus with 16-bit addresses, power and
  button handling, ADC lane receivers, output to the CPU, generator). On top of it sit the kinds:

  | Kind | USERCODE | What |
  |---|---|---|
  | BASE | `0xF1xx` | test design |
  | FAST | `0xF2xx` (released: `0xF2FA`) | full-rate frames in FPGA memory, edge trigger, generator; used by the scope app |
  | RADIO | `0xF6xx` (released: `0xF603`) | receiver front end for the RADIO app |
  | STREAM | — | continuous streaming; not there |

- Every design reports a capability table (kind, frame depth, trigger kinds, which blocks exist). The app and the PC
  read it instead of assuming features.
- Loading takes 2.8–3.8 s. The **ESP module** does it over JTAG; the CPU cannot. While the design is replaced, the
  FPGA lets go of the power-hold line, so the module also holds the power button with a transistor switch.

Details: [08-develop/fpga-fast.md](../08-develop/fpga-fast.md).

## 5. The ESP module (optional hardware add-on)

A XIAO ESP32-C5 board fitted inside the case and wired to the CPU (SPI, reset), the FPGA JTAG pins, the power button
and the fan. It gives:

- Wi-Fi control of the loader and the apps (TCP port 5350 for control frames, UDP for data);
- loading of FPGA designs over JTAG, with the power-button switch held during the load.

**Without the module** you can still install stage 0 and the loader, and run over USB apps that use the stock FPGA
design 🟡 (by design; never tried, because the test unit has the module fitted). **Apps with their own FPGA design (the
scope app, RADIO) need the module.** Fitting it means opening the case and soldering: [04-esp32](../04-esp32/README.md).

## 6. PC side

- `host/dposlib` — transport (USB, Wi-Fi) and control frames.
- `host/dpos2` — protocol v2: data blocks (`DPS2`), a native C receiver for USB and UDP, series reader, calibration
  file reader.
- `host/dpos2/mcp2` — the **MCP server** for AI agents. It builds its tools from the app's own description
  (`GET_CAPS`), so a tool that the running app or FPGA design cannot serve answers with the reason.

Details: [06-mcp](../06-mcp/README.md).

## Current line and legacy line

An older line ran a plugin *inside* the stock firmware, with the stock FPGA design and the PC server
`dposlib.mcp_server`. It is archived: the current loader does not run it, and "Standard" starts the stock firmware
without it. Description: [10-legacy](../10-legacy/README.md).
