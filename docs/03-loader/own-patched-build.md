# How to add your own patched firmware build

For developers who have their own patched build of the factory firmware 2025619, as an `.iso`, and want to start it
from the loader menu without installing it. Read [patched-firmware.md](patched-firmware.md) first.

**Needs:** your factory `.iso`, the patched base `.iso` your device was flashed with
([../02-install/3-stage0.md](../02-install/3-stage0.md)), your build's `.iso`, Python with `numpy`.

> **Warning.** The loader checks the folder, not the program. A build that starts from the menu can write the SPI NOR
> flash and the disk like any installed firmware. Never write NOR `0x1EB000`–`0x1FFFFF` (the unit's calibration and
> settings). Verified on one unit only.

A build someone else made is their work: get it from the author, keep the folder on your own PC and device, and do not
publish it.

## Make the folder

`tools/stockpatch.py` compares your build with the program in your device and writes the differences.

1. Build. `name` is up to 31 characters, `text` up to 60, `version` up to 16; only letters, digits, space and
   `! % ( ) * + , - . / : = ? _` (the tool accepts no others). The icon is 48 × 48 RGB565, 4 608 bytes (optional; shown
   by loader 2.6.0 and older). Icon, colour and description for loader 3.0.0: [menu
   fields](../08-develop/app-folder.md#menu-fields).
   ```sh
   python3 tools/stockpatch.py build \
       --base  patch/build/DPOS350P-MCP-loader-v2.iso \
       --stock dpos350p/fw/DPOS350P-FNIRSI-2025619.iso \
       --target my-build.iso --out build/MYFW \
       --name "My build" --text "what it adds" --version 1.0
   ```
   Expected: the list of rows, then `verify: result EQUALS the target EXE byte for byte`.
2. Check it again at any time:
   ```sh
   python3 tools/stockpatch.py verify build/MYFW --base patch/build/DPOS350P-MCP-loader-v2.iso \
           --target my-build.iso --stock dpos350p/fw/DPOS350P-FNIRSI-2025619.iso
   python3 tools/stockpatch.py info build/MYFW
   ```
   `verify` applies the folder the way the loader does.
3. Check the install on the PC, then install ([patched-firmware.md](patched-firmware.md#install-a-variant)). The folder
   name is up to 8 characters.
   ```sh
   python3 -m mcpscope.tools.wifi install --name MYFW --src build/MYFW --rollback-dir /abs/rollback --dry-run
   ```

Extra options: `--blob FILE@ADDRESS` adds your own memory block, `--file FILE` adds a data file that your program reads
from its folder (not `*.BIN`), `--gap` sets how close two differences must be to share one row (default 8).

## What the generator refuses, and why

| Message | Reason |
|---|---|
| `BASE is not the installed image`, `STOCK is not the factory 2025619 image` | the rows are built against exactly these two files |
| `.iso checksum footer invalid`, `.iso sizes differ` | the file is damaged or not an update file of this kind |
| `first 0x1000 bytes or EXE header differ`, `EXE length is not 0x95800` | the build is not based on 2025619, or it changed the image layout |
| `the target reads data from NOR that this device does not have` | the build differs from the base outside the program; see [NOR reads](#nor-reads-outside-the-program) |
| `a difference at 0x... lies in the tail the stock start zeroes` | `0x400954A4`–`0x400957DF` is cleared by the firmware at start |
| `target equals base` | nothing to do |
| `characters without a glyph`, `name 1..31, ...`, `icon is not 4608 bytes`, `data file name ...` | fix the argument |

Differences in the boot logo and the checksum footer are ignored: the logo is shown from flash at power-on only, so a
variant keeps your installed logo.

## NOR reads outside the program

Some builds keep extra code or data in flash next to the program and read it at start. Your device does not have it, and
the start never writes flash. The generator can carry that region in a memory block and point the build's reads at a
small read routine (`mcpscope/tools/stockpatch/norread.S`, 52 bytes) that copies from the block. A read outside the block
returns an error and writes nothing. It never reads the real flash.

This is safe only for a build whose reads are known, so the generator accepts only builds recorded in `NOR_BUILDS` of
`mcpscope/tools/stockpatch/redirect.py`, by the sha256 of the whole `.iso`. The list is empty. Add your record:

```python
NOR_BUILDS = {
    '<sha256 of my-build.iso>': dict(
        title='My build',
        nor_map=(0x71000, 0x20000),         # NOR address and length of the region (in the .iso at address - 0x57000)
        sites=((0x40095010, 'thumb_bl'),),  # each call of spi_flash_read in your code: 'thumb_bl' or 'literal'
        reads=((0x71000, 0x20000),),        # what those calls read, inside nor_map
        reader=0x40093F08, reader_room=56,  # a zero, unused, 4-byte aligned area for the read routine
        runtime_written=(),                 # (address, length) areas your build writes in memory while it runs
    ),
}
```

Then add `--nor-map auto` to the build command (`--blob-base` sets the block address, default `0x43100000`). The values
above are placeholders. The generator finds the call sites itself and refuses if they differ from your record; the
message lists what it found. It also refuses if your changed code references another routine of the flash driver (write,
erase, the save functions), if the reader area is not zero in your build and in the factory image, is referenced or is
written at run time, or if the optional checks fail (`crc_literal`, `len_literal`, `magic`; see the comments in
`redirect.py`). Only Thumb `bl`/`blx` sites and address words can be redirected.

These checks cover the NOR map and the changed code only. They do not prove that the build never writes flash.

## Where code and data may go

| Area | Use |
|---|---|
| `0x40000000`–`0x400954A3` | the program: rows may change anything here, including zero gaps |
| `0x400954A4`–`0x400957DF` | cleared at start: no changes |
| `0x400954A4`–`0x42E68D23` | zero-initialised memory of the firmware: no blocks |
| `0x42E68D24`–`0x43068D27` | stacks of the firmware: no blocks. Code a build places here at run time must be copied there by the build itself |
| `0x430F0000`–`0x437FFFFF` | **the only place for blocks**: up to 4, start address a multiple of 4, no overlap |

Limits: 4 096 rows of up to 4 096 bytes, `PATCH.DAT` up to 256 KiB, a block up to 6 MiB and all blocks together must fit
the loader's staging area (about 6.7 MiB).

## What the loader does and does not do

At start it re-checks the folder, requires the factory FPGA design, 20 % battery, no `.iso` in the disk root and the
expected program in flash; applies the rows in RAM (every old byte must match, and the result must have the expected
CRC-32); stops USB, interrupts, the timer and the capture interface; and jumps to the program as the boot loader of the
device does ([full list](patched-firmware.md#what-the-loader-checks-before-a-start)).

It does **not** analyse or sandbox the program, protect the flash or the disk from it, or reset the other peripherals to
their power-on state. It cannot take control back: the way back is power off and on.

## What to avoid in a build that should start from the menu

- **Code or data kept in flash outside the program.** Keep it inside the program's zero gaps, or give it to the
  generator as a block or a data file. Otherwise you need a `NOR_BUILDS` record.
- **A build made on top of the loader base.** Make your build from the factory `.iso`. If it still contains the loader's
  stage 0 (at `0x40093F00`, called from `0x4003477C`), the started variant loads the loader again instead of your
  program. You may use that gap and that call for your own code.
- **Changes in the cleared tail** `0x400954A4`–`0x400957DF`, or data that relies on zero-initialised memory keeping its
  contents.
- **Writes to SPI NOR.** A write to the program area damages the installed firmware and the loader's start; the
  calibration area must never be written. Keep your settings on the disk.
- **Replacing the power routines** (power button polling, power off). Switching off, also through the ESP module's key,
  may then not work as expected 🟡. Use the button.
- **Changing the generator code or its limits.** The output is connected to the user's circuit 🟡.
- **Disk writes without being asked, and clean-up functions that delete outside your own folder.** Leave `/apps`,
  `/fpga`, `/cal`, `/DPOSMCP.BIN` and the user's files alone, and do not leave an `.iso` in the disk root.
- **Assuming a cold start.** Memory and peripherals were used by the loader before your program starts. Initialise what
  you use.
- **Changes to the boot logo** expecting to see them: they are ignored.

If your build changes one of these, say so to the people who run it.

## Known limits

- NOR redirection was run on the test unit with one build. Your own record is a new case: check it with `verify`
  before you install the folder.
- Whether a particular build comes up correctly from a warm start can only be seen on the device. If it hangs, switch
  the device off with the button.

Next: [update.md](update.md)
