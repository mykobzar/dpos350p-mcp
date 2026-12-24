# What works today

For every reader: the state of each part, with its measured numbers, and what has never been checked on hardware.

State as of 2026-12-24. Everything was verified on **one unit**, the test unit, with stock firmware 2025-06-19. On the
test unit CH1 is permanently connected to the generator output, so scope test signals are the device's own sine.

## Main table

"Verified on": **1 unit** = on the test unit; **PC model only** = in an emulator, model or simulation; **not
verified** = not tested anywhere.

| Part | State | Numbers | Verified on |
|---|---|---|---|
| Stage 0 in the stock firmware | works | waits about 1.6 s (60 frames) for a touch; touch keeps the stock firmware; missing, empty, truncated or wrong-sum loader file is skipped | 1 unit; file checks PC model only |
| Loader 3.0.0 (menu with tiles, "i" panel and one-touch start, app folders, firmware variants, PC link over USB and Wi-Fi, self-update with on-screen confirmation) | works | 142 848 bytes; self-update done 8 times over Wi-Fi, among them 2.6.0 → 3.0.0 twice and 3.0.0 → 2.6.0 once; twice over USB with earlier versions; Service and the scope app started from the 3.0.0 menu; 2 s hold and `Cancel` checked; "Standard" verified with 2.4.0 | 1 unit |
| Firmware variants from the menu ([03-loader](../03-loader/patched-firmware.md)) | works | the clean factory program, "Factory + MCP10", "Factory + LCR meter" started from RAM; NOR unchanged | 1 unit |
| Service app 1.0 ([03-loader/service.md](../03-loader/service.md)) | works | 7 checks; flash backup to the disk and over USB, two equal reads in 1.8 s; calibration restore: the whole 2 MB flash equal to the backup afterwards; recovery mode (FEL) entered twice, left once by the PC program and once by the power button, flash unchanged | 1 unit; a power cut during a restore PC model only |
| ESP module firmware 0.15.0 (Wi-Fi, FPGA design load over JTAG, power key, CPU reset, fan) | works | design load 2.8–3.8 s (444 426 bytes); Wi-Fi UDP data 8.36–8.47 MB/s with a good signal; SPI link to the CPU 3 min / 1.5 GB without CRC errors; after a CPU reset back in the loader in 8 s | 1 unit |
| Scope app `C1TEST` 0.2.0 + FPGA design FAST `0xF2FA` | works, CH1 only | 800–1000 MS/s, 8 bit; app start 0.2 s; channel settings 20 of 20; frames up to 49 152 samples; **2 151 full frames/s** with and without per-frame measurements; series up to **1 024 frames**, 0 doubtful; USB series upload **45.20 MB/s** (3 runs, 0 errors); series continues while the Wi-Fi client is away (10.6 s, 0 gaps) | 1 unit |
| ADC quality against the stock firmware | works | at 950 MS/s: not worse than stock on 8 of 8 lanes, 0 missing codes (stock: 1 on lane 0); full-scale sine within ENOB ≥ 5.4, SFDR ≥ 45 dB, 0 missing codes: 800 MS/s 8/8 lanes, 850 MS/s 8/8, 950 MS/s 7/8, 1000 MS/s 4/8 | 1 unit |
| PC library + MCP server (`host/dpos2/mcp2`) | works | settings, series over Wi-Fi and over USB (500 frames, 0 doubtful), 2 151.1 frames/s, trigger position 1 000 of 1 000 frames with 0 mismatches; USB series upload through MCP **44.72–44.74 MB/s** (1 024 frames) | 1 unit |
| RADIO app 0.1.0 + FPGA design `0xF603` | works | FM: 20–23 stations, STEREO, RDS (BLER 0 %), C/N 21–23 dB on battery with choke, 29.7–29.8 dB on a power bank; DAB+: ensemble 7B "hr Radio" with 12 services, AAC OK 100 %, SNR 18.9–19.7 dB; CPU load 25 % FM / 53 % DAB+; 22 011 IQ frames, 0 lost | 1 unit, one place, one antenna |
| Plugin inside the stock firmware (`dposlib.mcp_server`) | partly | runs as the variants "Factory + MCP10" and "Factory + LCR meter"; the LCR meter is not checked with real parts | 1 unit |

Details: loader [03-loader](../03-loader/README.md); module [04-esp32](../04-esp32/README.md); scope numbers
[05-scope/performance.md](../05-scope/performance.md); MCP [06-mcp](../06-mcp/README.md); RADIO
[07-radio](../07-radio/README.md).

## The two USB upload numbers

The USB series upload is 45.20 MB/s when the scope is controlled over Wi-Fi and USB carries only data, and
44.72–44.74 MB/s through the MCP server when control and data share the one USB link. The difference is 1.07 %
(about 11.8 ms per 1 024 frames, about 11.5 µs per frame). No data is lost. The cause is not established ❓.
Details: [05-scope/performance.md](../05-scope/performance.md).

## Known limits of the scope

- One channel only: the FAST `0xF2FA` design has no CH2 path.
- One trigger kind: edge (rising or falling) with hysteresis.
- 8-bit samples only.
- One segment per frame.
- The app's generator outputs a sine only.
- Lane zero and gain calibration (`LANECAL`) has never been captured for `0xF2FA`. The PC can correct lanes from a
  calibration file; the FPGA cannot.
- No FPGA design switch from inside the app: the app answers "through the loader". Switching needs a power cycle.

## Not there

- Second channel.
- Other trigger kinds.
- 6-bit and 4-bit sample modes.
- Waveform screen on the device.
- FPGA design switch without a power cycle.
- STREAM design (continuous streaming).

## Never verified on hardware

| What | Known from | Page |
|---|---|---|
| Running stage 0, the loader and stock-design apps without the ESP module | design 🟡 | [architecture.md](architecture.md#5-the-esp-module-optional-hardware-add-on) |
| A damaged loader file header after a power cut during a loader update | PC model 🟡 | [safety.md](safety.md#remaining-risks) |
| Updating to loader 3.0.0 over USB (earlier versions: twice) | 🟡 | [03-loader/update.md](../03-loader/update.md#over-usb) |
| Copying loader 3.0.0 itself through "USB connect" (earlier loader files: 6 times; files from 2.4.0 on arrived by the update command) | 🟡 | [02-install/4-loader.md](../02-install/4-loader.md) |
| Menu pages, dimmed tiles with a reason, the key `Power off` after a failed design load (loader 3.0.0) | PC model 🟡 | [03-loader/menu.md](../03-loader/menu.md) |
| The time the loader 3.0.0 menu needs to draw a screen | not measured ❓ | [03-loader/README.md](../03-loader/README.md#known-limits) |
| Restoring the original firmware with the original `.iso` | updater analysis 🟡 | [recovery.md](recovery.md) |
| The stock updater's behaviour with a broken `.iso` | updater analysis 🟡 | [recovery.md](recovery.md) |
| `mcpscope/tools/l1/restore.py` | never run on the device ❓ | [recovery.md](recovery.md#the-restore-helper) |
| FEL mode with the case open, for a device that does not start | verified by masterbender on another unit ([issue 1](https://github.com/mykobzar/dpos350p-mcp/issues/1)), not repeated on the test unit 🟡 | [recovery.md](recovery.md#when-the-device-does-not-boot-at-all) |
| SPI NOR backup with today's build of the old NOR-reading plugin | ❓ | [02-install/2-backup.md](../02-install/2-backup.md) |
| The ESP module's own access point in 0.15.0 | 🟡 | [04-esp32/6-wifi-setup.md](../04-esp32/6-wifi-setup.md) |
| Setting the home network or the access-point password through the loader | 🟡 | [04-esp32/6-wifi-setup.md](../04-esp32/6-wifi-setup.md) |
| Rollback of an unconfirmed module update inside the device (done on the bench only) | 🟡 | [04-esp32/7-update.md](../04-esp32/7-update.md) |
| A failed design load after the FPGA was erased (stock design restored, key kept) | PC model 🟡 | [04-esp32/8-verification.md](../04-esp32/8-verification.md) |
| ESP pin states before its firmware runs | ❓ | [04-esp32/3-wiring.md](../04-esp32/3-wiring.md) |
| The order of steps for removing the module | 🟡 | [04-esp32/removal.md](../04-esp32/removal.md) |
| RADIO: sensitivity in dBµV, audio output, a second unit, another place | not measured ❓ | [07-radio/known-issues.md](../07-radio/known-issues.md) |
