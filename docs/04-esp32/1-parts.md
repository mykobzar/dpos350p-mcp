# Which parts do I need for the module?

This page lists the exact board and parts fitted in the test unit. It is for the module fitter. It is the list that
was soldered in and tested, not a recommendation of a "better" part.

## Module and antenna

| Item | Exact part | Notes | Verified |
|---|---|---|---|
| ESP board | **Seeed Studio XIAO ESP32-C5** (chip ESP32-C5HR8, revision 1.0; 8 MB flash, 8 MB PSRAM) | chosen for dual-band Wi-Fi 6, an external antenna connector (U.FL) and built-in USB for flashing. The pins were chosen from the board's schematic (Seeed V1.1) and the ESP32-C5 datasheet v0.5 | ✅ chip read when flashing |
| Antenna | external antenna on the board's U.FL connector | the U.FL shell is ground (Seeed schematic) | ❓ antenna model not recorded |

The module uses **11 lines** to the device: 4 JTAG, 4 SPI, RESET, the power-button key and the fan. The XIAO has 11
edge GPIOs; the design also uses its back-side pads.

The firmware also builds for an **ESP32-S3 Super Mini (HW-747)** board (`./build.sh s3`, with its own pin map in
[`mcpscope/esp/main/pins.h`](../../mcpscope/esp/main/pins.h)). That board was never installed in a device 🟡.

## Parts on the lines

| Where | Part | Value | Why |
|---|---|---|---|
| TCK (JTAG) | resistor to GND, soldered to the neighbouring GND pad on the XIAO back | **4.7 kΩ** | the Gowin guide asks for TCK pulled low; the device's board has no pull-down on TCK (continuity check) |
| TMS (JTAG) | **no external pull-up** | — | the XIAO's 3V3 is alive during sleep; through 10 kΩ about 270 µA 🟡 would flow into the unpowered FPGA. The firmware uses the internal pull-up, and only while the device is on. Do not fit an external pull-up on TMS |
| CLK, MOSI (SPI) | series resistor | **100 Ω** each | limits current if the ESP pin were ever wrongly an output |
| MISO (SPI) | series resistor | **100 Ω, mandatory** | the ESP drives this line only in its reply window; 100 Ω limits a clash with the SPI NOR |
| CS (SPI) | **no resistor, direct wire** | — | a resistor here would stop FEL mode from working (the CPU would win against the pull-down). So CS is the most dangerous line: the ESP must never drive it ([Wiring](3-wiring.md)) |
| RESET (CPU) | series resistor | **1 kΩ** | the ESP only ever pulls this line low |
| Power-button key | MOSFET **AO3400A** + **100 Ω** gate resistor + **100 kΩ** gate–source | drain → button pad K2, source → button pad K1 (GND) | replaces a finger on the power button while the FPGA reloads |
| Fan | MOSFET **AO3400A** (on the back of the XIAO) + **100 Ω** gate resistor + **100 kΩ** gate → XIAO 3V3 | drain → fan black wire; source → fan connector (−) | PWM speed control; with no signal from the ESP the pull-up keeps the fan at full speed |
| Fan | Schottky diode **SS34** across the fan | cathode → fan red (+), anode → MOSFET drain | flyback diode for the switched fan |
| Power | wires from the XIAO **BAT+ / BAT−** pads to the battery + / − | — | [Power, sleep, key and fan](4-power-key-fan.md) |
| Power | fuse, about **1 A**, in BAT+ near the battery | — | protects the battery wire |

Small parts and wire:

- Resistors on the XIAO back pads: size **0805**; the pad pitch is about 2.5 mm.
- Wire: **0.1–0.2 mm**.
- Kapton tape and glue to fix the wires and the board.

All parts in the table are fitted in the test unit.

## Parts not to use

| Part | Why not |
|---|---|
| any wire to the 3.3 V pin of the SPI/FEL header | the module has its own supply; feeding the board's 3.3 V rail from the ESP (or the other way) is not allowed |
| any wire to row 2 of the FPGA JTAG header | that row carries FPGA supplies (VCCO3 and the FPGA core VCC). Never connect |
| XIAO VBUS | not connected; see [Power, sleep, key and fan](4-power-key-fan.md) |
| I²C sensors on D4 / D5 (TMP117, DS18B20, MAX17048, DS3231) | not wired; the firmware keeps these pins as inputs |
| a direct wire from an ESP pin to the power button | the button node K2 sits at battery voltage (3.95 V measured) and is very sensitive: touching it with a probe switched the device off. Only a MOSFET key is used |
| a capacitor on VBUS | not needed: VBUS is not connected. A 1500 µF capacitor does not make the fan connector a usable supply ([why](4-power-key-fan.md#do-not-power-the-module-from-the-fan-connector)) |

## Printable soldering sheet

[`dpos350p/esp/wiring_sheet.py`](../../dpos350p/esp/wiring_sheet.py) generates an A4 "what goes where" sheet as a PDF
(needs the ReportLab Python package and the DejaVu fonts):

```sh
python3 dpos350p/esp/wiring_sheet.py esp-wiring-sheet.pdf
```

The sheet does **not** show the power-button key: it marks the MTDI pad as unused. The key wiring is in
[Wiring](3-wiring.md) and in the drawings.

Next: [Opening the device safely](2-opening-and-safety.md)
