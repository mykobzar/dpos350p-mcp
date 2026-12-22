# The PC side and the MCP server

The project turns the DPOS350P into a universal instrument that a PC controls and that AI agents can operate. This
part is the PC end of that goal: a Python library and an MCP server through which a program or an AI agent uses the
device as a measuring instrument. For MCP and AI users: what the server does, how it adapts to the device, and the
rules it follows. Confidence marks are explained in the [root README](../../README.md#confidence-marks).

With it you set the channel, sample rate and trigger, capture series of frames, store them with the device's
calibration, and analyse them on the PC.

## Parts

| Package | What it does |
|---|---|
| `host/dposlib` | transport (USB, Wi-Fi) and control frames |
| `host/dpos2` | protocol version 2: data blocks (`DPS2`), a native C receiver for USB and UDP, series reader, calibration file reader |
| `host/dpos2/mcp2` | the MCP server: `host/dpos2/mcp2/server.py`, server name `dpos-scope`, tools `scope_*` |

The server speaks protocol 2 with the device; the scope app reports version 2.4. The RADIO app
([07-radio](../07-radio/README.md)) speaks the same protocol family.

## Status

| Part | State | Numbers | Verified on |
|---|---|---|---|
| design, channel, sample rate, trigger through MCP | works | over Wi-Fi | 1 unit |
| series through MCP | works | 500 frames over Wi-Fi and over USB, 0 doubtful; 2 151.1 frames/s | 1 unit |
| series upload over USB through MCP | works | 44.72–44.74 MB/s, 1 024 frames | 1 unit |
| tools for modes the scope app does not offer | not there | the tool answers with the reason | — |
| analysis tools on series files | partly | ❓ written for continuous records; series files not checked | not verified |

Per-tool state: [tools.md](tools.md). Numbers and conditions: [05-scope/performance.md](../05-scope/performance.md).

## How the server learns what the device can do

1. On connect it reads `GET_INFO` and `GET_CAPS`. `GET_CAPS` is a JSON description: the app, the FPGA design and its
   capability table, the calibration state, the modes, and **every command with its parameter fields**.
2. It admits the FPGA design (`FPGA_ARM`) once per connection, using the design's USERCODE.
3. Each tool builds its command from the description, by name. The PC has no copy of the command layouts.
4. If a command needs another FPGA design (`E_UNSUPPORTED` with "needs design X"), the server tries `DESIGN_SWITCH`
   itself, at most twice per session; `DPOS_SCOPE_AUTOSWITCH=0` turns this off. The scope app refuses the switch and
   says to power off and choose the design in the loader menu; the tool returns that refusal with the design's name.

Some tools serve modes the scope app does not offer. They answer that `the device does not describe it in GET_CAPS`.
No tool fakes a result.

## Rules the server follows and passes on to the agent

- Read `scope_status` first: battery, app, what it can do. The device and its screen are shared with a person, so the
  settings may have changed.
- Battery guard: in the state "streams stopped" (charge 1/10 for 30 s) nothing starts; at 2/10 or less (≤ 20 %) no
  record longer than one minute starts.
- Volts only with the device's calibration **and** a known probe factor. The user states 1X, 10X or 100X; the device
  cannot detect it. Otherwise the values are codes and are called codes.
- Large arrays never go through MCP. They go to files (`.npy` + `.json`); tools return summaries and small views.
- Doubtful frames (bad header, FIFO flag, gap) are marked, never dropped silently.
- The generator is a physical output: switch it off at the end.

## What the data look like

![500 overlaid frames and one long frame read through the MCP server](../../images/scope-series-frames.png)

*Plot made on the PC from series files of the test unit read through the MCP server: 500 overlaid frames (left) and one
48 032-sample frame (right), raw ADC codes. Details in
[05-scope/performance.md](../05-scope/performance.md#through-the-mcp-server).*

## Pages

- [install.md](install.md) — install the PC side, choose the link, register the server, check it.
- [tools.md](tools.md) — the tools, which ones work with the scope app, and a typical session.

For developers: the protocol is described in [08-develop/protocol.md](../08-develop/protocol.md).

An older server for a plugin inside the stock firmware (tools `dpos_*`) is archived and does not work with the
current loader: [10-legacy](../10-legacy/README.md).

## Known limits

- Linux only; other systems are not tested.
- The analysis tools were written for continuous records; ❓ whether they accept series files is not checked.
  `scope_series_view` is the series viewer.
- Design switching from the PC is refused by the scope app; switch by power cycle and the loader menu.

Next: [install.md](install.md)
