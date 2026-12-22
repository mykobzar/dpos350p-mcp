# What must I know before opening the device?

This page lists the risks inside the case, where the parts the module connects to are, and the checks to run before
you close the case again. It is for the module fitter.

> **Warning.** This guide has **no step-by-step disassembly instructions** (screws, clips, order). If you do not know
> how to open your unit safely, stop here. Everything below was seen on one unit only (the test unit).

## What can go wrong

| Risk | What to know |
|---|---|
| **Battery** | the device has a 3.7 V Li-Po battery, 8000 mAh. The battery minus is the board ground (0 Ω, measured). The module is wired straight to the battery, **past the power switch** |
| **Soldering with power** | **solder only with the battery connector unplugged and USB unplugged.** Take a photo of the connectors before you unplug the battery |
| **Sensitive nodes switch the device off** | with the device on, touching the power-button pad K2 with a 1 MΩ probe switched it off. Touching the FPGA-side end of one of the `472` resistors next to the FPGA also switched it off (a RECONFIG_N glitch: the FPGA reloaded from its flash and dropped the power hold) |
| **Fine-pitch pins** | FPGA pins have a 0.4 mm pitch. Never put probes on fine-pitch pins of a powered board. Continuity checks only on a powered-off board; voltages only on accessible points (header pins, resistor ends, connector contacts) |
| **FPGA pins 8 and 10** | they go to a protection chip (an unmarked SOP-8) whose behaviour is unknown. Do not touch them |
| **Calibration** | the SPI NOR holds this unit's factory calibration and settings at `0x1EB000`–`0x1FFFFF`. Nothing in the module writes the SPI NOR. Do not add anything that could |
| **FPGA flash** | the FPGA's internal flash holds the stock design and is locked by the chip itself (STATUS bit 17 🟡). Gowin (UG290) warns that dropping power or pulsing RECONFIG_N **during a flash write or auto-load** can damage the flash permanently. The module never writes it |
| **ESD** | usual electronics practice: a grounded wrist strap, or at least touch the board ground before handling the module |
| **Heat** | the module sits in a hot area: a thermal camera showed 62–67 °C there while charging with the case open. The ESP32-C5 limit is 85 °C. The chip itself reached 54–59 °C under continuous Wi-Fi traffic with the case closed. The temperature of that area with the case closed is not measured ❓ |

The way back for any software problem above stage 0 does not need the case open: power on while touching the screen →
stock firmware → "USB connect" ([Recovery](../01-overview/recovery.md)). Battery rules, the one-USB-port rule and the
full never-do list are in [Safety](../01-overview/safety.md).

## What is where

Positions are given with the board seen from the component side and the BNC connectors at the top.

| Thing | Location |
|---|---|
| SPI/FEL header (4×2) | above the CPU, on the left. Silkscreen label above the top row |
| FPGA JTAG header (4×2) | to the lower right of the FPGA, near the board edge; the two top holes are flooded into the ground plane |
| Power-button pads K1 / K2 | at the power button, on the left board edge near the top. K1 = ground (0 Ω). K2 = high-impedance node, 1.2 MΩ to ground, 3.95 V when the device is off with the battery connected |
| Fan | 30×30×10 mm, 5 V, with a connector on the board. Its 5 V is present only while the device is on (not when off, not while charging off) |
| Module | lower-left corner, glued **face down** onto the shield of the power section, back side up, USB connector pointing down; close to the SPI/FEL header and the fan connector. Its edge contacts are 4 mm above the shield: no short, no insulation needed |

![Board map of the device with headers, button pads and fan connector](../../images/board-map.svg)

*Drawing: board map (schematic, not to scale).*

Pinouts of the two headers: [Wiring](3-wiring.md#the-two-headers).

## Check order before closing the case

Stop at the first failure. How to run each check with the current firmware: [Check the module](8-verification.md).

1. Power on with the button. Expected: the stock firmware starts; over JTAG, USERCODE reads the stock value
   `0x000084D0`.
2. Power off with the button.
3. Power on again. Expected: the module wakes up, Wi-Fi works, JTAG reads IDCODE `1100481B`.
4. SPI link. Expected: an app on the CPU (the loader) starts and talks to the module.
5. Key. First check with the gate wire not connected. Then send a short pulse. Expected: the device switches off exactly
   as with the button.
6. Load an FPGA design with the key, without a finger on the button. Battery at least 50 %. Expected: the design loads
   and the device stays on.
7. Fan, Wi-Fi on both bands, noise on the waveforms with the module running. Expected: no visible change in the noise.

Next: [Wiring](3-wiring.md)
