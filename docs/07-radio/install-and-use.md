# Install and use RADIO

How to put `/apps/RADIO` on the device, start it, use its screens, leave it and remove it. For readers with a device
that has the loader and the ESP module.

**Needs:** the loader running, the ESP module on your Wi-Fi, battery at 40 % or more to install and 50 % or more to
start RADIO. Read [hardware-setup.md](hardware-setup.md) and [known-issues.md](known-issues.md) §1 first.

> **Warning.** RADIO was verified on one unit only. Everything it does lives in RAM and the FPGA's SRAM, so
> switching the device off and on always ends it. If the device does not come back to the loader menu: power on
> while touching the screen → stock firmware → "USB connect" ([recovery](../01-overview/recovery.md)).

## 0. What you need

1. **The loader is installed and works** ([02-install](../02-install/README.md)). RADIO never touches the SPI NOR or
   the loader. Version 0.1.0 was verified with loader 2.4.0.
2. **The ESP module is fitted and on your Wi-Fi** ([04-esp32](../04-esp32/README.md)). The loader asks the module to
   load the app's FPGA design, and the installer reaches the device over Wi-Fi.
3. **The installer on the PC**, set up as in [Install an app folder](../03-loader/apps.md) (module address, password,
   rollback folder, exit codes).
4. **The app folder `RADIO/`.** Take the prebuilt folder `release/RADIO/` ([release/README.md](../../release/README.md))
   or build your own ([build-and-test.md](build-and-test.md)). The released files:

   | File | What | Size and sha256 |
   |---|---|---|
   | `APP.BIN` | the app (CPU), version 0.1.0 | 550 068 bytes, `f7696dc5d72ffbc6762937af38b94b11bec2a82606f6bb3f91ecc6d272ab355d` |
   | `APP.INF` | app description: `design.RADIO=FPGA/0000F603.FPG`, sizes and CRCs | `923e15d6c4e37793f4e97685a6abae4323f22f88b144e0b21c5725e01f4ccad3` |
   | `ICON.A4` | 96×96 icon of the loader 3.0.0 menu | 4 608 bytes, `9359f3f3df92fadbfaee82408e4c6d1912320a2f0d38930722dfe69e2948b677` |
   | `ABOUT.TXT` | description for the "i" panel of the menu | 730 bytes, `05d334962e4b3ca38949d172b0be2c5fe526d7cde9d682b19bc432a39e7a9922` |
   | `ICON.565` | 48×48 icon of loader 2.6.0 and older | 4 608 bytes, `1f59538c5841b3e64b78c6b0ca2a59e75017d9478de6104f759d9747cc14444b` |
   | `FPGA/0000F603.FPG` | RADIO FPGA design `0xF603` | 444 426 bytes, `edd6b91dca8ffd068601401bca7a5686540b6abf1c569f3d659ec124944aaf47` |

   The full list is `release/SHA256SUMS`. The released folder also carries the designs
   `0000F601.FPG` and `0000F602.FPG`; the app refuses them (they take the wrong ADC slots,
   [how-it-works.md](how-it-works.md) §2.1). They are listed in `APP.INF` so that the folder stays complete.
5. **Battery at 50 % or more** for listening: the loader refuses to load an FPGA design below that. Unplug the charger
   ([hardware-setup.md](hardware-setup.md) §3).

If you built your own `APP.BIN` or design, it must pass the pin check first ([build-and-test.md](build-and-test.md) §5).

## 1. Install `/apps/RADIO`

The installer writes only inside `/apps/RADIO/`. It first copies any older `APP.BIN` and `APP.INF` to your rollback
folder on the PC, writes every file as `*.new` and checks it, and replaces `APP.INF` **last**. At any moment the folder
is either the old complete app, "not fully installed", or the new complete app. If the transfer breaks, run the same
command again; it finishes the job.

> **Warning.** Battery at 40 % or more before you write. The installer checks it and refuses below that.

1. Check the folder on the PC only:
   ```sh
   python3 -m mcpscope.tools.wifi install --name RADIO --src release/RADIO --rollback-dir /abs/rollback --dry-run
   ```
   Expected: `--dry-run: PC checks passed, did not contact the device`.
   If it fails: the message names the file or rule; fix the folder and repeat.
2. Read the device and print the list of actions, without writing:
   ```sh
   python3 -m mcpscope.tools.wifi install --name RADIO --src release/RADIO --rollback-dir /abs/rollback
   ```
   Expected: `without --yes — only the list of actions (reads the device, writes nothing)`, then the numbered list.
3. Install:
   ```sh
   DPOS_ROLLOUT_OK=1 python3 -m mcpscope.tools.wifi install --name RADIO --src release/RADIO \
       --rollback-dir /abs/rollback --yes
   ```
   The installer writes nothing without both `--yes` and `DPOS_ROLLOUT_OK=1`.
   Expected: the last step `APP_LIST: the state of folder RADIO must be "whole"` passes, then
   `result: {'name': 'RADIO', 'changed': [...], 'already': False}`.
   If it fails: exit code 1 means nothing was changed; exit code 2 means the write stopped halfway, so run the same
   command again. Other codes: [apps.md](../03-loader/apps.md).

**Check:** the loader menu shows the RADIO tile, and `python3 -m mcpscope.tools.wifi apps` lists RADIO as whole.

## 2. Start

1. Connect the antenna to CH2, with the choke ([hardware-setup.md](hardware-setup.md) §2). Do **not** connect the
   amplifier to the generator output yet.
2. In the loader menu, touch the tile **RADIO** once (in loader 2.6.0: twice). The loader loads `FPGA/0000F603.FPG`
   through the ESP module (2.8–3.8 s) and starts the app.
3. The app checks the design: its identity, build `0xF603`, the capability table, CH2 present. With any other design it
   shows **`NO DESIGN`** and writes nothing to the FPGA.
4. Set-up runs by itself: lane receive settings → autorange → level measurement at 950, 850 and 800 MS/s → lane-delay
   calibration. Then the **FM LIST** page opens and a scan starts. The scan ends tuned to the strongest station, **with
   audio off**.
5. Wait until the message `Output CH1 ~+3.5 V while starting: connect phones only now` has gone (20 s after start).
   Then connect the amplifier or active speaker to the generator output.
6. Press **UNMUTE**. The sound fades in at 10 % volume. Adjust it with **VOL +** / **VOL -**.

Expected: the top bar shows `PLAYING` and `OUT ON 10 %`.

## 3. The screen

![FM LIST page on the device](../../images/radio-fm-list.png)

*FM LIST page (device screen capture from the test unit).*

**Top bar:** mode (`FM` or `DAB+`), state (`SCANNING`, `PLAYING`, `IDLE`, …), clock (from RDS CT or DAB; `--:--` until
received; the device has no real-time clock), `OUT OFF` or `OUT ON nn %`, CPU load, CH2 sample rate (for example `425M`
= fs/2), battery. When the input picks up hum, `HUM` appears instead of `CH2`.

**Tap the mode field (`FM` / `DAB+`) to switch between FM and DAB+.** Audio goes off when you switch. The switch is
refused during set-up or a scan, and on low battery.

**Bottom row**, nine buttons: two page-specific buttons, then `MAIN`, `LIST`, `MEAS`, `DIAG`, `VOL -`, `VOL +`,
`UNMUTE` / `MUTE`.

| Page | FM | DAB+ |
|---|---|---|
| **LIST** | `SCAN` / `STOP`, `PAGE`. Three columns of stations: frequency, PS name, level (dBFS), `ST`/`MO`, `RDS`, PI, PTY, C/N bar. **Tap a station** to tune (audio stays as it was). | `SCAN` / `STOP`, `PAGE`. Ensembles on the left (block, frequency, level, number of services), services on the right (name, DAB/DAB+, bit rate, PTY). **Tap a service** to play it. |
| **MAIN** | `-100k` / `+100k` steps. Large frequency and PS, STEREO/RDS/TP/TA, PI, PTY, RadioText, RT+ ARTIST/TITLE, a band bar 88–108 MHz (**tap it to tune**), level, C/N, BLER. **Tap the frequency** to switch the step between 100 and 50 kHz. | `< SERV` / `SERV >`. Service and ensemble name, block and frequency, DAB+ bit rate and protection, PTY, SNR, AAC OK %, level, DL Plus ARTIST/TITLE, DLS text, slideshow picture (`NO SLIDESHOW` if none). |
| **MEAS** | `RESET` (clears the longest-bus-pause counter), `EXIT`. Reception (level, C/N, multipath, offset, pilot, deviation, MPX power, RDS BLER, clock), audio output (volume, queue, underruns), AF list, device (ring use, drawing time), fs and frame counters. | `RESET`, `EXIT`. DAB measurements ([how-it-works.md](how-it-works.md) §3.2). |
| **DIAG** | `SPAN` (full 0–fs/2 or band), `HOLD`. Spectrum of the raw CH2 snapshot (FFT 4096) with a waterfall, noise floor, ADC peak, fs plan line. **Tap the AVG field** to change averaging (4/16/64/1); **tap the spectrum** to set a marker. | Same page. A raw snapshot needs the DDC stopped, which restarts DAB sync, so expect DAB audio to drop while DIAG is open. 🟡 Not checked on the test unit. |

Messages appear in the line above the buttons, for example
`Audio output OFF. Press UNMUTE to listen (volume starts low).`

## 4. Exit and return to the loader

1. Turn the audio off (**MUTE**) and disconnect the amplifier.
2. Tap **MEAS → EXIT**, then tap **SURE?** within 3 s. The app ramps the audio down, switches it off and stops the
   stream.
3. With the RADIO design in the FPGA the app cannot restart into the loader. It shows
   `Stopped, audio off. To return to the scope: power off and on`.
4. **Switch the device off and on** with the power button. Power-off clears the FPGA. At the next start the stock
   firmware loads its own design, then the loader menu appears ([menu](../03-loader/menu.md)).

Expected: the loader menu. The same safe path (audio fade and off, stream stop) also runs on low battery, on errors
and on a watchdog reset.

## 5. Remove or roll back

- **Remove:**
  ```sh
  DPOS_ROLLOUT_OK=1 python3 -m mcpscope.tools.wifi remove --name RADIO --rollback-dir /abs/rollback --yes
  ```
  The device screen asks `Delete RADIO?`; hold the right key, `Delete: hold 2 s` (you have 60 s to answer). Without an
  answer nothing is deleted. Other app folders are not touched.
- **Roll back** to the previous version: install the copy from your rollback folder the same way (§1).
- RADIO never writes to the internal disk, so there is nothing else to clean up.

## 6. Optional: status and screenshots over Wi-Fi

`radio/common/tools/radio_pc/radio_pc.py` reads the app's status block, its log ring and screenshots through the ESP
module, and can send touches. It is for debugging; the app runs without it.

```sh
python3 radio/common/tools/radio_pc/radio_pc.py status
python3 radio/common/tools/radio_pc/radio_pc.py log
python3 radio/common/tools/radio_pc/radio_pc.py shot radio.png
python3 radio/common/tools/radio_pc/radio_pc.py tap <x> <y>
```

- Commands: `info`, `status`, `ping`, `log`, `shot <file.png>`, `tap` / `press` / `release <x> <y>`,
  `reboot --yes` (the app takes its normal EXIT path).
- `--dev wifi[:<module address>]` or `--dev tcp:<module address>:<port>`; default from `RADIO_PC_DEV`, else `wifi`.
  The address comes from `DPOS_ESP_HOST`, the password from `DPOS_WIFI_PASS`; nothing is stored in the code. Only
  private network addresses are allowed.
- **UNMUTE from the PC is refused by the app.**

Next: [known-issues.md](known-issues.md)
