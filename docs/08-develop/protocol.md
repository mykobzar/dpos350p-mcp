# The app ↔ PC protocol, version 2

How an app and the PC talk: links, control frames, data blocks, errors, events, versioning rules, the self-description
`GET_CAPS`, and the commands of the scope app. For developers who write an app or a PC client. Confidence marks are
explained in the [root README](../../README.md#confidence-marks).

The code is the reference: `mcpscope/tools/c1/app/core/proto.c` and `proto.h` (device side), `host/dposlib/proto.py` and
`host/dpos2/proto2.py` (PC side). The scope app reports version 2.4.

## Links

| Link | Control | Data |
|---|---|---|
| USB 2.0 High Speed, VID:PID `8888:2222`, one interface, class `0xFF` | requests on endpoint `0x02`, answers and events on endpoint `0x82` | stream blocks on endpoint `0x81`, padded to a multiple of 512 bytes, a zero-length packet after the end block |
| Wi-Fi through the ESP module | TCP port 5350, password-protected channel, not encrypted | UDP, one block per datagram, at most 1 460 bytes |

Both links can be used at the same time; each has its own parser. A settings change that carries an outdated settings
number is refused with `E_CONFLICT`. USB data is enabled only by `USB_MODE`, because the data pull-up interferes with
charging. The module side of the Wi-Fi link: [04-esp32/http-api.md](../04-esp32/http-api.md) and
`mcpscope/esp/FRAMES.md`.

## Control frame

Request and answer have the same layout. All numbers are little-endian.

| Offset | Field |
|---|---|
| 0–1 | `A5 35` |
| 2 | protocol major version = 2 |
| 3 | flags: 1 answer, 2 event, 4 answer replayed from the repeat cache |
| 4–5 | command code |
| 6–7 | request number |
| 8–9 | result: 0 = OK, otherwise an error code |
| 10–13 | data length |
| 14–15 | header CRC-16/CCITT-FALSE over bytes 0…13 |
| 16… | data, then the CRC-32 of the data (only if the length is not 0) |

- Limits: request at most 1 024 bytes, answer at most 65 536 bytes. The PC reads them from `GET_INFO`.
- A repeated request (same command code and request number) gets the cached answer with flag 4 and is **not executed
  twice**. Answers of up to 256 bytes are cached.
- An error answer carries a 2-byte detail and a text of up to 64 characters that says what to do.

## Data blocks (`DPS2`)

Series uploads and streams use the same block format: a 32-byte header, little-endian, then the data.

| Offset | Field |
|---|---|
| 0 | magic `DPS2` (`0x32535044`) |
| 4 | stream number |
| 5 | kind: 0 data, 1 description (JSON), 2 end (JSON), 3 gap, 4 mark, 5 series frame |
| 6 | coding: 0 raw, 1 Rice (CPU), 3 Rice (FPGA) |
| 7 | bits per sample |
| 8 | block number (0 = description, the last one = end) |
| 12 | first sample number (64 bit) |
| 20 | sample count |
| 24 | data length |
| 28 | CRC-32 of header and data |

- Lost data is always reported by a "gap" block with a reason, never skipped silently.
- `STREAM_RESEND` sends lost blocks again: fully on USB, limited over Wi-Fi.
- A series frame carries the 16-byte FPGA frame header (frame number, flags, trigger place, time stamp) before its
  samples.

## Errors

| Code | Name | When |
|---|---|---|
| 0 | `OK` | |
| 1 | `E_BAD_CRC` | data CRC of the request is wrong |
| 2 | `E_BAD_LEN` | request length is wrong |
| 3 | `E_UNKNOWN_CMD` | no such command |
| 4 | `E_BAD_ARG` | value out of range; the text gives the allowed range |
| 5 | `E_UNSUPPORTED` | the running app or FPGA design cannot do it; detail `0x02KK` = "needs design kind KK" |
| 7 | `E_BUSY` | another mode is running; the text says which one and how to free it |
| 8 | `E_STATE` | wrong state (design not admitted, calibration not applied …) |
| 11 | `E_VERSION` | other major version; the detail is the device's version |
| 12 | `E_OVERFLOW` | the answer does not fit |
| 13 | `E_RANGE` | address or path outside the allowed area |
| 14 | `E_CONFLICT` | settings changed by another client |
| 255 | `E_INTERNAL` | internal error |

## Events

Event frames have flag 2 and carry the device time in ms, a running event number and fields. Lost events are not sent
again; a gap shows in the numbers. Series events: "frames ready" (at most 10 per second), "series done", "series
stopped".

## Versioning rules

1. Another major version gets `E_VERSION`. The PC switches if it can; otherwise it says which library version is needed.
2. New fields are only appended. The PC parses by length. Old fields never change meaning.
3. A command code, once given, is never reused for another meaning.
4. The minor version grows with every new command or field.
5. The PC takes the codes and layouts of mode commands from `GET_CAPS`, by name; it never hard-codes them.
6. App version and design version are independent. The app reads the design's capability table; an unknown design kind
   gets the common commands, and kind-specific commands answer `E_UNSUPPORTED`.

## `GET_CAPS`

The app describes itself, its FPGA design, its modes and every command in one JSON answer. An abridged example from the
scope app (a full sample is `host/dpos2/mcp2/caps_c1test_sample.json`):

```json
{"v": 1, "app": "mcpscope C1 test app", "app_version": "0.2.0", "proto": "2.4",
 "design": {"admitted": true, "build": "…", "kind": 2, "kind_name": "FAST",
            "caps": {"frame_words": 3072, "segments_max": 1, "trigger_kind_names": ["edge"],
                     "sample_bits_list": [8],
                     "blocks": {"generator": true, "bus_corr": false, "frame_header": true, "ch2": false}}},
 "modes": {"one_channel": {"available": true},
           "two_channel": {"available": false,
                           "reason": "design table 0x0034 bit 5 = 0: the running design has no second channel"},
           "series": {"available": true, "read_transport": ["usb", "wifi"]}},
 "commands": {"SERIES_ARM": {"cmd": 576, "params": [{"name": "n", "type": "u32", "min": 1}, …], "reply": […]}, …}}
```

Each field in `params` and `reply` has `name` and `type` (`u8`, `u16`, `u32`, `u64`, `i8`, `i16`, `i32`, `f32`), and as
needed `min`, `max`, `values`, `enum`, `index_of`, `add`, `default`, `keep`, `const`, `mask_of`, `optional`, `unit`,
`doc`. The payload is the fields in order, little-endian, without padding. The PC encoder is `host/dpos2/mcp2/caps.py`.

## Commands of the scope app

The scope app announces all its commands, with parameter descriptions, in `GET_CAPS`.

| Group | Commands |
|---|---|
| general | `PING`, `GET_INFO`, `GET_STATUS`, `GET_CAPS`, `GET_LINK_STATS`, `GET_CAL`, `USB_MODE`, `REBOOT`, `MEM_READ` |
| FPGA | `FPGA_ARM`, `FPGA_STATUS`, `FPGA_REGR`, `FPGA_REGR16`, `FPGA_REGW`, `FPGA_REGW16` (writes limited to what the design's table allows), `BUS_TEST` |
| design | `DESIGN_GET`, `DESIGN_LIST`, `DESIGN_SWITCH` (answers `E_UNSUPPORTED`: switch by power off and the loader menu) |
| input | `CH_SET`, `CH_GET`, `SETTINGS_GET` |
| clock | `TB_SET`, `TB_GET` (sample rate 800–1000 MS/s) |
| trigger | `TRIG_SET`, `TRIG_GET` |
| capture | `FAST_FRAME`, `CAPTURE`, `SERIES_ARM`, `SERIES_STAT`, `SERIES_STOP`, `SERIES_TABLE`, `SERIES_READ` |
| streams | `STREAM_STAT`, `STREAM_RESEND`, `STREAM_CLOSE`, `BUF_WRITE`, `BUF_STREAM`, `BUF_STAT` |
| calibration | `RXCAL`, `LANECAL` |
| generator | `GEN_SINE`, `GEN_OFF`, `GEN_CLK1` |

Back: [08-develop](README.md)
