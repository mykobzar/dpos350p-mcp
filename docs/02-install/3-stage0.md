# Install stage 0

Make the patched copy of the official update file and flash it with the stock updater. Stage 0 is what lets the device
start the loader while the stock firmware stays intact.

There are two equal ways to make the file, and both give the same bytes:

- **A. The page in your browser** ([mykobzar.github.io/dpos350p-mcp](https://mykobzar.github.io/dpos350p-mcp/)): it needs only a browser. It gives out the file only if it
  has exactly the published sha256.
- **B. One command on the PC** (`tools/make_stage0_iso.py`): it also runs the stage-0 emulation on the file on your PC.

**Needs:** [2-backup.md](2-backup.md) done; for way B also [1-pc-setup.md](1-pc-setup.md); battery at least 40 %.

> **Warning.** Step 2 writes the firmware area of the SPI NOR flash. Flash only an `.iso` that step 1 gave you: the
> page offered it for download (way A), or the command ended with `PASS` **for that exact file** (way B). A stage 0
> that hangs on every start can only be fixed in FEL mode, with the case open
> ([../01-overview/recovery.md](../01-overview/recovery.md)).

## What stage 0 is

Stage 0 is 484 bytes of code (`patch/loader/loader.c`) placed in a 4 KB all-zero gap of the stock firmware image at
`0x40093f00` (room for at most `0xfe0` bytes). It replaces one call in the firmware main loop. For the first 60 frames
(about 1.6 s) it watches the touch screen; a touch keeps the stock firmware. Otherwise it reads `/DPOSMCP.BIN`, checks
its header and sum, and runs it. A missing, empty, truncated or wrongly summed file is skipped.

Installing it puts the stock firmware of 2025-06-19 with stage 0 on the device, in place of whatever firmware version
the device has now.

Run every command from the repository root. Step 1 does not touch the device.

## 1. Make the patched `.iso`

### Way A: the page in your browser

1. Open the [patch page](https://mykobzar.github.io/dpos350p-mcp/) in a browser. The same page is in the repository as
   `web/index.html` and works when opened from the disk.
2. Press **Get the official file and patch it**. The page downloads the archive `DPOS350P_Firmware_file.zip` from
   FNIRSI's file server straight into the browser tab; this is the only time it contacts the network, and none of
   your files is sent anywhere. If you already have the archive or `DPOS350P-FNIRSI-2025619.iso`, choose that file
   under "Or use a file you already have" instead: then the page works without a connection.
3. The page checks that the update file has sha256 `6635ddd6…d58c`, adds stage 0 and checks that the result has sha256
   `64de5791ba7f700455ecbc56298c3f289e6a7af0059b8eccfefdea4a72cbfc38`. Expected: a green box that starts with
   `Ready: DPOS350P-MCP.iso, 948310 bytes.` and the button **Download DPOS350P-MCP.iso**.
4. Press the download button. The browser saves `DPOS350P-MCP.iso`. If the downloads folder already holds a file with
   this name, the browser saves the new one under another name, such as `DPOS350P-MCP (1).iso`: rename it to
   `DPOS350P-MCP.iso` before step 2.

**Go on only with a file the page gave you.** A red box that starts with `Refused. No file is given out.` names the
reason, and there is no download button: another firmware version, an incomplete or changed file, an archive without
the update file, or a download that did not succeed. After a failed download, get the archive yourself from the FNIRSI
"Manuals & Firmwares" page for the DPOS350P and choose it on the page.

A file with the sha256 above is identical, byte for byte, to the patched file the project ran through
the stage-0 emulation described under way B. The page does not run the emulation on your PC; way B does.

The part "Check a file" of the page shows the sha256 of any file you choose and names it if it is the official update
file, the patched update file or a file of `release/`.

### Way B: one command on the PC, with the emulation

```sh
.venv/bin/python tools/make_stage0_iso.py dpos350p/fw/DPOS350P-FNIRSI-2025619.iso
```

The argument is your official update file ([1-pc-setup.md](1-pc-setup.md#5-the-official-update-file)). Expected, after
a few seconds:

```text
official file and stage-0 files: sha256 as published
patched file: sha256 as published
stage-0 emulation on the patched file: 24 passed, 0 failed, 0 skipped
PASS: /…/patch/build/DPOS350P-MCP-loader-v2.iso  sha256 64de5791ba7f700455ecbc56298c3f289e6a7af0059b8eccfefdea4a72cbfc38  (stage-0 emulation passed on this file: 24 tests)
```

**Go on only if the last line starts with `PASS`** (exit code 0). The patched file is then at
`patch/build/DPOS350P-MCP-loader-v2.iso`, where the other tools of the project look for it. To write it somewhere
else, give the path as a second argument.

If the last line starts with `FAIL` (exit code 1), it names the reason, and **there is no patched file: do not flash
anything**.

| The `FAIL` line says | What to do |
|---|---|
| `this Python … cannot import the package "unicorn"` | run the command with `.venv/bin/python`, as written above ([1-pc-setup.md](1-pc-setup.md#2-python-packages)) |
| `the official update file is not the expected file` | you have another file or another firmware version; only `DPOS350P-FNIRSI-2025619.iso` with sha256 `6635ddd6…d58c` is accepted |
| `the stage-0 code is not the expected file`, `the test program of the emulation is not the expected file` | a file in `release/stage0/` was changed; take it again from the repository (`cd release && sha256sum -c SHA256SUMS`) |
| `the output path already holds another file` | the tool replaces only its own earlier result; give another output name |
| `the stage-0 emulation did not pass on the patched file` | the output of the failed tests is printed above that line; do not flash |

What the command does, in this order; any step that fails ends it:

1. Checks that your official file, `release/stage0/loader.bin` (stage 0, sha256 `c380a06a…5fcf`) and
   `release/stage0/DPOSMCP-dummy.BIN` (a small test program for the emulation, sha256 `31359571…2021`) are exactly the
   published files. This `loader.bin` is the stage 0 running on the test unit.
2. Runs `tools/mkpatch.py` on a copy of your file. It refuses unless the gap `0x40093f00..0x40094ee0` is all zeros, the
   hook site `0x4003477c` contains `bl ui_dispatch`, and the USB descriptors are where expected. Then it makes four
   changes inside the firmware image `eGON.EXE` (445 bytes of the file differ afterwards):
   1. writes stage 0 into the gap;
   2. redirects the main-loop call `bl ui_dispatch` at `0x4003477c` to stage 0;
   3. changes 4 bytes in the stock CDC USB descriptors: three class bytes to vendor class (`0xff`), the device class
      to `0x00`. Linux `cdc_acm` and ModemManager then leave the device alone. The stock firmware never enables this
      USB mode itself; the loader does;
   4. recomputes the 9-word checksum footer.

   The header and the length of `eGON.EXE` stay unchanged; BT0 checks only its 8-byte magic.
3. Checks that the result has sha256 `64de5791…fc38`.
4. Runs the stage-0 emulation, `host/tests/test_stage0_emu.py`, **on that result**, and accepts only 24 passed tests
   with none failed and none skipped.
5. Only then writes the file to its place and reads it back.

Do not share the patched `.iso`. It is FNIRSI's firmware with 445 bytes changed.

### What the emulation proves

It uses the Unicorn ARM emulator (`tools/plugin_emu.py`):

- **The `.iso` itself:** it passes the stock updater's checks (size, the `DPOS350P` prefix, the footer, computed as the
  updater does) and BT0's check (magic `eGON.EXE`, length `0x95800`). It differs from the stock file only in the gap,
  the hook, the descriptor bytes and the footer.
- **Stage 0 running inside the real patched image:**
  1. without `/DPOSMCP.BIN` the device stays stock;
  2. the file is opened exactly on frame 60;
  3. a touch during boot skips loading;
  4. a "release" touch event does not skip;
  5. a valid plugin is loaded and called every frame;
  6. eleven kinds of broken file never run;
  7. read errors and short reads are handled;
  8. a plugin whose `init` returns NULL leaves the stock firmware running;
  9. the file buffer lies outside the plugin and the stack;
  10. the stock USB-disk and HID descriptors are untouched.

### What stage 0 does with a broken loader file

The same stage 0 was also run in emulation against real loader files cut at **every** length (all 24 005 lengths of a
24 KB loader, and up to 96 KiB, 98 337 lengths, of a larger one), with every header and body byte corrupted in bit 0
and in bit 7:

| Kind of broken `/DPOSMCP.BIN` | What stage 0 does |
|---|---|
| missing, empty, cut short, or with a wrong body sum | skips it; the device stays stock |
| damaged header | **may run garbage**. The sum covers only the body. `entry` is checked only to be less than the size, so an odd value switches the CPU to Thumb mode. `hdr_version`, `fw_tag` and `flags` are not checked |

The way out of the second case: touch the screen at power-on, then fix the file through "USB connect".

## By hand, with your own stage-0 build

For those who build or change stage 0 ([../08-develop/loader-build.md](../08-develop/loader-build.md)).
`tools/make_stage0_iso.py` accepts only the published stage 0, so a changed one goes through the separate steps. A
rebuild from this repository with the toolchain of [1-pc-setup.md](1-pc-setup.md#4-arm-toolchain) gives the published
bytes, and then the one command above is enough.

1. Put stage 0 and the test program where the tools expect them. The test program is `patch/plugin/dummy.c`, which
   draws a frame counter; the prebuilt copy is used here:
   ```sh
   mkdir -p patch/build
   cp patch/loader/loader.bin patch/build/loader.bin
   cp release/stage0/DPOSMCP-dummy.BIN patch/build/DPOSMCP-dummy-UNTESTED.BIN
   ```
   To build the test program yourself:
   ```sh
   cd patch/plugin && sh build.sh dummy.c && cd ../..
   .venv/bin/python tools/mkplugin.py pack patch/plugin/plugin.bin patch/plugin/plugin.syms patch/build/DPOSMCP-dummy-UNTESTED.BIN
   ```
   `mkplugin.py` prints `payload 312 bytes`; the file has sha256
   `31359571b43f1442a10c9c63b23e3ed6721ee69d3e69340cb2859b086fb92021`.
2. Make the patched `.iso`. Keep the output path: `tools/plugin_emu.py` and `host/tests/test_stage0_emu.py` look for
   the file there.
   ```sh
   .venv/bin/python tools/mkpatch.py dpos350p/fw/DPOS350P-FNIRSI-2025619.iso patch/build/loader.bin \
           patch/build/DPOS350P-MCP-loader-v2.iso
   ```
   Expected with the published stage 0:
   ```text
   patch/build/DPOS350P-MCP-loader-v2.iso: 948310 bytes, sha256 64de5791ba7f700455ecbc56298c3f289e6a7af0059b8eccfefdea4a72cbfc38
   changed bytes: 445 (loader 484 @ 0x40093f00, hook @ 0x4003477c, 4 descriptor bytes, footer 36)
   ```
3. Run the stage-0 emulation on it (mandatory):
   ```sh
   .venv/bin/python -m pytest host/tests/test_stage0_emu.py -q --basetemp "$PWD/.pytest-stage0" \
     --deselect host/tests/test_stage0_emu.py::test_v2_differs_from_flashed_v1_only_in_descriptors \
     --deselect host/tests/test_stage0_emu.py::test_v2_descriptors_vendor_class_endpoints_unchanged
   ```
   Expected last line: **`24 passed, 2 deselected in …`**, with no `failed`, `error` or `skipped` in it. Anything
   else: **do not flash**. A Python without the `unicorn` package ends with an error here, not with a pass. The two
   deselected tests compare with an earlier patched image that is not in this repository.

## 2. Flash with the stock updater

How the stock updater takes the file (full description:
[../09-reference/boot-and-flash.md](../09-reference/boot-and-flash.md)): at start, the stock firmware looks in the disk
root for the first file whose extension after the first dot is exactly lower-case `iso`, of at least 1000 bytes,
starting with `DPOS350P`, with a correct footer. A bad file is **deleted**. A good one makes the firmware clear its own
header and restart into the updater, which writes the file from NOR `0x58000` in 100 steps, reads it back, checks the
footer and only then writes the firmware magic, as the last step. The `.iso` is deleted after any outcome. If anything
fails, the magic is not written and the updater starts again as a USB disk. It never writes `0x1EB000`–`0x1FFFFF`.

Steps 1 and 2 without the command line, with File Explorer or the Finder:
[windows.md](windows.md#put-the-update-file-on-the-disk), [macos.md](macos.md#put-the-update-file-on-the-disk).

1. Power on normally. Open **System → "USB connect"** and connect the cable. The disk "V3S Disk" (`0483:5720`) appears.
   Below, `/dev/sdX1` is its partition; `.venv/bin/python mcpscope/tools/l0_backup.py --find` names the disk
   ([2-backup.md](2-backup.md#1-back-up-the-internal-disk)).
2. Mount it read-write and copy the patched file to the **root** under a name with only one dot and a lower-case `iso`:
   ```sh
   sudo mkdir -p /mnt/dpos
   sudo mount -o rw,uid=$(id -u) /dev/sdX1 /mnt/dpos
   cp patch/build/DPOS350P-MCP-loader-v2.iso /mnt/dpos/DPOS350P-MCP.iso
   ls /mnt/dpos/*.iso
   sync && sudo umount /mnt/dpos
   ```
   After way A, copy the downloaded `DPOS350P-MCP.iso` in place of `patch/build/DPOS350P-MCP-loader-v2.iso`.
   Check: `ls` shows only `DPOS350P-MCP.iso`. There must be **no other `*.iso`** in the root.
3. Leave "USB connect" on the device screen and unplug the cable. Power the device off and on.
4. The device restarts into the updater and writes the firmware (a 100-step progress bar, known from the updater code
   🟡). Wait until the oscilloscope screen comes back. **Do not press the power button meanwhile.**
5. Check:
   - the oscilloscope works as before (stage 0 without `/DPOSMCP.BIN` changes nothing);
   - in "USB connect", the `.iso` is gone from the root.

   The stock menu has no firmware version display, so the patch is not visible there.

**If it fails:** if the device stays in a USB-disk-only mode after the update, the updater did not accept the file.
Copy the **original** `DPOS350P-FNIRSI-2025619.iso` to that disk and power cycle
([5-uninstall.md](5-uninstall.md)). Never format the disk on the PC, in this state or any other: the updater formats
such a disk itself and the files on it are lost
([../09-reference/boot-and-flash.md](../09-reference/boot-and-flash.md#how-the-stock-updater-works)).

Next: [4-loader.md](4-loader.md)
