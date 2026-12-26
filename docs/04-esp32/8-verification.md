# How do I check the module firmware and the fitted module?

This page has three parts: a check of the bare board after the first firmware and setup, checks on the PC for every
build of your own (the pin check), and checks on the device after the module is fitted or updated. It is for the
module fitter and for anyone who changes the firmware.

## On the bench, after the first firmware and the first setup

With the board on the USB cable and set up ([Wi-Fi setup](6-wifi-setup.md)), from a PC on the same network:

1. Request the status without a password:
   ```sh
   curl -i http://dpos-esp-xxxx.local/api/status
   ```
   Expected: `401` if you set a module password; the status itself if you set none.
2. Request it with the password:
   ```sh
   curl -u admin:<module password> http://dpos-esp-xxxx.local/api/status
   ```
   Expected: JSON with `"version":"0.16.0"`, `"pins_driven":0`, and in `cfg` the value `"setup_state":"set_up"`.

If the name does not open, use the module's address from the list of devices of your router.

## Part 1: on the PC, for every build of your own

### Why every build is checked

The module is powered from the battery past the power switch, and it has lines to the CPU reset, the power key,
the FPGA JTAG and the SPI bus shared with the boot flash. A firmware fault on one of them can stop the device or short
a CPU output. So every build is compared against a fixed list of every place in the code (including ESP-IDF
library calls) that changes a pin. The tools call this the "pins" gate. The installers refuse an image without a `pass`
record.

### What the firmware guarantees about its lines

`check/LINES.md` names these guarantees `Lin-1` … `Lin-7`:

1. After power-up and after any restart no line to the device is driven until an explicit command.
2. Making all lines inputs is the **first** thing the firmware does, before networking.
3. Holding the CPU reset or the JTAG lines is time-limited and released on any firmware failure: crash,
   watchdog, restart, sleep, update.
4. The same for the key, except the hold under the release rule ([key](4-power-key-fan.md#when-the-key-is-released)).
5. The line state and a counter "line active without a command" are visible in the status (`lines.oe`,
   `lines.uncmd`).
6. CS, CLK, MOSI and TDO are **never** outputs and never get pull-ups; MISO only in the reply window; no pin is handed
   to the ESP-IDF SPI slave driver.
7. With the device off (RESET = 0) there is no level and no pull-up on any line to the FPGA, the CPU or the SPI
   NOR.

### Commands

Run from `mcpscope/esp/`:

```sh
cd mcpscope/esp
./test/run_tests.sh                    # model tests of the real logic files (fan, key, network, update); gcc with ASan/UBSan
./test/lines/run.sh                    # the real firmware source compiled for the PC with simulated pins and time
./build.sh c5
python3 check/check_lines.py           # the pin check against check/LINES.md (needs the build and ESP-IDF 5.5.6)
python3 check/check_insertions.py      # shows that the pin check catches 12 kinds of hidden pin writes
```

Expected results for 0.16.0:

| Check | Expected |
|---|---|
| `run_tests.sh` | every model program ends with `OK`; the update logic prints `OK: scenarios 56, checks 1342753, failures 0` (with `UPD_WIFI_APPLY=1`) and `OK: scenarios 53, checks 1342740, failures 0` (with `UPD_WIFI_APPLY=0`) |
| `test/lines/run.sh` | `scenarios: 190, failures: 0` |
| `check_lines.py` | `pin gate: source — 289 places (188 lines), object — 160 references (4 objects), allowed forbidden places 73, external symbols 241, ELF — early hook, ln_early_init, crash wrappers in place; 0 mismatches, ESP-IDF 5.5.6` |
| `check_insertions.py` | `refused on 12 of 12 insertions` (each inserted pin write must be refused) |

`test/lines/run.sh` must also **fail** where it should: run it on older code with `--main DIR` to see a failing
scenario. That is how the test itself is checked.

### What `check_lines.py` compares

1. The object code of the `main` component, disassembled with `riscv32-esp-elf-objdump` (looked up under
   `~/.espressif/tools/`).
2. The source text.
3. Forbidden constructs: raw register addresses, `asm`, casts to `volatile` pointers.
4. The frozen list of external symbols.
5. The ELF: the early hook that removes the chip-reset pull-ups must run first.

Any new, missing or changed pin access gives exit code 1 and the message `REFUSED by the "pins" gate:` with the list.
If you change code that touches pins, update `check/LINES.md` on purpose. Have a second person review that change.

### The pin-check record

The installers want a JSON record with the SHA-256 of the exact image and `"pins_gate": "pass"`. Write it yourself
after all five checks above pass on your build. Format (read by
[`mcpscope/tools/m0/gate.py`](../../mcpscope/tools/m0/gate.py)):

```json
{"gate": "pins",
 "entries": [{"file": "dposesp.bin", "sha256": "<64 hex>", "version": "0.16.0",
              "pins_gate": "pass", "discrepancies": 0, "report": "<where the check output is>",
              "exception_model_test": true}]}
```

The record is refused if the hash is missing, if `pins_gate` is not `pass`, if `discrepancies` is not 0, or if
`version` differs from the image.

The record of the released firmware 0.16.0 is [`mcpscope/ref/esp0160/gate_pins.json`](../../mcpscope/ref/esp0160/gate_pins.json),
with the outputs of the checks beside it. A record is valid for one image only, the one whose SHA-256 it names; for
your build you write your own record.

## Part 2: on the device, after installing

Do these with the device on and the battery at 40 % or more. Use the module's HTTP API
(`curl -u admin:<module password> http://dpos-esp-xxxx.local/…`) or the loader over USB (`esp_ctl state`).

| Step | How | Expected |
|---|---|---|
| 1. version and lines at rest | `GET /api/status` | `"version":"0.16.0"`, `"pins_driven":0`, `lines.oe` 0, `lines.uncmd` 0, `lines.watch_ok` true, `key.hold` false |
| 2. the same through the loader | `python3 -m mcpscope.tools.l2.esp_ctl state` (USB) | version, CRC-32, idle, outputs `0x0`, key not pressed, network state |
| 3. JTAG IDCODE | `POST /api/jtag/idcode` | four times `1100481B FFFFFFFF` (one device in the chain, GW1N(R)-9C) and `pins_driven_after` 0. JTAG runs at about 100 kHz (long wires) |
| 4. FPGA state | `POST /api/jtag/read?op=0x13` (USERCODE), then `?op=0x41` (STATUS) | stock design: USERCODE `0x000084D0`, STATUS `0x0003F020` |
| 5. SPI link | `GET /api/spi/stat` | `running`; `frames` growing while the loader or an app runs; `bad_crc` 0, `leaks` 0, `pins_driven` 0 |
| 6. link to the loader over Wi-Fi | `GET_INFO` through TCP 5350 ([The PC tool](../03-loader/pc-tool.md)) | the loader answers with its name and version; app list |
| 7. sleep | switch the device off, wait more than 5 s | the module no longer answers; switch on → it is back on Wi-Fi by itself |
| 8. CPU reset (only if needed) | `POST /api/reset` | the device is back in the loader after about 8 s |
| 9. key (**only if you mean to switch the device off**) | `POST /api/button?ms=400` on a running device | the device switches off |
| 10. FPGA design load with the key | start an app with a design through the loader (battery ≥ 50 %) | key held, design loaded, key released by the release rule (`key.rule_released` 1, `last_pin6` 1) |
| 11. noise | CH1 with a shorted probe, 5 mV/div, Wi-Fi traffic on and off | no visible change |

All steps passed on the test unit.

Example of a healthy status fragment (network fields removed):

```json
"lines": {"oe": 0, "cmd": 0, "uncmd": 0, "uncmd_mask": 0, "jtag_off": 0, "jtag_cut": 0, "watch_ok": true},
"key":   {"hold": false, "rule_released": 0, "rule_kept": 0, "rule_torn": 0, "cmd_released": 0, "off_released": 0}
```

Next: [Troubleshooting](9-troubleshooting.md)
