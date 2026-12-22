# Install stage 0

Patch your official update file with stage 0, prove the result in the emulator, and flash it with the stock updater.
Stage 0 is what lets the device start the loader while the stock firmware stays intact.

**Needs:** [1-pc-setup.md](1-pc-setup.md) and [2-backup.md](2-backup.md) done; battery at least 40 %.

> **Warning.** Step 5 writes the firmware area of the SPI NOR flash. Flash an `.iso` only after the emulation in
> step 4 passed **on that exact file**. A stage 0 that hangs on every start can only be fixed in FEL mode, with the
> case open ([../01-overview/recovery.md](../01-overview/recovery.md)).

## What stage 0 is

Stage 0 is 484 bytes of code (`patch/loader/loader.c`) placed in a 4 KB all-zero gap of the stock firmware image at
`0x40093f00` (room for at most `0xfe0` bytes). It replaces one call in the firmware main loop. For the first 60 frames
(about 1.6 s) it watches the touch screen; a touch keeps the stock firmware. Otherwise it reads `/DPOSMCP.BIN`, checks
its header and sum, and runs it. A missing, empty, truncated or wrongly summed file is skipped.

Run every command from the repository root. Steps 1–4 do not touch the device.

## 1. Get stage 0

Take the prebuilt `release/stage0/loader.bin` and put it where the tools expect it:

```sh
mkdir -p patch/build
cp release/stage0/loader.bin patch/build/loader.bin
sha256sum patch/build/loader.bin
```

Expected: `c380a06af0f337dc68e6c64ebf84b4663d15273ccaa49c69518bd37d46215fcf`. This is the stage 0 running on the
test unit. To build it yourself, see [../08-develop/loader-build.md](../08-develop/loader-build.md); a rebuild from
this repository with the toolchain of [1-pc-setup.md](1-pc-setup.md) gives the same bytes.

## 2. Make the patched `.iso`

```sh
python3 tools/mkpatch.py dpos350p/fw/DPOS350P-FNIRSI-2025619.iso patch/build/loader.bin \
        patch/build/DPOS350P-MCP-loader-v2-UNTESTED.iso
```

Expected:

```text
patch/build/DPOS350P-MCP-loader-v2-UNTESTED.iso: 948310 bytes, sha256 64de5791ba7f700455ecbc56298c3f289e6a7af0059b8eccfefdea4a72cbfc38
changed bytes: 445 (loader 484 @ 0x40093f00, hook @ 0x4003477c, 4 descriptor bytes, footer 36)
```

`tools/mkpatch.py` **refuses to run** unless:

- the stock file has sha256 `6635ddd6…d58c` and a valid checksum footer;
- the gap `0x40093f00..0x40094ee0` is all zeros;
- the hook site `0x4003477c` contains `bl ui_dispatch`;
- the USB descriptors are where expected.

It then makes four changes inside the firmware image `eGON.EXE`:

1. writes stage 0 into the gap;
2. redirects the main-loop call `bl ui_dispatch` at `0x4003477c` to stage 0;
3. changes 4 bytes in the stock CDC USB descriptors: three class bytes to vendor class (`0xff`), the device class to
   `0x00`. Linux `cdc_acm` and ModemManager then leave the device alone. The stock firmware never enables this USB mode
   itself; the loader does;
4. recomputes the 9-word checksum footer.

The header and the length of `eGON.EXE` stay unchanged; BT0 checks only its 8-byte magic.

Keep the output path exactly as above: `tools/plugin_emu.py`, `host/tests/test_stage0_emu.py` and
`tools/nor_backup.py` look for the file there.

Do not share the patched `.iso`. It is FNIRSI's firmware with 445 bytes changed.

## 3. Put the test plugin in place

The emulation runs a small test program, `patch/plugin/dummy.c`, which draws a frame counter. A prebuilt copy is in
`release/stage0/DPOSMCP-dummy.BIN`; the emulation test expects it under `patch/build/`:

```sh
mkdir -p patch/build
cp release/stage0/DPOSMCP-dummy.BIN patch/build/DPOSMCP-dummy-UNTESTED.BIN
sha256sum patch/build/DPOSMCP-dummy-UNTESTED.BIN
```

Expected sha256: `31359571b43f1442a10c9c63b23e3ed6721ee69d3e69340cb2859b086fb92021`.

To build it yourself instead (ARM toolchain from [1-pc-setup.md](1-pc-setup.md)):

```sh
cd patch/plugin && sh build.sh dummy.c && cd ../..
python3 tools/mkplugin.py pack patch/plugin/plugin.bin patch/plugin/plugin.syms patch/build/DPOSMCP-dummy-UNTESTED.BIN
```

`mkplugin.py` prints `payload 312 bytes`; the file has the same sha256 as above.

## 4. Run the stage-0 emulation (mandatory)

```sh
.venv/bin/python -m pytest host/tests/test_stage0_emu.py -q --basetemp "$PWD/.pytest-stage0" \
  --deselect host/tests/test_stage0_emu.py::test_v2_differs_from_flashed_v1_only_in_descriptors \
  --deselect host/tests/test_stage0_emu.py::test_v2_descriptors_vendor_class_endpoints_unchanged
```

Expected: all tests pass, none fail. Give pytest its own folder with `--basetemp`. The two deselected tests compare
with an earlier patched image that is not in this repository.

If any test fails: **do not flash**. Check that the three files of steps 1–3 are at their paths and have the expected
hashes.

What the test proves, using the Unicorn ARM emulator (`tools/plugin_emu.py`):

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

## 5. Flash with the stock updater

How the stock updater takes the file (full description:
[../09-reference/boot-and-flash.md](../09-reference/boot-and-flash.md)): at start, the stock firmware looks in the disk
root for the first file whose extension after the first dot is exactly lower-case `iso`, of at least 1000 bytes,
starting with `DPOS350P`, with a correct footer. A bad file is **deleted**. A good one makes the firmware clear its own
header and restart into the updater, which writes the file from NOR `0x58000` in 100 steps, reads it back, checks the
footer and only then writes the firmware magic, as the last step. The `.iso` is deleted after any outcome. If anything
fails, the magic is not written and the updater starts again as a USB disk. It never writes `0x1EB000`–`0x1FFFFF`.

1. Power on normally. Open **System → "USB connect"** and connect the cable. The disk "V3S Disk" (`0483:5720`) appears.
2. Mount it read-write and copy the patched file to the **root** under a name with only one dot and a lower-case `iso`:
   ```sh
   sudo mount -o rw,uid=$(id -u) /dev/sdX1 /mnt/dpos
   cp patch/build/DPOS350P-MCP-loader-v2-UNTESTED.iso /mnt/dpos/DPOS350P-MCP.iso
   ls /mnt/dpos/*.iso
   sync && sudo umount /mnt/dpos
   ```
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
([5-uninstall.md](5-uninstall.md)).

Next: [4-loader.md](4-loader.md)
