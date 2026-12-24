# Use the loader menu

How to read the menu, start an app, a firmware variant or "Standard", and leave it again. The screen texts below are
quoted from `mcpscope/loader/src/`. This page describes loader 3.0.0.

> **Changed in 3.0.0.** **One touch starts an item.** In 2.6.0 the first touch selected and the second one started. In
> the questions on the screen the safe key is now at the left and the action at the right; in 2.6.0 it was the other way
> round.

## The menu

Power on without touching the screen. The stock screen shows for about 1.6 s, then the loader draws its menu.

![Loader 3.0.0 menu with seven tiles: Standard, PC oscilloscope, Factory + LCR meter, Factory + MCP10, a third-party patched build, RADIO and Service; the PC mark and the battery at 100 % in the header](../../images/loader-menu.png)

*The menu with seven items, screenshot from the device.*

- **Tiles:** eight on a page. The first is always **"Standard"**. After it comes one tile per folder in `/apps`, sorted
  by folder name, up to 32. A tile shows the icon, the name, a short description and marks for the type.
- **Header:** the loader version at the left; at the right the battery in steps of 10 % (red under 20 %), `PC` while a
  USB host is connected, and the ESP module: `Module starts` while the loader waits for it, `No module` when it does not
  answer. There is no mark when the module works.
- **More than eight items:** the menu has pages. Touch the page key at the left or right edge, or move a finger sideways
  across the tiles. The keys show the page number, for example `1 / 2`.

| Mark on the tile | Type in the "i" panel | What it is |
|---|---|---|
| none | `Factory` | "Standard", the stock firmware |
| `MOD` | `Factory mod` | a variant of the factory firmware started from RAM ([patched-firmware.md](patched-firmware.md)) |
| `APP` | `App` | a program of its own, without its own FPGA design |
| `APP` `FPGA` | `FPGA app` | a program with its own FPGA design; it needs the ESP module |
| `DATA` | row `Extra data` | the folder brings extra data, for example chip descriptions |

App folders made for older loaders work without changes. Their tile has a "no icon" picture and a grey colour, because
the loader takes both from [new keys of `APP.INF`](apps.md#what-the-menu-shows-for-an-app).

### Touch

| Touch | Effect |
|---|---|
| touch a tile and lift the finger on it | the item starts |
| touch the **i** in the corner of a tile, or hold the tile for 0.8 s | the "i" panel opens |
| touch a page key, or move sideways by at least 80 pixels | the page turns |
| touch while a message is shown at the top | the message closes, nothing else happens |

To cancel a touch, move the finger by 20 pixels or more before you lift it. When something new appears on the screen,
lift the finger first: a finger that is already down does nothing.

### The "i" panel

![The "i" panel of the app Service: icon, name, type, version, FPGA design, description, and the keys Back and Start](../../images/loader-info.png)

*The "i" panel of the app Service, drawn on a PC by the loader's own screen code from the files in `release/SERVICE`.*

The panel shows the type, the version, the FPGA design (`Factory` for the stock design; `RADIO +2` means that the folder
has two more designs) and a longer description: what the item does, what it needs and how to leave it. Move the text
with the finger if it is longer than its field. `Back` closes the panel, `Start` starts the item.

### Items that cannot start

A dimmed tile cannot start; its reason stands in place of the description. A touch shows the whole sentence at the top.
In its "i" panel the sentence is shown and there is no `Start`.

| Reason on the tile | What to do |
|---|---|
| `Damaged` (bad `APP.INF`, missing file, wrong sum, bad header) | install it again from the PC |
| `Not fully installed` (no `APP.INF`, for example an interrupted install) | run the install again |
| `FPGA design missing`, `FPGA design damaged` | install the app again from the PC |
| `Needs the module` | the ESP module does not answer: wait, or check the module ([../04-esp32/9-troubleshooting.md](../04-esp32/9-troubleshooting.md)) |
| `Battery under 50 %` (apps with their own FPGA design) | charge |
| `Battery under 20 %` (firmware variants) | charge |

The exact reason, for example the name of the bad file, goes to the PC: `start NAME` prints it.

A folder that is not an app at all (wrong folder name and similar) is not shown. Details of the app folder:
[../08-develop/app-folder.md](../08-develop/app-folder.md).

### Automatic power-off

The menu waits forever. It powers the device off by itself (`Battery empty`) only when all of these hold: battery level
0 for more than 60 s, at least 2 min since start, no USB host, and no PC requests for 30 s.

## Start an item

Touch its tile once.

![A start in progress: the tile RADIO shows Loading, 45 % and a progress bar, the other tiles are dimmed](../../images/loader-start.png)

*How the progress looks, drawn on a PC by the loader's own screen code. The tiles, the battery level and the item that
starts are examples; `Loading` appears only for apps with their own FPGA design.*

Expected: the tile shows the progress, the other tiles are dimmed, then the item takes over the screen. From the PC, the
same is `start NAME` ([apps.md](apps.md#start-and-stop)); the menu then turns to the page of that item.

| Word on the tile | What happens |
|---|---|
| `Module starts` with seconds | the ESP module needs 20–25 s after power-on; the loader waits for it up to 30 s after power-on |
| `Loading` with a percent number | the FPGA design goes to the module |
| `Module busy` | the module is still busy; the loader waits |
| `Loading` without a number | the module loads the design into the FPGA |
| `Starting` | the item is about to take over |

What the loader does when an app starts:

- If the app has an FPGA design, the loader sends it to the ESP module, which loads it into the FPGA's SRAM over JTAG.
  The FPGA's own flash is never written.
- The battery must be at least 50 % for that.
- The loaded design must identify itself on the bus; the loader refuses any other design.
- A failure is shown as a sentence at the top of the screen, for example `RADIO did not start: the module does not
  answer.`, and returned to the PC with more detail. The menu stays.

What it does for a firmware variant is described in [patched-firmware.md](patched-firmware.md#start-a-variant).

### When a design load fails and the power button does not work

During a design load the ESP module keeps the device powered. If the load fails, the module may have to go on doing
that, and then the power button does not work.

- **Started on the screen:** the loader asks. `Power off` (a touch) switches the device off, `Retry: hold 2 s` loads
  the design again. The question has no time limit.
- **Started from the PC, or the cause is unknown:** the menu stays usable and shows an orange line with the key
  `Power off`. **One touch switches the device off.** You can also start an app with the `FPGA` mark, or decide from
  the PC, which gets a "key held" error.

![Orange line at the top of the menu: The power button does not work: the module keeps the power on; beside it the key Power off](../../images/loader-power-held.png)

*The line with `Power off`, drawn on a PC by the loader's own screen code. The tiles and the battery level are
examples.*

This state was checked on the PC model only 🟡.

## Questions on the screen

The loader asks before it replaces itself, before it replaces the ESP module firmware and before it deletes an app or a
calibration. The requests come from the PC; the answer is given on the device.

![The question Update the loader? with the present and the new version, the remaining seconds, an orange warning, the key Cancel at the left and the key Update: hold 2 s at the right, which is being held and shows a blue progress bar](../../images/loader-question.png)

*The question before a loader update while the right key is held, drawn on a PC by the loader's own screen code. The
tiles, the versions and the battery level are examples.*

- **Left key:** the safe answer, `Cancel`. A touch is enough.
- **Right key:** the action, for example `Update: hold 2 s`. Hold it for 2 s; a bar shows the progress. Lifting the
  finger or leaving the key starts the count again.
- Touches in the first second do not count; the words on the keys are grey then.
- With no answer in 60 s nothing is done.
- If a finger is on the screen when the request comes, the loader first asks to lift it.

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

- `Standard did not start: the module keeps the power on. Start an app with the FPGA mark.`
- `Standard did not start: the power button does not work yet. Wait for the message that it works.` The message is
  `The power button works again.`

Before it sends `start Standard`, the Wi-Fi tool reads the FPGA's USERCODE over JTAG through the module and refuses
unless it is the stock design `0x000084D0`.

## Leave an app or a variant

There is no direct switch from one item to another. Reboot an app (from the app, from the PC, or by the app's watchdog)
and you are back in the loader menu, or power off. With an app's own FPGA design loaded, power off and on. Leave a
firmware variant by power off and on.

Next: [pc-tool.md](pc-tool.md)
