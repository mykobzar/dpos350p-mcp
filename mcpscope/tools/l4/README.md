# tools/l4 — loader over Wi-Fi, PC side

| file | what |
|---|---|
| `wifi_link.py` | `WifiLink` (TCP 5350, `DPOSAUTH`, loader frame version 1 — the same code `host/dposlib/client.py:Dpos` as for USB), `WifiPolicy` (second line of defence: "USB only", battery before a write), `open_link` |
| `keyrel.py` | ESP_KEY_RELEASE 0x053A (192-byte reply — `KeyReply`; module < 0.15.0 — `ModuleTooOld`, `detail` 27), "key pressed" after a failed load — `key_held` (GET_STATUS `detail` 13, APP_LIST `status` 6), start without a design while the key is pressed — `KeyHeld` |
| `cli.py` | `python3 -m mcpscope.tools.l4.cli {l1|l3|esp} … --port wifi[:HOST[:PORT]]` — the installers of earlier stages over Wi-Fi without changing them |
| `fake_module.py` | `WifiRelay` — fake relay module for tests (TCP + DPOSAUTH → channel of the fake loader l1/l2/l3) |

Module password — only `DPOS_WIFI_PASS` or keyboard input; never on the command line, never in logs. A module set up without a
password (0.16.0+): `DPOS_WIFI_PASS` set to an empty value, or Enter alone at the question — the line on port 5350 is then `DPOSAUTH` alone.
Tests: `.venv/bin/pytest mcpscope/tools/l4 --basetemp ~/dpos-data/scratch/mcpscope/L4/c-pytest`.

**Full Wi-Fi work (2026-11-29)** (module address without a name, waiting for the module channel, password only from the environment, all debug and
write commands) — one tool `mcpscope/tools/wifi/` (`python3 -m mcpscope.tools.wifi …`, README there); it uses `WifiLink`/`WifiPolicy` and `cli.py`
from here. The hint for an unresolvable name `dpos-esp` is in the `WifiTransport` error text.
