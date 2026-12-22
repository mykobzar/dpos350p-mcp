# What is inside the DPOS350P

For developers and module fitters: the main parts of the device, the data path from the probe to the CPU, the link
speeds measured on the test unit, and what is still unknown. These are the hardware facts the apps, FPGA designs and
the ESP module are built on.

## How these facts are known

There is no public schematic of the DPOS350P. The facts here come from: static analysis of the stock firmware (the
official update file), measurements on the test unit, a photo of the test unit's board, chip markings, datasheets,
and community reports (the EEVblog DPOS350P thread, mkubi's notes). A fact that rests only on a community report or on
analysis is marked 🟡 (marks: [README](../../README.md#confidence-marks)).

## Main parts

| Part | What | How known |
|---|---|---|
| CPU | Allwinner **R11** (marking on the chip); the same die family as **V3s**, ARM Cortex-A7 | marking on the board photo ✅; V3s family (FEL ID `0x00168100`, `xfel` reports "V3s") from community reports 🟡 |
| DRAM | 64 MB at `0x40000000` | community report (`xfel` "DRAM: 64M V3s") 🟡; the stock firmware is linked at `0x40000000` ✅ |
| SPI NOR | W25Q16JV, 2 MB: boot code (BT0), stock updater, logo, stock firmware, calibration and settings | part number from community reports and board photos of other units 🟡; 2 MB size and layout from the stock firmware ✅ |
| Internal disk | managed NAND CSNP1GCR01-B0W (1 Gbit = 128 MB) on the SD controller SDC0, FAT16; the disk that "USB connect" shows | marking on the board photo ✅; FAT16 ✅ |
| FPGA | Gowin **GW1N-LV9EQ176C6/I5** (GW1N-9C family, EQ176 package), JTAG IDCODE `0x1100481B`; stock design USERCODE `0x000084D0` | marking on the board photo ✅; designs built for this part run on the test unit ✅ |
| ADC | 4 chips marked "2445", probably MXT2088; together **8 interleaved lanes** | marking ✅; part number 🟡 (community, not printed on the chip) |
| Generator DAC | MS9714, 14 bit | marking ✅; 14 bit from firmware analysis 🟡 |
| Clock generator | MS5351M (Si5351-type) on a software I²C on `PE20`/`PE21`; CLK0 = ADC clock, CLK1 = DAC clock | firmware analysis and measurements ✅ |
| Screen | RGB565 frame buffer **1022 × 600** (the panel is sold as 1024 × 600; the firmware, its BMP screenshots and the touch all stop at 1022) | firmware analysis and screenshots ✅ |
| Touch | GT911 on I²C (`PG6`/`PG7`), ready and reset on `PE22`/`PE24` | firmware analysis ✅ |
| Input relays | HFD4/3-S signal relays in the front end | board photo ✅ |
| USB | one USB-C port (OTG). Charging **or** data: the data pull-up stops fast charging, so the apps turn USB data on only when asked | measurements ✅ |
| Battery level | read through the CPU's LRADC | ✅ |
| Unmarked 8-pin chip | probably an SMEC88SP security controller with a mailbox in the stock FPGA design; it does not affect this stack's own designs | analysis 🟡 |

## Data path from probe to CPU

- **Sample rate.** The ADC clock (MS5351M CLK0) is multiplied by 5 inside the FPGA. The eight ADC lanes are clocked
  with a phase shift, each at one quarter of that. One channel therefore samples at **ADC clock × 10**:
  80 MHz → 800 MS/s, 95 MHz → 950 MS/s, 100 MHz → 1000 MS/s. With two channels the eight lanes split four and four, so
  each channel gets half the rate.
- **ADC clock range.** This stack keeps the ADC clock inside 80–100 MHz (800–1000 MS/s). It is the range the stack is
  built and checked for, not a measured hardware limit.
- **FPGA → CPU.** Port E of the CPU carries two things: a register bus to the FPGA (this stack's designs use a 16-bit
  address with auto-increment) and, on `PE8`–`PE15`, an 8-bit sample stream into the CPU's camera interface (CSI1)
  with DMA.
- **CPU ↔ ESP module.** SPI (only with the module fitted). The ESP32-C5 SPI slave is specified up to 40 MHz; on the
  test unit data frames run at 100 MHz without CRC errors ([04-esp32](../04-esp32/README.md)).

## Measured link speeds

| Link | Measured | Conditions |
|---|---|---|
| FPGA → CPU (CSI), one full frame | 118.5–118.9 MB/s (4 957–4 972 ticks of 12 MHz per 8-line frame); the bus ceiling is 118.75 MB/s | 950 MS/s, scope app + FAST `0xF2FA` |
| CPU → PC over USB, series upload | 45.20 MB/s | 1 024 frames, 3 runs, control over Wi-Fi |
| CPU → PC over USB, series upload through the MCP server | 44.72–44.74 MB/s | 1 024 frames, control and data on the same USB link |
| CPU → PC over USB, continuous stream | 44.4 MB/s | a bare-metal test app that is not part of this repository |
| ESP module → PC over Wi-Fi (UDP) | 8.36–8.47 MB/s | good signal |

More scope numbers: [05-scope/performance.md](../05-scope/performance.md).

## What was not checked

- The ADC part number (not printed): "probably MXT2088" 🟡.
- Why a few output codes are missing on lane 0 at 950 MS/s. It behaves like a property of the ADC, because the stock
  firmware shows the same 🟡. See [05-scope/performance.md](../05-scope/performance.md).
- The wiring of 19 CPU pins and 5 FPGA pins. All code of this stack treats them as **inputs only**; a pin with unknown
  wiring is never driven. Pin tables: [08-develop/device-rules.md](../08-develop/device-rules.md).

## Board map

![Main board map, component side, BNC connectors at the top](../../images/board-map.svg)

*Where the main parts and headers sit on the main board (drawing, schematic, not to scale; not a photo). Component
side, BNC connectors at the top. Items drawn dashed (battery and fan connectors, display and touch flex connectors)
are approximate. Which BNC is CH1, CH2 or the generator output is not recorded.*
