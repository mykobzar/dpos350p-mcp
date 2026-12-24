# Service: PC program

`service_backup.py` is the other side of the key `Copy to PC` of the app "Service". It only reads the device.
It needs Python 3 with `pyusb` and `numpy`, the folder `host/` of this repository and the udev rule `host/udev/70-dpos350p.rules`.

## Save a backup

1. On the device open Backup, choose `Copy to PC` and connect the USB cable (battery 20 % or more).
2. `python3 service_backup.py save` (or `save --out FOLDER`; the default folder is `dpos-backups`).

The flash is read twice; where the reads differ, a third time. Three files are written and nothing is overwritten:

| File | Content |
|---|---|
| `dpos-flash-<date>.bin` | the image |
| `dpos-flash-<date>.sha256` | its SHA-256 |
| `dpos-flash-<date>.txt` | chip, size and how it was found, problems, warnings |

A copy with `UNRELIABLE` in its name has problems (listed in the text file). It is kept because it may be all there
is; do not treat it as a good backup. Exit code: 0 good, 1 unreliable copy saved, 2 nothing saved.

The image holds FNIRSI firmware and the calibration of your unit: do not publish it, do not write it to another unit.

## Compare two backups

`python3 service_backup.py compare A.bin B.bin` lists, area by area (boot code, updater, logo, firmware, calibration
blocks, settings), what differs. Exit code: 0 equal, 1 different, 2 error. Settings may change between two sessions.

## Report for a public issue

With `Copy to PC` on the screen (USB is on only there), run
`python3 service_backup.py report` (or `report --out FILE`) saves the device info and check results. The file holds
no CPU serial number, no user name and no path of the PC; read it before you post it.

## Recovery mode

`service_recovery.py` talks to the device when it is in recovery mode: the CPU waits for the PC over USB and the screen is dark.
It needs Python 3 with `pyusb` and the file `../app/fel/felwake.bin`. It never writes to the flash.

**Before you start:** battery at least 40 %, all probes and cables off the inputs and the generator output, and only this program:
no `xfel` (it writes to a status register of the flash even when it only reads). Nobody watches the battery in this mode, and the bus between
the CPU and the FPGA floats, so a wrong state of the inputs or the generator is not excluded.

1. On the device open Recovery and hold the button until the mode starts. Then connect the USB cable.
2. `python3 service_recovery.py info` shows whether the device is there and the code of its flash chip.
3. `python3 service_recovery.py save` (or `save --out FOLDER`) reads the whole flash twice, compares and saves the same three files as above, with
   `-recovery` in the name. Exit code: 0 good, 1 unreliable copy saved, 2 failed.
4. `python3 service_recovery.py leave` starts the device normally. Do this at the end; the device need not be switched off.

If `leave` does not help: unplug USB, switch the device off with the power button, wait 10 seconds, switch it on.
The battery is not watched in this mode: do not leave the device in it.

On Linux access without root needs the rule file `71-dpos350p-recovery.rules` of this folder in `/etc/udev/rules.d/`. If a computer with USB-C
only does not see the device, connect it through a USB hub (found by masterbender on macOS,
[issue 1](https://github.com/mykobzar/dpos350p-mcp/issues/1)).

## Tests

`python3 -m pytest tests` runs against fake devices (`tests/fake.py`; for the recovery mode `../app/tests/felemu.py`, needs `unicorn`); no USB.
