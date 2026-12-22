# How do I wire the module?

This page gives every wire between the XIAO ESP32-C5 and the device, the lines that must never be connected, and the
voltage levels. It is for the module fitter.

**Needs:** the parts from [Parts](1-parts.md); the case open as in [Opening the device safely](2-opening-and-safety.md).

> **Warning.** Solder only with the battery connector and USB unplugged. Never connect the lines in
> [Lines that must never be connected](#lines-that-must-never-be-connected): they are supply rails or pins that hold the
> ESP in reset. CS has no series resistor, so an ESP output on CS would short a CPU output. Before any modified
> module firmware goes to the device, it must pass the pin check ([Check the module](8-verification.md)).

## Drawings

![Every connection between the XIAO and the device](../../images/esp-wiring.svg)

*Drawing: connections between the module and the device (schematic, not to scale).*

![Pinouts of the SPI/FEL header and the FPGA JTAG header as seen on the board](../../images/esp-headers.svg)

*Drawing: header pinouts as seen on the board, BNC connectors at the top (schematic, not to scale).*

![Module placement inside the device and the route of every wire](../../images/esp-install.svg)

*Drawing: module placement and every wire inside the device (schematic, not to scale).*

## How to read positions

- The board is viewed **from the component side with the BNC connectors at the top**. Header rows are counted **top to
  bottom (row 1 … row 4)**; columns are **L** (left) and **R** (right).
- XIAO pad names are Seeed's names: `D0` … `D10`, the back-side test pads `MTDO`, `MTCK`, `MTDI`, `MTMS`, `EN`,
  `BOOT`, `3V3`, `GND`, and the battery pads `BAT+`, `BAT−`.
- GPIO numbers are ESP32-C5 numbers, as in [`mcpscope/esp/main/pins.h`](../../mcpscope/esp/main/pins.h).

## The two headers

Both headers were checked for continuity on the test unit.

**SPI/FEL header** (4×2, above the CPU). Continuity to the W25Q16 SPI NOR (SOIC-8): row 2 L = NOR pins 8, 3
(WP), 7 (HOLD); row 3 L = pin 1 (CS); row 3 R = pin 6 (CLK); row 4 L = pin 2 (MISO); row 4 R = pin 5 (MOSI). This
matches the community "FEL mode" description. RESET (row 2 R) goes to the R11 reset pin according to the datasheet;
this was not checked by continuity ❓.

| Row | L | R |
|---|---|---|
| 1 | GND | GND |
| 2 | **3.3 V: do not connect** (3.09 V measured) | RESET |
| 3 | SPI CS | SPI CLK |
| 4 | SPI MISO | SPI MOSI |

**FPGA JTAG header** (4×2, lower right of the FPGA). Pin numbers are GW1N-9 EQ176 pins (assignment from the Apicula
database 🟡; row 2 R measures 0 Ω to the core-VCC pins 1 and 44, which confirms the count).

| Row | L | R |
|---|---|---|
| 1 | GND | GND |
| 2 | **VCCO3 (bank 3 I/O supply), 3.0 V: do not connect** | **FPGA core VCC, 1.2 V: never connect** |
| 3 | TCK (FPGA pin 17) | TDI (pin 19) |
| 4 | TDO (pin 20) | TMS (pin 16) |

JTAGSEL_N (pin 9) and RECONFIG_N (pin 21) are **not** on the header. JTAGSEL_N is not needed: JTAG answers with the
stock design running.

## Every wire

Directions are seen from the ESP. "Driven" means the ESP pin is ever an output.

| # | Device side | Signal | XIAO pad | GPIO | Direction (ESP) | In the line | Open drain | Why it is safe | Verified |
|---|---|---|---|---|---|---|---|---|---|
| 1 | JTAG row 3 L | TCK | back pad **MTDO** | 5 | output **only during a JTAG operation and only while the device is on**; input otherwise | 4.7 kΩ to GND (neighbouring GND pad) | no | only the ESP drives JTAG. With the device off the firmware starts no JTAG operation (a short one already running finishes) | ✅ |
| 2 | JTAG row 4 R | TMS | back pad **MTCK** | 4 | same as TCK | wire, no external pull-up | no | internal pull-up **only while RESET = 1** (device on). MTCK has a pull-up after the ESP chip resets; the firmware removes it in its very first code (note 1) | ✅ code and model; 🟡 note 1 |
| 3 | JTAG row 3 R | TDI | **D2** | 25 | same as TCK | wire | no | no pull-ups | ✅ |
| 4 | JTAG row 4 L | TDO | **D0** | 1 | **input only, never an output** | wire | — | TDO is an FPGA output; an ESP output here would fight it | ✅ |
| 5 | SPI/FEL row 3 L | CS | **D7** | 12 | **input only, never; no pull-ups** | **direct, no resistor** | — | the CPU drives CS. With no resistor, an ESP output here would be a direct short against the CPU: the most dangerous line. The ESP-IDF SPI slave driver is **not given** any pin (it would make CS and MOSI outputs and add pull-ups); the signal is routed by hand, inverted | ✅ |
| 6 | SPI/FEL row 3 R | CLK | **D8** | 8 | input only, never; no pull-ups | 100 Ω | — | CPU output | ✅ |
| 7 | SPI/FEL row 4 R | MOSI | **D10** | 10 | input only, never; no pull-ups | 100 Ω | — | CPU output | ✅ |
| 8 | SPI/FEL row 4 L | MISO | **D9** | 9 | output **only in the reply window**: after a request frame, ≤ 20 ms, only while CS = 1 (SPI NOR not selected) and RESET = 1; driven only by the SPI peripheral, never as a plain GPIO level | **100 Ω, mandatory** | no | the SPI NOR drives MISO only while selected (CS = 0) and releases it otherwise. Any RESET edge with the window open releases MISO at once | ✅ |
| 9 | SPI/FEL row 2 R | RESET (CPU) | **D1** | 0 | **open drain to 0 only**, never drives 1. Also read as an input: RESET = 1 means "device on" | 1 kΩ | **yes** | the only command that pulls it is `POST /api/reset` (100 ms). Who else drives this net on the board is unknown ❓ | ✅ |
| 10 | button pads K2 (drain), K1 (source) | key | back pad **MTDI** | 3 | output to a MOSFET gate | 100 Ω to the gate; 100 kΩ gate–source | — | not a pin of any chip on the board. Floating pin → MOSFET off → "button not pressed". **Any press switches a running device off; a 1 s press switches a device that is off on** | ✅ |
| 11 | fan wires | fan PWM | **D3** | 7 | output to a MOSFET gate | 100 Ω to the gate; 100 kΩ gate → XIAO 3V3 | — | own circuit, not a chip line. No signal → fan at full speed | ✅ |
| 12 | battery + (red) | power | **BAT+** | — | — | fuse ~1 A | — | [Power, sleep, key and fan](4-power-key-fan.md) | ✅ |
| 13 | battery − (black) | ground | **BAT−** | — | — | direct | — | battery − = board GND, 0 Ω measured | ✅ |
| 14 | JTAG row 1 (GND) | ground | XIAO GND | — | — | — | — | run the long JTAG wires together with this ground wire | ❓ exact routing not recorded |

Lines 5–8 (the SPI lines shared with the SPI NOR) are checked by the pin check in every build.

**Note 1: before the firmware runs.** Right after the ESP chip resets, its ROM state includes pull-ups on GPIO4 (TMS)
and GPIO12 (CS). The firmware removes them in its first function (a wrapped `esp_mspi_pin_init`, before PSRAM is
started). In the PC model of the real code this remaining time is about 120 ms with the device on and 0 with the device
off 🟡. The exact pin states of the ESP32-C5 before any firmware runs are not established from the datasheet ❓.

## Lines that must never be connected

| Where | What | Why |
|---|---|---|
| JTAG header row 2 L and R | VCCO3 (3.0 V) and the FPGA **core** VCC (1.2 V) | FPGA supply rails |
| SPI/FEL header row 2 L | 3.3 V | board supply; the module has its own |
| XIAO **3V3** | anything on the device | only the module's own pull-ups may use it |
| XIAO **VBUS** | anything | [Power, sleep, key and fan](4-power-key-fan.md) |
| XIAO **EN, BOOT, MTMS** | anything | EN low holds the ESP in reset; BOOT selects the ESP's own download mode; MTMS is a strapping pin (left free) |
| XIAO **D6** (GPIO11, U0TXD) | any line of the device | the ESP ROM prints its boot log on it; 499 Ω on the XIAO board |
| XIAO **D4, D5** (GPIO23, 24) | anything | not wired; the firmware keeps them as inputs |

**Soldering traps on the XIAO back:** GND is next to EN (a solder bridge holds the ESP in reset); MTCK (TMS) is next to
MTMS. Fix the wires to the pads mechanically.

## Why these GPIOs

From the ESP32-C5 datasheet v0.5 and the XIAO schematic:

- the boot mode is set by **GPIO28 (BOOT)**, which is not used;
- GPIO26 and GPIO27 are taken on the XIAO by battery sensing and the LED;
- **GPIO7 (D3)** selects the JTAG source only if the eFuse `EFUSE_JTAG_SEL_ENABLE` = 1; on the test unit's board it
  reads 0, so GPIO7 is not sampled at boot;
- GPIO25 (D2) and MTDI are strapping pins only for SDIO edge selection;
- MTMS chooses the crystal only if `XTAL_48M_SEL_MODE` = 0; on this board it is 1. MTMS is still left free;
- D8–D10 are not the IO-MUX pins of SPI2; the link runs through the GPIO matrix (ESP-IDF documents no loss up to
  80 MHz; in practice data frames run at 100 MHz).

## Levels

| Line | Numbers | Verified |
|---|---|---|
| JTAG | VCCO3 = 3.0 V. GW1N inputs tolerate up to 3.6 V (DS100), so 3.3 V from the ESP is allowed. TDO: FPGA VOH ≥ 2.6 V against ESP VIH 2.48 V, a small margin but within spec | ✅ measured; 🟡 margin |
| SPI/FEL | the header's 3.3 V pin = 3.09 V. R11 inputs tolerate VCC-IO + 0.3 V ≈ 3.39 V 🟡 (if that pin is the CPU's VCC-IO). An ESP output of 3.3 V fits with 0.09 V margin: keep the 100 Ω in MISO. The other way: R11 output ≥ 2.89 V against the ESP threshold 2.48 V | ✅ measured; 🟡 margin |

## Passive check before the module drives any line

The firmware can count edges on the lines without driving them: `GET /api/pins/sample?ms=N` (N up to 500) returns the
number of samples, edges and high samples per line ([HTTP API](http-api.md)). Use it to see that the wiring picks up the
expected signals before anything is driven.

Result on the test unit, with the ESP awake and the device switched off and on, first 250 ms of start-up (sampling about
200 kHz, so the counts are low): CLK 5740 edges, MISO 8936, CS 36, MOSI 859. RESET went to 0 on power-off and to 1 on
power-on. The device's start-up was not disturbed.

Next: [Power, sleep, key and fan](4-power-key-fan.md)
