# Factory + MCP10

The factory oscilloscope with everything it normally does, **plus** a protocol analyzer on the screen, extra generator
modes and a PC link. The factory menus, buttons and measurements keep working, and a person at the screen and a program
on the PC can use the device at the same time. For owners who decode buses or drive the scope from a PC.

**Needs:** the folder built and installed as in [patched-firmware.md](patched-firmware.md).

> **Warning.** The generator output has no off switch: it is always active. To turn it off, set amplitude 0, offset 0
> and disabled (`dpos_generator(enabled=false)` does that). Do it before you change what is connected, and when you
> finish. The PC link reads the disk but does not write it.

The variant starts on the test unit. The ✅ marks below are for functions as tested on that unit with the same code
installed as a plugin; the variant packages that code unchanged except for the read-only disk. All checks used the
device's own generator as the signal source (output wired to CH1).

![Oscilloscope view with the DEC button](../../images/variant-mcp10-scope-dec.png)

*Device screen capture: the factory oscilloscope with the added DEC button.*

## On the screen

A **DEC** button appears in the top left corner of the oscilloscope area. Tap it to switch to the analyzer view; tap
**DEC** in the analyzer header to go back. ✅

The analyzer view replaces only the waveform area. The top bar (System, Function, Measure, ...), the right column
(Run/Stop, Auto, V/div, 50 %, T) and the bottom bar (CH1, CH2, HOR, ACQ, TRI, GEN) work as usual, and their pop-up
menus open on top of the analyzer. ✅ It draws in about 3 ms per frame, with no flicker. ✅

![Analyzer: UART decode, Terminal tab](../../images/variant-mcp10-analyzer-uart.png)

Layout, top to bottom:
- **Status strip** per channel: peak-to-peak, low and high levels, threshold, frequency and duty cycle (or
  "aperiodic"), clipping. ✅
- **Mini graph** of both channels with the logic threshold dashed. ✅
- **Event strip**: one coloured block per decoded event along the time axis, labelled where it fits. ✅
- **Header**: protocol button, tabs **Table / Values / Terminal / Stats**, frame time, **Send** (IR and 433 MHz), **DEC**. ✅
- **Panel** with the selected tab. Drag with a finger to scroll the table. 🟡 (scrolling by touch was not tried from the PC)

The display stays steady: the analyzer looks for a pause in the signal and starts the shown part there ("sync: pause");
a signal without pauses is shown live ("live"). ✅

## Protocol analyzer

Tap the protocol button for a grid of 22 entries (16 protocols, some on a choice of channels), four per row. Line names say which channel carries which signal.

![Analyzer: protocol picker](../../images/variant-mcp10-analyzer-picker.png)

| Protocol (grid name) | Lines | What is shown | Checked |
|---|---|---|---|
| Pulses CH1 / CH2 / CH1+2 | 1-2 | every pulse: start, level, width; Stats: frequency, duty, min/mean/max widths | ✅ |
| UART CH1 / CH2 / CH1+2 | 1-2 | bytes as hex and characters, framing and parity errors, break; automatic baud rate; 8N1, 8E1, 8O1; inverted lines; Terminal tab shows the text | ✅ CH1 ("Hello DPOS!", 9600 and 300-115200 baud on the PC); CH2 🟡 same decoder |
| I2C SCL1 SDA2 | 2 | START / repeated START / STOP, 7-bit address, R/W, ACK/NACK, data | 🟡 PC tests; ❓ device (needs a real I2C bus) |
| SPI m0 / m1 / m3 CK1 D2 | 2 | bytes, modes 0-3, MSB/LSB first; frames split by clock pauses (no chip select line) | 🟡 PC tests; ❓ device |
| 1-Wire CH1 | 1 | reset/presence, ROM commands by name, function commands, family (DS18B20, DS18S20, DS1822, DS2401), CRC-8 check | ✅ incl. a deliberately bad CRC shown in red |
| CAN CH1 | 1 (transceiver RX) | ID (standard and extended), DLC, data, CRC-15, ACK, stuff errors; automatic bit rate 10k...1M | ✅ 125k standard, 500k extended |
| IR CH1 | 1 | NEC (incl. repeat code), Samsung32, Sony SIRC 12/15/20, RC5 (toggle bit); receiver output or raw signal with carrier (carrier frequency shown) | ✅ all five, Sony with a 40 kHz carrier |
| OOK 433 CH1 | 1 (receiver output) | EV1527 / PT2262 / rc-switch: code, number of bits, pulse length T | ✅ |
| WS2812 CH1 | 1 | R, G, B per LED with a colour swatch, LED number, chain reset | ✅ |
| DHT CH1 | 1 | DHT11 / DHT22 humidity and temperature, checksum | ✅ both, incl. negative temperature |
| Modbus CH1 | 1 | Modbus RTU: address, function by name, registers, exceptions, CRC-16; 8E1 or 8N1 picked automatically | ✅ both |
| DMX512 CH1 | 1 | break, start code, channel values | ✅ |
| MIDI CH1 | 1 | Note On/Off with note name, Control, Program, Pitch Bend, running status, real-time, SysEx | ✅ |
| PS/2 CK1 D2 | 2 | scan codes with key names, release and extended prefixes, parity | 🟡 PC tests; ❓ device |
| SWD CK1 IO2 | 2 | line reset, requests (AP/DP, read/write, register name), ACK OK/WAIT/FAULT, data, parity | 🟡 PC tests; ❓ device |
| TM1637 CK1 D2 | 2 | display commands and digits | 🟡 PC tests; ❓ device |

![Analyzer: CAN frames, Table tab](../../images/variant-mcp10-analyzer-can.png)

How much fits into one capture (one capture = 10 divisions of the timebase): about 200-600 bytes of bus traffic, for
example about 570 bytes of UART at 115200 baud on one channel, or about 220 bytes of I2C at 400 kHz. Longer exchanges
are read capture by capture. 🟡 (calculated from the sample memory: 47 504 points on one channel, 23 752 on two)

## Chip-level values

The **Values** tab turns decoded bus traffic into readings: temperature, pressure, CO2, position, text of an LCD, image
of an OLED. Each recognised chip gets a card with its name, address, "confirmed" or "by address", age and values.

![Analyzer: Values tab with sensor cards](../../images/variant-mcp10-analyzer-values.png)

Chip descriptions are data files (`.chip`, format in `patch/chips/README.md`). The variant folder carries them and the
device reads them from `/apps/MCP10/`, so installing the folder installs them 🟡.

| Bus | Chips (27 descriptions) | Checked |
|---|---|---|
| UART | PMS5003 (dust), MH-Z19 (CO2), SDS011 (dust), LD2410 (presence radar, 256000 baud), RDM6300 (RFID), GPS NMEA ($GGA/$RMC: fix, satellites, position, altitude, time, speed), PZEM-004T (Modbus: V, A, W, Wh, Hz, PF) | ✅ all seven, the generator imitating each sensor |
| 1-Wire | DS18B20 (temperature, resolution, TH/TL), DS18S20 | ✅ DS18B20; DS18S20 🟡 |
| I2C | BME280, BMP280 (Bosch compensation), SHT3x, SHT4x, AHT10/20, BH1750, INA219, INA226, ADS1115, DS3231, DS1307, MPU6050, PCF8574, LCD 16x2/20x4 behind PCF8574 (text), SSD1306 (OLED image) | 🟡 PC tests (e.g. the BMP280 datasheet example: 25.08 C, 1006.53 hPa); ❓ device |
| SPI / two-wire | MAX7219 (digits or 8x8 matrix), TM1637 (digits, colon, brightness), HX711 (24-bit value and gain) | 🟡 PC tests; ❓ device |

Bosch sensors send their calibration only at power-up: if it was not captured, the card shows raw values and a hint to
restart the sensor during capture.

## Generator modes

The factory generator (sine, square, triangle and so on) stays as it is. MCP10 adds modes driven from the PC:

| Mode | What it does | Checked |
|---|---|---|
| UART text | any text at any common baud rate, 0...3 V | ✅ "Hello DPOS!\r\n" decoded on the device |
| Bus frames | 1-Wire, WS2812, DHT11/22, MIDI, DMX512, Modbus 8E1/8N1, CAN, OOK 433, and sensor frames (PMS5003, MH-Z19, SDS011, LD2410, RDM6300, DS18B20, GPS, PZEM-004T) in a loop | ✅ each decoded on the device |
| Arbitrary waveform | up to 2000 points per period, from a formula of the phase or a list of levels; up to 125 M points/s | ✅ 1 kHz sine 3.19 Vpp |
| PWM | frequency and duty or pulse width, e.g. a 50 Hz servo signal of 1500 us | ✅ 50.01 Hz, 7.50 % |
| Keyed output | carrier bursts switched by a list of durations (experimental) | ✅ NEC with a 38 kHz carrier recorded by the device |

Output offset is limited to +-3 V around zero with the given swing; 0...3.3 V is not possible, the default is 0...3 V. ✅

## IR and 433 MHz transmitter

The generator output sends remote-control codes:
- **IR**: NEC, Samsung, Sony, RC5 with a carrier (to an IR LED through a transistor) or without (straight into the
  receiver line of the target device). ✅ (self-test: sent and decoded by the device itself)
- **433 MHz OOK** (rc-switch protocol 1 / EV1527) to the data input of a transmitter module such as FS1000A. ✅ self-test
  (code 5A5A5A, 24 bits, T 349 us); ❓ with a real transmitter module.
- **Send** button in the IR and OOK 433 analyzer: tap a decoded frame, tap **Send** to repeat it. ✅
- **Learning remote** on the PC: learn a decoded frame (or a raw burst of an unknown protocol) under a name, send it
  later. The library is kept on the PC, not on the device. ✅ (RC5 learned and repeated to the microsecond)

![Analyzer: IR frame with the Send button](../../images/variant-mcp10-analyzer-ir.png)

## From the PC

| Link | What | State |
|---|---|---|
| USB | vendor-class device `8888:2222` "DPOS350P MCP"; about 11 MB/s, a screenshot in 0.23 s | ✅ (as the plugin) |
| Wi-Fi | the same protocol over TCP port 5350 through the ESP module | ❓ not checked with ESP firmware 0.15.0 |

The MCP server is `host/dposlib/mcp_server.py`; Python packages are in `host/requirements.txt`.

```sh
cd host
DPOS_PORT=usb python3 -m dposlib.mcp_server       # auto | usb | wifi | tcp:<host>:<port>
```

For `wifi`, set `DPOS_ESP_HOST` and `DPOS_WIFI_PASS`. Every call that changes something is written to an audit log
(`DPOS_AUDIT_LOG`).

## MCP tools

One line per tool. Marks are for the device unless stated.

**Device and screen**
- `dpos_info` — device, plugin build, protocol, capabilities, limits ✅
- `dpos_status` — run/stop, trigger, settings and capture counters, sample rate, timebase, battery ✅
- `dpos_get_config` — both channels (V/div with probe, coupling, bandwidth), timebase, trigger ✅
- `dpos_screenshot` — the screen, 1022 x 600 PNG ✅
- `dpos_ui_tap` — tap the screen at (x, y): any factory menu can be reached ✅
- `dpos_clocks` — CPU and bus clocks, read only ✅

**Settings**
- `dpos_run_control` — run / stop / single / autoset ✅
- `dpos_set_channel` — on/off, V/div, coupling, probe, bandwidth, position ✅
- `dpos_set_timebase` — 5 ns ... 50 s per division ✅
- `dpos_set_trigger` — mode, edge, source, level ✅

**Capture and analysis**
- `dpos_fetch_waveform` — the current record in volts with per-channel statistics, arrays saved as `.npz` ✅
- `dpos_capture` — one single-shot capture ✅
- `dpos_burst` — up to 64 records back to back without drawing: about 360-380 captures/s at 20 us/div (factory: about 40/s) ✅
- `dpos_device_measurements` — the device's own automatic measurements ✅
- `dpos_measure` — measurements on the PC (levels, frequency, duty, edges) ✅
- `dpos_fft` — spectrum on the PC: fundamental, harmonics, THD, noise floor, SNR ✅
- `dpos_report` — PNG + HTML report of a record ✅
- `dpos_spectrum` — the factory spectrum analyzer result (peaks in dBmV, array) ✅
- `dpos_fra` — the factory frequency-response analyzer result (gain, phase, -3 dB bandwidth) ✅
- `dpos_save_state_file` — the full device state in its `.wav` format, saved on the PC ✅

**Protocol analyzer**
- `dpos_decode_protocols` — list of decoders ✅
- `dpos_decode_setup` — select protocol and tab, show or hide the analyzer view ✅
- `dpos_decode_read` — decoded events with times, values, ACK, errors, UART text ✅
- `dpos_decode_values` — chip cards and readings (Values tab) ✅
- `dpos_decode_chips_install` — disabled: it would write the device disk

**Generator**
- `dpos_generator` — waveform, frequency, amplitude, offset, duty ✅
- `dpos_generator_uart` — UART text ✅
- `dpos_generator_bus` — bus and sensor frames in a loop ✅
- `dpos_generator_ir` — IR frame as a receiver output ✅
- `dpos_generator_arb` — arbitrary waveform, PWM ✅
- `dpos_generator_key` — keyed carrier bursts (experimental) ✅

**Transmitters and instruments**
- `dpos_ir_send` — IR code from the generator output ✅
- `dpos_ir_remote` — learning remote: list, learn, learn raw, send, delete ✅
- `dpos_rf_send` — 433 MHz OOK code to a transmitter module ✅ self-test, ❓ with a module
- `dpos_tdr` — cable reflectometer: distance and type of reflections (open, short, matched), load estimate; about 0.1 m
  accuracy, nearest reflection about 4 m on coax (generator edge 15 ns ✅) — ❓ not tried with a cable
- `dpos_lcr_measure`, `dpos_lcr_calibrate` — LCR measurement computed on the PC (generator, reference resistor, two
  channels) 🟡 PC tests; ❓ with real parts. The on-screen LCR meter is the other variant, see [factory-lcr.md](factory-lcr.md)

**Logging**
- `dpos_log_start`, `dpos_log_status`, `dpos_log_stop`, `dpos_log_report` — background log of chip values,
  measurements and decoded events on the PC (CSV + events), with a report ✅

**Files**
- `dpos_files`, `dpos_file_read` — list and download files from the device disk 🟡 (read-only build)
- `dpos_file_install`, `dpos_file_delete` — refused in this variant: `the disk is read-only in this variant` 🟡
- `dpos_reboot` — restart; the device comes back to the loader menu 🟡

Not available in this variant: `dpos_apps` / `dpos_app_start` (there is no app menu inside the variant), `dpos_scope8_burst`
(needs another FPGA design; the variant uses the factory design), the LCR meter screen tools `dpos_lcr_view`,
`dpos_lcr_read`, `dpos_lcr_sweep`, `dpos_lcr_cal` (only in "Factory + LCR meter").

## Limits

- **Speed is the factory speed.** MCP10 shares the processor with the factory program and its acquisition loop: tens of
  frames per second, a pause of about 85 ms between captures at idle. `dpos_burst` bypasses the drawing for short series.
- **Two inputs, common ground.** Protocols with more than two lines (SPI with chip select and both data lines, I2S, JTAG) do
  not fit. SPI is decoded from the clock and one data line.
- **Trigger is the factory edge trigger.** There is no trigger on content; the analyzer syncs on pauses in software.
- **Probe switch.** The device cannot see the 1X/10X switch on the probe; volts are right only when the channel setting
  matches the probe.
- **The screen is shared.** A person and the PC change the same settings; the tools report a settings counter so the PC
  notices changes made by touch.
- **No disk writes** from the PC link
  ([patched-firmware.md](patched-firmware.md#the-two-variants-you-can-build)).

Next: [factory-lcr.md](factory-lcr.md)
