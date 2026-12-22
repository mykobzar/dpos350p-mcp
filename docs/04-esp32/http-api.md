# What does the module's HTTP API offer?

Reference for the module's HTTP endpoints and its TCP 5350 link, firmware 0.15.0. It is for the module fitter and for
anyone writing PC tools. The reference is the handler table in
[`mcpscope/esp/main/main.c`](../../mcpscope/esp/main/main.c).

## Access

- HTTP on port 80, **HTTP Basic** authentication, realm `dpos-esp`. The user and password are `SECRET_ADMIN_USER` /
  `SECRET_ADMIN_PASS` from `secrets.h` ([Build](5-firmware.md#1-set-the-passwords-secretsh)). Without them the answer is
  `401`.
- Address: `dpos-esp` or `dpos-esp.local` on your network; `192.168.4.1` on the module's own access point.
- Example:
  ```sh
  curl -u admin:<admin password> http://dpos-esp/api/status
  ```

## Endpoints

| Endpoint | What |
|---|---|
| `GET /` | the module's web page: status, network setup, firmware upload |
| `GET /api/status` | version, ELF hash, IDF version, reset reason, crash record, memory, chip temperature, Wi-Fi (`net`), update state, fan, `pins_driven`, `lines` (`oe`, `uncmd`, `watch_ok`), `key` |
| `GET /api/log` | in-memory log (8 KB) |
| `GET /api/coredump`, `POST /api/coredump/erase` | read or clear the crash dump |
| `GET /api/pins/sample?ms=N` | passive edge count on the lines (N ≤ 500 ms); nothing is driven |
| `POST /api/jtag/idcode` | four DR reads after a JTAG reset → `"reads":["1100481B FFFFFFFF", …]`; `409` if the device is off |
| `POST /api/jtag/read?op=…` | read-only JTAG with a white list: `0x11` IDCODE, `0x13` USERCODE, `0x41` STATUS, `0x01` SAMPLE |
| `GET /api/spi/stat` | CPU link counters (`frames`, `bad_crc`, `pins_driven`, `leaks`, `fpga_guard`) |
| `POST /api/spi/start`, `/api/spi/stop` | start or stop the CPU link (normally automatic) |
| `POST /api/fpga/upload`, `/api/fpga/arm`, `/api/fpga/load`, `/api/fpga/reload`, `GET /api/fpga/status` | direct FPGA design load from the PC, and reload of the stock design (normally the loader does this) |
| `POST /api/button?ms=N`, `?hold=1`, `POST /api/button/release` | key: press for N ms (≤ 600 000; `ms=0` releases), hold (only with RESET = 1 and a good IDCODE), release |
| `POST /api/reset` | pull the CPU RESET low for 100 ms (refused with `409` during a design load) |
| `POST /api/fan?pct=20..100&hz=20..30000` | fan speed and PWM frequency |
| `POST /api/stay?min=N` | do not sleep for N minutes (≤ 240) |
| `POST /api/reboot` | restart the module |
| `POST /api/install?on=1` / `?on=0` | set or clear the "install in progress" flag (only the PC sets and clears it) |
| `GET /api/scan`, `POST /api/wifi`, `/api/forget`, `/api/wifi/temp`, `/api/wifi/home` | network ([Wi-Fi setup](6-wifi-setup.md)) |
| `POST /update?crc=…`, `/api/ota/apply?len=…&crc=…`, `/api/ota/cancel`, `/api/ota/confirm`, `GET /api/ota/state` | firmware update ([Update](7-update.md#over-wi-fi)) |
| `GET /api/speed`, `POST /api/udp`, `POST /api/band`, `POST /api/wifi/mode`, `GET /api/wifi/phy`, `/api/wtest/*`, `POST /api/test/panic` | throughput tests and diagnostics |

`POST /api/test/panic` crashes the module on purpose; use it only to test crash handling.

## TCP 5350

- The first line the PC sends is `DPOSAUTH <admin password>`. After it, bytes pass unchanged between the PC and the
  CPU (the loader or the running app).
- One client at a time; a new client replaces the old one.
- Traffic is not encrypted beyond Wi-Fi's own encryption. Use it only on a network you trust.

Data streams from the device go over UDP.

The frame formats between the CPU and the ESP (types 1–11, `DSL1` / `DSR1` / `DSU1` / `DSC1` …) are described in
[`mcpscope/esp/FRAMES.md`](../../mcpscope/esp/FRAMES.md).
