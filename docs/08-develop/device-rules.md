# What an app must never do

This page lists the hardware rules every app (and every other CPU program) must keep so that it cannot damage the device
or lose its factory data. It is for developers. The pin checks on [app-build-and-check.md](app-build-and-check.md)
enforce most of these rules automatically, but you must know them to write code that passes.

There is no schematic of the device. The pin facts below come from datasheets, the stock firmware's behaviour, a
third-party pin table and probing on the test unit. Where nothing is known, the rule is **input only, do not touch**.

## CPU pins (Allwinner R11 / V3s)

| Pins | Connected to | Allowed |
|---|---|---|
| **PE6, PE7, PB0…PB10, PG8…PG13** (19 pins) | **unknown** ❓ | **input only, never configure** |
| **PE22, PE24** | touch controller ready (INT) and reset (RST); which is which is ❓ (sources disagree) | **never touch**: not the direction (`PE_CFG2/3`), not the level (a `PE_DAT` write must keep bits 22 and 24), not the pull (`PE_PUL1`) |
| PE0…PE3, PE8…PE15 | the FPGA parallel bus (strobe/control and data D0…D7) | only by the bus rules below, through `core/fpga_bus.c` |
| PE1 | FPGA pin 168 (direction of the bus) | output |
| PE20, PE21 | I²C of the clock chip MS5351M | like the stock firmware: output; SDA input while the chip answers |
| PG6, PG7 | I²C of the touch controller | like the stock firmware; the only write to the controller is `0x814E = 0` |
| PC0…PC3 | SPI: SPI NOR **and** the ESP module (PC2 = NOR chip select) | CS, CLK, MOSI output; MISO input only; **keep NOR CS high** |
| PF0…PF5 | internal disk SD-NAND (after reset: CPU JTAG function) | only function 2 (SDC0) with pull-up, and only for the calibration write in [Disk writes](#disk-writes) |
| port D (PD0…PD21) | display; line mapping not analysed ❓ | do not touch; the stock firmware set it up |
| special pins (USB, MIPI, audio, boot select) | — | do not touch |

Paths on this page are under `mcpscope/tools/c1/app/` unless they start otherwise.

### Why PE22 and PE24 matter most

The way back from any app is to power on while touching the screen: the stock firmware then skips the loader
([../01-overview/recovery.md](../01-overview/recovery.md)). That needs the touch controller (GT911 on `PG6`/`PG7`, with
`PE22`/`PE24`) in the state the stock firmware expects. No program in this project changes `PE22`/`PE24`, and the only
write to the touch controller is the status clear `0x814E = 0`. The pin check verifies both for every CPU build.

### FPGA pins an FPGA design must leave alone

Five FPGA pins are not fully known. Pins 8 and 10 go to a protection chip: never describe them in a design. Pins 42, 170
and 171 are inputs with pull-down. See [fpga-build-and-check.md](fpga-build-and-check.md).

## The FPGA bus on port E

Both the CPU and the FPGA can drive D0…D7 and PE0/PE2/PE3. A clash means two outputs fighting. Five rules prevent it.
The bus checker reports them as `PE1`…`PE5` (the sources write `P-E1`…`P-E5`).

1. **Who may drive.** The CPU enables its D outputs only while `PE1 = 0` and `PE2 = 1`. `PE3 = 1` is allowed only
   together with `PE2 = 1`.
2. **Writing.** Set `PE2 = 1`, wait **≥ 1 µs**, then enable the D outputs. To go back, switch D to inputs first, then
   set `PE2 = PE3 = 0`.
3. **Before the FPGA sends data** (raising `PE1`): switch PE0, PE2, PE3 and D to inputs, wait **≥ 1 µs**, set `PE1 = 1`.
   Back: inputs with the idle pulls, wait **≥ 1 µs**, set `PE1 = 0`, wait **≥ 5 µs**, then enable outputs.
4. **Hand-over** (loader → app) only in the idle state: PE1 an output at 0, D inputs.
5. **First access** after any reset or unknown state follows a fixed order:
   1. (a) D to inputs; (b) set the idle pulls (PE0 up, PE2/PE3 down); (c) PE2/PE3 to inputs and wait ≥ 5 µs; (d) PE0 to
      input;
   2. write `PE1 = 0`, then make PE1 an output;
   3. wait ≥ 5 µs;
   4. write the idle levels, then make PE0/PE2/PE3 outputs; D stays input;
   5. the first transfer uses a **two-byte address**.

The core does rule 5 in `fpga_bus_acquire()` (`core/fpga_bus.c`) at start-up. Do not write your own bus code that skips
it.

## FPGA registers

- **Identify the design before you write any register.** Read `0x0001` (the designs of this project answer `A5 A5 5A
  5A`) and the signature at `0x006C` ("S9", map version, build number, checksum).
- The core writes only to a design of the admitted family (`fpga_bus_admit`, `core/c1_family.h`). An unknown design is
  read-only.
- **Power-off register `0x0003`:** `0xA5` for the own family, the stock form `0x03 = 0x01` for the stock design. Write
  it only from a person's action or the empty-battery rule, **never on a PC command**.
- **Button power-off lock `0x006C`:** only the dedicated function writes it (the loader sets and clears it around a
  design load).
- Auto-increment bursts must not cross `0x0003`, `0x006C` or `0x0B00…0x0B02`.
- **Input relays:** at most 5 switches per second, at least 60 ms hold. Debug writes to `0x28…0x30` are forbidden.
- **ADC clock CLK0:** only 80–100 MHz (800–1000 MS/s). Change it only while no stream, recording or auto-zero runs. If
  the FPGA stops answering, go back to the previous value. Do not change the CPU clock.
- **Generator output:** amplitude 0–5 V, |offset| ≤ 2.5 V, sum within ±3 V. Switch it off at exit (`fpga_gen_safe()`,
  called by `sys_reset()`).

## Never

- **Never write the SPI NOR**, including the area `0x1EB000`–`0x1FFFFF`, which holds this unit's factory calibration and
  settings. The core has no NOR write code, and its SPI driver keeps NOR CS high. The app Service is the only
  exception: its `Restore` writes 13 fixed calibration sectors after a hold on the screen, and its pin check runs that
  code
  on a model of the flash (`mcpscope/tools/service/app/check/`).
- **Never write the FPGA's own flash, its security bits, or eFuses.** Designs go into SRAM only, loaded by the ESP
  module.
- Do not run the stock calibration procedures.

## Disk writes

- By default **an app does not write to the disk**. It has no file system after the jump.
- The only allowed places are in the app's **own** folder:
  - `/apps/<NAME>/TMP/`, if `APP.INF` says `tmp=1`;
  - calibration files in `/apps/<NAME>/CAL/`.
- Add a write function only when it is really needed, and keep it to these folders. The shipped
  apps write to the disk in two places: the scope app's calibration write (`core/caldisk.c`, `core/sdmmc.c`, FatFs)
  and the
  backups of Service, new files in `/BACKUP/` (`mcpscope/tools/service/app/src/bkdisk.c`). The pin check accepts the
  SD pins
  `PF0…PF5` only for a build that declares this write (`gate_c1.py --cal-write`).
- Apart from these backups, everything else (installing, updating, deleting) is done by the PC **through the loader**,
  never by an app.

## Battery and power

The full battery rules are in [../01-overview/safety.md](../01-overview/safety.md). What an app must do:

| Battery | What |
|---|---|
| ≥ 50 % | loading an FPGA design (the loader checks it) |
| ≥ 40 % | installing anything |
| ≥ 20 % | analog work, streams, switching USB on |
| 10 % | stop everything and power off cleanly |
| level 0 for 60 s (not in the first 2 min after start) | the app powers off by itself (the empty-battery rule) |

- Feed the watchdog (`wdog_feed()`) from the main loop. The core arms it for 16 s.
- Keep USB off unless the PC really uses it. The device has one USB port, and its D+ pull-up stops QC charging.

## Leaving the app

- `sys_reset()` returns to the loader **only if the stock FPGA design is loaded**. A CPU reset keeps the FPGA design,
  and with a design of this project in the FPGA the stock firmware hangs after the reset (seen on the test unit).
- So do as `C1TEST`: read FPGA register `0x0001` first and allow the reboot only when the stock design is identified.
  Otherwise tell the user to power off with the button, or offer `power_off()`. After a power cycle the stock design is
  back.

Next: [app-folder.md](app-folder.md)
