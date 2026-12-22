# Use the loader menu

How to read the menu, start an app or "Standard", and leave an app. The screen texts
below are quoted from `mcpscope/loader/src/`.

## The menu

Power on without touching the screen. The stock screen shows for about 1.6 s, then the loader draws its menu:

```text
LOADER 2.4.1          TAP TWICE TO START       PC  BAT 80%
+--------------------------------------------------------+
| [icon]  Standard                                        |
|         Stock oscilloscope firmware                     |
+--------------------------------------------------------+
| [icon]  <app name> <version>                            |
|         <one-line description from APP.INF>             |
+--------------------------------------------------------+
  ... up to 4 rows per screen, scroll for more ...
```

![Loader 2.4.1 menu with Standard, the scope app 0.2.0 and RADIO 0.1.0, each with its icon](../../images/loader-menu.png)

*The loader menu on the test unit with two apps installed. Device screen capture, read from the frame buffer over USB
([pc-tool.md](pc-tool.md#take-a-screenshot)).*

- `PC` is shown while a USB host is connected. The battery is shown in percent, in steps of 10 %.
- Row 1 is always **"Standard"**, with its own icon built into the loader. After it comes one row per folder in `/apps`,
  sorted by folder name, up to 32. Each row has a 48 × 48 icon (the app's `ICON.565`, or a grey square if the app has
  none), the name and version, and the `text=` line of the app's `APP.INF`. The released `C1TEST` and `RADIO` folders
  both include an icon.
- The menu waits forever. It powers the device off by itself (`Low battery: power off`) only when all of these hold:
  battery level 0 for more than 60 s, at least 2 min since start, no USB host, and no PC requests for 30 s.

### App states

| State | In the menu | Start |
|---|---|---|
| whole | shown | yes |
| whole, but the requested FPGA design is missing or bad | shown | refused, with the reason |
| unfinished (no `APP.INF`, for example an interrupted install) | hidden | — |
| damaged (bad `APP.INF`, missing file, wrong sum, bad header) | shown with `(damaged)` and the reason | no |
| not an app (wrong folder name and similar) | hidden | — |

Details of the app folder: [../08-develop/app-folder.md](../08-develop/app-folder.md).

## Start an app

1. Tap the row once. It is highlighted and shows `Tap again to start`.
2. Tap the same row again within 3 s.

Expected: the app takes over the screen. From the PC, the same is `start NAME` ([apps.md](apps.md#start-and-stop)).

What the loader does when an app starts:

- If the app has an FPGA design, the loader sends it to the ESP module, which loads it into the FPGA's SRAM over JTAG.
  The FPGA's own flash is never written.
- The battery must be at least 50 %, otherwise: `battery N%: FPGA design load needs >= 50%, charge first`.
- The loaded design must identify itself on the bus; the loader refuses any other design.
- The ESP module needs 20–25 s after power-on before its link is up. In the first 30 s after power-on the loader waits
  for it and shows `ESP is starting... FPGA design load waits, up to N s`.
- Every failure is shown on the screen and returned to the PC. The menu stays.

If the design load fails and the module still holds the power key, the loader asks:
`RETRY - load the design again. POWER OFF - release the key, the instrument turns off.` with the buttons **RETRY** and
**POWER OFF**. A request from the PC gets a "key held" error instead; the PC then retries or releases the key.

## "Standard"

"Standard" leaves the device in the stock firmware: the normal oscilloscope, with the loader idle in the background.
In this mode the loader's PC link accepts **only reads and REBOOT**: no file writes, no loader update, no module
commands.

The other way to the stock firmware is to **touch the screen during power-on**. Then the loader is not started at all.
This is also the recovery path.

> **Warning.** A reboot without a power cycle keeps the FPGA design that is loaded, and the stock firmware does not
> work with the project's designs. After an app ran with its own FPGA design, **power the device off and on** before
> using "Standard".

The loader refuses "Standard" while the ESP module still holds the power key, or while the power-button lock is still
set:

- `power key held by the ESP module: Standard refused (start an app with a design)`
- `power-button lock 0x6C still on: Standard refused until it clears`

Before it sends `start Standard`, the Wi-Fi tool reads the FPGA's USERCODE over JTAG through the module and refuses
unless it is the stock design `0x000084D0`.

## Leave an app

There is no direct switch from one app to another. Reboot (from the app, from the PC, or by the app's watchdog) and you
are back in the loader menu, or power off. With an app's own FPGA design loaded, power off and on.

Next: [pc-tool.md](pc-tool.md)
