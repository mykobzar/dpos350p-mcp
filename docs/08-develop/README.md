# Add your own function to the device

The device is meant to be a universal instrument. Each function is a separate app that you start from the loader menu.
An app may bring its own FPGA design. The stock oscilloscope mode, "Standard", stays untouched and is always available.
This part is for developers who want to add such a function: write an app, if needed write an FPGA design for it, build
both, check them, and hand them to the loader. It also covers building the loader itself. It assumes C, bare-metal ARM,
Verilog and Python.

Everything here was verified on one unit, the test unit. Confidence marks are explained in the [root
README](../../README.md#confidence-marks).

## How a new function fits in without breaking "Standard"

- Your app lives in its own folder `/apps/<NAME>/` on the internal disk. The loader writes it there; nothing else on the
  device changes.
- Your FPGA design is loaded into FPGA SRAM only, by the ESP module, when the loader starts your app. The FPGA's own
  flash keeps the stock design, and it comes back at the next power-off.
- Your app never writes the SPI NOR, the stock calibration or the FPGA flash ([device-rules.md](device-rules.md#never)).
  So after a power cycle "Standard" starts exactly as before.
- The PC and AI agents reach your app over USB or Wi-Fi with the same protocol as the scope app
  ([protocol.md](protocol.md)).

Two real apps use everything described here: the scope app `C1TEST` with the FAST design
(`mcpscope/tools/c1/app/apps/c1test/main.c`, see [../05-scope/](../05-scope/README.md)) and the RADIO app with its own
design (`radio/`, see [../07-radio/](../07-radio/README.md)).

## What an app is

An app is a bare-metal ARM program. The loader shows it as a tile in its menu and jumps to it. From the jump on, the app
owns the whole device:

- its own vectors, stacks, MMU table and memory;
- no calls into the stock firmware or the loader;
- no way back except a reboot or power-off.

## Life of an app

```text
PC:     build.py / mk.sh ──► APP.BIN (+ FPGA/*.FPG, ICON.565) ──► APP.INF (sums) ──gate_c1.py──► "passed"
                                                                           │
            install over USB or Wi-Fi (the loader writes /apps/<NAME>/…, APP.INF last)
                                                                           ▼
device: loader menu ── one touch / APP_START ──► check APP.INF + APP.BIN ──► FPGA design via the ESP module (JTAG, SRAM)
        ──► identify the design ("S9") ──► calibration from CAL/ ──► boot-info block "DBI1" at 0x43700000
        ──► jump to 0x43800000 ──► start.S ► core_start() ► app_main()  … until sys_reset() / power_off() / watchdog
```

## What to read

| You want to | Read |
|---|---|
| know what an app may and may not do on the device | [device-rules.md](device-rules.md) |
| lay out an app folder: `APP.INF`, `APP.BIN`, icons and description, designs, calibration | [app-folder.md](app-folder.md) |
| know the memory, link script and CPU state your app starts with | [app-runtime.md](app-runtime.md) |
| use the bare-metal core: screen, touch, battery, links, FPGA access | [core-library.md](core-library.md) |
| build, pack and pin-check an app; ship an FPGA design with it | [app-build-and-check.md](app-build-and-check.md) |
| start from the smallest possible app | [example-app.md](example-app.md) |
| understand the FAST FPGA design of the scope app | [fpga-fast.md](fpga-fast.md) |
| build an FPGA design and run its pin check | [fpga-build-and-check.md](fpga-build-and-check.md) |
| talk to an app from the PC | [protocol.md](protocol.md) |
| build and check the loader | [loader-build.md](loader-build.md) |
| build the ESP module firmware | [../04-esp32/5-firmware.md](../04-esp32/5-firmware.md) |
| run the PC-side test suites | [tests.md](tests.md) |

Installing a finished app folder on the device is a user task: [../03-loader/apps.md](../03-loader/apps.md).

## Every build is pin-checked before it goes to the device

There is no schematic of the device. A wrong pin direction, or two outputs driving the same line, can damage it. So
every build of an app, an FPGA design, the loader or the ESP module firmware passes a pin-and-direction check on the PC
before it is installed. The tools call this check the "gate". A build that does not pass is not installed.

What the checks cover:

- all 148 FPGA I/O pins: name, direction and drive match the reference pin file (the `.cst` file is byte-identical);
- the conditions under which the FPGA drives CPU port E (only one side may drive the shared bus at a time);
- the pin state after a design load, the power-hold line and the power button behaviour;
- a timing margin of at least 5 % at the highest clock;
- bit-exact simulation of the design against a reference;
- a rebuild gives the same file, byte for byte;
- after the first load of a new design on the device: a JTAG snapshot of all pin directions. On the test unit, 144 pins
  were compared in every session, with 0 differences ✅.

For CPU programs (apps and the loader) the check also lists every write to a CPU port register, compares it with the pin
table in [device-rules.md](device-rules.md), and runs a model of the port E bus rules.

Have a second person rerun the check and read its output before a build goes to the device.

| Build | Its check |
|---|---|
| app | [app-build-and-check.md](app-build-and-check.md#the-pin-check) |
| FPGA design | [fpga-build-and-check.md](fpga-build-and-check.md) |
| loader | [loader-build.md](loader-build.md) |
| ESP module firmware | [../04-esp32/8-verification.md](../04-esp32/8-verification.md) |

## Tool locations

All builds run on a Linux PC. The tools find their toolchains through these environment variables:

| Variable | Used by | Meaning | Default |
|---|---|---|---|
| `TC` | `mk.sh`, the loader's `build.sh` | ARM compiler prefix | `~/opt/arm-gnu-toolchain-14.2.rel1-x86_64-arm-none-eabi/bin/arm-none-eabi-` |
| `ARM_TC` | `tools/armtc.py`, used by `build.py` and the pin checks (they ignore `TC`) | root folder of the ARM toolchain | `~/opt/arm-gnu-toolchain-14.2.rel1-x86_64-arm-none-eabi` |
| `DPOS_DATA` | `build.py`, the pin checks, FPGA benches | data folder; temporary build folders go to `$DPOS_DATA/scratch/` and are deleted after each run | `~/dpos-data` |
| `GOWIN_HOME` | FPGA build | the Gowin EDA `IDE` folder | none |
| `GOWIN_LIBS` | FPGA build | the Gowin library folder | none |
| `IV` | FPGA simulation benches | folder with `iverilog` and `vvp` | `~/opt/fpga/oss-cad-suite/bin` |
| `PRIM` | FPGA simulation benches | Gowin `prim_sim.v` (not in the repository) | none |

The ARM toolchain is Arm GNU Toolchain 14.2.Rel1 (`arm-none-eabi`, x86_64 Linux host). How to install it:
[../02-install/1-pc-setup.md](../02-install/1-pc-setup.md).

## Pages

1. [device-rules.md](device-rules.md) — pins, FPGA bus and register rules, what never to do, disk, battery, leaving an
   app.
2. [app-folder.md](app-folder.md) — `/apps/<NAME>/` and its files, name rules, limits, app states.
3. [app-runtime.md](app-runtime.md) — memory map, link script, CPU state at entry, the boot-info block.
4. [core-library.md](core-library.md) — the bare-metal core: API by area and the main-loop pattern.
5. [app-build-and-check.md](app-build-and-check.md) — build, pack, pin check, ship an FPGA design.
6. [example-app.md](example-app.md) — a minimal app skeleton (not built).
7. [fpga-fast.md](fpga-fast.md) — the FAST design: blocks, registers, clocks.
8. [fpga-build-and-check.md](fpga-build-and-check.md) — Gowin toolchain, build, FPGA pin check tools.
9. [protocol.md](protocol.md) — app ↔ PC protocol 2.4.
10. [loader-build.md](loader-build.md) — build the loader and run its checks.
11. [tests.md](tests.md) — PC test suites and what a fresh clone cannot run.
