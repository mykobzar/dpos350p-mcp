# mcpscope/tools/l2 — PC tools of stage L2 (ESP module firmware through the loader)

Not run on the device.

| file | what |
|---|---|
| `esp_proto.py` | ESP_* codes (0x0530…0x0539), APP_DELETE/STAT, GET_INFO bits 19/20, request packing, reply parsing (FW block, ESP_STATE, DSU1/DSC1/DLN1, APP_DELETE_STAT), `detail` texts |
| `esp_lib.py` | `Esp` — commands over the channel `tools/l1/link.py`; `AllowLink` (list of allowed commands on the PC side); `remove_app` (APP_DELETE → wait for the outcome → check); `Unsure` — "sent, outcome not verified" |
| `esp_installer.py` | module firmware installer through the loader over USB: `--dry-run` by default, `--go` + `DPOS_ROLLOUT_OK=1`; pin gate, battery ≥ 40 %, BEGIN → DATA → APPLY (question on the screen) → return on probation → probe of the frame 9 and 10 path → (a)/(b) → CONFIRM; otherwise automatic rollback |
| `esp_ctl.py` | `state`, `fw-stat` (read); `probe` (probe of the frame 9 and 10 path); `net-set`, `ap-pass`, `net-forget`, `restart`, `app-delete` (`--go` + `DPOS_ROLLOUT_OK=1`); password — from a file or the keyboard |
| `fake_loader.py` | fake loader with bits 19/20 — Python model over `tools/l3/fake_loader.py`; the module is the real logic (`upd_logic.c`, `cfg_logic.c`) through `tools/m0/fake_module.py` |
| `tests/test_vs_real_loader.py` | integration: the installer against the REAL loader built for the PC (`loader/host/intmodel.py`: channel `ldr_esp.c`, question on the screen) and the real module code 0.14.2; GET_INFO and BATTERY are answered by an adapter (they are built by `loader.c`, which is not built for the PC) |
| `tests/` | `cd mcpscope && .venv/bin/python -m pytest tools/l2 tools/l3 --basetemp ~/dpos-data/scratch/mcpscope/L2/c/pytest` (from the `mcpscope` folder, not from the working-copy root: the base `pytest` folder shadows the package) |

`tools/l3/installer.py remove` with bit 20 removes an app with a single APP_DELETE (tests — `tools/l3/tests/test_remove_app_delete.py`).

Reply timeout for `Esp` requests (ESP_*, APP_DELETE*) — `esp_lib.ESP_TIMEOUT_S` = 20 s (must be no less than 7 s).
