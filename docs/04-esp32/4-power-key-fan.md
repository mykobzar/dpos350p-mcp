# How is the module powered, and how do the key and the fan work?

This page explains where the module gets its power, when it sleeps and wakes, how the power-button key holds the
device on during an FPGA design load, and how the fan is controlled. It is for the module fitter. Numbers are for
firmware 0.15.0.

## Power from the battery

The module is powered **from the device's battery, directly, past the power switch**:

- XIAO `BAT+` → battery + (red), through a fuse of about **1 A** close to the battery;
- XIAO `BAT−` → battery − (black).

Battery − is the board ground (0 Ω, measured on the test unit). There is no shunt in the minus, so `BAT−` can go to the
battery connector's minus.

### Do not power the module from the fan connector

> **Warning.** The fan connector's 5 V cannot power the module. On every Wi-Fi burst VBUS dropped from 5.04 V to
> 3.05 V within about 2 ms, hundreds of times below 4.6 V. Below 4.33 V the XIAO switches to its battery input and
> resets. Even with 1500 µF on VBUS the voltage still dropped to 4.09 V every 316 ms. The fan line is weak (single to
> tens of ohms, slow recovery), and it is present only while the device is on.

The device's 3.3 V rail is not suitable either: Wi-Fi peaks of 300–500 mA 🟡.

### VBUS and the XIAO's USB

**XIAO VBUS is not connected.** If it were wired to the fan line, the XIAO charger (200 mA) would load the weak line
and charge the device battery from it.

> **Warning.** If you plug a USB cable into the XIAO **inside** the device while `BAT+` is connected, the XIAO charges
> the device battery at about 200 mA. Do not leave it like that.

### Current

| State | Current | Verified |
|---|---|---|
| deep sleep (device off), whole module from BAT+ | **0.01 mA** on a multimeter with 10 µA resolution (so roughly 5–15 µA) | ✅ |
| awake, Wi-Fi active | total device load estimated at 1.5–2.5 A at 3.7 V; one long session drained the battery from 75 % to 5 % in 3.5–4 h | 🟡 |

## Sleep and wake-up

The module senses whether the device is on through the **RESET line** (SPI/FEL row 2 R, on D1 / GPIO0): 1 = on,
0 = off.

| Event | Behaviour | Verified |
|---|---|---|
| battery connected (module powered for the first time) | stays awake **10 minutes** even if the device is off: time for the first setup, to log in and to update. A module without a home network stays awake up to 30 minutes while a phone or PC is on its own network | ✅ code |
| device switched off | RESET = 0 for **5 s** → all lines to the device are made inputs, the TMS pull-up is removed, then deep sleep | ✅ |
| device switched on | RESET = 1 wakes the module; it rejoins Wi-Fi by itself | ✅ |
| `POST /api/stay?min=N` | do not sleep for N minutes (at most 240) | ✅ code |
| sleep is postponed | while an update is unconfirmed or being received, and while the key is held | 🟡 code |
| SPI link to the CPU after power-on | started by the module 20–25.5 s after the device is switched on; the loader waits up to 30 s for it before loading an FPGA design | ✅ |

The module **cannot switch the device on remotely**: it is asleep when the device is off and has no wake-up timer.

## Battery

The device reports its battery level in steps of 10 %. The PC tools refuse below the thresholds: **50 %** to load an
FPGA design (the key holds the power during the load), **40 %** to install firmware (module or loader); stop at
**10 %** and switch off cleanly. The full rules are in [Safety](../01-overview/safety.md).

## The power-button key

### Why it exists

The stock FPGA design holds the device's power on through FPGA pin 6. When the FPGA is erased for a new design, all its
pins are released and that hold is gone: the device would switch itself off in the middle of the load. While the FPGA
is reloaded, the module therefore holds the power button down with a MOSFET.

### Circuit

AO3400A: drain → button pad **K2**, source → button pad **K1** (ground), 100 kΩ gate–source, gate through 100 Ω to the
XIAO back pad **MTDI** (GPIO3). After start-up and during sleep MTDI is an input with a pull-down.

### Measured behaviour

On the test unit:

- no command: FPGA pin 7 (button) = 1, key open;
- 400 ms press with the device on: pin 7 = 0 during the press, the power hold (pin 6) dropped to 0 at once, and the
  device **switched off** after release;
- 1 s press with the device off: the device **switched on**;
- FPGA load with the key and no finger on the button: key held, load 2.8 s, pin 6 = 1 again right after, key released,
  the device keeps running.

> **Warning.** Any press of the key (or the button) switches a running device off. Only the module itself presses the
> key, during a design load, or on purpose to switch the device off or on.

### When the key is released

| Rule | Verified |
|---|---|
| A design load presses the key **with no time limit** | ✅ code |
| The key is released **only** when JTAG reads, with RESET = 1, IDCODE `0x1100481B` and a SAMPLE in which FPGA pin 6 is an **output driving 1**, that is, the new design holds the power itself. The status then shows `rule_released 1`, `last_pin6 1` | ✅ |
| Exception: RESET = 0 for **≥ 5 s** without edges (the device was switched off) → release unconditionally. A 100 ms reset pulse or noise does not count | ✅ code and model |
| If the design did not load, the module restores the stock design from the FPGA flash, **keeps** the key pressed and reports to whoever asked (loader, app or PC). That requester decides to retry or to switch off. The "release key" command: frame 10 op 6, `POST /api/button/release`, or `POST /api/button?ms=0` | 🟡 code and model (a failed load was never provoked on the device) |
| Module restart, rollback of an unconfirmed update and sleep **wait** until the key is released | 🟡 code |
| On a crash the module releases all lines to the device, the key first, within microseconds | ✅ 13 µs measured on the test unit with an earlier firmware build; 🟡 not re-measured on 0.15.0 |

The remaining risk 🟡: if the ESP crashes while only the key holds the power, the key is released and the device
switches off. This damages nothing; the device is only switched off.

## The fan

AO3400A on the back of the XIAO: drain → fan **black** wire, source → short wire to the fan connector (−), gate 100 Ω
to **D3** (GPIO7) and 100 kΩ to XIAO 3V3. SS34 across the fan (cathode to red +, anode to drain).

| Behaviour | Verified |
|---|---|
| no signal from the ESP (not running, in reset, removed) → full speed | ✅ |
| `POST /api/fan?pct=20..100&hz=20..30000`; 25 kHz PWM by default; minimum 20 % (cooling is needed). 50 % at 25 kHz is noticeably quieter | ✅ |
| chip above 75 °C → 100 % until it is ≤ 65 °C for 30 s; during a Wi-Fi stream sent by the ESP → at least 75 % | 🟡 code |
| the setting is kept in NVS | ✅ code |

Noise check on the test unit (case closed, CH1 with a shorted probe, 5 mV/div):

- no 25 kHz PWM harmonics visible (≤ 6 µV, with an ADC step of about 200 µV);
- baseline noise 0.25 mV RMS at 50 % and 100 % fan speed;
- in 3 of 7 records at 50 % the noise rose to 0.33–0.67 mV; not seen at 100 % (0 of 4). Small sample 🟡;
- full-speed Wi-Fi traffic on 5 GHz: 0.058 → 0.059 mV, no effect.

Whether the 50 % fan setting heats the input stages more is not measured ❓.

Next: [First firmware](5-firmware.md)
