# Calibrate the scope

What calibration the scope stores on the device, which parts of it exist today, and how to run the receive
calibration `RXCAL`. For anyone who runs the oscilloscope and wants correct times and volts. Confidence marks are
explained in the [root README](../../README.md#confidence-marks).

Calibration here means measured properties of **this** device that turn samples into correct times and volts. A value
that changes from one FPGA load to the next is a design fault, not something to calibrate.

## What is stored and where

- One file per device and FPGA build: `/apps/C1TEST/CAL/<SID>_<build>.cal` on the internal disk.
- Format: 64-byte header, then typed sections with lengths (unknown sections are skipped), CRC-32 over the file. The
  CRC is also the calibration ID.
- The file is bound to the CPU serial number (SID). A file from another device is never applied.

| Section | Content | Depends on | Applied by | State for `0xF2FA` |
|---|---|---|---|---|
| receive window (section 8) | per lane and per sample rate: delay setting of the lane receiver and early-sample select | design build and sample rate | the app, which writes FPGA registers at start and at every rate change | measured with `RXCAL` at 4/4 clock duty; all 8 lanes passed at the first run |
| lane zero and gain (section 2) | offset and gain of each of the 8 lanes | ADC chips, clock, receiver | the PC (FAST has no correction block); the app uses it for per-lane trigger thresholds | ❓ never measured for `0xF2FA` |
| scale and zero per V/div | codes per volt; zero per coupling and V/div | analog front end | the PC | 28.0 codes/div ± 2 %; not measured for `0xF2FA` |
| ADC non-linearity table | per lane | ADC chips and sample rate | the PC | not taken |

## Rules

- A section that has a sample rate applies only at **exactly** that rate. There is no "nearest rate". At an
  uncalibrated rate the data are marked uncalibrated.
- Each section is applied in exactly one place (FPGA, app or PC), and every record says what was applied.
- The PC keeps no calibration of its own. It reads the file from the device (`GET_CAL`) and stores it next to each
  record, so volts can be recomputed later without the device.
- The probe setting (1X, 10X, 100X) is not calibration. The device cannot detect it; you state it.

## Run the receive calibration (`RXCAL`)

**Needs:** the ESP module and Wi-Fi (the runner refuses USB for these commands); the scope app installed; battery at
least 40 %; `DPOS_ESP_HOST` and `DPOS_WIFI_PASS` set
([06-mcp/install.md](../06-mcp/install.md#6-environment-variables)).

The runner is `mcpscope/tools/c1/scen/run.py`. Every command needs `--out-dir`, a folder on the PC for its log and raw
data. The runner exits with 0 when no scenario failed.

1. With the device in the **loader menu** (not in the app), check that the folder `/apps/C1TEST/CAL/` exists. The app
   does not create folders; the loader does.
   ```sh
   python3 -m mcpscope.tools.c1.scen.run --port wifi --cal-dir check --out-dir /abs/cal-check
   ```
   Expected: one line about `/apps/C1TEST/CAL` that says whether the folder is present (with its files) or missing.
2. If the folder is missing, create it (one write through the loader: an empty folder):
   ```sh
   DPOS_ROLLOUT_OK=1 python3 -m mcpscope.tools.c1.scen.run --port wifi --cal-dir create --yes --out-dir /abs/cal-create
   ```
   Expected: exit code 0. Without `--yes` the runner prints the plan and writes nothing. Exit codes: 0 done, 1 refused,
   2 failure after the write started, 4 not started.
3. Start `C1TEST` from the menu (battery at least 50 % for the FPGA load). Wait for design `F2FA` on the screen.
4. Run `RXCAL`. `--build` is the USERCODE of the running design; `--yes-f1` confirms that the runner may write FPGA
   registers; `--rx-duty 4/4` is the clock duty used for the calibration on the test unit.
   ```sh
   python3 -m mcpscope.tools.c1.scen.run --port wifi --rxcal --rx-write --rx-duty 4/4 \
       --build 0xF2FA --yes-f1 --out-dir /abs/rxcal
   ```
   Defaults: sweep step 4, 2 frames per position, stop after 900 s at most.
   Expected: every lane reported as calibrated, and a write result with the code `OK` and the calibration ID (CRC-32).

What happens: the app sweeps the delay of every lane, finds the error-free window, writes `CAL/<SID>_<build>.cal.new`,
reads it back and replaces the old file. 🟡 The stored section has values per sample rate; check in the runner's output
which rates were covered, and repeat for a rate you use that is missing.

If nothing is written, the answer says why. The runner prints the reason as a short text followed by its code in
brackets:

| Code | Meaning | What to do |
|---|---|---|
| `BATT` | battery below 40 % | charge and repeat |
| `NEW` | the temporary `.cal.new` file could not be written; usually the `CAL/` folder is missing | do steps 1–2 |
| `NO_SID` | the loader passed no CPU serial number | start the app from the loader menu again |
| `READBACK` | the written file did not read back equal; the old file is kept | repeat |
| `REPLACE` | replacing the old file failed; the file may be damaged | delete the `.cal` file or copy your previous one back |
| `NO_BUILD` | the design did not identify itself, so its build number is unknown | power off and on, start the app again |

## Lane zero and gain (`LANECAL`)

`LANECAL` works the same way with `--lanecal` instead of `--rxcal --rx-write --rx-duty 4/4`. It needs the generator sine
on CH1 and a valid receive window at 850, 950 and 1000 MS/s. ❓ It has never been run for `0xF2FA`.

## Go back

Delete the `.cal` file (the app then reports "not calibrated"), or copy your previous file back from the PC. Both are
file operations through the loader: [03-loader/apps.md](../03-loader/apps.md).

Next: [performance.md](performance.md)
