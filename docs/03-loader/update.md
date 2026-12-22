# Update the loader

Replace `/DPOSMCP.BIN` with a newer (or older) loader file from the PC, over Wi-Fi or USB, with a confirmation on the
device screen. A first install goes through "USB connect" instead
([../02-install/4-loader.md](../02-install/4-loader.md)).

**Needs:** the loader in its menu; battery at least 40 %; a checked loader file (`tools/mkplugin.py check` and the
expected sha256); an absolute rollback folder on the PC; a person at the device.

> **Warning.** Do not power off during the update. If power is lost in the short window described at the end of this
> page, the device starts the stock firmware; put the old file back through "USB connect" from the rollback folder.

## Who can replace the loader

Only a running loader, and only after a person confirms on the device screen. Apps cannot, "Standard" cannot, and plain
file commands cannot: write, delete and rename all refuse `/DPOSMCP.BIN`.

The loader itself checks that:

- the device is in the loader menu;
- the new file was written and passes the same checks as stage 0;
- the battery is at least 40 %, by the loader's own measurement;
- the person confirms on the screen;
- no app start, design load or module update is running.

## The procedure

The PC tool does steps 1–4 and 8–9.

1. Reads the version and the battery.
2. Copies the running `/DPOSMCP.BIN` to the rollback folder on the PC and verifies the copy.
3. Writes the new file as `/DPOSMCP.BIN.new` and verifies its CRC.
4. Sends the update request. The loader checks the temporary file and shows the question.
5. **On the device:**
   - if a finger is on the screen, the loader first asks to lift it:
     `LOADER UPDATE requested: lift your finger from the screen`;
   - the question shows `LOADER UPDATE`, the current version (`Now:  v2.6.0  mcpscope-ldr60`), the new version, its
     length and CRC-32, `Request from: USB` or `Request from: Wi-Fi`, the battery, and
     `Do not power off the instrument while the update runs.`;
   - compare the length and CRC with what the PC printed;
   - **hold `UPDATE` for 2 seconds** (the button says `hold 2 seconds`). Touches in the first second are ignored.
     Lifting the finger restarts the count.

   `CANCEL` is a normal tap. With no answer in 60 s the update is cancelled. After a refusal, a new question can come
   only after 60 s.
6. The loader copies the temporary file over `/DPOSMCP.BIN` (`LOADER UPDATE: replacing the loader file...`), reads the
   result back and compares it with exactly what was shown on the screen.
7. The loader deletes the temporary file.
8. The PC reads the file back and checks its sha256 itself, then sends REBOOT.
9. After the reboot, `info` must show the new build string.

Final messages on the screen:

| Message | Meaning |
|---|---|
| `Loader replaced and checked. REBOOT to start it` | done |
| `Loader update cancelled: nothing changed` | `CANCEL` was tapped |
| `Loader update: no answer in 60 s, nothing changed` | no answer |
| `Loader update refused: battery or state changed, nothing changed` | a condition failed after the confirmation |
| `Loader update FAILED: loader file DAMAGED` (or `old (intact)`, `new`), followed by the state of the temporary file | the copy failed; with `DAMAGED`, the next start goes to the stock firmware |

## Over Wi-Fi

Verified 5 times on the test unit.

1. Wait for the module link (the device must be on for at least 30 s) and read the current state:
   ```sh
   python3 -m mcpscope.tools.wifi status --wait 30
   python3 -m mcpscope.tools.wifi info
   ```
2. Check on the PC only:
   ```sh
   python3 -m mcpscope.tools.wifi loader-update --new release/loader/DPOSMCP.BIN --rollback-dir /abs/rollback --dry-run
   ```
   Expected: the size (90 772 bytes) and sha256 (`05b0195f…`) of the new loader, then
   `--dry-run: checks on the PC passed, the device was not accessed`.
3. Update:
   ```sh
   DPOS_ROLLOUT_OK=1 python3 -m mcpscope.tools.wifi loader-update --new release/loader/DPOSMCP.BIN \
           --rollback-dir /abs/rollback --expect-version mcpscope-ldr60
   ```
   Before the first write the tool reads the FPGA's USERCODE through the module and refuses unless the stock design
   `0x000084D0` is loaded, because the update ends with a reboot.

   Expected output, in this order:
   1. the new loader size and sha256;
   2. the battery level;
   3. the path of the old loader saved in the rollback folder;
   4. `QUESTION ON THE DEVICE SCREEN "update loader": version 0x2060000 (mcpscope-ldr60), length 90772, CRC-32 82d95a84 — check and confirm: hold "update" for 2 s (waits 60 s)`;
   5. after the confirmation, the result "replaced and verified" and, after the reboot, the new build string;
   6. exit code 0.
4. Check:
   ```sh
   python3 -m mcpscope.tools.wifi info
   ```
   Expected: build `mcpscope-ldr60`, version 2.6.0.

## Over USB

Verified twice on the test unit. The Wi-Fi tool refuses a loader update over USB, because without the module it cannot
check which FPGA design is loaded. Use the installer directly, with the stock FPGA design loaded (power off and on
first if an app with its own design ran):

```sh
.venv/bin/python mcpscope/tools/l1/installer.py update --port usb --rollback-dir /abs/rollback \
        --new release/loader/DPOSMCP.BIN --expect-version mcpscope-ldr60 --dry-run
DPOS_ROLLOUT_OK=1 .venv/bin/python mcpscope/tools/l1/installer.py update --port usb --rollback-dir /abs/rollback \
        --new release/loader/DPOSMCP.BIN --expect-version mcpscope-ldr60
```

`--expect-version` is compared with the **build string** (for example `mcpscope-ldr60`), not with the version number.
The installer writes a run log with the battery before every step into the rollback folder. Its exit codes are those
of [apps.md](apps.md#install-an-app).

## Go back to the previous loader

Run the same update with the old file from the rollback folder as `--new`, with its build string in
`--expect-version` (2.4.1: `mcpscope-ldr41`) 🟡 (tried on the PC model only). Folders of firmware variants are shown as
damaged by loaders older than 2.5.0 and cannot be started there; apps are not affected. If the
loader does not start at all, use "USB connect" ([../01-overview/recovery.md](../01-overview/recovery.md)).

## The remaining risk

The FAT file system on the device has no atomic replace; the file is overwritten in place. In the disk model (the real
FatFs code on an image of the device disk), `/DPOSMCP.BIN` is **empty** during 53 of the 119 disk writes of a
replace 🟡.

If power is lost inside that window, stage 0 skips the empty file and the device starts the stock firmware. Put the
old file back through "USB connect" ([../02-install/4-loader.md](../02-install/4-loader.md)). What the flash chip itself
does on a power cut in the middle of a sector write is unknown ❓.

Never update with a low battery, and never without the rollback copy on the PC.

## ESP module firmware

The loader also carries the ESP module's firmware and network settings over the device's USB; replacing the module
firmware also asks on the screen. See [../04-esp32/7-update.md](../04-esp32/7-update.md).
