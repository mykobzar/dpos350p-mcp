# Add a program with the browser page

For anyone whose device already shows the loader menu and who wants one more tile in it, without the command line and
without the ESP module. A program is one folder `/apps/<NAME>/` on the internal disk; the
[browser page](https://mykobzar.github.io/dpos350p-mcp/apps/) gives that folder as one zip archive, and you copy it
with a file manager.

**Needs:** the loader in its menu ([../02-install/README.md](../02-install/README.md)), a PC with a web browser, a
USB-C data cable, battery at least 40 %. For the two variants of the factory firmware also your own official update
file `DPOS350P-FNIRSI-2025619.iso`, the one you used for the install.

> **Warning.** A plain copy keeps no copy of what it replaces and does not protect other folders. Copy the program
> folder **into** `apps`; never let the PC replace the folder `apps` as a whole: it holds your other programs and, in
> `apps/<NAME>/CAL/`, calibration files of this unit.

## The programs of the page

| Program | Folder | What you choose on the page | ESP module | Page |
|---|---|---|---|---|
| Factory + MCP10 | `MCP10` | your official update file | not needed | [factory-mcp10.md](factory-mcp10.md) |
| Factory + LCR meter | `LCR` | your official update file | not needed | [factory-lcr.md](factory-lcr.md) |
| Service | `SERVICE` | nothing | not needed | [service.md](service.md) |
| PC oscilloscope | `C1TEST` | nothing | **needed** to start it | [../05-scope/README.md](../05-scope/README.md) |
| RADIO | `RADIO` | nothing | **needed** to start it | [../07-radio/README.md](../07-radio/README.md) |

- **Service, PC oscilloscope, RADIO:** the archive is the folder of `release/`, unchanged, packed by
  `tools/mk_app_table.py`. The page shows its size and sha256. No FNIRSI file is in it.
- **Factory + MCP10, Factory + LCR meter:** variants of the factory firmware
  ([patched-firmware.md](patched-firmware.md)). Their folders hold parts of that firmware, so they are not shipped. The
  page makes the folder in the browser tab from your official update file and gives the archive out only if it has
  the sha256 the project publishes: it is then identical, byte for byte, to the folder
  `mcpscope/tools/stockpatch/mkfolders.sh` and `mcpscope/tools/l3/appfolders/build.py` build on a PC. The file is not
  sent anywhere; the script of the page cannot make a request. **Do not share this archive or the folder.**

## Steps

1. Open the [page](https://mykobzar.github.io/dpos350p-mcp/apps/), choose the program and get the archive. Unpack it on
   the PC. It holds one folder `apps` with the program folder inside, for example `apps/MCP10`.
2. In the loader menu touch **"Standard"**. On the oscilloscope screen open **System → "USB connect"** and connect the
   cable. The disk of the device appears on the PC.
3. On that disk open the folder `apps` and copy the program folder into it, for example `MCP10`. Keep the name as it
   is. If the disk has no folder `apps` yet, copy the whole folder `apps` from the archive to its top level. Eject the disk on the PC ("Eject", "Safely remove") and wait until the PC says it is done.
4. Unplug the cable. Switch the device off and on. The loader menu shows the new tile; one touch starts it.

How each PC action is done on your system: [../02-install/windows.md](../02-install/windows.md),
[../02-install/macos.md](../02-install/macos.md).

## What the loader does with a copied folder

The loader has no list of programs. It reads the folder `/apps` every time it shows the menu
(`mcpscope/loader/src/ldr_apps.c`), so a copied folder needs nothing else.

| On the disk | What the menu shows |
|---|---|
| the whole folder | the tile; it starts |
| the folder without `APP.INF` (the copy stopped early; `APP.INF` is the last file of the archive) | the tile with `Not fully installed`; it does not start |
| a file named in `APP.INF` missing, cut short or changed | the tile with `Damaged`; it does not start |
| the icon or the description text missing or changed | the tile without it; the program starts |
| a folder name that is not 1–8 characters `A`–`Z`, `0`–`9`, `_` | no tile |
| files a PC adds on its own (`.DS_Store`, names starting with `._`, `System Volume Information`) | not read |

In the first three cases copy the folder again. To remove a program, delete its folder through "USB connect"; if it
holds a folder `CAL`, copy that to the PC first.

For the two variants the loader checks more before a start
([patched-firmware.md](patched-firmware.md#what-the-loader-checks-before-a-start)). Two points matter after a copy:

- Keep no `.iso` file on the top level of the disk. The variant does not start while one is there.
- The folder fits only a device whose firmware was installed from the patched update file of this project. On any
  other firmware the loader answers `it was made for another factory firmware` and stays in its menu.

## For maintainers

- The data of the page is generated: `python3 tools/mk_app_table.py` writes it, `--check` compares, `--out-dir DIR`
  builds the archives of the prebuilt apps. The publication (`.github/workflows/pages.yml`) runs the last two.
- `release/variants/` holds what the page needs for the two variants: the stage 0 of the variants (`STAGE0.BIN`), the
  two app programs with the firmware signature words left empty (`MCP10.BIN`, `LCR.BIN`; not installable as they
  are), their `APP.INF` (`*.INF`) and 48 × 48 icons (`*.565`), and `variants.json` with the sha256 of the two archives.
  No file there holds a byte of the factory firmware.
- After a change of the variant sources, rebuild and refresh these files, then the page:
  ```sh
  sh mcpscope/tools/stockpatch/mkfolders.sh "$PWD/build/variants"
  python3 mcpscope/tools/l3/appfolders/build.py MCP10 build/variants/MCP10 --out build/variants-menu
  python3 mcpscope/tools/l3/appfolders/build.py LCR build/variants/LCR --out build/variants-menu
  python3 tools/mk_app_table.py --import build/variants/work build/variants-menu
  python3 tools/mk_app_table.py
  ```
  `--import` refuses unless its own computation gives every file of both folders byte for byte.
- Tests: `host/tests/test_web_apps_page.py` (the page in a headless Chrome against the generators).

Next: [patched-firmware.md](patched-firmware.md)
