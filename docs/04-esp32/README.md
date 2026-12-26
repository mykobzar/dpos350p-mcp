# The ESP module: what it adds to the device

The project turns the device into a universal instrument: functions load as separate apps from the loader menu, each
app may bring its own FPGA design, and the stock mode "Standard" stays untouched. The ESP module is the part of that
goal that adds **Wi-Fi**, **loads the apps' FPGA designs** into the FPGA, and gives **remote control** of the device
from a PC (and through MCP, from AI agents).

This part is for the **module fitter**: it explains how to add a Seeed XIAO ESP32-C5 board inside the DPOS350P, what
it is wired to, how to put its firmware on it and set it up, and how to check it. Without the ESP module there is no way to
load an app's own FPGA design and no Wi-Fi link; stage 0, the loader and apps that use the stock FPGA design still work
without it. The module is wired to the CPU's RESET line,
the power-button key, the FPGA JTAG and the CPU's SPI bus; TCP 5350 carries control, UDP carries data.

> **Warning.** Everything in this part was done once, on one unit (the test unit). Opening the device and soldering to
> it is at your own risk. Read [Opening the device safely](2-opening-and-safety.md) before you open the case.

The confidence marks ✅ 🟡 ❓ are explained in the [root README](../../README.md#confidence-marks).

## What the module gives

| Feature | How | State | Numbers | Verified on |
|---|---|---|---|---|
| Load your own FPGA design | JTAG from the ESP to the GW1N-9 FPGA, **into SRAM only**. The stock design in the FPGA's internal flash is never touched; power-cycling the device brings it back | works | 444 426 bytes in 3.8 s total, through the loader | 1 unit |
| Read the FPGA state | JTAG with a fixed white list: IDCODE, USERCODE, STATUS, SAMPLE (boundary scan); used to read pin directions after every new design | works | IDCODE `0x1100481B` (GW1N(R)-9C) | 1 unit |
| Power-button key | an AO3400A MOSFET in parallel with the power button; the ESP "presses" the button while the FPGA is reloaded, because the stock design holds the power on and that hold disappears while the FPGA is erased | works | design load 2.8 s with the key | 1 unit |
| Link to the CPU | the ESP sits on the CPU's SPI0 bus (shared with the SPI NOR) as a slave with an **inverted** chip select: frames travel while CS = 1, so the SPI NOR ignores them | works | 100 MHz data frames; 3 min / 1.5 GB without CRC errors | 1 unit |
| Wi-Fi to the PC | TCP port 5350 carries the CPU protocol unchanged; HTTP port 80 (with the module password you choose) controls the module; UDP carries data streams | works | 8.36–8.47 MB/s UDP with a good signal | 1 unit |
| Updates | the loader and apps are installed over Wi-Fi through the module; the module's own firmware is updated through the loader over the device's USB (the Wi-Fi path has limits, see [Update](7-update.md)) | works | module image 1 236 112 bytes | 1 unit |
| CPU reset | the ESP can pull the CPU's RESET line low (open drain) to get out of a hang | works | back in the loader after 8 s | 1 unit |
| Fan control | PWM on a MOSFET in the fan's minus wire; without the ESP the fan runs at full speed | works | 25 kHz, 20–100 % | 1 unit |

The module firmware is **0.16.0**, built with ESP-IDF v5.5.6. The ready files are in
[`release/esp/`](../../release/esp/); a [browser page](https://mykobzar.github.io/dpos350p-mcp/esp/) writes them to the
board over USB, with nothing installed on the PC. The firmware holds no password: at the first setup you choose the
module password yourself. Source: [`mcpscope/esp/`](../../mcpscope/esp/). Every build passes the pin check before it
may go to the device ([Check the module](8-verification.md)).

## The short way for a new board

1. On the bench, before any soldering: write the firmware from the
   [browser page](https://mykobzar.github.io/dpos350p-mcp/esp/) ([First firmware](5-firmware.md)).
2. Still on the bench: join the module's setup network, choose your home Wi-Fi and a module password
   ([Wi-Fi setup](6-wifi-setup.md)).
3. Then open the device and wire the module in (pages 1 to 4).

## What it does not do

- It **never writes the FPGA's internal flash**: the firmware has no such command. Only SRAM.
- It **never writes the SPI NOR** (boot flash and the calibration area `0x1EB000`–`0x1FFFFF`). It is only a slave on
  that bus.
- It **cannot switch the device on remotely**: when the device is off, the module is in deep sleep and has no wake-up
  timer.
- It **stores nothing about the device**: no designs, no calibration. Those live on the device's internal disk.
- It has no code for FEL mode (holding SPI CS low at power-up) and no SPI NOR access.
- The pads D4 and D5 (meant for I²C sensors) are **not wired**; the firmware keeps them as inputs.

## Pages, in order

1. [Parts](1-parts.md): the exact board and parts.
2. [Opening the device safely](2-opening-and-safety.md): risks inside the case; what is where.
3. [Wiring](3-wiring.md): every wire, pin by pin; lines never to connect.
4. [Power, sleep, key and fan](4-power-key-fan.md): where the module gets power, when it sleeps, the power-button key,
   the fan.
5. [First firmware](5-firmware.md): the browser page, the esptool command, your own build; flash layout. Done on the
   bench, before page 2.
6. [Wi-Fi setup](6-wifi-setup.md): first setup, your network, the module password. Done on the bench, before page 2.
7. [Update the module firmware](7-update.md): through the loader over USB, over Wi-Fi, or over the module's own USB.
8. [Check the module](8-verification.md): on the bench after the first setup, on the PC for every build of your own,
   and on the device after installing.
9. [Troubleshooting](9-troubleshooting.md): symptoms and how the module comes back.

Any order:

- [Remove the module](removal.md).
- [HTTP API and TCP 5350](http-api.md): reference.

## Drawings

| Image | What it shows |
|---|---|
| [`images/esp-wiring.svg`](../../images/esp-wiring.svg) | every connection between the XIAO and the device |
| [`images/esp-headers.svg`](../../images/esp-headers.svg) | the two header pinouts as seen on the board |
| [`images/esp-install.svg`](../../images/esp-install.svg) | where the module sits and the route of every wire |
| [`images/board-map.svg`](../../images/board-map.svg) | board map with the headers, button pads and fan connector |

![Where the module sits inside the device and every wire](../../images/esp-install.svg)

*Drawing: module position and wires inside the device (schematic, not to scale).*

## Related parts

- [The loader](../03-loader/README.md): talks to the module, asks on screen before replacing the module firmware, and
  loads FPGA designs through it.
- [MCP and the PC side](../06-mcp/README.md): uses the Wi-Fi link.

## Known limits

- Verified on one unit only.
- Updating the module firmware over Wi-Fi with the PC tool does not work with loader 2.4.x and newer; use the loader
  over USB ([Update](7-update.md#over-wi-fi)).
- If a confirmed firmware breaks both Wi-Fi and the CPU link, the only way back is the XIAO's own USB inside the
  case ([Troubleshooting](9-troubleshooting.md)).

Next: [Parts](1-parts.md)
