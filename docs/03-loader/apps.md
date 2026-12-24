# Install, start and remove apps

Apps are how the device gains functions: each lives in its own folder `/apps/<NAME>/`, may bring its own FPGA design,
and leaves "Standard" untouched. This page shows how to install a prebuilt app folder from `release/`, start and stop
it, roll it back and delete it. App developers install their own folders the same way.

**Needs:** the loader in its menu; battery at least 40 %; the PC link ([pc-tool.md](pc-tool.md)); for an app with its
own FPGA design the ESP module, and 50 % battery to start it.

> **Warning.** Install only with the installer described here. It checks sizes and sums, writes new files under
> temporary names first and `APP.INF` last, so an interrupted install never leaves a half-written app that starts.
> Install only builds that passed the pin check; the prebuilt folders did
> ([../08-develop/README.md](../08-develop/README.md)). Verified on one unit only. The device has one USB port: over USB
> it does not charge while you install. If an app misbehaves, power off; if the menu does not come back, power on while
> touching the screen and use "USB connect" ([../01-overview/recovery.md](../01-overview/recovery.md)).

## The prebuilt apps

| Folder | App | Version | FPGA design | Pages |
|---|---|---|---|---|
| `release/C1TEST/` | the scope app | 0.2.0 | FAST `0xF2FA` | [../05-scope/README.md](../05-scope/README.md) |
| `release/RADIO/` | FM and DAB+ receiver | 0.1.0 | `0xF603` (default) | [../07-radio/README.md](../07-radio/README.md) |
| `release/SERVICE/` | checks, backup, calibration, recovery mode | 1.0 | none (stock design) | [service.md](service.md) |

- `C1TEST` and `RADIO` need the **ESP module**: the loader loads their FPGA designs through it. Without the module only
  "Standard" and apps without their own design, such as Service, can start.
- `RADIO/APP.INF` also lists the designs `0xF601` and `0xF602`; the files are in the folder so that it matches its
  `APP.INF`, but the app refuses to run with them.
- `C1TEST` and `RADIO` read this device's calibration from the disk if it is there (`cal=optional` in `APP.INF`). No
  calibration
  is shipped: it belongs to one unit only ([../05-scope/calibration.md](../05-scope/calibration.md)).

Check the files first: `cd release && sha256sum -c SHA256SUMS`.

## Install an app

The installer runs over Wi-Fi by default, or over USB with `--port usb`. It copies every file it replaces into the
rollback folder on the PC (an absolute path).

1. Check on the PC only:
   ```sh
   python3 -m mcpscope.tools.wifi install --name C1TEST --src release/C1TEST --rollback-dir /abs/rollback --dry-run
   ```
   Expected: exit code 0; the device was not contacted.
2. See the plan. Without `--yes` the tool reads the device and prints the list of actions, but writes nothing:
   ```sh
   python3 -m mcpscope.tools.wifi install --name C1TEST --src release/C1TEST --rollback-dir /abs/rollback
   ```
3. Install:
   ```sh
   DPOS_ROLLOUT_OK=1 python3 -m mcpscope.tools.wifi install --name C1TEST --src release/C1TEST \
           --rollback-dir /abs/rollback --yes
   ```
   Expected: exit code 0, and `apps` shows the app as whole.

For `RADIO`, use `--name RADIO --src release/RADIO`; for Service, `--name SERVICE --src release/SERVICE`. Over USB,
add `--port usb` (the tool then calls
`mcpscope/tools/l3/installer.py install --port usb` with the same options).

### Why an interrupted install is safe

1. Every file is written as `*.new` and verified.
2. The old `APP.INF` is deleted.
3. The files are swapped one by one.
4. `APP.INF` is written **last**.
5. The app list must show the app as whole.

After an interruption the app is either the old whole app, unfinished (hidden in the menu), or the new whole app.
Running the same install again finishes it.

| Exit code | Meaning |
|---|---|
| 0 | done |
| 1 | refused, nothing changed on the device |
| 2 | failure after the first change; the message says what is on the device |
| 3 | the person at the device declined (delete only) |
| 4 | not run (arguments, no `DPOS_ROLLOUT_OK`) |

## Firmware variants

Folders with `kind=stock-patch` are installed, listed and removed with the same commands. They are started differently
and left only by power off and on: [patched-firmware.md](patched-firmware.md).

## Install calibration files

Calibration files go into `/apps/<NAME>/CAL/` separately. The previous file is copied to the PC first.

```sh
DPOS_ROLLOUT_OK=1 .venv/bin/python mcpscope/tools/l3/installer.py cal --port usb --name C1TEST \
        --rollback-dir /abs/rollback --yes FILE.cal
```

The Wi-Fi tool has no `cal` command, so this one runs over USB. How a calibration file is made:
[../05-scope/calibration.md](../05-scope/calibration.md).

## Start and stop

```sh
python3 -m mcpscope.tools.wifi start C1TEST [--design KIND]
python3 -m mcpscope.tools.wifi start C1TEST --port usb
```

Or tap the row twice on the device ([menu.md](menu.md#start-an-item)). `--design` picks one of the designs listed in
`APP.INF`; without it the default design is loaded. The tool follows the start for up to 30 s (`--follow`) and prints
the outcome or the refusal.

To stop, reboot into the loader: from the app itself (in Service the key `Exit`), or with a PC command the app
supports, but only while the stock
FPGA design is loaded. With an app's own FPGA design loaded, power the device off and on.

## Roll back

Keep the previous app folder on the PC (the installer also saves every replaced file under the rollback folder, in a
subfolder named after the time and the app). Install that folder again with the same command. A broken app file or
design file is refused by the loader at start, with the reason on the screen, and the menu stays 🟡 (from the code and
the model).

## Delete an app

```sh
DPOS_ROLLOUT_OK=1 python3 -m mcpscope.tools.wifi remove --name C1TEST --rollback-dir /abs/rollback --yes
```

Over USB:

```sh
DPOS_ROLLOUT_OK=1 .venv/bin/python mcpscope/tools/l3/installer.py remove --port usb --name C1TEST \
        --rollback-dir /abs/rollback --yes
```

1. The tool copies the app's `CAL/` folder to the PC and verifies the copy. Without the copy nothing is deleted.
2. It sends one delete request. The request alone deletes nothing.
3. The device screen shows a question with the app name and version, the number of files and of `CAL/` files, where
   the request came from, and the battery level.
4. The person at the device **holds `DELETE` for 2 s**. With no answer in 60 s nothing is deleted
   (`Delete: no answer in 60 s, nothing deleted`), and a new request is accepted only after 60 s.
5. The tool reports that the folder was deleted and checked.

Deleting files inside `CAL/` also asks on the screen. Ordinary writes inside `/apps/<NAME>/` do not ask: the loader
protects itself and deletions, not installs.

Next: [update.md](update.md)
