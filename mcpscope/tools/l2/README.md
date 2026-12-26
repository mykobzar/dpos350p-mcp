# mcpscope/tools/l2 — PC tools of stage L2 (ESP module firmware through the loader)

Not run on the device.

| file | what |
|---|---|
| `esp_proto.py` | ESP_* codes (0x0530…0x0539), APP_DELETE/STAT, GET_INFO bits 19/20, request packing, reply parsing (FW block, ESP_STATE, DSU1/DSC1/DLN1, APP_DELETE_STAT), `detail` texts |
| `esp_lib.py` | `Esp` — commands over the channel `tools/l1/link.py`; `AllowLink` (list of allowed commands on the PC side); `remove_app` (APP_DELETE → wait for the outcome → check); `Unsure` — "sent, outcome not verified" |
| `esp_installer.py` | module firmware installer through the loader over USB: `--dry-run` by default, `--go` + `DPOS_ROLLOUT_OK=1`; pin gate, battery ≥ 40 %, BEGIN → DATA → APPLY (question on the screen) → return on probation → probe of the frame 9 and 10 path → (a)/(b) → CONFIRM; otherwise automatic rollback |
| `esp_ctl.py` | `state`, `fw-stat` (read); `probe` (probe of the frame 9 and 10 path); `net-set`, `ap-pass`, `net-forget`, `restart`, `app-delete` (`--go` + `DPOS_ROLLOUT_OK=1`); password — from a file or the keyboard |
| `esp_installer.py --first-setup`, `--confirm-first-setup yes\|no` | image 0.16.0+ onto a module older than 0.16.0 that has neither a home network nor an access-point password stored (`esp_ctl.py net-forget` first). The first run installs and stops with the firmware ON TRIAL (exit code 5); a person looks for the network DPOS-SETUP-XXXX; the second run, same arguments, confirms on `yes` after repeating every check, or leaves the module to return by itself on `no`. Rehearsal with the real logic of both versions: `tests/test_first_setup.py`, `real_module.py` |
| `esp_ctl.py admin-pass`, `factory-reset` (T8) | loader 3.1.0+ (GET_INFO bit 22), module 0.16.0+, USB only. `admin-pass` — new admin password of the module (file or keyboard, typed twice; never on the command line). `factory-reset` — the module forgets the home network and both passwords after a question on the device screen. Both take effect after `restart`; after a reset the module raises the setup access point with the published password. `state` names a module set up without a password in words: "NO LOGIN by the stored choice", access point "OPEN by the stored choice" (DSC1 flags 10, 11). `esp_installer.py` takes such a module as set up |
| `esp_installer.py`, T8 guard | an image 0.16.0+ (no compiled-in passwords) is sent only if the running firmware reports the stored passwords: `DSC1` of 0.16.0+, or the HTTP status of the bridge 0.15.1 (`--host`, `--pass-file`); a trial that is not `SET UP` is not confirmed |
| `fake_loader.py` | fake loader with bits 19/20 — Python model over `tools/l3/fake_loader.py`; the module is the real logic (`upd_logic.c`, `cfg_logic.c`) through `tools/m0/fake_module.py` |
| `tests/test_vs_real_loader.py` | integration: the installer against the REAL loader built for the PC (`loader/host/intmodel.py`: channel `ldr_esp.c`, question on the screen) and the real module code 0.14.2; GET_INFO and BATTERY are answered by an adapter (they are built by `loader.c`, which is not built for the PC) |
| `tests/` | `cd mcpscope && .venv/bin/python -m pytest tools/l2 tools/l3 --basetemp ~/dpos-data/scratch/mcpscope/L2/c/pytest` (from the `mcpscope` folder, not from the working-copy root: the base `pytest` folder shadows the package) |

`tools/l3/installer.py remove` with bit 20 removes an app with a single APP_DELETE (tests — `tools/l3/tests/test_remove_app_delete.py`).

Reply timeout for `Esp` requests (ESP_*, APP_DELETE*) — `esp_lib.ESP_TIMEOUT_S` = 20 s (must be no less than 7 s).
