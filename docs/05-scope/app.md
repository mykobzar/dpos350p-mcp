# The scope app on the device

What the scope app `C1TEST` does on the device, what its screen shows, what its buttons do and how to leave it. For
anyone who runs the oscilloscope. Confidence marks are explained in the [root README](../../README.md#confidence-marks).

The app lives in the folder `/apps/C1TEST/` on the internal disk. The prebuilt folder is
[`release/C1TEST/`](../../release/README.md): `APP.BIN`, `APP.INF`, `FPGA/0000F2FA.FPG`, the menu
icons and the description. In the loader menu it is called **PC oscilloscope**; the app reports itself as
`mcpscope C1 test app` version 0.2.0, protocol 2.4. The folder name comes from its first role as a test app; it is the
scope app.

## What the app does

The app is a bare-metal program for the R11 CPU. The loader copies `APP.BIN` to DRAM and jumps to it; from then on the
stock firmware is not running. The app:

- recognises the FPGA design by reading its capability table, and writes registers only of a design of its own family
  that it has admitted (command `FPGA_ARM`);
- applies this device's calibration passed by the loader, after checking the CPU serial number (SID), the design build
  and the CRC;
- talks to the PC over USB, only after the PC asks for it (`USB_MODE`), and over Wi-Fi through the ESP module, both at
  once if needed;
- refuses a settings change that carries an outdated settings number (`E_CONFLICT`), so two clients cannot silently
  overwrite each other;
- runs series of FAST frames by interrupt into two blocks of CPU memory, with optional per-frame measurements;
- keeps a series running when the Wi-Fi client goes away (client away for 10.6 s: no gaps);
- switches the device off when the battery is empty.

The app writes to the internal disk only the calibration files made by `RXCAL` and `LANECAL`, only into
`/apps/C1TEST/CAL/`, only when that folder exists and the battery is at least 40 %.

## Screen

The screen is a status console: battery, USB, touch, FPGA design and link counters, with four buttons.

![Status screen of the scope app with the FAST design 0xF2FA loaded](../../images/scope-app-screen.png)

*Device screen capture of `C1TEST` 0.2.0 on the test unit, read from the LCD frame buffer over USB
([how](../03-loader/pc-tool.md)). One minute after start: FPGA design `F2FA` loaded by the ESP module, calibration
present (`cal yes`), USB started by the PC. The lines are cut at the right edge on the device too. The PC was connected
over USB, so the battery reading may include charging.*

| Button | Action |
|---|---|
| **Loader** | restarts into the loader menu, **only when the stock FPGA design is in the chip**. With a FAST design loaded the stock firmware would hang on restart, so the button refuses and says to use **Power off** |
| **USB on** / **USB off** | enables or disables USB data. USB data and charging share the one port |
| **0x01 test** | two taps within 3 s: writes the "power test" value `0x01` to the design and checks that the device and the design are still on |
| **Power off** | two taps within 3 s: switches the device off through the design |

There is no oscilloscope screen (waveform, measurements) on the device.

## Leave the app

1. Hold the power button until the device switches off.
2. Switch it on again.
   Expected: the FPGA holds the stock design again and the loader menu appears. If you touch the screen early during
   power-on, the stock firmware starts instead.

Returning to the loader without a power cycle is not possible: a restart with a FAST design loaded is refused.

## Install, update, remove

The folder is installed, rolled back and deleted with the loader tools: [03-loader/apps.md](../03-loader/apps.md).
Keep the previous folder on the PC so that you can put it back. To build your own folder:
[08-develop/app-build-and-check.md](../08-develop/app-build-and-check.md).

The commands the app understands are listed in
[08-develop/protocol.md](../08-develop/protocol.md#commands-of-the-scope-app).

Next: [calibration.md](calibration.md)
