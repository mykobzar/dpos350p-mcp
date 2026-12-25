# The legacy plugin line

For developers and MCP users who meet the old code in this repository: what the archived plugin line was, where its
code is, how it worked and which of its tools existed. It does not run with the current loader.

**Status: the old launcher and its apps are archived.** The loader's **"Standard"** item runs the stock firmware
*without* the plugin. The plugin itself is built again as the menu variants
[Factory + MCP10](../03-loader/factory-mcp10.md) and [Factory + LCR meter](../03-loader/factory-lcr.md), which use
this MCP server; how it worked under the old launcher is described below.

## Where the code is

| Folder | What |
|---|---|
| `patch/plugin/` | the plugin and old launcher sources: `launcher.c` (old menu), `mcp10.c` (MCP + decoder app), `mcp9.c` (NOR backup), `dummy.c` (stage-0 test plugin), `decode*.c`, `chips.c`, `lcrview.c`, `burst.c`, link code, `fw2.h` / `sigs.h` (stock-firmware addresses and their 8-byte signatures), `old/` (earlier versions) |
| `patch/chips/` | chip descriptions (`*.chip`) for the on-device decoder |
| `patch/doom/` | the DOOM platform layer for the old launcher (`dg_dpos.c`, `syscalls.c`, linker script, `build.sh`). The engine ([doomgeneric](https://github.com/ozkl/doomgeneric), GPL-2.0) is **not included**: `build.sh` takes it from `$DG`. No game data is included; the game reads `/doom/doom1.wad` from the device disk, which you supply. See [THIRD_PARTY.md](../../THIRD_PARTY.md) |
| `host/dposlib/` | the v1 PC library and this MCP server (`mcp_server.py`) with its helpers (`irlib`, `lcr`, `tdr`, `awg`, `logger`, `scope8`, `sim`) |
| `tools/dpos_wav.py` | parser of the stock firmware's `.wav` state file (used by `dpos_save_state_file`) |

## How it worked

- Stage 0 started an older launcher (`/DPOSMCP.BIN`) with a text menu of apps in `/apps/*.BIN`.
- The app "MCP + decoder" (`/apps/MCP10.BIN`) was a **plugin running inside the stock firmware**: it changed the
  firmware's settings variables and called its apply functions from the main loop. The normal oscilloscope screen
  kept working while a PC controlled it; the person at the screen and the agent both changed settings.
- Link: USB (vendor class `8888:2222`, after a patch of the USB descriptors in the `.iso`; about 2 MB/s for frames) or
  Wi-Fi through an earlier ESP firmware.
- Protocol v1; the PC side is `host/dposlib` (`client.py`, `proto.py`, `transport.py`), the same package the current
  server builds on.

## Configuration

```sh
DPOS_PORT=auto python -m dposlib.mcp_server
```

- `DPOS_PORT=auto | usb | wifi | /dev/ttyACM0 | tcp:<host>:<port>` (the last one for the simulator
  `host/dposlib/sim.py`).
- `DPOS_AUTOSTART=<menu item>` started an app from the launcher menu on connect.
- Tools had safety tiers: 0 read, 1 acquisition settings, 2 input path (relays), 3 generator output, 4 debug (only with
  `DPOS_MCP_ENABLE_RAW=1`). Calls of tier 1 and above were written to an audit log (`DPOS_AUDIT_LOG`).

## Tools

| Tool | What it did |
|---|---|
| `dpos_info` | device and plugin identity, protocol version, capabilities, limits |
| `dpos_status` | run/stop, trigger mode, settings and capture counters, sample rate, timebase, battery |
| `dpos_get_config` | both channels (V/div with probe, coupling, bandwidth), timebase, trigger |
| `dpos_screenshot` | device screen 1022 × 600 as PNG |
| `dpos_fetch_waveform` | current record without restart: per-channel statistics in volts, frequency, clipping; arrays in `.npz` |
| `dpos_capture` | single capture: SINGLE → wait → read |
| `dpos_run_control` | run / stop / single / autoset |
| `dpos_set_channel` | channel V/div, coupling, probe, bandwidth, position |
| `dpos_set_timebase` | timebase from the 5 ns … 50 s series |
| `dpos_set_trigger` | trigger mode, edge, source, level |
| `dpos_ui_tap` | tap the screen at (x, y) — universal menu control |
| `dpos_device_measurements` | the device's own 12 automatic measurements per channel |
| `dpos_measure` | measurements on the PC from a record |
| `dpos_fft` | spectrum on the PC: fundamental, harmonics, THD, noise floor, SNR |
| `dpos_report` | PNG + HTML report of a record |
| `dpos_spectrum` | result of the device's built-in spectrum analyser |
| `dpos_fra` | result of the device's built-in frequency-response analyser |
| `dpos_save_state_file` | full device state in its own `.wav` format, saved on the PC |
| `dpos_clocks` | CPU and bus clocks from the clock-control registers (read only) |
| `dpos_burst` | fast burst of records without on-device drawing (2–10× more captures per second) |
| `dpos_scope8_burst` | burst on an early test FPGA design at 950 MS/s, ADC codes with lane correction |
| `dpos_files`, `dpos_file_read` | list / download files of the device disk |
| `dpos_file_install`, `dpos_file_delete` | upload / delete a file (old file copied to the PC first) |
| `dpos_apps`, `dpos_app_start` | launcher menu items; start one |
| `dpos_reboot` | reboot to the launcher menu |
| `dpos_decode_protocols`, `dpos_decode_setup`, `dpos_decode_read`, `dpos_decode_values` | on-device protocol analyser (22 protocols: UART, I²C, SPI, 1-Wire, pulses …) and decoded chip values (BME280, DS3231 …) |
| `dpos_decode_chips_install` | disabled: would have written chip descriptions to the device disk |
| `dpos_generator` | generator: waveform, frequency, amplitude, offset, duty (physical output) |
| `dpos_generator_uart`, `dpos_generator_ir`, `dpos_generator_bus`, `dpos_generator_arb`, `dpos_generator_key` | generator as UART source, IR remote burst, one-wire bus burst, arbitrary waveform / PWM, on-off keying (experiment) |
| `dpos_ir_send`, `dpos_ir_remote` | IR remote codes (NEC, Samsung, RC5 …) from the generator output; learning remote library on the PC |
| `dpos_rf_send` | 433 MHz OOK remote codes (rc-switch protocol 1 / EV1527) through a transmitter module |
| `dpos_tdr` | cable reflectometer: generator → tee → cable, CH1 at the tee |
| `dpos_lcr_measure`, `dpos_lcr_calibrate` | LCR meter on the PC: generator → reference resistor → part; two channels |
| `dpos_lcr_view`, `dpos_lcr_read`, `dpos_lcr_sweep`, `dpos_lcr_cal` | on-device LCR meter app: view, reading, 25-point sweep 100 Hz…1 MHz, open/short calibration |
| `dpos_log_start`, `dpos_log_status`, `dpos_log_stop`, `dpos_log_report` | background logging on the PC with a report |
| `dpos_mem_read` | (debug, tier 4) read DRAM |

Other apps of the old launcher: a drawing demo and **DOOM** (it ran on the test unit; you need your own WAD file and the
doomgeneric engine). They depended on the old launcher and the stock firmware's file functions.

## NOR backup with the old plugin

The current way to back up the SPI NOR flash is the app Service ([../03-loader/service.md](../03-loader/service.md)).
This older way reads it without Service.

The loader itself has no NOR read command. The other reader in this repository is the older plugin `patch/plugin/mcp9.c`
(command `NOR_READ`, read only), run for a while in place of the loader. `tools/nor_backup.py` reads the full 2 MB
through it twice and saves the dump only if both reads are equal. On the test unit this gave a dump whose firmware area
equalled the patched `.iso` and whose calibration area was the unit's own.

This part needs stage 0 on the device, so do it after [../02-install/3-stage0.md](../02-install/3-stage0.md), before
[../02-install/4-loader.md](../02-install/4-loader.md) or with the loader file temporarily replaced. It also needs the
ARM toolchain ([../02-install/1-pc-setup.md](../02-install/1-pc-setup.md#4-arm-toolchain)).

1. Build the old plugin and pack it:
   ```sh
   cd patch/plugin && sh build.sh mcp9.c && cd ../..
   mkdir -p build/nor
   .venv/bin/python tools/mkplugin.py pack patch/plugin/plugin.bin patch/plugin/plugin.syms build/nor/DPOSMCP.BIN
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
   `patch/build/DPOS350P-MCP-loader-v2.iso` (where [../02-install/3-stage0.md](../02-install/3-stage0.md) writes it). If that file is
   missing, the compare step fails after the dump has already been saved. A comparison with a third-party dump is
   skipped when that dump is absent.
5. Put the loader back as `/DPOSMCP.BIN` ([../02-install/4-loader.md](../02-install/4-loader.md)).

**Never write a NOR dump from another unit into yours.** Its calibration belongs to that unit.

## Why the current line is faster

The plugin shared the CPU with the stock firmware and was limited by it: the frame rate of the stock acquisition loop,
the stock FPGA design, and USB through the stock driver. A current app replaces the firmware while it runs and uses its
own FPGA design: 2 151 full frames/s and about 45 MB/s, against tens of frames per second and about 2 MB/s.
Current server: [06-mcp](../06-mcp/README.md).
