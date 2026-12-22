# Reference

For developers and module fitters: the facts about the device that the other pages build on. These pages are tables to
look things up in, not procedures. They describe the hardware and the stock firmware that the apps, the FPGA designs
and the ESP module live with.

Everything was found or verified on one unit, the test unit. Confidence marks (✅ 🟡 ❓) are explained in the
[root README](../../README.md#confidence-marks).

## Pages

| Page | What it answers |
|---|---|
| [hardware.md](hardware.md) | which parts are inside, the data path from the probe to the CPU, measured link speeds, what is unknown, the board map |
| [boot-and-flash.md](boot-and-flash.md) | how the device boots, how the stock updater writes the SPI NOR, the SPI NOR map |
| [disk-and-memory.md](disk-and-memory.md) | the internal disk layout, what the loader writes, the DRAM map, where FPGA designs and the module firmware live |

Related: pin and bus rules are in [08-develop/device-rules.md](../08-develop/device-rules.md); the app's view of memory
is in [08-develop/app-runtime.md](../08-develop/app-runtime.md).

Back: [documentation map](../README.md)
