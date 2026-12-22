# Use the loader menu

How to read the menu, start an app, a firmware variant or "Standard", and leave it again. The screen texts below are
quoted from `mcpscope/loader/src/`.

## The menu

Power on without touching the screen. The stock screen shows for about 1.6 s, then the loader draws its menu.

![Loader 2.6.0 menu with "Standard", the scope app and RADIO, each with its icon and type badge](../../images/loader-menu.png)

*The menu with the two released apps: a rendering of the loader's drawing code on a PC, not a device capture.*

![Top of the menu on the device: the scope app and the two factory variants, with a scroll mark above the list](../../images/loader-menu-variants.png)

*Device screen capture, cropped to the header and three rows: the scope app, "Factory + LCR meter" and
"Factory + MCP10". The mark above the list shows that there are more items above.*

- **Header:** the loader version, the hint `TAP AN ITEM, TAP IT AGAIN TO START`, the ESP module state (`ESP ...` while
  waiting, `ESP OK`, `NO ESP`), `PC` while a USB host is connected, and the battery in steps of 10 %.
- **Five rows.** The first item of the list is always **"Standard"**. After it comes one row per folder in `/apps`,
  sorted by folder name, up to 32. A row shows the 48 × 48 icon (the folder's `ICON.565`, or an empty frame), the name,
  the `text=` line of `APP.INF`, and on the right a type badge with its caption and the version.
- **Longer lists:** drag the list with a finger. Marks above and below show that there is more; the bottom line reads
  `ITEMS a-b OF n`.
- The menu waits forever. It powers the device off by itself (`Low battery: power off`) only when all of these hold:
  battery level 0 for more than 60 s, at least 2 min since start, no USB host, and no PC requests for 30 s.

| Type caption | What it is |
|---|---|
| `FACTORY` | "Standard", the stock firmware |
| `FACTORY MOD` | a variant of the factory firmware started from RAM ([patched-firmware.md](patched-firmware.md)) |
| `APP` | a program of its own, without its own FPGA design |
| `FPGA APP` | a program with its own FPGA design; the second line names the design |

### Row states

A problem is written in red in place of the description. A blocked row shows `CANNOT START` when selected, and the
second tap does nothing.

| Red line | Start |
|---|---|
| `Damaged: <reason>` (bad `APP.INF`, missing file, wrong sum, bad header) | blocked |
| `Not fully installed. Install it again from the PC.` (no `APP.INF`, for example an interrupted install) | blocked |
| `FPGA design file missing: <path>`, `... does not match: <path>`, `... cannot be read: <path>` | blocked |
| `Needs the ESP module, and it does not answer.` | blocked until the module answers |
| `Battery below 50 %: the FPGA design is not loaded.` | allowed; the start is then refused |
| `Battery below 20 %: not started.` (firmware variants) | allowed; the start is then refused |

A folder that is not an app at all (wrong folder name and similar) is not shown. Details of the app folder:
[../08-develop/app-folder.md](../08-develop/app-folder.md).

## Start an item

1. Tap the row once. It gets an amber frame and the plate `TAP AGAIN TO START`.
2. Tap the same row again within 3 s.

Expected: the item takes over the screen. From the PC, the same is `start NAME` ([apps.md](apps.md#start-and-stop)).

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

What it does for a firmware variant is described in [patched-firmware.md](patched-firmware.md#start-a-variant).

## "Standard"

"Standard" leaves the device in the stock firmware: the normal oscilloscope, with the loader idle in the background.
In this mode the loader's PC link accepts **only reads and REBOOT**: no file writes, no loader update, no module
commands.

The other way to the stock firmware is to **touch the screen during power-on**. Then the loader is not started at all.
This is also the recovery path.

> **Warning.** A reboot without a power cycle keeps the FPGA design that is loaded, and the stock firmware does not
> work with the project's designs. After an app ran with its own FPGA design, **power the device off and on** before
> using "Standard".

> **Warning.** The stock menu item **Disk formatting** erases the internal disk, including `/apps` and the loader
> file `/DPOSMCP.BIN` 🟡. Do not use it unless you mean to reinstall them.

The loader refuses "Standard" while the ESP module still holds the power key, or while the power-button lock is still
set:

- `power key held by the ESP module: Standard refused (start an app with a design)`
- `power-button lock 0x6C still on: Standard refused until it clears`

Before it sends `start Standard`, the Wi-Fi tool reads the FPGA's USERCODE over JTAG through the module and refuses
unless it is the stock design `0x000084D0`.

## Leave an app or a variant

There is no direct switch from one item to another. Reboot an app (from the app, from the PC, or by the app's watchdog)
and you are back in the loader menu, or power off. With an app's own FPGA design loaded, power off and on. Leave a
firmware variant by power off and on.

Next: [pc-tool.md](pc-tool.md)
