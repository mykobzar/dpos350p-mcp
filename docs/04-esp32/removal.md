# How do I take the module out?

This page lists what you lose without the module and the steps to remove it. It is for the module fitter.

**Needs:** battery at 40 % or more; the device off and the module asleep; the case open as in
[Opening the device safely](2-opening-and-safety.md).

The device works without the module with its stock firmware. Without the module you lose: apps' own FPGA designs (only
the module can load them), Wi-Fi, and fan speed control.

> **Warning.** Unplug the battery and USB before you unsolder anything. Photograph the connectors first.

## Steps

The order below follows the wiring; it has not been tried on the test unit 🟡.

1. Battery at 40 % or more, device off, module asleep. Open the case.
2. **Unplug the battery and USB.** Photograph the connectors first.
3. Unsolder BAT+ and BAT− from the battery wires first. The module is then unpowered.
4. Unsolder the four JTAG wires (rows 3 and 4 of the JTAG header) and the ground wire from row 1.
5. Unsolder the five SPI/FEL wires: CS, CLK, MISO, MOSI at rows 3–4, and RESET at row 2 R.
6. **Power key:** remove the AO3400A from the button pads K1/K2, or at least cut its gate wire (with the 100 kΩ
   gate–source resistor the MOSFET then stays off).
7. **Fan:** the fan's black wire goes through the MOSFET on the XIAO. Reconnect the fan's black wire directly to the
   fan connector (−); remove the SS34 diode if you like. Otherwise the fan does not run at all once the module is gone.
8. Peel off the module. Check that nothing is left loose near the headers or the power section.
9. Reconnect the battery, close the case, switch on. Expected: the stock firmware starts and the fan runs.

If the fan does not run, check step 7. If the device switches off by itself, check that the key MOSFET is removed or
its gate wire is cut (step 6).
