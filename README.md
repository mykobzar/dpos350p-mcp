# Open firmware stack for the FNIRSI DPOS350P

This project turns the **FNIRSI DPOS350P** handheld oscilloscope into a universal instrument. Each function is a
separate app that you start from a menu on the device, and an app may bring its own FPGA design. The stock oscilloscope
stays untouched and is always available from the menu ("Standard"). A small Wi-Fi module is added, and the device can be
controlled from a PC and, through the Model Context Protocol (MCP), by AI agents.

The device: Allwinner R11 CPU, Gowin GW1N-9 FPGA, 2 × 350 MHz inputs, built-in generator. Not affiliated with FNIRSI.
Use at your own risk: read [Safety](#safety) first.

## Get started

Read [Safety](#safety) first.

**You need:**

- a DPOS350P and a USB-C data cable;
- a PC with a web browser. The loader menu and Service are installed with a browser page and a file manager; the
  other instructions and the tools are written for **Linux** and its command line;
- **your own copy of the official update file** `DPOS350P-FNIRSI-2025619.iso`. You download it from FNIRSI yourself;
  no FNIRSI file is in this repository. The install puts the stock firmware of 2025-06-19, with a small addition, on
  the device in place of whatever version it has now, and the tools accept only this file;
- for the oscilloscope driven from a PC, for RADIO and for Wi-Fi: **opening the case and soldering** a XIAO ESP32-C5
  board inside it (the ESP module). The loader menu, Service and the variants of the factory firmware need no soldering.

| Level | You get | Needs | Start |
|---|---|---|---|
| 1 | the loader menu; the stock oscilloscope stays as "Standard" | the PC, the cable and your official file; no soldering | [the browser page](https://mykobzar.github.io/dpos350p-mcp/), [docs/02-install](docs/02-install/README.md) |
| 2 | the Service app (device check, flash backup, calibration save and restore) and variants of the factory firmware started from the menu | level 1; Service comes in the starter pack of level 1; the variants and the other apps come from [the page "Add a program"](https://mykobzar.github.io/dpos350p-mcp/apps/) | [docs/03-loader/add-a-program.md](docs/03-loader/add-a-program.md), [docs/03-loader/service.md](docs/03-loader/service.md), [patched-firmware.md](docs/03-loader/patched-firmware.md) |
| 3 | Wi-Fi and apps with their own FPGA design: the oscilloscope driven from a PC, RADIO | level 1; **opening the case and soldering** the board; its firmware is written from [a browser page](https://mykobzar.github.io/dpos350p-mcp/esp/) | [docs/04-esp32](docs/04-esp32/README.md) |
| 4 | the oscilloscope driven by a program or an AI agent (MCP) | level 3 | [docs/05-scope](docs/05-scope/README.md), [docs/06-mcp](docs/06-mcp/README.md) |

Level 1 writes the firmware flash once, with the device's own updater, and only the one
patched file whose sha256 the project publishes; [a page in your browser](https://mykobzar.github.io/dpos350p-mcp/) or one command
makes it from the official file. You can undo it by installing the original file again. When the oscilloscope screen
is back after that update, the second step is a copy: the starter pack from the same page, with the loader and
Service, goes to the device's disk ([docs/02-install/4-loader.md](docs/02-install/4-loader.md)). Both steps, key by
key, without the command line: [Windows](docs/02-install/windows.md), [macOS](docs/02-install/macos.md). Stop after
any level: each one works without the next.

The four levels step by step, with what each needs and changes: [docs/get-started.md](docs/get-started.md).

## Where to start

| You want to … | Start at |
|---|---|
| install stage 0 and the loader, use "Standard" and apps, go back to stock | [docs/02-install](docs/02-install/README.md) |
| fit the ESP module (parts, wiring, firmware, checks) | [docs/04-esp32](docs/04-esp32/README.md) |
| capture data from a PC or an AI agent | [docs/05-scope](docs/05-scope/README.md), then [docs/06-mcp](docs/06-mcp/README.md) |
| listen to FM or DAB+ on the scope | [docs/07-radio](docs/07-radio/README.md) |
| write an app or an FPGA design | [docs/08-develop](docs/08-develop/README.md) |
| install the prebuilt files without building them | [release/README.md](release/README.md) |
| understand the parts first | [docs/01-overview](docs/01-overview/README.md) |
| look up hardware, flash, disk and memory facts | [docs/09-reference](docs/09-reference/README.md) |

The full map of the documentation, with a reading order for each reader: [docs/README.md](docs/README.md).

## How the parts serve the goal

- **Separate apps, stock mode kept.** Stage 0, a small addition to the official firmware (484 bytes of code), starts the
  **loader** at power-on. The loader's menu offers "Standard" (the unchanged stock oscilloscope) and one tile per app
  folder; one touch starts it. An app owns the device until you reboot; the stock oscilloscope keeps working as before.
  Its calibration is written only if you restore your own copy in the app Service.
- **Own FPGA designs per app.** An app folder can carry FPGA designs. They are loaded into the FPGA's SRAM only, so
  every power-off brings the stock design back.
- **Wi-Fi.** The ESP module (a XIAO ESP32-C5 board inside the case) gives the Wi-Fi link and loads the FPGA designs
  over JTAG.
- **PC and AI agents.** A Python library talks to the apps over USB or Wi-Fi; an MCP server on top of it lets an AI
  agent run the scope and read its data at full speed.

![Block diagram of the stack: stage 0 in the stock firmware, the loader, app folders, FPGA designs, the ESP module and the PC side](images/architecture.svg)

*The parts of the stack and how they connect (drawing, not to scale).*

## What you get

Three apps exist today: the scope app (driven from a PC or an AI agent) and RADIO (an FM/DAB+ receiver), each with its
own FPGA design, and Service (checks, backup and calibration of the device), which needs no ESP module. The menu also
starts **patched builds of the factory firmware** without installing them: the
changes are applied in RAM, the flash is never written, and a power cycle brings the menu back.

| Part | What it does | Docs |
|---|---|---|
| **Stage 0** | a small addition to the official firmware, installed once with the device's own updater. At power-on: touch the screen → stock firmware; otherwise → the loader | [docs/02-install](docs/02-install/README.md) |
| **Loader** (`/DPOSMCP.BIN`) | a menu on the device: **"Standard"** (the unchanged stock oscilloscope) and one tile per app folder, with an "i" panel that describes the app. Installs apps and updates itself over USB or Wi-Fi, with an on-screen confirmation for risky steps | [docs/03-loader](docs/03-loader/README.md) |
| **Apps** (`/apps/<NAME>/`) | bare-metal programs for the CPU, each in its own folder with its FPGA designs and this device's calibration. A core library and an example app for your own | [docs/08-develop](docs/08-develop/README.md) |
| **FPGA designs** | Verilog designs loaded into the FPGA's SRAM (never into its flash): **FAST** (full-rate frames, trigger, generator) and **RADIO** | [docs/08-develop/fpga-fast.md](docs/08-develop/fpga-fast.md) |
| **ESP module** (hardware add-on) | a XIAO ESP32-C5 board fitted inside the case: Wi-Fi control and the JTAG loader for FPGA designs. **Needed for every app with its own FPGA design** | [docs/04-esp32](docs/04-esp32/README.md) |
| **Scope app, PC library, MCP server** | an oscilloscope driven from a PC or an AI agent: series of up to 1 024 frames at 800–1000 MS/s, 2 151 frames/s, upload at about 45 MB/s | [docs/05-scope](docs/05-scope/README.md), [docs/06-mcp](docs/06-mcp/README.md) |
| **RADIO app** | FM receiver with RDS and DAB+ receiver on the oscilloscope: antenna into CH2, sound from the generator output, touch control, no PC needed | [docs/07-radio](docs/07-radio/README.md) |
| **Service app** | checks the device, backs up the firmware flash to the internal disk or the PC, saves and restores this unit's calibration, starts the CPU's USB recovery mode (FEL) without opening the case. No ESP module needed | [docs/03-loader/service.md](docs/03-loader/service.md) |
| **Patched factory firmware** | builds of the factory firmware with changes, started from the menu: patched in RAM, the flash never written, no ESP module needed. Two variants (Factory + MCP10: protocol analyzer and PC link; Factory + LCR meter) and a guide for your own builds | [docs/03-loader/patched-firmware.md](docs/03-loader/patched-firmware.md), [own-patched-build.md](docs/03-loader/own-patched-build.md) |

![Loader 3.0.0 menu with seven tiles: Standard, PC oscilloscope, Factory + LCR meter, Factory + MCP10, a third-party patched build, RADIO and Service](images/loader-menu.png)

*The loader 3.0.0 menu with apps and patched firmware builds, screenshot from the device. One touch on a tile starts
it.*

## Status

State as of 2026-12-24. Everything was verified on **one unit** (the test unit, stock firmware 2025-06-19).
Full table with conditions: [docs/01-overview/status.md](docs/01-overview/status.md).

| Part | State | Key numbers |
|---|---|---|
| Stage 0 + loader 3.1.0 | works | 2.6.0 → 3.0.0 and back, and 3.0.0 → 3.1.0, over Wi-Fi with on-screen confirmation; "Standard" starts the stock firmware |
| Patched factory firmware from the menu | works | variants built on your PC, started from RAM, flash unchanged; [docs/03-loader](docs/03-loader/patched-firmware.md) |
| Service app 1.0 | works | flash backup equal in two reads; calibration restored, the whole 2 MB flash equal to the backup afterwards; recovery mode entered and left twice |
| ESP module firmware | works | FPGA design load 2.8–3.8 s; Wi-Fi data 8.36–8.47 MB/s (measured with firmware 0.15.0). Released version: 0.16.0, with no password built in, written from a browser page |
| Scope app `C1TEST` 0.2.0 + FAST `0xF2FA` | works, CH1 only | 800–1000 MS/s, 8 bit; 2 151 full frames/s; up to 1 024 frames per series; USB upload 45.20 MB/s; trigger position right on 1 000 of 1 000 frames |
| ADC quality vs stock firmware | works | at 950 MS/s not worse on 8 of 8 lanes, 0 missing codes; full-scale sine within limits on 8/8 lanes at 800 and 850 MS/s, 7/8 at 950, 4/8 at 1000 |
| PC library + MCP server | works | settings and series of 500 frames over Wi-Fi and over USB, 0 doubtful frames; USB series upload through MCP 44.72–44.74 MB/s |
| RADIO app 0.1.0 | works | FM: 20–23 stations, RDS, C/N up to 29.8 dB; DAB+: ensemble 7B with 12 services, AAC OK 100 % |
| Not there | — | second channel, other trigger kinds, 6/4-bit modes, waveform screen on the device, design switch without a power cycle, continuous-stream design (STREAM) |

## Safety

- **Verified on one unit only.** Your unit may differ in board revision, ADC batch or firmware version.
- **This can make your device unusable.** Most failures are undone by a power cycle, by touching the screen at
  power-on (stock firmware), or by the stock firmware's "USB connect" mode. A hang in the code that runs right after
  the boot ROM can only be fixed through the CPU's FEL mode, which needs the case opened.
- **Never erase SPI NOR `0x1EB000`–`0x1FFFFF`.** It holds this unit's factory calibration and settings, and
  nothing can restore it except your own backup. One function of this stack writes there: `Restore` in
  [Service](docs/03-loader/service.md), which puts back this unit's own saved calibration.
- The firmware area of the SPI NOR is written only by the **stock updater**, once, to install stage 0, and only after
  the stage-0 emulation passed on that exact `.iso`. The FPGA's configuration flash is never written. No FNIRSI file
  is shipped:
  you supply your own official update file (`DPOS350P-FNIRSI-2025619.iso`).
- Every FPGA design, CPU program and ESP firmware passes a **pin-and-direction check** (the pin check) before it goes
  to the device. If you change them, keep doing it.
- Fitting the ESP module means opening the case and soldering.

What never to do, battery rules and remaining risks: [docs/01-overview/safety.md](docs/01-overview/safety.md).
Every way back: [docs/01-overview/recovery.md](docs/01-overview/recovery.md).

## Confidence marks

The documentation marks how a statement is known:

- ✅ verified on the test unit, or by a byte-exact check;
- 🟡 from analysis, a model, simulation or a community source, not re-checked on hardware;
- ❓ unknown or open.

## Repository layout

Run every command from the repository root. The tools find each other by these paths (`python3 -m mcpscope.tools…`,
the pin checks import `tools/armtc.py`, `tools/nor_backup.py` imports `host/dposlib`, and so on).

| Folder | Content |
|---|---|
| `release/` | **prebuilt files**: stage-0 code, loader `DPOSMCP.BIN` 3.1.0, the `C1TEST`, `RADIO` and `SERVICE` app folders, `SHA256SUMS`; see [release/README.md](release/README.md) |
| `patch/loader/` | stage 0 sources (the small addition to the stock firmware) |
| `tools/` | `.iso` checker and patcher (`fnirsi_iso.py`, `mkpatch.py`), the one command that makes the patched `.iso` and runs the stage-0 emulation on it (`make_stage0_iso.py`), the emulator (`plugin_emu.py`), SPI NOR backup (`nor_backup.py`), app packer (`mkplugin.py`), toolchain helper (`armtc.py`), JTAG pin reader, MCP acceptance runner |
| `mcpscope/loader/` | the loader: sources (`src/`), PC-side models (`host/`), tests, pin check (`check/`) |
| `mcpscope/tools/c1/app/` | the app core library and the scope app `C1TEST`: core (`core/`), FatFs (`ff/`), the app (`apps/c1test/`), build, checks, tests |
| `mcpscope/tools/service/` | the Service app (`app/`) and its PC programs (`pc/`) |
| `mcpscope/tools/` | PC tools: loader link and installers (`l0`–`l4`), menu icons and descriptions of the apps (`l3/appfolders`), Wi-Fi tool (`wifi`), ESP module tools (`l2`, `m0`), device scenarios and calibration (`c1/scen`), FPGA pin check and simulation (`c1/pins`, `c1/firstload`, `c1/sim`, `f1`, `f2`) |
| `mcpscope/fpga/` | FPGA designs: shared base and FAST (`fast/`) |
| `mcpscope/esp/` | ESP module firmware 0.16.0; the release build tool is `mcpscope/tools/release/` |
| `mcpscope/ref/` | reference records of the released builds (hashes, pin-check records) |
| `patch/fpga/scope/` | FPGA pin constraint files |
| `host/` | Python library (`dposlib`), protocol v2, native receiver and MCP server (`dpos2`), tests, `requirements.txt`, udev rule |
| `dpos350p/` | the ESP wiring-sheet script and the FPGA package and boundary-scan fact tables used by the pin check |
| `patch/plugin/`, `patch/doom/`, `patch/chips/`, `fw/`, `fpga/scope9/` | the archived **legacy line** (plugin inside the stock firmware, old launcher, DOOM port, decoder chip files) and small pieces the current code still imports; see [docs/10-legacy](docs/10-legacy/README.md) |
| `radio/` | the RADIO app (separate licence, GPL-2.0) |
| `third_party/` | licence texts of included third-party parts |
| `docs/`, `images/` | documentation and its drawings and screen captures |

## Licences

- The project's own code and documentation: **MIT** (see [LICENSE](LICENSE)).
- `radio/`: **GPL-2.0** (see [radio/LICENSE](radio/LICENSE)).
- Third-party code included, each under its own licence: FatFs (ChaN), TJpgDec (ChaN), faad2 (GPL-2.0-or-later, in
  `radio/`), the Terminus font (SIL OFL 1.1) and a derivative of Ubuntu Condensed (Ubuntu Font Licence 1.0) as
  generated bitmaps. Full list with versions and sources:
  [THIRD_PARTY.md](THIRD_PARTY.md).
- Not included and never redistributed: FNIRSI firmware or update files, NOR dumps, the Gowin primitive simulation
  models, datasheets.

## Credits

The project stands on public work by others. Used as sources of facts, algorithms or reference — no code copied
unless stated:

- **mkubi — [FNIRSI-DPOS350P-Hack](https://github.com/mkubi/FNIRSI-DPOS350P-Hack)** and its fork by **fk0815**:
  hardware notes, the CPU↔FPGA bus on port E, the update-file checksum algorithm (used in the `.iso` checker), FEL
  notes. mkubi's [FNIRSI-DPOS350P-Boot](https://github.com/mkubi/FNIRSI-DPOS350P-Boot) was studied as an
  alternative boot approach.
- **pecostm32 — [FNIRSI-1013D-1014D-Hack](https://github.com/pecostm32/FNIRSI-1013D-1014D-Hack)**: the FNIRSI
  firmware architecture and the same checksum family.
- **The EEVblog DPOS350P thread**, in particular **onefabis**, whose public NOR dump made the boot-chain analysis
  possible (the dump is not redistributed), and the members who posted board photos and chip markings.
- **masterbender**: FEL mode through the SPI/FEL header, flash reads and writes with `xfel`, and the way into FEL without
  opening the case, verified on another unit ([issue 1](https://github.com/mykobzar/dpos350p-mcp/issues/1)).
- **mikljohansson — [fnirsi-1013d-mcp](https://github.com/mikljohansson/fnirsi-1013d-mcp)** (GPL-3): the idea and
  architecture of an MCP server for a FNIRSI scope; no code taken.
- **YosysHQ OSS CAD Suite, nextpnr and [Apicula](https://github.com/YosysHQ/apicula)**: early open-toolchain builds
  for the GW1N-9C and reading of Gowin bitstreams in the project's checks.
- **[openFPGALoader](https://github.com/trabucayre/openFPGALoader)**: reference for the Gowin JTAG SRAM
  configuration sequence implemented in the ESP firmware.
- **ChaN — [FatFs](https://elm-chan.org/fsw/ff/)**; **Terminus font**.
- Linux, U-Boot and TinyUSB Allwinner drivers, as register references for the USB and camera interfaces.
- `xfel` (FEL tool) is the community's recovery path; the project has not needed it.
