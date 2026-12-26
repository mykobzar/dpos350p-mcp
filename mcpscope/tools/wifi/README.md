# tools/wifi — working with the device over Wi-Fi

One command-line tool. Wi-Fi is the default; USB only with an explicit `--port usb` (fallback path).

```
export DPOS_WIFI_PASS=…            # the only way to pass the password (not on the command line and not by input)
export DPOS_WIFI_PASS=             # EMPTY value: the module is set up without a password (0.16.0+); not set at all — an error with a hint
# The password taken by a command (an env.sh of a run): stop when the command gave nothing — an empty value now MEANS "no password":
#   DPOS_WIFI_PASS="$(command that prints the password)"; [ -n "$DPOS_WIFI_PASS" ] || { echo 'no password read: stop' >&2; return 1; }; export DPOS_WIFI_PASS
export DPOS_ESP_HOST=192.168.x.y   # module address; otherwise the name dpos-esp / dpos-esp.local; if none — an error with a hint
python3 -m mcpscope.tools.wifi info
python3 -m mcpscope.tools.wifi apps | status | esp | journal [--module] | mem 0x… N | screen
python3 -m mcpscope.tools.wifi start C1TEST [--design BASE]        # start progress; refusals as text (AL_*)
python3 -m mcpscope.tools.wifi install --name C1TEST --src FOLDER --rollback-dir /abs [--yes]
python3 -m mcpscope.tools.wifi remove  --name C1TEST --rollback-dir /abs [--yes]   # question on the device screen
python3 -m mcpscope.tools.wifi loader-update --new DPOSMCP.BIN --rollback-dir /abs  # question on the device screen
python3 -m mcpscope.tools.wifi fpga-load DESIGN.bin --gate RECORD.json --app FOLDER --kind KIND
python3 -m mcpscope.tools.wifi power-state                    # pins.reset, stay_s, key — read only
python3 -m mcpscope.tools.wifi stay --min 30                  # keep the module awake (up to 240); --min 0 — release
python3 -m mcpscope.tools.wifi power-off [--stay-min 30]      # 400 ms; sets stay itself if absent; waits for pins.reset = 0
python3 -m mcpscope.tools.wifi power-on                       # 1000 ms; waits for pins.reset = 1, channel up to 40 s, info
```
Common options: `--host HOST[:TCP]`, `--tcp-port`, `--http-port`, `--wait 30` (wait for the module channel after power-on; 0 — do not wait), `--port wifi|usb`.
Writes (`install`, `remove`, `loader-update`, `fpga-load`, `power-off`, `power-on`, `stay --min N>0`) — only with `DPOS_ROLLOUT_OK=1`; `--dry-run` contacts neither the module nor the device.
Exit codes — at the top of `cmds.py` (0 done · 1 refused without changes · 2 failure after a write started · 3 operator refused · 4 arguments · 5 password · 6 module/channel not ready · 7 not available over Wi-Fi).

| file | what |
|---|---|
| `connect.py` | address, password, waiting for the module channel to be ready (HTTP `/api/status` + `/api/spi/stat`: `running`) |
| `cmds.py` | commands; installers l1/l3/esp — through `tools/l4/cli.py` (battery and "USB only" policy), design loading — `tools/c1/firstload` |
| `texts.py` | AL_* and loader refusals as text |
| `tests/` | fake L4 relay module + fake L1/L2/L3 loaders + fake module HTTP; TCP drops in the middle of a write |

Tests: `.venv/bin/pytest mcpscope/tools/wifi --basetemp ~/dpos-data/scratch/mcpscope/W1-pytest`.

## Exit codes
| code | meaning |
|---|---|
| 0 | done |
| 1 | refused, nothing changed on the device (including `fpga-load`: gate, step 1 conditions) |
| 2 | failure after a write started (read the outcome with `apps`/`status`); `fpga-load`: load failed or the readback did not match — device switched off |
| 3 | the operator at the device refused or did not answer |
| 4 | argument/environment error, the device was not contacted (including `fpga-load`: files not read) |
| 5 | password not accepted |
| 6 | module or channel not ready, no connection |
| 7 | not available over Wi-Fi |
| 8 | a person is needed at the device: `fpga-load` — power-off not confirmed, the device may be on with an unchecked design |

`fpga-load`: firstload codes 0/2/3/4/5/6 → 0/4/1/1/2/8 (`cmds.FIRSTLOAD_CODES`). `loader-update` without `--yes`: `.new` is written with `DPOS_ROLLOUT_OK=1`, replacement only after the question on the screen.

**Leaving an app / going to the stock firmware.** `start Standard` and `loader-update` (REBOOT at the end) read USERCODE over JTAG through the module's HTTP before the first write/request
(read only): if it is not the stock 0x000084D0 or not read — refusal "the chip does not hold the stock FPGA design: switch the device off with the button"; the same on GET_STATUS
AL_IDENT / AL_LOCK / AL_LOCK_PENDING. With our design the only way out is power-off; the "Loader" button works only with the stock design.

**Over USB** `start Standard` and `loader-update` always refuse: USERCODE is read only through the module's HTTP (Wi-Fi); over USB there is no way to check the design in the chip (`require_stock` did not read it — refusal).
After code 0, `fpga-load` checks that the app answers (GET_INFO, protocol 2, up to 20 s); otherwise code 8 "a person is needed": switch the device off with the button.
`loader-update` checks `DPOS_ROLLOUT_OK` first (before contacting the module and the device).

**Power button over Wi-Fi (development mode).** `pins.reset` is read before every press; if the state is wrong (`power-off` when off, `power-on` when on),
the key is held, a previous press is in progress or `stay` was not accepted — refusal (code 1) without a press. After the press the state change is awaited; if it does not change — code 2, **no repeated press**.
No loader channel within 40 s after power-on — code 6 (the device is on). Series order: `stay --min N` → `power-off` → `power-on` → … → `stay --min 0`.
Tests — `tests/test_power.py` (model of the module HTTP, no network).
