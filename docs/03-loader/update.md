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
5. **On the device** (loader 3.0.0 and newer; for an update from 2.6.0 see [below](#the-question-of-loader-260)):
   - if a finger is on the screen, the loader first asks to lift it:
     `Update the loader? Lift your finger to answer.`;
   - the question `Update the loader?` shows where the request came from, the present version (`Now`), the new version
     (`New`), the seconds left to answer and `Do not power off during the update.` If both versions have the same
     number, the build strings are shown too;
   - compare the new version with what the PC printed;
   - **hold `Update: hold 2 s`**, the right key. A bar shows the progress. Touches in the first second are ignored.
     Lifting the finger restarts the count.

   `Cancel`, the left key, is a normal touch. With no answer in 60 s the update is cancelled. After a refusal, a new
   question can come only after 60 s.
6. The loader copies the temporary file over `/DPOSMCP.BIN` (`Updating the loader`, `Do not power off.`), reads the
   result back and compares its length and CRC-32 with those of the checked file.
7. The loader deletes the temporary file.
8. The PC reads the file back and checks its sha256 itself, then sends REBOOT.
9. After the reboot, `info` must show the new build string.

Final messages on the screen:

| Message | Meaning |
|---|---|
| `Loader updated. Turn the instrument off and on to use it.` | done; the PC tool restarts the device itself |
| `Loader update cancelled. Nothing changed.` | `Cancel` was touched |
| `Loader update: no answer in 60 s. Nothing changed.` | no answer |
| `The loader was not updated: battery under 40 %, or the instrument was busy. Nothing changed.` | a condition failed after the confirmation |
| `Loader update failed. The old loader is in place.` | the copy failed; the old file is whole |
| `Loader update ended with an error, but the new loader is in place.` | the new file is whole |
| `Loader update failed, the loader is damaged. Do not power off: send the update again from the PC.` | the running loader is still in memory and can take the file again. After a power-off the device starts the stock firmware |

### The question of loader 2.6.0

When you update **from 2.6.0**, the running loader is still the old one, so its question looks different and its keys
are **the other way round**:

| | Loader 2.6.0 | Loader 3.0.0 and newer |
|---|---|---|
| Title | `LOADER UPDATE` | `Update the loader?` |
| Update, hold 2 s | **left**, `UPDATE` | right, `Update: hold 2 s` |
| Cancel, a touch | **right**, `CANCEL` | left, `Cancel` |

The question of 2.6.0 also shows the length and the CRC-32 of the new file; compare them with what the PC printed.

## From 3.0.0 to 3.1.0

Loader 3.1.0 has the menu and the screens of 3.0.0. It adds two things for the ESP module with firmware 0.16.0: the PC
can set a new module password and can reset the module to "never set up", both only over the device's USB, the reset
only after the question `Reset the module?` on the screen
([../04-esp32/6-wifi-setup.md](../04-esp32/6-wifi-setup.md#the-module-password-is-forgotten)).

The update is the procedure of this page with `release/loader/DPOSMCP.BIN` as the new file and `mcpscope-ldr71` as the
expected build string; the commands are below. The way back to 3.0.0 is the same update with the file the tool saved
in your rollback folder ([Go back to the previous loader](#go-back-to-the-previous-loader)).

## Over Wi-Fi

Verified 9 times on the test unit: two of them from 2.6.0 to 3.0.0, one from 3.0.0 to 3.1.0.

1. Wait for the module link (the device must be on for at least 30 s) and read the current state:
   ```sh
   python3 -m mcpscope.tools.wifi status --wait 30
   python3 -m mcpscope.tools.wifi info
   ```
2. Check on the PC only:
   ```sh
   python3 -m mcpscope.tools.wifi loader-update --new release/loader/DPOSMCP.BIN --rollback-dir /abs/rollback --dry-run
   ```
   Expected: the size (146 408 bytes) and sha256 (`b898ab42…`) of the new loader, then
   `--dry-run: checks on the PC passed, the device was not accessed`.
3. Update:
   ```sh
   DPOS_ROLLOUT_OK=1 python3 -m mcpscope.tools.wifi loader-update --new release/loader/DPOSMCP.BIN \
           --rollback-dir /abs/rollback --expect-version mcpscope-ldr71
   ```
   Before the first write the tool reads the FPGA's USERCODE through the module and refuses unless the stock design
   `0x000084D0` is loaded, because the update ends with a reboot.

   Expected output, in this order:
   1. the new loader size and sha256;
   2. the battery level;
   3. the path of the old loader saved in the rollback folder;
   4. `QUESTION ON THE DEVICE SCREEN "update loader": version 0x3010000 (mcpscope-ldr71), length 146408, CRC-32 6e717fb7 — check and confirm: hold "update" for 2 s (waits 60 s)`;
   5. after the confirmation, the result "replaced and verified" and, after the reboot, the new build string;
   6. exit code 0.
4. Check:
   ```sh
   python3 -m mcpscope.tools.wifi info
   ```
   Expected: build `mcpscope-ldr71`, version 3.1.0.

## Over USB

The Wi-Fi tool
refuses a loader update over USB, because without the module it cannot check which FPGA design is loaded. Use the
installer directly, with the stock FPGA design loaded (power off and on first if an app with its own design ran):

```sh
.venv/bin/python mcpscope/tools/l1/installer.py update --port usb --rollback-dir /abs/rollback \
        --new release/loader/DPOSMCP.BIN --expect-version mcpscope-ldr71 --dry-run
DPOS_ROLLOUT_OK=1 .venv/bin/python mcpscope/tools/l1/installer.py update --port usb --rollback-dir /abs/rollback \
        --new release/loader/DPOSMCP.BIN --expect-version mcpscope-ldr71
```

`--expect-version` is compared with the **build string** (for example `mcpscope-ldr71`), not with the version number.
The installer writes a run log with the battery before every step into the rollback folder. Its exit codes are those
of [apps.md](apps.md#install-an-app).

## Go back to the previous loader

Run the same update with the old file from the rollback folder as `--new`, with its build string in `--expect-version`
(3.0.0: `mcpscope-ldr70`; 2.6.0: `mcpscope-ldr60`; 2.4.1: `mcpscope-ldr41`). Verified once on the test unit, from 3.0.0 to 2.6.0 over Wi-Fi.

- 3.0.0 has the same menu as 3.1.0. It lacks the two module commands of 3.1.0: setting the module password and resetting
  the module over USB ([../04-esp32/6-wifi-setup.md](../04-esp32/6-wifi-setup.md#the-module-password-is-forgotten)).
- 2.6.0 accepts app folders with the menu fields of 3.0.0 and skips those fields.
- Remember that 2.6.0 starts an item with the second touch and has the keys of its questions the other way round.
- Loaders older than 2.5.0 show folders of firmware variants as damaged and cannot start them; apps are not affected.

If the loader does not start at all, use "USB connect" ([../01-overview/recovery.md](../01-overview/recovery.md)).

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
