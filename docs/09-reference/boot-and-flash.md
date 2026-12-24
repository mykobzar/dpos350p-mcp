# How the device boots, and what is in the SPI NOR

For developers and curious device users: the boot sequence, how the stock updater writes the SPI NOR, the NOR map with
the places stage 0 changes, and what this stack does with the NOR. This is how the stack adds its own apps
while the stock firmware stays intact.

Sources: static analysis of the stock boot code (from a public NOR dump of another DPOS350P on the same firmware) and
of the official update file; the stage-0 emulation; installs on the test unit. Only offsets and behaviour are given
here, no FNIRSI code.

![Boot flow: boot ROM, BT0, stock firmware with stage 0, the loader, "Standard" or an app](../../images/boot-flow.svg)

*The boot flow with stage 0 installed (drawing).*

## Boot sequence

1. The CPU boot ROM loads BT0 from the NOR and checks BT0's own checksum.
2. BT0 reads 32 bytes at `0xA8000`. If they start with `eGON.EXE`, it loads the stock firmware to `0x40000000`
   (without its 32-byte header) and jumps to it. **Only the magic is checked, no checksum.**
3. If the magic is missing, BT0 starts the **stock updater** at `0x18000` instead.
4. In the stock firmware, stage 0 watches the touch screen for the first 60 frames (about 1.6 s). Touch → stay in the
   stock firmware. No touch → load `/DPOSMCP.BIN` (the loader) from the internal disk.
5. The loader shows its menu: **"Standard"** (stock oscilloscope) or an app.

## How the stock updater works

1. At start, the stock firmware looks in the disk root for the first file whose extension after the first dot is
   exactly lower-case `iso`. It needs a size of at least 1000 bytes, the first bytes `DPOS350P` and a correct checksum
   footer. A bad file is **deleted**.
2. For a good file, the firmware zeroes 4 KB at NOR `0xA8000` (the firmware header) and resets through the watchdog.
   BT0 then finds no firmware header and starts the updater (NOR `0x18000`).
3. The updater looks for a file with the extension `iso`. If there is none, it switches the device into **USB disk
   mode** and waits, so you can copy an `.iso` from the PC.
4. It writes the image to the NOR from `0x58000` in 100 steps with a progress bar 🟡 (from the updater code), reads
   everything back and checks the footer. **Only then** does it write the 8-byte firmware magic at `0xA8000`, as the
   very last step.
5. It deletes the `.iso` after any outcome and reboots. If anything failed, the magic is not written, the device starts
   in the updater again and shows itself as a USB disk, where you can put a good `.iso`.

**The updater never touches `0x1EB000`–`0x1FFFFF`** 🟡 (analysis). A failed update therefore does not make the device
unbootable. The only thing that can do so through this path is code that hangs *after* BT0 on every start, such as a
broken stage 0. That is why stage 0 is emulated on the exact `.iso` before it is flashed
([02-install/3-stage0.md](../02-install/3-stage0.md)).

### The checksum footer

The updater checks a 9-word footer in the last 36 bytes of the `.iso`, stored big-endian: the sum of the bytes and 8
sums of bit indices over `[0x1000, size − 36)`. `tools/fnirsi_iso.py` recomputes it. The algorithm follows the public
`mkubi/FNIRSI-DPOS350P-Hack` documentation and a reading of the updater ✅.

## SPI NOR map (2 MB, W25Q16JV)

The image headers were read from a public NOR dump of another unit on the same firmware. The test unit's own NOR
backup matched it in BT0 and the updater ✅; its firmware area matched the patched `.iso` ✅.

| NOR offset | Content | Length | Written by |
|---|---|---|---|
| `0x000000` | BT0 (`eGON.BT0`), loaded by the boot ROM, which checks its checksum | `0x6800` | nobody |
| `0x018000` | stock updater (`eGON.EXE`) | `0x24800` | nobody |
| `0x058000` | boot logo (`eGON.BMP`); start of the area written from an `.iso` | `0x18a00` | stock updater |
| `0x0A8000` | stock firmware (`eGON.EXE`), loaded to DRAM `0x40000000` without its 32-byte header | `0x95800` | stock updater; the firmware zeroes its header to request an update |
| `0x058000`–`0x13E855` | everything written from the 2025-06-19 `.iso` (`.iso` bytes from `0x1000` to the end, footer included) | | stock updater |
| `0x0DC79C` | stage-0 hook: one `bl` instruction (firmware address `0x4003477c`) | 4 | stock updater, from the patched `.iso` |
| `0x13BF20`–`0x13CF00` | stage-0 code in a zero gap (firmware addresses `0x40093f00`–`0x40094ee0`) | ≤ `0xfe0` | stock updater, from the patched `.iso` |
| `0x13E855`–`0x1EAFFF` | free | | nobody |
| `0x1EB000`–`0x1FFFFF` | **settings and factory calibration of this unit** | | stock firmware menus (below) and `Restore` of the app Service. **Never erase; nothing replaces it** |

The NOR offsets of the hook and the gap are computed 🟡: firmware address − `0x40000000` + `0x51020` gives the `.iso`
offset, and NOR offset = `.iso` offset + `0x57000`.

### Inside the calibration area

From analysis of the stock firmware:

| Range | Written by |
|---|---|
| `0x1F3000`–`0x1FA000` | preset save and select, language, "Factory settings" (settings only) |
| `0x1FB000` | "System calibration" |
| `0x1F0000` | generator calibration |
| `0x1EB000`, `0x1EC000`, `0x1F2000` | the factory test |

## What this stack does with the NOR

- The loader, the scope app and RADIO contain no NOR write code.
- The app Service reads the whole NOR. Its `Restore` writes the calibration blocks `0x1EB000`–`0x1F2FFF` and
  `0x1FB000`–`0x1FFFFF` (13 sectors of 4 KB), only sectors that differ, and only from a file saved on the same unit. The
  settings `0x1F3000`–`0x1FAFFF` and everything below `0x1EB000` are never written. The list of sectors is fixed in
  `mcpscope/tools/service/app/src/nor_wr.c`.
- For the recovery mode Service puts the NOR to sleep (command `0xB9`) and resets the CPU; the PC program wakes it
  (`0xAB`).
- The app core's SPI driver for the ESP module keeps the NOR chip select high and uses only the read command `0x03`
  for the NOR.
- The only other NOR change you make is installing the patched `.iso` with the stock updater, once.

Disk and memory maps: [disk-and-memory.md](disk-and-memory.md).
