# Install the PC side and register the MCP server

How to install the Python library and the MCP server, choose the link to the device, register the server in an MCP
client and check that it works. For MCP and AI users who know Python environments and MCP client configuration.
Confidence marks are explained in the [root README](../../README.md#confidence-marks).

**Needs:** Linux (tested on Debian 13, x86-64, Python 3.13); the scope app installed on the device
([05-scope](../05-scope/README.md)); for Wi-Fi, the ESP module ([04-esp32](../04-esp32/README.md)).

The native USB receiver uses Linux `usbfs`. ❓ Other systems are not tested.

## 1. System packages

```sh
sudo apt install python3 python3-venv gcc zlib1g-dev libusb-1.0-0
```

## 2. Virtual environment

From the repository root:

```sh
python3 -m venv .venv
.venv/bin/pip install -r host/requirements.txt
```

Expected: the packages of `host/requirements.txt` installed at these versions:

| Package | Version | Used for |
|---|---|---|
| `mcp` | 2.3.0 | MCP server framework (brings `mcp_types` 2.3.0) |
| `numpy` | 2.5.4 | arrays, records |
| `pyusb` | 1.3.1 | USB control link when the native receiver is missing |
| `pyserial` | 3.5 | only the legacy serial transport |
| `pillow` | 13.0.0 | legacy screenshots |
| `matplotlib` | 3.11.2 | optional: PNG reports (`scope_report`) |
| `pytest` | 9.1.1 | tests |
| `unicorn` | 2.1.4 | tests: ARM emulation (loader, stage 0) |
| `capstone` | 5.0.9 | tests: disassembly checks |

## 3. Native receiver

Data arrive at up to about 45 MB/s; Python does not touch them. Build the C receiver once:

```sh
sh host/dpos2/build_dps2usb.sh
```

Expected: `built …/host/dpos2/_dps2usb.so` (compiled with `gcc -O3 -march=native`, linked with zlib).

Without it, control over USB still works through `pyusb`, but USB data (series upload, streams) is refused with
`needs the usb2 transport with _dps2usb.so (dpos2/build_dps2usb.sh)`.

## 4. USB permissions

The apps identify as USB VID:PID `8888:2222`, vendor class; no kernel driver binds to them. Install the udev rule
`host/udev/70-dpos350p.rules`; the rule and its explanation are in
[02-install/1-pc-setup.md](../02-install/1-pc-setup.md). The two commands:

```sh
sudo cp host/udev/70-dpos350p.rules /etc/udev/rules.d/
sudo udevadm control --reload && sudo udevadm trigger
```

Your user must be in the `plugdev` group. The rule sets `power/control` to `on` so that the kernel does not suspend the
device between transfers.

USB data must be **enabled by the app** (`USB_MODE`; the server does it when a tool needs USB), because the data
pull-up interferes with charging. The device has one USB port: while it is your data cable, it is not charging.

## 5. Choose the link

| `DPOS_SCOPE_PORT` | Control | Data | Notes |
|---|---|---|---|
| `usb2` (default) | USB, endpoints `0x02` / `0x82` | USB endpoint `0x81`, native receiver | fastest; the device must be on the cable |
| `wifi` | TCP 5350 through the ESP module | UDP (one block per datagram) or USB | needs the ESP module; host from `DPOS_ESP_HOST` |
| `wifi:<host>` | the same, with an explicit host | as `wifi` | |
| `tcp:<host>:<port>` | plain TCP without a password | | for the simulator and the fake device in tests |

You can mix: control over Wi-Fi and series upload over USB, with `scope_series_read(transport="usb")`. Control over
Wi-Fi with upload over USB gave 45.20 MB/s; control and data on the same USB link gave 44.72 MB/s
([performance](../05-scope/performance.md#two-numbers-for-the-usb-upload)).

## 6. Environment variables

| Variable | Meaning | Default |
|---|---|---|
| `DPOS_SCOPE_PORT` | link, see above | `usb2` |
| `DPOS_ESP_HOST` | IP address or name of the ESP module in your network | none: Wi-Fi stops with `DPOS_ESP_HOST is not set` |
| `DPOS_WIFI_PASS` | password of the module's control channel: the admin password you set when building the module firmware ([04-esp32/5-firmware.md](../04-esp32/5-firmware.md)) | none: Wi-Fi stops with `DPOS_WIFI_PASS is not set` |
| `DPOS_WIFI_USER` | user name for the module's HTTP interface | `admin` |
| `DPOS_SCOPE_DATA` | folder for records; a subfolder per date is created | `~/dpos-data/dpos350p/scope` |
| `DPOS_DATA` | root of the tools' work folders (`scratch/` for builds and tests) | `~/dpos-data` |
| `DPOS2_ESP`, `DPOS2_UDP_PORT`, `DPOS2_PC_IP` | Wi-Fi data: module HTTP address, UDP port, the PC address the module sends to | `DPOS_ESP_HOST`, `5003`, found automatically |
| `DPOS_SCOPE_AUTOSWITCH=0` | do not switch FPGA designs automatically | switching on |
| `DPOS_SCOPE_AUTOARM=0` | do not admit the FPGA design on connect | admitting on |

## 7. Register the MCP server

### Claude Code

Put `.mcp.json` in your working folder. Replace `/path/to/repo` and the placeholders:

```json
{
  "mcpServers": {
    "dpos-scope": {
      "type": "stdio",
      "command": "/path/to/repo/.venv/bin/python",
      "args": ["-c", "import sys; sys.path.insert(0, '/path/to/repo/host'); from dpos2.mcp2.server import main; main()"],
      "env": {
        "DPOS_SCOPE_PORT": "wifi",
        "DPOS_ESP_HOST": "<module address>",
        "DPOS_WIFI_PASS": "<module password>",
        "DPOS_SCOPE_DATA": "/path/to/records"
      }
    }
  }
}
```

> **Warning.** Do not commit a file that contains your password.

After editing, reconnect the server in the client (`/mcp` in Claude Code).
Expected: the server `dpos-scope` is connected and lists the `scope_*` tools.

### Other MCP clients

The server speaks MCP over stdio. Any client that can start a stdio server works: the command is the venv's Python,
`host/` is on the Python path, and the call is `dpos2.mcp2.server.main()`, with the environment as above.

## 8. Check

With the device: the scope app running, the module reachable.

```sh
cd host
DPOS_SCOPE_PORT=wifi DPOS_ESP_HOST=<module address> DPOS_WIFI_PASS=<module password> \
  ../.venv/bin/python -c "from dpos2.mcp2.device import Device; d=Device(); d.open(); print(d.info)"
```

Expected: the app's `GET_INFO`, with the name `mcpscope C1 test app` and protocol 2.x. Then, in the agent: "call
`scope_status`, then `scope_design`"; expect kind FAST, build `0xF2FA`.

Without a device, against the fake device:

```sh
.venv/bin/python -m pytest -q host/tests/test_p10_z2.py host/tests/test_dpos2_mcp2.py --basetemp /tmp/dpos-tests
```

Expected: all tests pass.

## 9. Device check script

`tools/mcp2_accept.py --c1test` runs the scope steps through the MCP server, calling the tools by name as an agent
would: design, signal, channel, sample rate, trigger, series over USB and over Wi-Fi, frames per second, the
trigger-position check and the series upload speed. The report goes to
`$DPOS_DATA/rec/dpos_bench/<date>/mcp2_accept.{json,md}`.

> **Warning.** The script switches the generator on (a physical output) and changes the device settings. Use it only
> when you know what is connected to CH1 and to the generator output. It switches the generator off at the end.

```sh
cd host
../.venv/bin/python ../tools/mcp2_accept.py --c1test --dry-run
```

Expected: the list of calls, without touching the device. Remove `--dry-run` to run it.

Next: [tools.md](tools.md)
