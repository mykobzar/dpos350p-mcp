# Service: check the device, back it up, restore the calibration

Service is an app in the loader menu. It shows what is inside your device, checks it, saves a copy of the firmware
flash, puts a saved calibration back, and can start the CPU's USB recovery mode (FEL) without opening the case. It is
for every owner: it uses the stock FPGA design, so no ESP module is needed, and everything except Recovery mode works
without a PC.

**Needs:** loader 2.6.0 or later ([README.md](README.md)); battery at least 40 % to install.

> **Warning.** Verified on one unit only. **Restore** writes the calibration area of the SPI NOR flash, and
> **Recovery mode** hands the device over to the PC. Both start only from a button that you hold on the screen, never
> from the PC. Make a backup and copy it to the PC before you use either of them.

![Service: Device info with firmware, loader, flash chip, flash size, charging and Wi-Fi
module](../../images/service-info.png)

*Device info, the first screen. All pictures on this page are drawn on a PC by the app's own screen code, with example
values.*

## What it does

| Key | What it does | Changes on the device | Verified on |
|---|---|---|---|
| `Device info` | firmware version, loader, flash chip and size, charging, ESP module | nothing | 1 unit |
| `Check all` | seven automatic checks | nothing | 1 unit |
| `Screen test` | solid colours for bad pixels, a grid for dead touch zones | nothing | 1 unit |
| `Backup` | copy of the whole firmware flash to the internal disk or to the PC | new files in `/BACKUP/` | 1 unit |
| `Calibration` → `Save` | copy of the calibration area | a new file in `/BACKUP/` | 1 unit |
| `Calibration` → `Restore` | puts a saved calibration of this unit back | up to 52 KB of the SPI NOR, a new file in `/BACKUP/` | 1 unit |
| `Recovery` | starts the USB recovery mode of the CPU (FEL) without opening the case | nothing; the flash sleeps until it is woken | 1 unit |

It never writes the boot code, the firmware or your settings, and never overwrites or deletes a finished backup.

## Install and start

**With the starter pack.** Service comes with the loader in one archive that you copy to the device disk, with no PC
tools: [../02-install/4-loader.md](../02-install/4-loader.md#way-a-copy-the-starter-pack). After that copy the tile
"Service" is in the menu; go on with step 3 below. The folder alone can be copied the same way:
[apps.md](apps.md#copy-an-app-folder-through-usb-connect).

**With the installer.** Use it to update Service and to install it over Wi-Fi; the exit codes and the rollback folder
are explained in [apps.md](apps.md).

1. Check the folder on the PC only:
   ```sh
   .venv/bin/python -m mcpscope.tools.wifi install --name SERVICE --src release/SERVICE --rollback-dir /abs/rollback --dry-run
   ```
   Expected: `--dry-run: PC checks passed, did not contact the device`.
2. Install (add `--port usb` if you have no ESP module):
   ```sh
   DPOS_ROLLOUT_OK=1 .venv/bin/python -m mcpscope.tools.wifi install --name SERVICE --src release/SERVICE \
           --rollback-dir /abs/rollback --yes
   ```
   Expected: exit code 0.
3. On the device touch the tile **Service** once (in loader 2.6.0: twice).
   Expected: `Device info`. Some rows show `Checking` for a few seconds.

To leave, tap `Exit`: the device restarts to the loader menu. If the screen asks you to switch the device off instead,
hold the power button until the screen goes dark.

## Check the device

Open `Check all` and tap `Start`. Nothing is written to the flash or the disk.

![Service: Check all, seven rows with OK](../../images/service-check.png)

*Check all after a run without problems.*

| Row | What is checked |
|---|---|
| `Firmware` | the firmware area is read and its checksum compared |
| `Calibration` | the calibration blocks are present and not empty |
| `Internal disk` | every sector can be read and the file system is sound |
| `Memory` | patterns are written to free RAM and read back |
| `FPGA` | the stock design answers, always with the same identification |
| `Battery` | the voltage reading is plausible: 3.0–4.5 V. This is not a test of the battery's condition |
| `Wi-Fi module` | the ESP module answers. Without a module the row shows `Not installed`, which is not a fault |

A firmware that Service does not know is shown as `Unknown version`. That alone is not a fault either. The inputs and
the generator are not checked.

For the reason of a `FAIL`, save a report ([below](#save-a-report)).

## Test the screen and the touch panel

![Service: Screen test, the two buttons Test screen and Test touch](../../images/service-screen-test.png)

*Screen test: the two tests.*

- `Test screen` fills the whole screen with one colour after another. Look for bad pixels and tap to go on. After the
  last colour the first screen comes back.
- `Test touch` shows a grid. Draw over the whole screen with a finger: every touched cell turns blue. The result comes
  when all cells are touched, or 10 seconds after the last touch. Cells that stay dark did not react to touch; tap
  `Repeat` to try again.

## Back up the flash to the internal disk

The backup holds the boot code, the firmware, your settings and the factory calibration of your unit.

1. Open `Backup` and tap `Save to device`. Do not switch the device off while it works.
   Expected: `Backup saved` and a file name such as `FLASH001.BIN`. `Already saved` means that the flash has not
   changed since the last backup.
2. **Copy the file to the PC.** A file inside a device that does not start cannot be reached. Leave Service, start
   "Standard", open **System → "USB connect"** and copy the folder `BACKUP`.

The flash is read twice and compared, and the file is read back after it is written. The text file next to it
(`FLASH001.TXT`) names the chip, its size and any doubts.

![Service: Backup, the buttons Save to device and Copy to PC](../../images/service-backup.png)

*Backup, with the last file on the disk and the free space.*

| Message | What to do |
|---|---|
| `Not enough space` | delete files on the internal disk (2 MB are needed for each backup) |
| `Backup has errors` | the two reads differ; the file is kept. Repeat the backup |
| `The internal disk could not be used. Check it on a PC.` | the file system is damaged, so nothing was written. Copy your files to the PC through "USB connect" and repair the disk there |
| `The flash chip does not answer. Switch the device off and on.` | do that and try again |

Do not use **Disk formatting** of the stock menu to repair the disk: it erases `/apps` and the loader file 🟡.

## Back up the flash to the PC

**Needs:** battery at least 20 %; [../02-install/1-pc-setup.md](../02-install/1-pc-setup.md) done.

1. Open `Backup`, tap `Copy to PC` and connect the USB cable.
2. On the PC:
   ```sh
   .venv/bin/python mcpscope/tools/service/pc/service_backup.py save --out /abs/flash-backup
   ```
   Expected: `Good copy saved:` with the path, and `Backup complete` on the device.
   If it prints `UNRELIABLE copy saved:`, the reads differed. The text file lists where; repeat the backup.

Three files are written: the image `.bin`, its `.sha256` and a `.txt` with the details. Existing files are never
overwritten. To see what differs between two backups, area by area:

```sh
.venv/bin/python mcpscope/tools/service/pc/service_backup.py compare A.bin B.bin
```

Differences in the settings are normal if you used the device in between.

> **Warning.** A flash image contains FNIRSI firmware and the calibration of your unit. Do not publish it, and never
> write it to another unit.

### Save a report

With `Copy to PC` on the screen, this command saves the device info and the check results as text. Run `Check all`
first, in the same session.

```sh
.venv/bin/python mcpscope/tools/service/pc/service_backup.py report --out report.txt
```

The report holds no serial number and no name or path from your PC, so it is suitable for a public issue. Read it
before you post it.

## Save and restore the calibration

**Save.** Open `Calibration` and tap `Save`. The file `CAL001.BIN` holds the calibration area with a checksum and the
serial number of the CPU. Copy it to the PC like a full backup.

![Service: Calibration, the buttons Save and Restore](../../images/service-calibration.png)

*Calibration, before anything is started.*

**Restore.** Use it only when the calibration is damaged or was changed by mistake.

**Needs:** battery at least 40 %; a Winbond W25Q16JV flash chip (`EF 40 15` in `Device info`).

> **Warning.** Do not switch the device off while `Restoring` is shown. If the power fails, the calibration can be left
> half old and half new: start Service again and repeat the restore from the same file.

1. Open `Calibration`, tap `Restore`, select a file and tap `Next`.
   Files of another device, of another flash chip and damaged files cannot be selected.
2. Hold `Hold to restore` until it starts.
   Service first saves the current calibration to a new file. If that fails, the flash is not touched.
3. Expected: `Calibration restored`. Tap `Restart`: the new calibration is read at the next start.
   If `Restore failed` is shown, leave the device on and tap `Try again`.

![Service: Restore, list of saved calibrations; the file of another device is grey](../../images/service-restore.png)

*Choosing a file. A calibration of another device cannot be selected.*

Restore writes only the five calibration blocks, and only sectors that differ. Every sector is read back. Your
language, presets and other settings stay as they are.

`This backup may not match the installed firmware` means that the file was saved under another firmware. Whether such a
calibration fits is unknown ❓.

## Recovery mode (FEL)

Recovery mode (FEL) is the CPU's own USB mode. The PC can then read the flash while no firmware runs. The other known
way into it needs the case open ([../01-overview/recovery.md](../01-overview/recovery.md)).

It starts from Service, so it **cannot help a device that no longer reaches the loader menu**.

**Needs:** battery at least 40 %; a flash backup on the PC; all probes and cables off the inputs and the generator.

> **Warning.** The screen is dark in this mode and nothing watches the battery, so do not leave the device in it.

![Service: Recovery mode, the warnings before the start](../../images/service-recovery.png)

*The warnings before the start.*

1. Allow access to the USB device once, on Linux:
   ```sh
   sudo cp mcpscope/tools/service/pc/71-dpos350p-recovery.rules /etc/udev/rules.d/
   sudo udevadm control --reload
   ```
2. Open `Recovery` and hold `Hold to enter recovery mode`. When the screen goes dark (about 10 seconds), connect the
   USB cable.
3. Check the connection:
   ```sh
   .venv/bin/python mcpscope/tools/service/pc/service_recovery.py info
   ```
   Expected: the device and the code of its flash chip.
4. Read the flash, if you need a copy:
   ```sh
   .venv/bin/python mcpscope/tools/service/pc/service_recovery.py save --out /abs/flash-backup
   ```
5. **Always finish with:**
   ```sh
   .venv/bin/python mcpscope/tools/service/pc/service_recovery.py leave
   ```
   Expected: the device starts normally.
   Without a PC, or if it does not start: unplug USB, switch the device off with the power button, wait 10 seconds and
   switch it on.

`service_recovery.py` has no command that writes the flash. Writing with other tools such as `xfel` is not covered
here. On Zbit flash chips `xfel` is reported to erase the flash and write nothing 🟡; Service warns you if it finds such
a chip.

## Known limits

- Service runs only while stage 0 and the loader work.
- It does not write firmware. To go back to the stock firmware use the stock updater
  ([../02-install/5-uninstall.md](../02-install/5-uninstall.md)).
- A backup made after the install contains stage 0, so it is not the original factory image.
- Restore works only with the Winbond W25Q16JV. Backup works with other chips too; the first 16 MB are copied 🟡.
- Service cannot be controlled over Wi-Fi.

Next: [patched-firmware.md](patched-firmware.md)
