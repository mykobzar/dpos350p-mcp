# What do I do when the module misbehaves?

This page lists how the module comes back from a bad firmware, and common symptoms with their cause and fix. It is for
the module fitter. It covers the module only; for the device itself see [Recovery](../01-overview/recovery.md).

> **Warning.** The module is powered from the battery and wired to the CPU reset, the power key and the FPGA
> JTAG. A bad module firmware can affect the device even when it runs the stock firmware. This is why every build passes
> the pin check ([Check the module](8-verification.md)).

## How the module comes back

| What happened | Way back | Needs the module's Wi-Fi |
|---|---|---|
| new firmware does not start or is not confirmed | automatic return to the previous firmware within 5 minutes (on the next restart of the unconfirmed image) ✅ on the bench | no |
| firmware confirmed, but its Wi-Fi does not work | update through the loader over the device's USB ([Update](7-update.md#through-the-loader-over-usb)) ✅ | no |
| wrong home network settings | the module raises its own network `DPOS-ESP-XXXX` if the home network is not seen for 30 s from start-up; its page says why the network was not joined. Or set the network through the loader (`esp_ctl net-set`) | USB path: no |
| the module password is forgotten | reset the module from the PC over the device's USB (loader 3.1.0, a question on the screen) and set it up again; or erase it over the XIAO's own USB ([Wi-Fi setup](6-wifi-setup.md#the-module-password-is-forgotten)) | no |
| firmware confirmed, but the CPU link does not work | builds with `UPD_WIFI_APPLY=1` (the default): update over Wi-Fi, applied when the CPU has been silent for at least 60 s 🟡 | yes |
| both Wi-Fi and the CPU link broken in a confirmed firmware | only the XIAO's own USB, **inside the case**. There is no other way back | — |
| a firmware that holds the CPU reset, the key or JTAG at every start | if it happens at random: a module restart or a flat battery clears it. If at every start and with no network: only by opening the case. The pin check on every build prevents this | — |

The confirmation rule protects the way back: a new image is confirmed only after the CPU↔ESP path is shown to
work.

## Symptoms

| Symptom | Likely cause | What to do |
|---|---|---|
| the board is not in the browser's list of ports, or the page says `No ESP chip answered on this port` | a charge-only cable; another program holds the port; the board is not in its download mode | another cable and USB port; close serial monitors; hold **BOOT** while you plug the cable in ([First firmware](5-firmware.md#way-a-the-browser-page)) |
| the page says `The write did not finish` | the cable or the port dropped out during the write | connect the board again, by the BOOT button if needed, and write once more; an interrupted write does no lasting harm |
| after the first firmware the network `DPOS-SETUP-XXXX` is not in the Wi-Fi list | the phone has not searched again yet; or the module went to sleep (10 minutes after its start without the instrument) | refresh the Wi-Fi list; unplug the board's USB cable and plug it in again |
| `http://dpos-esp-xxxx.local/` does not open | the phone or PC does not resolve `.local` names, or is on another network | open the module's address from the list of devices of your router (device `dpos-esp`) |
| the module answers `403` | it was addressed by a name it does not know, for example one the router made up | use `dpos-esp-xxxx.local`, `dpos-esp.local` or the address |
| the module raises no network of its own, is not on your network and shows no page, while the loader still loads FPGA designs through it | its stored settings are incomplete or cannot be read; the module then closes its network side | reset the module from the PC over the device's USB, or erase it over the XIAO's own USB, and set it up again ([Wi-Fi setup](6-wifi-setup.md#the-module-password-is-forgotten)) |
| module keeps rebooting, never on the network | powered from the fan connector (VBUS dips to 3 V on Wi-Fi bursts) | power it from the battery through BAT+/BAT− ([Power](4-power-key-fan.md)) |
| module not reachable with the device off | it sleeps 5 s after the device is switched off (10 min after it is first powered) | switch the device on; or send `POST /api/stay?min=N` before switching off |
| loader says `ESP does not answer` right after power-on | the module starts the SPI link 20–25.5 s after the device is switched on | the loader waits up to 30 s; if it still fails, try again after 30 s |
| `POST /api/jtag/idcode` → `409` "instrument is off" | RESET reads 0: the device is off | switch the device on |
| `409 busy` on `/api/reset`, `/api/spi/stop` or network changes | an FPGA load, a JTAG read, an update or the "install" flag is active | wait; clear the install flag with `POST /api/install?on=0` |
| `/api/ota/apply` → `409 NEED_DEVICE` | the CPU is talking to the module, so applying over Wi-Fi without the on-screen question is not allowed | update through the loader over USB |
| 2.4 GHz slow, with pauses | busy band | 5 GHz is used first (both bands after 25 s without a network); 802.11n HT40 first, 802.11ax 20 MHz if there is no connection in 12 s |
| the device switched off when you touched something | the K2 button pad and the FPGA-side end of a `472` resistor are sensitive | measure only where [Opening the device safely](2-opening-and-safety.md) says |
| `lines.uncmd` is 1 with `uncmd_mask` 16 | seen once: one event on bit 4 (GPIO4 = TMS); all other recorded statuses show 0. Cause unknown ❓ | note it; check whether it happened around a power-off |
| crash record in `/api/status` → `crash.last` | the firmware crashed and restarted (all lines are released on a crash) | `GET /api/coredump` for the dump; `POST /api/coredump/erase` to clear it |

## The module does not touch the SPI NOR or the FPGA flash

The module never writes the SPI NOR or the FPGA flash, and power-cycling the device always brings the stock FPGA design
back. Evidence on the test unit: after a firmware fault had left the SPI lines MOSI and CS driven for some minutes, the
whole 2 MB SPI NOR was read back and compared with the backup: **0 differences**. Since then the SPI lines are checked
by the pin check in every build.

If the device itself no longer boots, recovery goes through the stock updater (`.iso`) or FEL:
[Recovery](../01-overview/recovery.md).

Next: [Remove the module](removal.md) (only if you want to)
