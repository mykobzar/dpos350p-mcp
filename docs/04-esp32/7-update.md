# How do I update the module firmware?

This page explains how a new module firmware is installed: with a trial boot and an automatic way back, through the
loader over the device's USB (the main path for a fitted module) or over Wi-Fi; or over the module's own USB while
the board is on the bench. It is for the module fitter.

**Needs:** the loader in the device's menu ([Install the loader](../02-install/4-loader.md)); battery at least 40 %; a
new image that passed the pin check, with its record ([Check the module](8-verification.md)).

> **Warning.** Before any modified module firmware goes to the device, it must pass the pin check: the installers refuse
> an image whose SHA-256 is not in a pin-check record marked `pass`. Keep the battery at 40 % or more. The device has
> one USB port: it either charges or carries data.

## How an update protects you

- Every replacement ends with a **trial boot** and a **confirmation**. Without confirmation within **5 minutes** the
  module returns to the previous firmware by itself (bench test: rollback after 5 min 19 s).
- An image for another project or chip is refused before anything is erased.
- While a new image is on trial, a further update is refused (`409`).
- A new image is confirmed only after the CPU↔ESP path is shown to work, because that path is the way back.
- An update through the loader or over Wi-Fi replaces only the app slot; the ESP boot loader and the partition table are not touched
  ([flash layout](5-firmware.md#flash-layout-8-mb)).

## Over the module's own USB

For a board on the bench, or whenever you can reach the XIAO's USB port. Open the
[browser page](https://mykobzar.github.io/dpos350p-mcp/esp/) and press **Choose the port and write** ([First firmware](5-firmware.md#way-a-the-browser-page)). The page writes the released
firmware and leaves the stored Wi-Fi network and passwords as they are; the module comes back on your network. This
path has no trial boot: the page checks every written area instead.

## A fitted module with firmware older than 0.16.0

Firmware 0.16.0 keeps its passwords in the module's settings, and an older firmware has stored none. So the move to
0.16.0 goes through the first setup. It is done through the loader over the device's USB, with a phone at hand, and the
case stays closed. It needs loader 3.1.0 in its menu, the battery at 40 % or more and a person at the device.
Run from the repository root; `/abs/rollback` is a folder on the PC.

1. Make the module forget its home network, so that the new firmware starts as never set up. The installer of step 2
   refuses a module that still has a home network or a password of its own network stored:
   ```sh
   DPOS_ROLLOUT_OK=1 .venv/bin/python -m mcpscope.tools.l2.esp_ctl net-forget --rollback-dir /abs/rollback --go
   ```
2. Install the released firmware. Answer the question `Update the module?` on the device screen by holding
   **`Update: hold 2 s`**:
   ```sh
   DPOS_ROLLOUT_OK=1 .venv/bin/python -m mcpscope.tools.l2.esp_installer --image release/esp/dposesp.bin \
           --gate-record mcpscope/ref/esp0160/gate_pins.json --rollback-dir /abs/rollback --first-setup --go
   ```
   Expected: the tool stops with exit code 5. The new firmware now runs on trial for 5 minutes.
3. Look at the Wi-Fi networks on a phone. **`DPOS-SETUP-XXXX` must be in the list.**
4. Tell the tool what you saw: the same command with `--confirm-first-setup yes` in place of `--first-setup`:
   ```sh
   DPOS_ROLLOUT_OK=1 .venv/bin/python -m mcpscope.tools.l2.esp_installer --image release/esp/dposesp.bin \
           --gate-record mcpscope/ref/esp0160/gate_pins.json --rollback-dir /abs/rollback \
           --confirm-first-setup yes --go
   ```
   With `yes` the tool repeats its checks and confirms the firmware. With `no`, or with no answer in the 5 minutes, the
   module returns to the previous firmware by itself; set its home network again
   ([Wi-Fi setup](6-wifi-setup.md#through-the-device-usb-and-the-loader)).
5. Do the first setup from the phone: join `DPOS-SETUP-XXXX` with the password `dpos-first-setup`, open
   `http://192.168.4.1/`, choose your home Wi-Fi and a module password ([Wi-Fi setup](6-wifi-setup.md#first-setup)).
   The setup page answers only after step 4.
6. Put the new module password into the PC programs (`DPOS_WIFI_PASS`).

Without `--go` each command only prints what it would do.

## Through the loader over USB

This is the main path for a module inside the device. Run from the repository root.

1. Dry run, checks on the PC only:
   ```sh
   python3 -m mcpscope.tools.l2.esp_installer --image mcpscope/esp/build_c5/dposesp.bin \
           --gate-record /abs/gate_pins.json --rollback-dir /abs/rollback
   ```
   Expected: the image facts, the pin-check record found, and the list of actions. The device is not accessed.
   For the released firmware use `--image release/esp/dposesp.bin --gate-record mcpscope/ref/esp0160/gate_pins.json`.
2. Install:
   ```sh
   DPOS_ROLLOUT_OK=1 python3 -m mcpscope.tools.l2.esp_installer --image mcpscope/esp/build_c5/dposesp.bin \
           --gate-record /abs/gate_pins.json --rollback-dir /abs/rollback --go
   ```
3. What happens:
   1. The tool checks that the loader offers the module update, the battery is at least 40 %, and the module is idle
      (not on trial, no design load, key not pressed, no line driven, RESET = 1).
   2. The image is sent in pieces and checked by CRC-32. It is received but not applied.
   3. **A question appears on the device screen**: `Update the module?`, with the present and the new version. Hold the
      right key, **`Update: hold 2 s`**, to accept; `Cancel` is at the left. With no answer in 60 s the update is
      refused. (Loader 2.6.0 asks `MODULE FIRMWARE UPDATE` and has its keys the other way round: **UPDATE** at the left,
      CANCEL at the right.)
   4. The module restarts into the new firmware on trial.
   5. The tool checks that the running version and CRC are the ones sent, and that the CPU↔ESP path works (a
      probe upload that is cancelled; nothing is written).
   6. The tool confirms. If any check fails, it does not confirm and waits for the automatic return.
4. Check: `python3 -m mcpscope.tools.l2.esp_ctl state` shows the new version.

Exit codes of `esp_installer`:

| Code | Meaning |
|---|---|
| 0 | done and confirmed |
| 1 | refused or link lost before the "apply" request; the previous firmware runs, nothing replaced |
| 2 | outcome unknown after the "apply" request: read `esp_ctl state` |
| 3 | the question on the screen was refused or not answered; nothing replaced |
| 4 | not started (arguments, or no `DPOS_ROLLOUT_OK=1`); the device was not accessed |

Related `esp_ctl` commands (each needs `--rollback-dir … --go` and `DPOS_ROLLOUT_OK=1`): `fw-cancel` discards an image
the module has received but not applied; `probe` checks the update path without sending "apply"; `restart` restarts the
module. `esp_ctl fw-stat` (read only) shows the update state.

## Over Wi-Fi

> **Known limit.** With loader 2.4.x and newer the PC tool for this path refuses to run (details at the end of this section). Use
> the USB path above. The HTTP sequence itself is what the module's web page uses.

Over Wi-Fi the device cannot ask its on-screen question. The module therefore applies an image received over Wi-Fi only
when it was built with `UPD_WIFI_APPLY=1` (the default) **and** the CPU has not sent it a valid frame for at least
60 s; otherwise it answers `409 NEED_DEVICE`, and you use the USB path.

HTTP sequence ([HTTP API](http-api.md)):

1. `POST /update?crc=XXXXXXXX` with the image: the image is received and checked, **not** applied.
2. `POST /api/ota/apply?len=N&crc=XXXXXXXX`: applied only under the condition above; otherwise `409 NEED_DEVICE`.
3. The module restarts into the new image on trial. Check `GET /api/status` (version, ELF hash).
4. `POST /api/ota/confirm`. Without it the module returns to the previous image within 5 minutes.

The module's web page (`http://dpos-esp-xxxx.local/`) has an upload button that runs the same sequence.

The PC tool for this path is `mcpscope/tools/m0/installer.py`:

```sh
python3 -m mcpscope.tools.m0.installer --image mcpscope/esp/build_c5/dposesp.bin --gate-record /abs/gate_pins.json \
        --host dpos-esp --rollback-dir /abs/rollback [--pass-file /abs/module-pass.txt]   # dry run
```

The module password comes from a file (`--pass-file`) or is typed when asked. For a module set up without a password,
give `--no-password` instead. The other PC tools take the password from the environment variable `DPOS_WIFI_PASS`; an
empty value (`export DPOS_WIFI_PASS=`) means a module without a password.

**Known limit.** This tool does not work with loader 2.4.x or newer. It also reads the loader over the device's USB (battery and
`GET_INFO`) and accepts only one loader build string, which is not that of the current loader. It stops at its
first step with exit code 1, and nothing is changed. With the current loader, update the module through the loader over
USB (above).

Next: [Check the module](8-verification.md)
