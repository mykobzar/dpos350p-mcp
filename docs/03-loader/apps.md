# Install, start and remove apps

Apps are how the device gains functions: each lives in its own folder `/apps/<NAME>/`, may bring its own FPGA design,
and leaves "Standard" untouched. This page shows how to install a prebuilt app folder from `release/`, start and stop
it, roll it back and delete it. App developers install their own folders the same way.

**Needs:** the loader in its menu; battery at least 40 %; the PC link ([pc-tool.md](pc-tool.md)); for an app with its
own FPGA design the ESP module, and 50 % battery to start it.

> **Warning.** For updates and for installs over Wi-Fi use the installer described here. It checks sizes and sums,
> writes new files under temporary names first and `APP.INF` last, and copies every file it replaces to the PC, so an
> interrupted install never leaves a half-written app that starts. A first install can also be a plain copy through
> "USB connect" ([below](#copy-an-app-folder-through-usb-connect)): the loader starts an app only if its program has
> the length and the CRC-32 written in `APP.INF`. On the disk, never delete or replace a folder you did not put there:
> `/apps/<NAME>/CAL/` holds calibration files of this unit.
> Install only builds that passed the pin check; the prebuilt folders did
> ([../08-develop/README.md](../08-develop/README.md)). Verified on one unit only. The device has one USB port: over USB
> it does not charge while you install. If an app misbehaves, power off; if the menu does not come back, power on while
> touching the screen and use "USB connect" ([../01-overview/recovery.md](../01-overview/recovery.md)).

## The prebuilt apps

| Folder | App | Version | FPGA design | Pages |
|---|---|---|---|---|
| `release/C1TEST/` | the scope app | 0.2.0 | FAST `0xF2FA` | [../05-scope/README.md](../05-scope/README.md) |
| `release/RADIO/` | FM and DAB+ receiver | 0.1.0 | `0xF603` (default) | [../07-radio/README.md](../07-radio/README.md) |
| `release/SERVICE/` | checks, backup, calibration, recovery mode | 1.0 | none (stock design) | [service.md](service.md) |

- `C1TEST` and `RADIO` need the **ESP module**: the loader loads their FPGA designs through it. Without the module only
  "Standard" and apps without their own design, such as Service, can start.
- `RADIO/APP.INF` also lists the designs `0xF601` and `0xF602`; the files are in the folder so that it matches its
  `APP.INF`, but the app refuses to run with them.
- `C1TEST` and `RADIO` read this device's calibration from the disk if it is there (`cal=optional` in `APP.INF`). No
  calibration
  is shipped: it belongs to one unit only ([../05-scope/calibration.md](../05-scope/calibration.md)).

Check the files first: `cd release && sha256sum -c SHA256SUMS`.

## Install an app

The installer runs over Wi-Fi by default, or over USB with `--port usb`. It copies every file it replaces into the
rollback folder on the PC (an absolute path).

1. Check on the PC only:
   ```sh
   .venv/bin/python -m mcpscope.tools.wifi install --name C1TEST --src release/C1TEST --rollback-dir /abs/rollback --dry-run
   ```
   Expected: exit code 0; the device was not contacted.
2. See the plan. Without `--yes` the tool reads the device and prints the list of actions, but writes nothing:
   ```sh
   .venv/bin/python -m mcpscope.tools.wifi install --name C1TEST --src release/C1TEST --rollback-dir /abs/rollback
   ```
3. Install:
   ```sh
   DPOS_ROLLOUT_OK=1 .venv/bin/python -m mcpscope.tools.wifi install --name C1TEST --src release/C1TEST \
           --rollback-dir /abs/rollback --yes
   ```
   Expected: exit code 0, and `apps` shows the app as whole.

For `RADIO`, use `--name RADIO --src release/RADIO`; for Service, `--name SERVICE --src release/SERVICE`. Over USB,
add `--port usb` (the tool then calls
`mcpscope/tools/l3/installer.py install --port usb` with the same options).

### Why an interrupted install is safe

1. Every file is written as `*.new` and verified.
2. The old `APP.INF` is deleted.
3. The files are swapped one by one.
4. `APP.INF` is written **last**.
5. The app list must show the app as whole.

After an interruption the app is either the old whole app, unfinished (its tile shows `Not fully installed` and does not
start), or the new whole app.
Running the same install again finishes it.

| Exit code | Meaning |
|---|---|
| 0 | done |
| 1 | refused, nothing changed on the device |
| 2 | failure after the first change; the message says what is on the device |
| 3 | the person at the device declined (delete only) |
| 4 | not run (arguments, no `DPOS_ROLLOUT_OK`) |

## Copy an app folder through "USB connect"

A prebuilt app folder can also be put on the disk with a file manager, without the PC tools. The starter pack does
this for Service together with the loader ([../02-install/4-loader.md](../02-install/4-loader.md#way-a-copy-the-starter-pack)).
For any other folder of `release/` (the [browser page](https://mykobzar.github.io/dpos350p-mcp/apps/) gives each as one
archive, [add-a-program.md](add-a-program.md)):

1. Check the files on the PC: `cd release && sha256sum -c SHA256SUMS`, or choose a file under "Check a file" on the
   [browser page](https://mykobzar.github.io/dpos350p-mcp/); it names every file of `release/`.
2. Battery at least 40 %. Back up the internal disk first ([../02-install/2-backup.md](../02-install/2-backup.md)).
3. Open the stock **System → "USB connect"** (from the loader menu touch "Standard" first, or power on while touching
   the screen) and connect the cable.
4. On the device disk open the folder `apps` at the top level; make it if there is none. Copy the whole app folder
   into it under the name it has in `release/`, for example `release/SERVICE` as `apps/SERVICE`. Keep the names as they
   are: the loader takes only folder names of 1–8 characters `A`–`Z`, `0`–`9` and `_`.
5. Eject the disk on the PC and wait until the PC says it is done.
6. Connect the disk again and choose `APP.BIN` of the copied folder from the device disk under "Check a file".
   Expected: `This is release/<NAME>/APP.BIN.` After any other answer, copy the folder again. Eject the disk.
7. Unplug the cable and power off and on. The tile of the app is in the menu.

What a plain copy does not do:

- **It keeps no copy of what it replaces.** For an app that is already on the disk use the installer, or copy the old
  folder to the PC first.
- **It does not protect other folders.** Copy the app folder into `apps`; never let the PC replace the folder `apps`
  as a whole, and never delete or replace an app folder that holds `CAL/`.
- **It does not finish an interrupted copy.** A folder without `APP.INF` gives a tile `Not fully installed`; a program
  whose length or CRC-32 differs from `APP.INF` gives a dimmed tile with the reason. Neither starts. Copy the folder
  again.

The loader checks the folder every time it shows the menu and again before the start: `APP.INF`, the program, and an
FPGA design file before it is loaded. Files a PC adds on its own (`.DS_Store`, names starting with `._`) are not read.
An app with its own FPGA design needs the ESP module to start, however it was installed.

## What the menu shows for an app

The tile and the "i" panel of [the menu](menu.md) come from the app folder: from `name`, `text` and `version` in
`APP.INF`, and from four more keys that loader 3.0.0 reads. All four are optional.

| Key | Value | Where it is shown |
|---|---|---|
| `icon96` | name of the icon file, usually `ICON.A4`, with a `sum.` line | the 96 × 96 icon on the tile and in the panel; without it a "no icon" picture |
| `color` | one digit, 1–7 | the colour of the tile; without it grey |
| `data` | 1–30 characters | the mark `DATA` on the tile and the row `Extra data` in the panel |
| `about` | name of a text file, usually `ABOUT.TXT`, with a `sum.` line | the long description in the panel |

Example, an app with all four keys (the numbers after `sum.` are the length and the CRC-32 of each file):

```text
format=1
name=My app
text=What it does, in one line
version=1.0
firmware=APP.BIN
tmp=0
sum.APP.BIN=204128,E7F46EF1
color=4
data=Chip descriptions
icon96=ICON.A4
sum.ICON.A4=4608,9934F511
about=ABOUT.TXT
sum.ABOUT.TXT=1202,60DFA82D
```

`ABOUT.TXT` is plain ASCII text, up to 4 096 bytes. The loader wraps it and **joins lines that have no empty line
between them into one paragraph**. Put an empty line before every new paragraph and between the items of a list:

```text
My app measures the frequency on CH1 and shows it in large digits.

Needs: a probe on CH1 and a battery at 20 % or more.

- Touch the number to hold it.

- Touch it again to go on.

To leave: switch the instrument off and on. The loader comes back.
```

- A wrong value or a missing or damaged icon or text file never makes the app "damaged": the menu leaves that field out.
- **Old folders work without changes** in loader 3.0.0, with a "no icon" picture and a grey tile.
- **New folders work in loader 2.6.0 and older too:** those skip the four keys and show the 48 × 48 `ICON.565`.

You do not have to write the keys and sums by hand: `mcpscope/tools/l3/menufields.py` adds them to a copy of a folder.
How to use it, and the icon format: [../08-develop/app-folder.md](../08-develop/app-folder.md#menu-fields).

## Firmware variants

Folders with `kind=stock-patch` are installed, listed and removed with the same commands. They are started differently
and left only by power off and on: [patched-firmware.md](patched-firmware.md).

## Install calibration files

Calibration files go into `/apps/<NAME>/CAL/` separately. The previous file is copied to the PC first.

```sh
DPOS_ROLLOUT_OK=1 .venv/bin/python mcpscope/tools/l3/installer.py cal --port usb --name C1TEST \
        --rollback-dir /abs/rollback --yes FILE.cal
```

The Wi-Fi tool has no `cal` command, so this one runs over USB. How a calibration file is made:
[../05-scope/calibration.md](../05-scope/calibration.md).

## Start and stop

```sh
.venv/bin/python -m mcpscope.tools.wifi start C1TEST [--design KIND]
.venv/bin/python -m mcpscope.tools.wifi start C1TEST --port usb
```

Or touch the tile once on the device ([menu.md](menu.md#start-an-item)). `--design` picks one of the designs listed in
`APP.INF`; without it the default design is loaded. The tool follows the start for up to 30 s (`--follow`) and prints
the outcome or the refusal.

To stop, reboot into the loader: from the app itself (in Service the key `Exit`), or with a PC command the app
supports, but only while the stock
FPGA design is loaded. With an app's own FPGA design loaded, power the device off and on.

## Roll back

Keep the previous app folder on the PC (the installer also saves every replaced file under the rollback folder, in a
subfolder named after the time and the app). Install that folder again with the same command. A broken app file or
design file dims the tile, with the reason on it, and cannot be started; the menu stays 🟡 (from the code and the
model).

## Delete an app

```sh
DPOS_ROLLOUT_OK=1 .venv/bin/python -m mcpscope.tools.wifi remove --name C1TEST --rollback-dir /abs/rollback --yes
```

Over USB:

```sh
DPOS_ROLLOUT_OK=1 .venv/bin/python mcpscope/tools/l3/installer.py remove --port usb --name C1TEST \
        --rollback-dir /abs/rollback --yes
```

1. The tool copies the app's `CAL/` folder to the PC and verifies the copy. Without the copy nothing is deleted.
2. It sends one delete request. The request alone deletes nothing.
3. The device screen asks, for example, `Delete Service?`. The question names the folder, where the request came from
   and how many calibration files are deleted with it.
4. The person at the device **holds `Delete: hold 2 s`** at the right. `Cancel` at the left is a touch. With no answer
   in 60 s nothing is deleted (`Delete: no answer in 60 s. Nothing was deleted.`), and a new request is accepted only
   after 60 s.
5. The tool reports that the folder was deleted and checked.

Deleting files inside `CAL/` also asks on the screen. Ordinary writes inside `/apps/<NAME>/` do not ask: the loader
protects itself and deletions, not installs.

Next: [update.md](update.md)
