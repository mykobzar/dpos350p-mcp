# Talk to the loader from the PC

How a PC reaches the loader over USB or Wi-Fi, how to use the command-line tool `mcpscope.tools.wifi`, and how to take
a screenshot. Use it to run the device without touching it; the same link is what the MCP server
and AI agents use ([../06-mcp/README.md](../06-mcp/README.md)).

**Needs:** the loader in its menu ([menu.md](menu.md)); for USB the udev rule
([../02-install/1-pc-setup.md](../02-install/1-pc-setup.md#3-usb-access-without-root)); for Wi-Fi the ESP module in your
network ([../04-esp32/6-wifi-setup.md](../04-esp32/6-wifi-setup.md)).

Run every command from the repository root, with the Python of the virtual environment, `.venv/bin/python`
([../02-install/1-pc-setup.md](../02-install/1-pc-setup.md#2-python-packages)): the USB link needs the `pyusb` package
installed there.

## The two links

| Link | What | Needs |
|---|---|---|
| USB | vendor-class device `8888:2222` "FNIRSI DPOS350P MCP", bulk endpoints; framing from `host/dposlib` | the udev rule; the cable (the device does not charge meanwhile) |
| Wi-Fi | TCP port 5350 of the ESP module, password login (`DPOSAUTH`), the same frames | the ESP module in your network |

Some loader commands are **USB only**: module network settings, module firmware replacement, module restart, and USB
mode. If the module is misbehaving, you can still repair it over the cable.

## Settings

| Variable or option | Meaning |
|---|---|
| `DPOS_WIFI_PASS` | the module password (Wi-Fi only). Read from the environment only; the tool refuses it on the command line. For a module set up without a password, set it to an empty value: `export DPOS_WIFI_PASS=` |
| `DPOS_ESP_HOST` | the module address; otherwise the names `dpos-esp` and `dpos-esp.local` are tried |
| `DPOS_ROLLOUT_OK=1` | required by every command that writes; see below |
| `DPOS_ROLLBACK_DIR` | default for `--rollback-dir` (an absolute path on the PC) |
| `--port usb` | use USB instead of Wi-Fi; placed after the command name |
| `--host HOST[:TCP]`, `--tcp-port`, `--http-port` | override the module address and ports |
| `--wait S` | how long to wait for the module link after power-on (0: do not wait) |

```sh
export DPOS_WIFI_PASS=...            # module password
export DPOS_ESP_HOST=192.168.x.y     # module address
.venv/bin/python -m mcpscope.tools.wifi info
.venv/bin/python -m mcpscope.tools.wifi info --port usb
```

Expected from `info`: `answering: loader; build "mcpscope-ldr71"; protocol 1.…; version 3.1.0 (0x03010000)`, the
capability list and the battery level.

## Commands

Read-only commands:

| Command | What it shows |
|---|---|
| `info` | who answers (loader or app), build string, version, battery |
| `status` | the loader state and the reason of the last start refusal |
| `apps` | the app list, as in the menu, with state and FPGA designs |
| `esp` | the ESP module state |
| `journal [--module]` | the recent log lines |
| `mem ADDR LEN [--out FILE]` | a memory read (see screenshots below) |
| `screen` | only explains that there is no screenshot over Wi-Fi |

Commands that change something: `start`, `install`, `remove`, `loader-update`, `fpga-load`, `power-off`,
`power-on`, `stay --min N`. They are described in [apps.md](apps.md) and [update.md](update.md).

**`DPOS_ROLLOUT_OK=1`.** Every command that writes (install, remove, loader update, FPGA load, power) refuses to run
unless this environment variable is set. It protects against a write started by mistake. Use `--dry-run` first: it checks
everything on the PC and contacts neither the module nor the device.

## Exit codes

| Code | Meaning |
|---|---|
| 0 | done |
| 1 | refused, nothing changed on the device |
| 2 | failure after a write started; read the outcome with `apps` or `status` |
| 3 | the person at the device refused or did not answer |
| 4 | argument or environment error; the device was not contacted |
| 5 | password not accepted |
| 6 | module or link not ready, no connection |
| 7 | not available over Wi-Fi |
| 8 | a person is needed at the device (`fpga-load` only) |

The reference list is in `mcpscope/tools/wifi/README.md`.

## Take a screenshot

There is no screenshot command. A screenshot is a plain memory read of the stock firmware's LCD front buffer:

| Item | Value |
|---|---|
| Address | `0x41fb8fe8` (`FW_FB_FRONT` in `mcpscope/loader/src/fw2.h`) |
| Format | RGB565, little-endian 16-bit words (5 bits red, 6 green, 5 blue) |
| Size | 1022 × 600 pixels, line stride 2044 bytes (`FB_STRIDE`), 600 × 2044 = 1 226 400 bytes |
| Command | `MEM_READ` (`0x0F10`, request `<addr u32, len u32>`), at most 64 KiB per request |
| Link | **USB only**: over Wi-Fi the loader answers `MEM_READ` only inside its own image in memory (`wl_env_area` in `mcpscope/loader/src/ldr_wifi.c`) |

Reading memory changes nothing and needs no `DPOS_ROLLOUT_OK`. It works while the loader runs.

1. Read the frame buffer in 19 pieces:
   ```sh
   for i in $(seq 0 18); do
     off=$((i * 65536)); len=$((1226400 - off)); [ $len -gt 65536 ] && len=65536
     .venv/bin/python -m mcpscope.tools.wifi mem $((0x41FB8FE8 + off)) $len --port usb --out fb_$(printf %02d $i).part
   done
   ```
   Expected: 19 lines `read N bytes from 0x… → fb_NN.part`.
2. Join the pieces and convert them to an image (PPM, which most viewers open):
   ```sh
   .venv/bin/python - <<'EOF'
   import glob, struct
   raw = b''.join(open(p, 'rb').read() for p in sorted(glob.glob('fb_*.part')))
   assert len(raw) == 1226400
   out = bytearray()
   for y in range(600):
       for x in range(1022):
           v, = struct.unpack_from('<H', raw, y * 2044 + 2 * x)
           out += bytes(((v >> 11) << 3, ((v >> 5) & 63) << 2, (v & 31) << 3))
   open('screen.ppm', 'wb').write(b'P6 1022 600 255\n' + out)
   EOF
   ```

Next: [apps.md](apps.md)
