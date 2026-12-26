# Running patched firmware from the menu

The loader (2.5.0 and later) can start a **variant of the factory firmware 2025619** from its menu: the factory program
with a set of changes applied in memory at start-up. For owners who want more in the oscilloscope mode without
installing a modified firmware.

**Needs:** the loader in its menu ([menu.md](menu.md)), your own official update file, battery at least 40 % to install.

> **Warning.** A variant is a modified factory program with full access to the device, including the SPI NOR flash and
> the disk. The loader checks that the variant folder is intact and matches your device; it cannot check what the
> program does after it starts. Start only builds you trust. Verified on one unit only.

## How it works

- **Nothing is installed.** The program in the SPI NOR flash is not changed. To leave a variant, switch the device off
  and on, and the loader menu comes back.
- A variant folder `/apps/<NAME>/` holds rows "address, old bytes, new bytes" and, if needed, memory blocks. At start
  the loader reads the installed program from the flash (read only), applies the rows in RAM and restarts into the
  result.
- **No ESP module is needed.** A variant starts from the screen or over USB.
- The folder is built **on your PC from your own files**. It contains bytes of the factory firmware, so it is not
  shipped here: do not publish or pass it on.

| File | What |
|---|---|
| `APP.INF` | `kind=stock-patch`, `name`, `text`, `version`, `base=` (length and CRC-32 of the program the rows were built for), `patch=`, `blob.N=`, `icon=`, `sum.<file>=`; optional [menu fields](../08-develop/app-folder.md#menu-fields) |
| `PATCH.DAT` | the rows |
| `BLOB0.DAT` … `BLOB3.DAT` | memory blocks (optional) |
| `ICON.565` | menu icon of loader 2.6.0 and older, 48 × 48, RGB565 |
| `ICON.A4`, `ABOUT.TXT` | icon and description for loader 3.0.0 (optional) |
| other data files | read by the started program (for example chip descriptions) |

The data files are `.DAT`, not `.BIN`: the loader treats every `*.BIN` in an app folder as a program.

## The two variants you can build

| Menu item | What it adds to the factory oscilloscope | Page |
|---|---|---|
| **Factory + MCP10** | on-screen protocol analyzer, chip-level values, generator modes, PC link with MCP tools | [factory-mcp10.md](factory-mcp10.md) |
| **Factory + LCR meter** | LCR / impedance meter on the screen and the PC link | [factory-lcr.md](factory-lcr.md) |

In both, the PC link **only reads the disk**: write, rename, delete and make-folder requests answer
`the disk is read-only in this variant (reading and listing work)`. The factory part still saves screenshots and
waveforms when you press its own buttons.

For a patched build of your own, or one you got from its author, see [own-patched-build.md](own-patched-build.md).

## Get the folders without a build

The [browser page](https://mykobzar.github.io/dpos350p-mcp/apps/) makes both folders from your official update file,
byte for byte the folders of the build below, and you copy them through "USB connect":
[add-a-program.md](add-a-program.md). No toolchain and no PC link are needed.

## Build the folders

**Needs:** [../02-install/1-pc-setup.md](../02-install/1-pc-setup.md) (ARM toolchain, Python with `numpy` and
`pillow`), and the two files of [../02-install/3-stage0.md](../02-install/3-stage0.md):
`dpos350p/fw/DPOS350P-FNIRSI-2025619.iso` and the patched `patch/build/DPOS350P-MCP-loader-v2.iso` that your
device was flashed with.

```sh
sh mcpscope/tools/stockpatch/mkfolders.sh "$PWD/build/variants"
```

The script uses `python3`; set `PY=.venv/bin/python` if the packages are in your virtual environment, and `TC` for a
toolchain in another place.

Expected: exit code 0, two folders `build/variants/MCP10` and `build/variants/LCR`. The logs
`build/variants/work/*.log` hold the line `verify: result EQUALS the target EXE byte for byte`. If it fails, nothing on
the device has changed; the message names what does not match.

These folders work in every loader from 2.5.0 on, but the menu of loader 3.0.0 shows them with a "no icon" picture. Add
the icon, the colour and the description:

```sh
.venv/bin/python mcpscope/tools/l3/appfolders/build.py MCP10 build/variants/MCP10 --out build/variants-menu
.venv/bin/python mcpscope/tools/l3/appfolders/build.py LCR build/variants/LCR --out build/variants-menu
```

Then install from `build/variants-menu/` instead of `build/variants/`.

## Install a variant

The same installer as for apps ([apps.md](apps.md#install-an-app)); it checks every file on the PC first.

```sh
python3 -m mcpscope.tools.wifi install --name MCP10 --src build/variants/MCP10 --rollback-dir /abs/rollback --dry-run
DPOS_ROLLOUT_OK=1 python3 -m mcpscope.tools.wifi install --name MCP10 --src build/variants/MCP10 \
        --rollback-dir /abs/rollback --yes
```

Add `--port usb` without the ESP module. Remove a variant with `remove --name MCP10` (the device asks on its screen).

## Start a variant

1. Touch the tile once. From the PC: `python3 -m mcpscope.tools.wifi start MCP10`.
2. The tile shows `Starting`; a few seconds later the variant runs.

The PC loses its link to the loader at that moment. The tool reports it as the expected result:
`stock firmware variant started; the loader link is gone until power-off`.

To return, switch the device off with its button and on again. Powering off from the PC through the loader does not
work while a variant runs, because the loader is not there to answer.

## What the loader checks before a start

Every check runs before anything is stopped. A refusal changes nothing and the loader stays in its menu.

The message on the screen starts with the name of the variant; the PC gets a more exact text.

| Screen message | Text for the PC | What to do |
|---|---|---|
| `... needs battery 20 %, it is at 10 %. Charge the instrument.` | `battery below 20 %` | charge |
| `... the battery level is not known yet. Try again.` | `battery not measured yet` | wait a few seconds after power-on |
| `... it needs the factory FPGA design. Turn the instrument off and on.` | `factory FPGA design needed: switch the device off and on` | an app with its own design ran since power-on; power cycle, then start the variant first |
| `... a firmware file (.iso) on the disk would be installed. Delete it from the PC first.` | `an .iso in the disk root would be installed by the factory program` | remove the `.iso` from the disk root |
| `... it was made for another factory firmware.` | `installed program is not the base this variant was built for`, `NOR program header differs` | your flash holds another program; rebuild the folder from the file you flashed |
| `... the factory firmware cannot be read. Try again.` | `NOR read failed` | try again |
| `... is damaged. Install it again from the PC.` | `... old bytes differ`, `result sum differs` | folder and device do not match; rebuild or reinstall the folder |
| `... turn the instrument off and on, then try again.` | `unexpected device state` | power off and on |

A folder with a wrong sum, a bad header, rows outside the program or a block outside the allowed area is shown as
`Damaged` and cannot be started. A start is also refused while the ESP module holds the power key, like "Standard".

## Safety limits

- The start mechanism **never writes** the SPI NOR or the disk. It changes only RAM.
- The started program behaves like the same program installed: the factory part stores its settings in the flash during
  normal use, as "Standard" does. Normal use does not write the calibration area `0x1EB000`–`0x1FFFFF` 🟡.
- Do not run **Disk formatting** from the factory menu inside a variant: it erases `/apps` and the loader file 🟡.
- A variant is tied to one base program. On a device with another program in flash it is refused, not run.

Next: [factory-mcp10.md](factory-mcp10.md)
